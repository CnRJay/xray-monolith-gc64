#include "stdafx.h"
#pragma hdrstop

#include "ResourceManager.h"
#include "blenders\Blender_Recorder.h"
#include "blenders\Blender.h"

#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"

#include "dxRenderDeviceRender.h"

#include "svp_constants.h"
#include "svp_console.h"

extern Fvector4 ps_dev_param_8;
extern Fvector4 ps_s3ds_param_2;
extern Fvector4 ps_s3ds_param_3;
extern Fvector4 ps_s3ds_param_4;

static constexpr int S3DS_SEE_THROUGH_BIT = 1 << 2;

// stale nvg patch shaders still declare this, a deterministic zero keeps them on authored behavior
static class svp_nvg_view_binder : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		RCache.set_c(C, 0.f, 0.f, 0.f, 0.f);
	}
} binder_svp_nvg_view;

// pip intent flags for the patched 3DSS shaders, x/y/z = strip parallax shadow / chromatism /
// nvg blur under true PiP, the per-image-type judgment lives in the shader
static class svp_control_binder : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		extern int ps_r__svp_clean_optics;
		extern int ps_r__svp_thermal_sim;
		extern int ps_r__svp_chroma;
		const float k = (ps_r__svp_clean_optics && Device.true_pip_on) ? 1.f : 0.f;
		// chromatism kept when r__svp_chroma is on so real per-scope CA survives clean optics
		const float ky = (ps_r__svp_clean_optics && !ps_r__svp_chroma && Device.true_pip_on) ? 1.f : 0.f;
		const float ts = (ps_r__svp_thermal_sim && Device.true_pip_on) ? 1.f : 0.f;
		RCache.set_c(C, k, ky, k, ts);
	}
} binder_svp_control;

// pip keeps the packed 3DSS lane untouched and publishes the effective scale separately
static class svp_mas_binder : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		const float packed = ps_s3ds_param_2.w;
		const float fraction = fmodf(packed, 0.01f);
		const bool authored = fraction > 0.0005f && fraction < 0.0095f;
		const float authored_scale = authored ? fraction * 1000.f : 0.f;
		const bool see_through = (int(ps_s3ds_param_4.w) & S3DS_SEE_THROUGH_BIT) != 0;
		const bool override_scale = authored && ps_r__svp_clean_optics
			&& Device.true_pip_on && Device.m_SecondViewport.IsSVPActive()
			&& ps_s3ds_param_3.x <= 1.5f && !see_through;
		const float effective_scale = override_scale ? 1.f : authored_scale;
		RCache.set_c(C, effective_scale, override_scale ? 1.f : 0.f,
			authored_scale, packed);

		if (ps_r__svp_cop_diag && Device.m_SecondViewport.IsSVPActive())
		{
			static u32 last_log = 0;
			if (Device.dwTimeGlobal - last_log > 1000)
			{
				last_log = Device.dwTimeGlobal;
				PipMsg("[SVP-MAS] packed=%.4f authored=%.3f effective=%.3f override=%d",
					packed, authored_scale, effective_scale, override_scale ? 1 : 0);
			}
		}
	}
} binder_svp_mas;

// glass optics tunables, y = field curvature edge softness, w = auto reticle flip, x z retired
static class svp_glass_binder : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		extern float ps_r__svp_field_curve;
		extern int ps_r__svp_autoflip_reticle;
		if (Device.true_pip_on)
			RCache.set_c(C, 0.f, ps_r__svp_field_curve, 0.f, ps_r__svp_autoflip_reticle ? 1.f : 0.f);
		else
			RCache.set_c(C, 0.f, 0.f, 0.f, 0.f);
	}
} binder_svp_glass;

// near-blur composite selector, x = scatter mode (0 gather default, 1 scatter accumulator)
static class svp_nearblur_binder : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		extern int ps_r__svp_nearblur_scatter;
		RCache.set_c(C, ps_r__svp_nearblur_scatter ? 1.f : 0.f, 0.f, 0.f, 0.f);
	}
} binder_svp_nearblur;

