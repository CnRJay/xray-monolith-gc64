/*
	=====================================================================
	Addon      : Shader 3D Scopes
	Link       : https://www.moddb.com/mods/stalker-anomaly/addons/shader-3d-scopes
	Authors    : LVutner, party_50

	All credit to original authors.
	=====================================================================
*/
// PIP_COMPAT_PATCH scope_custom_image 20261130

#include "scope_3dss_common.h"

#define LCD_RES float2(640,640)

#include "svp_hooks_image.h"

float3 scope_custom_image(Scope s) {
	float CHROMA_POWER = svp_img_chroma_power(s3ds_param_3.w, s);

	// True PiP renders the SVP camera aligned to the scope's optical axis, so the
	// eyepiece UV samples the SVP render target directly without s.sfp distortion.
	float2 scope_tc;
	if (isSVPActive()) {
		scope_tc = s.tc0;
		svp_img_flat_window(scope_tc, s);
		svp_img_fix_flipped_lens(scope_tc, s);
	} else {
		float2 coord = (RETICLE_TYPE == RT_SCREEN || RETICLE_TYPE == RT_FLAT_SCREEN) ? s.tc0 : s.sfp;
		scope_tc = SCOPECOORD_TO_TEXCOORD(coord);
	}

	float3 lens_col = (dot(LENS_COLOR, LENS_COLOR) > 0.0001) ? LENS_COLOR : float3(1.0, 1.0, 1.0);
	float3 back;

	if ((IMAGE_TYPE == IT_THERMAL || IMAGE_TYPE == IT_THERMAL_COLOR) && markswitch_current.x < 2) {
		if (shader_scope_params.w < -1.5) {
			svp_img_thermal_fill(scope_tc, s);
		} else if (SETTING(SETTINGS, ST_THERMAL_PIXELATION)) {
			float pixelate = max(curMag(), 1.0);
			float2 coord = (RETICLE_TYPE == RT_SCREEN || RETICLE_TYPE == RT_FLAT_SCREEN) ? s.tc0 : s.sfp;
			float2 sfp = (floor(coord * LCD_RES / pixelate) * pixelate + 0.5) / LCD_RES;
			scope_tc = SCOPECOORD_TO_TEXCOORD(sfp);
		}

		float2 rez = screen_res.xy;
		gbuffer_data gbd = gbuffer_load_data(scope_tc, scope_tc * rez.xy, 0);
		back = infrared(gbd, scope_tc * rez.xy, scope_tc);
		if (markswitch_current.x == 1) {
			back = 1.0 - back;
		}
		if (IMAGE_TYPE == IT_THERMAL_COLOR) {
			back = s_heat_map.Sample(smp_base, float2(back.x, 0.5)).rgb;
		}
		svp_img_sensor_noise(back, scope_tc);
		svp_img_thermal_veil(back, gbd);
		svp_img_lcd_mask(back);
	} else {
		bool nvg_blur = SETTING(SETTINGS, ST_NVG_BLUR) && floor(shader_param_8.x) != 0
			&& !(shader_scope_params.w < -1.5 && svp_control.z > 0.5);
		bool blur = nvg_blur || (!isSVPActive() && zoomRotateFactor() == 0.0);
		bool use_chroma = SETTING(SETTINGS, ST_CHROMATISM)
			&& !(shader_scope_params.w < -1.5 && svp_control.y > 0.5);

		back = back_image_sample(s.tc0, scope_tc, ogse_c_screen.x, CHROMA_POWER, blur, use_chroma);
		back *= lens_col;
		svp_image_glass_fx(back, scope_tc, s);
	}

	if (IMAGE_TYPE == IT_NV && markswitch_current.x == 0) {
		if (shader_scope_params.w < -1.5 && svp_glass4.x > 0.001) {
			back = apply_nvg_bleach(scope_tc, back, svp_glass4.x, max(svp_glass4.y, 1.0));
		} else {
			back = apply_nvg(scope_tc, back);
		}
	}

	return back;
}
