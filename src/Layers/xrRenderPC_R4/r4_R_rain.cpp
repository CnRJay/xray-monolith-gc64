#include "stdafx.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/irenderable.h"
#include "../xrRender/FBasicVisual.h"

#include "../xrRender/R_sun_support.h"

const float tweak_rain_COP_initial_offs = 1200.f;
const float tweak_rain_ortho_xform_initial_offs = 1000.f; //. ?

//	Defined in r2_R_sun.cpp
Fvector3 wform(Fmatrix& m, Fvector3 const& v);

//////////////////////////////////////////////////////////////////////////
bool CRender::is_raining()
{
	float fRainFactor = 0;
	if (ps_ssfx_gloss_method == 0)
		fRainFactor = Device.m_rt_env.valid ? Device.m_rt_env.rain_density : g_pGamePersistent->Environment().CurrentEnv->rain_density;
	else
		fRainFactor = Device.m_rt_env.valid ? Device.m_rt_env.wetness_factor : g_pGamePersistent->Environment().wetness_factor;

	if (fRainFactor < EPS_L) return false;
	return true;
}

void CRender::extract_rain_smap()
{
	if (!is_raining() || !Lights.rain_light || !pOutdoorSector)
	{
		m_rt_rain_needs_smap = false;
		return;
	}

	PIX_EVENT(EXTRACT_RAIN_SMAP);

	//	Use light as placeholder for rain data.
	light& RainLight = *Lights.rain_light;

	static const float source_offset = 10000.f;
	const float fRainFar = ps_r3_dyn_wet_surf_far;
	const s32 limit = _min(o.smapsize, ps_r3_dyn_wet_surf_sm_res);

	RainLight.direction.set(0.0f, -1.0f, 0.0f);
	RainLight.X.D.minX = 0;
	RainLight.X.D.maxX = limit;
	RainLight.X.D.minY = 0;
	RainLight.X.D.maxY = limit;

	// Static roof wetness shadowmap is camera-centered 360 deg with a 4m margin, so turning
	// the camera or moving < 3m horizontally reuses TargetMain->rt_smap_rain with zero CPU/GPU cost.
	const bool hasDedicated = (TargetMain && TargetMain->rt_smap_rain);
	if (hasDedicated && m_rain_smap_cache.valid)
	{
		const float dx = Device.vCameraPosition.x - m_rain_smap_cache.pos.x;
		const float dz = Device.vCameraPosition.z - m_rain_smap_cache.pos.z;
		const float dy = _abs(Device.vCameraPosition.y - m_rain_smap_cache.pos.y);
		if ((dx * dx + dz * dz) < 9.0f && dy < 8.0f &&
			_abs(m_rain_smap_cache.rain_far - fRainFar) < 0.01f &&
			m_rain_smap_cache.limit == limit)
		{
			RainLight.position.set(m_rain_smap_cache.pos.x, m_rain_smap_cache.pos.y + source_offset,
				m_rain_smap_cache.pos.z);
			RainLight.X.D.combine = m_rain_smap_cache.combine;
			m_rt_rain_needs_smap = false;
			return;
		}
	}

	RainLight.position.set(Device.vCameraPosition.x, Device.vCameraPosition.y + source_offset,
	                       Device.vCameraPosition.z);

	{
		FPU::m64r();

		// Top-down ortho view centered on the camera
		Fmatrix mdir_View, mdir_Project;
		Fvector L_dir, L_up, L_right, L_pos;
		L_pos.set(RainLight.position);
		L_dir.set(RainLight.direction).normalize();
		L_right.set(1, 0, 0);
		if (_abs(L_right.dotproduct(L_dir)) > .99f) L_right.set(0, 0, 1);
		L_up.crossproduct(L_dir, L_right).normalize();
		L_right.crossproduct(L_up, L_dir).normalize();
		mdir_View.build_camera_dir(L_pos, L_dir, L_up);

		// 360-degree extent around camera + 4m cache margin so small moves stay fully inside the map
		const float halfExtent = _max(1.0f, fRainFar) + 4.0f;
		D3DXMatrixOrthoOffCenterLH((D3DXMATRIX*)&mdir_Project,
			-halfExtent, +halfExtent,
			-halfExtent, +halfExtent,
			source_offset - tweak_rain_ortho_xform_initial_offs,
			source_offset + tweak_rain_ortho_xform_initial_offs);
		rainwet_cull_xform.mul(mdir_Project, mdir_View);

		// build viewport xform
		float view_dim = float(limit);
		float fTexelOffs = (.5f / o.smapsize);
		Fmatrix m_viewport = {
			view_dim / 2.f, 0.0f, 0.0f, 0.0f,
			0.0f, -view_dim / 2.f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f,
			view_dim / 2.f + fTexelOffs, view_dim / 2.f + fTexelOffs, 0.0f, 1.0f
		};
		Fmatrix m_viewport_inv;
		D3DXMatrixInverse((D3DXMATRIX*)&m_viewport_inv, 0, (D3DXMATRIX*)&m_viewport);

		// snap zero point to pixel
		Fvector cam_proj = wform(rainwet_cull_xform, Fvector().set(0, 0, 0));
		Fvector cam_pixel = wform(m_viewport, cam_proj);
		cam_pixel.x = floorf(cam_pixel.x);
		cam_pixel.y = floorf(cam_pixel.y);
		Fvector cam_snapped = wform(m_viewport_inv, cam_pixel);
		Fvector diff;
		diff.sub(cam_snapped, cam_proj);
		Fmatrix adjust;
		adjust.translate(diff);
		rainwet_cull_xform.mulA_44(adjust);

		// full-xform
		FPU::m24r();
	}

	// COP above camera, frustum matches exact snapped ortho shadow volume
	rainwet_cull_COP.mad(Device.vCameraPosition, RainLight.direction, -tweak_rain_COP_initial_offs);
	rainwet_cull_frustum.CreateFromMatrix(rainwet_cull_xform, FRUSTUM_P_ALL);

	// Begin SMAP-render (uses per-graph i_mask[fl_normal] == false, no global phase mutation)
	GMRainWet.traverse(pOutdoorSector, rainwet_cull_frustum, rainwet_cull_COP, rainwet_cull_xform);
	GMRainWet.r_dsgraph_capture_static();

	// Finalize & Cleanup
	RainLight.X.D.combine = rainwet_cull_xform;
	m_rain_smap_cache.pos = Device.vCameraPosition;
	m_rain_smap_cache.rain_far = fRainFar;
	m_rain_smap_cache.limit = limit;
	m_rain_smap_cache.combine = rainwet_cull_xform;
	m_rain_smap_cache.valid = false;
	m_rt_rain_needs_smap = true;
}

