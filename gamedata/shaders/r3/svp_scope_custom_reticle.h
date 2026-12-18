// PIP_COMPAT_PATCH svp_scope_custom_reticle 20261211

#include "svp_scope_3dss_common.h"
#include "svp_hooks_reticle.h"

float4 scope_custom_reticle(Scope S) {
	float RETICLE_SIZE = (S3DS_OPTICS.x > 0.01) ? S3DS_OPTICS.x : 4.0;
	int FFP = int(S3DS_OPTICS.w);

	float RETICLE_PROJECT = (RETICLE_TYPE == RT_FLAT_SCREEN) ? 0.0 : 10.0;

	float current_zoom = max((curMag() - minMag()) * 0.4 + 1.0, 1.0);
	float zoom_part = zoomPercent();
	float lum = current_lum();

	float3x3 TBN = cotangent_frame(S.v_N + 0.0039, S.v_P.xyz + 0.0039, S.tc0.xy);
	float3 V_tangent = normalize(float3(dot(-S.v_P.xyz, TBN[0]), dot(-S.v_P.xyz, TBN[1]), dot(-S.v_P.xyz, TBN[2])));

	float2 t_field = svp_reticle_t_field(S, V_tangent.xy);
	float2 reticle_lens_tc = project(S.tc0, t_field, RETICLE_PROJECT, RETICLE_SIZE);
	bool scale_ffp = (FFP != 0) || RETICLE_TYPE == RT_GIPERON;
	float2 reticle_tc = project(S.tc0, t_field, RETICLE_PROJECT, RETICLE_SIZE * (scale_ffp ? current_zoom : 1.0));

	if (RETICLE_TYPE == RT_FLAT_SCREEN) {
		reticle_lens_tc = S.tc0;
		reticle_tc = S.tc0;
	} else if (RETICLE_TYPE != RT_SCREEN && svp_reticle_pip_pin() > 0.5) {
		float2 fish = fisheye(S.tc0, V_tangent.xy * svp_effective_mas(mas_scale())) / current_zoom;
		reticle_lens_tc += fish;
		reticle_tc += fish;
	}

	svp_reticle_flip(reticle_tc, reticle_lens_tc, S);

	float3 mark_col = S3DS_MARK_COLOR;
	float4 mark_texture = float4(0, 0, 0, 0);
	if (reticle_tc.x >= 0.0 && reticle_tc.x <= 1.0 && reticle_tc.y >= 0.0 && reticle_tc.y <= 1.0)
	{
		float2 sample_uv = reticle_tc;
		if (RETICLE_TYPE == RT_MARK_MAGNIFIER)
			sample_uv = svp_mark_adjust(sample_uv);
		float2 tc = SCOPECOORD_TO_TEXCOORD(clamp(sample_uv, 0.0, 1.0));
		mark_texture = s_reticle.Sample(smp_base, tc);

		// Determine whether the texture is opaque (black-backed) or alpha-masked
		bool opaque1 = s_reticle.SampleLevel(smp_base, float2(0.233, 0.1), 24).a > 0.99;
		bool opaque2 = s_reticle.SampleLevel(smp_base, float2(0.1, 0.233), 24).a > 0.99;
		if (opaque1 && opaque2)
			mark_texture.a = length(mark_texture.xyz);
	}

	if (RETICLE_TYPE == RT_DFP || RETICLE_TYPE == RT_DFP_ALT)
	{
		float4 tex_ffp = float4(0, 0, 0, 0);
		float4 tex_sfp = float4(0, 0, 0, 0);

		if (reticle_tc.x >= 0.0 && reticle_tc.x <= 1.0 && reticle_tc.y >= 0.0 && reticle_tc.y <= 1.0)
			tex_ffp = s_reticle.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp(reticle_tc, 0.0, 1.0)));

		if (reticle_lens_tc.x >= 0.0 && reticle_lens_tc.x <= 1.0 && reticle_lens_tc.y >= 0.0 && reticle_lens_tc.y <= 1.0)
			tex_sfp = s_reticle.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp(reticle_lens_tc, 0.0, 1.0)));

		float vis = max(tex_ffp.r, tex_sfp.g);
		float led = (RETICLE_TYPE == RT_DFP_ALT) ? tex_ffp.b : tex_sfp.b;
		float illum_enabled = saturate(dot(mark_col, 1.0));

		float4 base_lines = float4(0.0, 0.0, 0.0, vis);
		float4 led_layer  = float4(mark_col, led * illum_enabled);
		mark_texture = rgba_blend(base_lines, led_layer);
	}

	if (RETICLE_TYPE == RT_DFP_3)
	{
		float4 tex_ffp = float4(0, 0, 0, 0);
		float4 tex_sfp = float4(0, 0, 0, 0);

		if (reticle_tc.x >= 0.0 && reticle_tc.x <= 1.0 && reticle_tc.y >= 0.0 && reticle_tc.y <= 1.0)
			tex_ffp = s_reticle.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp(reticle_tc, 0.0, 1.0)));

		if (reticle_lens_tc.x >= 0.0 && reticle_lens_tc.x <= 1.0 && reticle_lens_tc.y >= 0.0 && reticle_lens_tc.y <= 1.0)
			tex_sfp = s_reticle.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp(reticle_lens_tc, 0.0, 1.0)));

		float vis = tex_ffp.r;
		float led = max(tex_ffp.g, tex_sfp.b);
		float illum_enabled = saturate(dot(mark_col, 1.0));

		float4 base_lines = float4(0.0, 0.0, 0.0, vis);
		float4 led_layer  = float4(mark_col, led * illum_enabled);
		mark_texture = rgba_blend(base_lines, led_layer);
	}

	float4 giperon_sfp = float4(0, 0, 0, 0);
	if (RETICLE_TYPE == RT_GIPERON)
	{
		mark_texture = mark_texture.r;
		float finder = s_reticle.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp(reticle_lens_tc, 0.0, 1.0))).g;
		float shift_3x = 0.053;
		float angle = -PI * (zoom_part + shift_3x) / (1.0 + shift_3x);
		float2 tc = reticle_lens_tc - 0.5;
		tc = float2(tc.x * cos(angle) - tc.y * sin(angle), tc.x * sin(angle) + tc.y * cos(angle));
		tc += 0.5;
		float numbers = s_reticle.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp(tc, 0.0, 1.0))).b;
		giperon_sfp = float4(0, 0, 0, max(finder, numbers));
	}

	if (RETICLE_TYPE == RT_ACOG)
	{
		float3 black = float3(0, 0, 0);
		float3 text = float3(0.3, 0.3, 0.3);
		float tritium_lum = 0.2;
		mark_texture = rgba_blend(
			rgba_blend(float4(black, mark_texture.r), float4(mark_col * max(tritium_lum, lum * 2.0), mark_texture.g)),
			float4(text, mark_texture.b * lum));
	}

	if (RETICLE_TYPE == RT_LED || RETICLE_TYPE == RT_GIPERON)
	{
		mark_texture = float4(mark_col, mark_texture.a);
		giperon_sfp = float4(mark_col, giperon_sfp.a);
	}

	if (RETICLE_TYPE == RT_SPECTER)
	{
		float3 black = float3(0, 0, 0);
		float4 light = float4(0, 0, 0, 0);
		if (int(S3DS_MARK_CURRENT) == 1)
			light = float4(mark_col, mark_texture.g);
		if (int(S3DS_MARK_CURRENT) == 2)
			light = float4(mark_col, mark_texture.b);

		mark_texture = rgba_blend(float4(black, mark_texture.r), light);
	}

	if (RETICLE_TYPE == RT_LED_MASKED)
	{
		float3 black = float3(0, 0, 0);
		mark_texture = rgba_blend(float4(black, mark_texture.r), float4(mark_col, mark_texture.g));
	}

	// Support 3DSS v5+ flattened reticle tint payload packed in fraction of S3DS_IMAGE.y
	float rtype_frac = frac(max(S3DS_IMAGE.y, 0.0));
	if (RETICLE_TYPE != RT_SCREEN && RETICLE_TYPE != RT_FLAT_SCREEN && rtype_frac >= 0.499)
	{
		int code = clamp(int(floor((rtype_frac - 0.5) * 8192.0 + 0.5)), 0, 4095);
		float3 flat_col = float3(float((code / 256) % 16), float((code / 16) % 16), float(code % 16)) / 15.0;
		mark_texture.rgb = flat_col;
		giperon_sfp.rgb = flat_col;
	}

	// LED-illuminated inside walls (only when not screen/specter/acog/ffp)
	float4 inside = float4(0, 0, 0, 0);
	if (RETICLE_TYPE != RT_SCREEN && RETICLE_TYPE != RT_FLAT_SCREEN && RETICLE_TYPE != RT_SPECTER
		&& RETICLE_TYPE != RT_ACOG && RETICLE_TYPE != RT_MARK_MAGNIFIER && FFP == 0)
	{
		float4 raw_inside = s_inside.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(clamp((reticle_lens_tc - 0.5) * 0.62 + 0.5, 0.0, 1.0)));
		inside = float4(mark_col * raw_inside.r, raw_inside.a);
	}

	if (!SETTING(SETTINGS, ST_SEE_THROUGH))
	{
		mark_texture.rgb *= zoomRotateFactor();
		giperon_sfp.rgb *= zoomRotateFactor();
	}

	float4 result = (RETICLE_TYPE == RT_GIPERON)
		? rgba_blend(mark_texture, giperon_sfp)
		: mark_texture;
	result = rgba_blend(result, inside);

	svp_reticle_washout(result, lum);
	return result;
}
