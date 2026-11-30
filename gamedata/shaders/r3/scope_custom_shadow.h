/*
	=====================================================================
	Addon      : Shader 3D Scopes
	Link       : https://www.moddb.com/mods/stalker-anomaly/addons/shader-3d-scopes
	Authors    : LVutner, party_50

	All credit to original authors.
	=====================================================================
*/
// PIP_COMPAT_PATCH scope_custom_shadow 20261130

#include "scope_3dss_common.h"
#include "svp_hooks_shadow.h"

float scope_custom_shadow(v_out I, Scope S) {
	float EYE_RELIEF = (s3ds_param_1.y > 0.01) ? s3ds_param_1.y : 4.0;
	float EXIT_PUPIL = (s3ds_param_1.z > 0.01) ? s3ds_param_1.z : 0.3;
	float SHADOW_WIDTH = 0.15;

	float current_zoom = max((curMag() - minMag()) * 0.4 + 1.0, 1.0);

	// Specter magnification switch transition shadow
	float4 zoom_switch_shadow = float4(0, 0, 0, 0);
	if (RETICLE_TYPE == RT_SPECTER)
	{
		zoom_switch_shadow = sample_zoom_switch_shadow(S.tc0);
	}

	if (RETICLE_TYPE == RT_SCREEN || RETICLE_TYPE == RT_FLAT_SCREEN)
	{
		return zoom_switch_shadow.a;
	}

	float4 shadow_texture = float4(0, 0, 0, 0);

	if (svp_physical_optics_active())
	{
		// True PiP physical aperture model: eyebox exit-pupil overlap + profiled tube tunneling + ocular field stop
		float2 lens_tc = svp_scope_lens_tc(I.w_P);
		float4 persistent = svp_profiled_tunneling_shadow(lens_tc + svp_scope_tunneling_offset());
		float transmission = svp_exit_pupil_transmission(lens_tc);
		float4 transient = float4(0.0, 0.0, 0.0, 1.0 - transmission);
		shadow_texture = svp_merge_black_shadow(persistent, transient);
		shadow_texture = svp_merge_black_shadow(shadow_texture, float4(0.0, 0.0, 0.0, svp_field_stop_alpha(S)));
	}
	else
	{
		float3x3 TBN = cotangent_frame(S.v_N + 0.0039, S.v_P.xyz + 0.0039, S.tc0.xy);
		float3 V_tangent = normalize(float3(dot(-I.v_P.xyz, TBN[0]), dot(-I.v_P.xyz, TBN[1]), dot(-I.v_P.xyz, TBN[2])));
		float mas = svp_effective_mas(mas_scale());

		float2 tangent_off = svp_shadow_swing(V_tangent.xy * mas);
		float pupil_scale = EXIT_PUPIL * (SETTING(SETTINGS, ST_SEE_THROUGH) ? 1.0 : zoomRotateFactor());
		float2 exit_pupil_tc = project(I.tc0, tangent_off, -EYE_RELIEF, max(pupil_scale, 0.001));
		shadow_texture = sample_shadow(exit_pupil_tc, SHADOW_WIDTH + 0.02 * (current_zoom - 1.0));

		if (!SETTING(SETTINGS, ST_PARALLAX_SHADOW)) {
			shadow_texture *= 1.0 - m_hud_params.x;
		}

		// Under True PiP without physical aperture, ride the swing envelope and ocular field stop
		if (shader_scope_params.w < -1.5)
		{
			shadow_texture = svp_shadow_soften(shadow_texture);
			shadow_texture = svp_merge_black_shadow(shadow_texture, float4(0.0, 0.0, 0.0, svp_field_stop_alpha(S)));
		}
	}

	return rgba_blend(zoom_switch_shadow, shadow_texture).a;
}