void CRender::shadowmap_rain_submit()
{
	if (!Lights.rain_light || !TargetMain)
		return;

	const bool useDedicated = (TargetMain->rt_smap_rain != nullptr);
	ref_rt& smap = useDedicated ? TargetMain->rt_smap_rain : TargetMain->rt_smap_depth;
	if (!smap)
		return;

	if (useDedicated && !m_rt_rain_needs_smap && m_rain_smap_cache.valid)
		return;

	PIX_EVENT(RENDER_RAIN_SMAP);
	light& RainLight = *Lights.rain_light;

	// Clear depth so leftovers never read as a roof and keep the ground dry
	TargetMain->phase_smap_spot_clear(smap);

	// Render shadow-map into dedicated rt_smap_rain (or shared rt_smap_depth fallback)
	bool bDeffered_Shadows = GMRainWet.RGraph.mapStaticPasses[0][0].size() || GMRainWet.RGraph.mapDynamicPasses[0][0].size();
	bool bForward_Shadows = GMRainWet.RGraph.mapStaticPasses[1][0].size() || GMRainWet.RGraph.mapDynamicPasses[1][0].size() || GMRainWet.RGraph.mapStaticSorted.Sorted.size() || GMRainWet.RGraph.mapDynamicSorted.Sorted.size();
	if (bDeffered_Shadows || bForward_Shadows)
	{
		phase = PHASE_SMAP;
		TargetMain->phase_smap_direct(&RainLight, smap, SE_SUN_RAIN_SMAP);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(Fidentity);
		RCache.set_xform_project(RainLight.X.D.combine);
		GMRainWet.r_dsgraph_render_graph(0);
		phase = PHASE_NORMAL;
	}
	else
	{
		GMRainWet.clear();
	}

	if (useDedicated)
		m_rain_smap_cache.valid = true;
	m_rt_rain_needs_smap = false;
}

void CRender::shadowmap_rain()
{
	if (!is_raining())
		return;
	extract_rain_smap();
	shadowmap_rain_submit();
}

//////////////////////////////////////////////////////////////////////////
void CRender::render_rain()
{
	if (!is_raining() || !Lights.rain_light || !Target)
		return;

	PIX_EVENT(render_rain);

	light& RainLight = *Lights.rain_light;

	// Restore XForms
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);

	// Ensure SVP reads the rain occlusion depth map rendered on TargetMain
	if (Target == TargetSVP)
		share_main_smaps();

	static const shared_str rtNameSmapDepth(r2_RT_smap_depth);
	const bool useDedicated = (TargetMain && TargetMain->rt_smap_rain && TargetMain->rt_smap_depth);
	if (useDedicated)
		RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_rain->pTexture);

	// Accumulate
	Target->phase_rain();
	Target->draw_rain(RainLight);

	if (useDedicated)
		RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
}