// glass environment data, x = veiling glare (sun near the scope boresight scatters off the coatings), y = rain
static class svp_env_binder : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		extern float ps_r__svp_veiling_glare;
		if (!Device.true_pip_on)
		{
			RCache.set_c(C, 0.f, 0.f, 0.f, 0.f);
			return;
		}
		const bool on_rt = CRenderThread::IsOnRenderThread();
		Fvector sun_dir{ 0.f, -1.f, 0.f };
		Fvector sun_color{ 0.f, 0.f, 0.f };
		float rain_density = 0.f;
		float sky_open = 1.f;
		if (on_rt && Device.m_rt_env.valid)
		{
			sun_dir = Device.m_rt_env.sun_dir;
			sun_color = Device.m_rt_env.sun_color;
			rain_density = Device.m_rt_env.rain_density;
			sky_open = Device.m_rt_env.sky_open;
		}
		else if (g_pGamePersistent)
		{
			sky_open = g_pGamePersistent->Environment().sky_open;
			if (g_pGamePersistent->Environment().CurrentEnv)
			{
				CEnvDescriptor& desc = *g_pGamePersistent->Environment().CurrentEnv;
				sun_dir = desc.sun_dir;
				sun_color = desc.sun_color;
				rain_density = desc.rain_density;
			}
		}
		const Fvector& fwd = Device.m_SecondViewport.svp_fwd;
		const float svp_fov = on_rt ? Device.m_rt_view.svp_fov : Device.m_SecondViewport.svp_fov;
		// sun_dir points FROM the sun, so -dot is how much the scope points TOWARD it
		float align = -sun_dir.dotproduct(fwd);
		float sun_luma = 0.299f * sun_color.x + 0.587f * sun_color.y + 0.114f * sun_color.z;
		float glare = 0.f;
		if (align > 0.f && ps_r__svp_veiling_glare > 0.f)
		{
			extern int ps_r__svp_glare_model;
			float fall;
			if (ps_r__svp_glare_model)
			{
				// Stiles-Holladay disability glare, veil falls as 1/theta^2 off axis, the floor is
				// the scope's own half fov where the sun enters the image and stops being veil
				const float t0 = _max(rad2deg(svp_fov) * 0.5f, 2.f);
				const float th = _max(rad2deg(acosf(_min(align, 1.f))), t0);
				fall = (t0 / th) * (t0 / th);
			}
			else
				fall = powf(align, 6.f);
			glare = fall * (sun_luma > 1.f ? 1.f : sun_luma) * ps_r__svp_veiling_glare;
		}
		extern float ps_r__svp_rain_optic;
		extern float ps_r__svp_rain_debug;
		extern int ps_r__svp_uv_debug;
		extern int ps_r__svp_autoflip;
		float rain = (ps_r__svp_rain_optic > 0.f) ? rain_density * ps_r__svp_rain_optic : 0.f;
		// no fresh drops land on the glass under a roof, same 0.1..0.25 cover range the rain scripts use
		const float open = clampr((sky_open - 0.1f) / 0.15f, 0.f, 1.f);
		rain *= open * open * (3.f - 2.f * open);
		// debug forces the droplets in any weather, the value stands in for the density product
		if (ps_r__svp_rain_debug > 0.f)
			rain = ps_r__svp_rain_debug;
		RCache.set_c(C, glare, rain, (float)ps_r__svp_uv_debug, ps_r__svp_autoflip ? 1.f : 0.f);
	}
} binder_svp_env;

// scope magnification (curMag/minMag/maxMag/fov), pip overrides with the engine range, else 3DSS Lua passthrough
extern Fvector4 ps_shader_scope_params;
extern float g_pip_scope_magnification;
extern float g_pip_scope_min_mag;
extern float g_pip_scope_max_mag;
extern float g_pip_scope_ratio;

// pip [SVP-RETBIND] logs the values the reticle shader actually receives at bind time
static void retbind_diag(const char* lane, float cur, float mn, float mx, float w)
{
	extern int ps_r__svp_diag;
	if (!ps_r__svp_diag) return;
	static u32 s_ms = 0;
	if (Device.dwTimeGlobal - s_ms < 1000) return;
	s_ms = Device.dwTimeGlobal;
	extern Fvector4 ps_s3ds_param_1;
	extern Fvector4 ps_s3ds_param_3;
	PipMsg("[SVP-RETBIND] lane=%s cur=%.3f min=%.3f max=%.3f w=%.1f mag=%.3f ratio=%.3f eng_min=%.3f eng_max=%.3f rsize=%.2f rtype=%.0f lua=(%.2f,%.2f,%.2f,%.2f) hudy=%.2f fovp=(%.2f,%.2f)",
		lane, cur, mn, mx, w, g_pip_scope_magnification, g_pip_scope_ratio,
		g_pip_scope_min_mag, g_pip_scope_max_mag,
		ps_s3ds_param_1.x, ps_s3ds_param_3.y,
		ps_shader_scope_params.x, ps_shader_scope_params.y, ps_shader_scope_params.z, ps_shader_scope_params.w,
		g_pGamePersistent ? g_pGamePersistent->m_pGShaderConstants->hud_params.y : 0.f,
		g_pGamePersistent ? g_pGamePersistent->m_pGShaderConstants->hud_fov_params.x : 0.f,
		g_pGamePersistent ? g_pGamePersistent->m_pGShaderConstants->hud_fov_params.y : 0.f);
}

