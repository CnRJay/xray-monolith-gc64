/*
	=====================================================================
	Addon      : Shader 3D Scopes
	Link       : https://www.moddb.com/mods/stalker-anomaly/addons/shader-3d-scopes
	Authors    : LVutner, party_50

	All credit to original authors.
	=====================================================================
*/
// PIP_COMPAT_PATCH scope_custom_lens 20261130

#include "scope_3dss_common.h"
#include "svp_hooks_lens.h"

float4 scope_custom_lens(v_out I, Scope s) {
	if (svp_lens_flat_window_cull())
		return float4(0, 0, 0, 0);

	float DIRT_INTENSITY = saturate(s3ds_param_3.z);
	// Default 0.65 (bluish anti-reflective coating) when uninitialized
	float REFLECTION_HUE = (s3ds_param_2.x > 0.0001) ? s3ds_param_2.x : 0.65;
	// GAMMA 3DSS writes ~1.25 here; classic 3DSS / Zona leaves s3ds_param_2.y at 0.
	float LENS_BRIGHTNESS = (s3ds_param_2.y > 0.001) ? clamp(s3ds_param_2.y, 0.5, 2.0) : 1.0;

	float lum = current_lum() * 2.0;

	float3x3 TBNw_inv = transpose(float3x3(I.w_T, I.w_B, I.w_N));
	float3 normalmap = sample_lens_normalmap(s.tc0, 3.0);
	float3 lensnormal = normalize(float3(dot(normalmap, TBNw_inv[0]), dot(normalmap, TBNw_inv[1]), dot(normalmap, TBNw_inv[2])));
	float4 dirt = s_dirt.Sample(smp_base, s.tc0);
	dirt = saturate(float4((1.0 - dirt.rgb) * 1.5 * calc_model_lq_lighting(lensnormal), dirt.a * DIRT_INTENSITY));

	// Multi-layer HSV tinted lens reflections
	float3 layer1_color = HSVtoRGB(float3(REFLECTION_HUE, 0.16, 1.0));
	float3 layer2_color = HSVtoRGB(float3(frac(REFLECTION_HUE - 0.1 + 1.0), 0.70, 1.0));
	float3 layer3_color = HSVtoRGB(float3(frac(REFLECTION_HUE + 0.1), 0.40, 1.0));

	bool is_flat = (RETICLE_TYPE == RT_FLAT_SCREEN);
	float4 reflections;
	reflections.a = sample_reflections_weight(dirt.a, s.w_P, s.w_N, lum, SETTING(SETTINGS, ST_SEE_THROUGH) != 0);
	reflections.rgb  = sample_reflections(s.tc0.xy,   0.0,  3.0, dirt.a, TBNw_inv, s.w_P, s.w_N, lum, is_flat) * layer1_color;
	reflections.rgb += sample_reflections(s.tc0.xy, 100.0,  2.0, dirt.a, TBNw_inv, s.w_P, s.w_N, lum, is_flat) * layer2_color;
	reflections.rgb += sample_reflections(s.tc0.xy,  40.0, -1.0, dirt.a, TBNw_inv, s.w_P, s.w_N, lum, is_flat) * layer3_color;
	reflections *= LENS_BRIGHTNESS;

	// Sun specular glint across lens elements
	float3 specular = float3(0, 0, 0);
	if (!is_flat)
	{
		specular  = sample_specular(s.tc0.xy,   0.0,  3.0, SPECULAR_FACTOR,       dirt.a, TBNw_inv, s.w_P, s.w_N, SETTING(SETTINGS, ST_SEE_THROUGH) != 0) * layer1_color;
		specular += sample_specular(s.tc0.xy, 100.0,  2.0, SPECULAR_FACTOR * 0.1, dirt.a, TBNw_inv, s.w_P, s.w_N, SETTING(SETTINGS, ST_SEE_THROUGH) != 0) * layer2_color;
		specular += sample_specular(s.tc0.xy,  40.0, -1.0, SPECULAR_FACTOR * 0.1, dirt.a, TBNw_inv, s.w_P, s.w_N, SETTING(SETTINGS, ST_SEE_THROUGH) != 0) * layer3_color;
	}

	// Subtle ocular rim vignette
	float4 vignette = float4(0, 0, 0, smoothstep(0.4, 2.0, 2.0 * length(s.tc0.xy - float2(0.5, 0.5))));

	float4 final_scope_2 = float4(0, 0, 0, 0);
	final_scope_2 = rgba_blend(final_scope_2, vignette);
	final_scope_2 = rgba_blend(final_scope_2, reflections);

	float4 final_scope_3 = float4(0, 0, 0, 0);
	final_scope_3 = rgba_blend(final_scope_3, dirt);

	final_scope_2.rgb = tonemap(final_scope_2.rgb, s.v_P.xyz);
	final_scope_3.rgb = tonemap(final_scope_3.rgb, s.v_P.xyz);

	float4 final_scope = rgba_blend(final_scope_2, final_scope_3);
	float spec_luma = max(specular.r, max(specular.g, specular.b));
	final_scope = rgba_blend(final_scope, float4(1.0, 1.0, 1.0, saturate(spec_luma)));
	final_scope.rgb += specular;

	return final_scope;
}