static class shader_scope_params : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
#if 1 // pip drive curMag/minMag so the reticle current_zoom lands on mag/min (matches the 2D reticle)
		if (Device.true_pip_on && g_pip_scope_magnification > 0.01f)
		{
			// curMag = ratio*scope bounds the exit-pupil shadow, minMag solved so current_zoom = mag/min
			const float r = g_pip_scope_ratio;
			const float mn_eng = (g_pip_scope_min_mag > 0.01f) ? g_pip_scope_min_mag : g_pip_scope_magnification;
			const float zoom_ratio = g_pip_scope_magnification / mn_eng; // 1.0 at min zoom, scope zoom ratio at max
			const float cur0 = r * g_pip_scope_magnification;
			const float span = (zoom_ratio - 1.0f) * 2.5f; // (cur - mn) * 0.4 + 1 == zoom_ratio
			// the shader divides by minMag so it stays above zero, scaling cur and mx by the
			// same factor keeps the zoom span and the dial ratio exact instead of a floor
			const float k = (cur0 < span + 0.01f) ? (span + 0.01f) / cur0 : 1.0f;
			const float cur = cur0 * k;
			const float mn = cur - span;
			const float mx = k * r * ((g_pip_scope_max_mag > 0.01f) ? g_pip_scope_max_mag : g_pip_scope_magnification);
			// w = -2 is the true-PiP sentinel, the legacy Lua writes -1 so patched shaders gate on
			// w < -1.5 and stay inert at svpscope 0
			const float w = Device.m_SecondViewport.IsSVPActive() ? -2.f : ps_shader_scope_params.w;
			retbind_diag("pip", cur, mn, mx, w);
			RCache.set_c(C, cur, mn, mx, w);
		}
		else
#endif
		if (ps_shader_scope_params.y > 0.f)
		{
			retbind_diag("lua", ps_shader_scope_params.x, ps_shader_scope_params.y, ps_shader_scope_params.z, ps_shader_scope_params.w);
			RCache.set_c(C, ps_shader_scope_params.x, ps_shader_scope_params.y, ps_shader_scope_params.z, ps_shader_scope_params.w);
		}
		else if (Device.true_pip_on)
		{
			// engine fallback for a scope with no Lua data, only meaningful while PiP drives the mags
			const float cur = g_pip_scope_magnification;
			const float mn = (g_pip_scope_min_mag > 0.f) ? g_pip_scope_min_mag : cur;
			const float mx = (g_pip_scope_max_mag > 0.f) ? g_pip_scope_max_mag : cur;
			retbind_diag("fallback", cur, mn, mx, 0.f);
			RCache.set_c(C, cur, mn, mx, 0.0f);
		}
		else
			// svpscope 0 passes the authored vector through untouched
			RCache.set_c(C, ps_shader_scope_params.x, ps_shader_scope_params.y, ps_shader_scope_params.z, ps_shader_scope_params.w);
	}
}    shader_scope_params;

static class ssfx_issvp : public R_constant_setup
{
	virtual void setup(R_constant* C)
	{
		// pip force_water_reflect and force_svp_sss make this read 0 so the water and sun take their non SVP path
		const bool force0 = Device.m_SecondViewport.force_water_reflect || Device.m_SecondViewport.force_svp_sss;
		const float issvp = force0 ? 0.f : float(Device.m_SecondViewport.IsSVPFrame());
		RCache.set_c(C, issvp, 0, 0, 0);
	}
}    ssfx_issvp;

// one table drives both registration and the startup guard so the two never drift
static const struct { const char* name; R_constant_setup* setup; } s_svp_binders[] = {
	{ "shader_scope_params", &shader_scope_params }, // scope magnification
	{ "svp_control", &binder_svp_control }, // pip clean-optics intent flags
	{ "svp_mas", &binder_svp_mas }, // pip explicit attachment scale
	{ "svp_glass", &binder_svp_glass }, // pip glass optics tunables
	{ "svp_env", &binder_svp_env }, // pip glass environment data (glare, rain)
	{ "ssfx_issvp", &ssfx_issvp },
	{ "svp_nearblur_mode", &binder_svp_nearblur }, // pip near-blur composite selector
	{ "svp_nvg_view", &binder_svp_nvg_view }, // pip stale nvg patch inertizer
};

void RegisterSvpConstants(CBlender_Compile& dst)
{
	static bool s_validated = false;
	if (!s_validated) { s_validated = true; ValidateSvpConstants(); }
	for (const auto& b : s_svp_binders)
		dst.r_Constant(b.name, b.setup);
}

// name-matched binders fail silently, so log the table health once at first use
void ValidateSvpConstants()
{
	const int n = (int)(sizeof(s_svp_binders) / sizeof(s_svp_binders[0]));
	int bad = 0;
	for (int i = 0; i < n; ++i)
	{
		if (!s_svp_binders[i].setup)
		{
			Msg("! [SVP-GUARD] MISSING %s (null binder)", s_svp_binders[i].name);
			++bad;
			continue;
		}
		for (int j = 0; j < i; ++j)
			if (0 == xr_strcmp(s_svp_binders[j].name, s_svp_binders[i].name))
			{
				Msg("! [SVP-GUARD] MISSING %s (duplicate registration)", s_svp_binders[i].name);
				++bad;
			}
	}
	Msg("[SVP-GUARD] binders ok (%d)", n - bad);
}
