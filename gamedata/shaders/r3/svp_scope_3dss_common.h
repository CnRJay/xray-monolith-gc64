// PIP_COMPAT_PATCH svp_scope_3dss_common 20261211
// Self-contained True PIP 3DSS common helpers (zero external nv_utils.h / thermal_utils.h dependency).

#ifndef SVP_SCOPE_3DSS_COMMON_H
#define SVP_SCOPE_3DSS_COMMON_H

#include "svp_scope_common.h"

// -----------------------------------------------------------------------------
// Built-in NVG color/grain helpers (self-contained fallback for nv_utils.h)
// -----------------------------------------------------------------------------
float4x4 svp_brightnessMatrix(float brightness)
{
	return float4x4(
		1, 0, 0, 0,
		0, 1, 0, 0,
		0, 0, 1, 0,
		brightness, brightness, brightness, 1);
}

float4x4 svp_contrastMatrix(float contrast)
{
	float t = (1.0 - contrast) * 0.5;
	return float4x4(
		contrast, 0, 0, 0,
		0, contrast, 0, 0,
		0, 0, contrast, 0,
		t, t, t, 1);
}

float3 Brightness(float3 color, float brightness, float contrast)
{
	float4 res = mul(float4(color, 1.0), mul(svp_brightnessMatrix(brightness), svp_contrastMatrix(contrast)));
	return res.rgb;
}

float3 svp_RGBToHCV(in float3 RGB)
{
	float4 P  = (RGB.g < RGB.b) ? float4(RGB.bg, -1.0f, 2.0f / 3.0f) : float4(RGB.gb, 0.0f, -1.0f / 3.0f);
	float4 Q1 = (RGB.r < P.x) ? float4(P.xyw, RGB.r) : float4(RGB.r, P.yzx);
	float C   = Q1.x - min(Q1.w, Q1.y);
	float H   = abs((Q1.w - Q1.y) / (6.0f * C + 0.000001f) + Q1.z);
	return float3(H, C, Q1.x);
}

float3 svp_RGBToHSL(in float3 RGB)
{
	RGB.xyz    = max(RGB.xyz, 0.000001f);
	float3 HCV = svp_RGBToHCV(RGB);
	float L    = HCV.z - HCV.y * 0.5f;
	float S    = HCV.y / (1.0f - abs(L * 2.0f - 1.0f) + 0.000001f);
	return float3(HCV.x, S, L);
}

float svp_bw_curve(float x, float k)
{
	float s = sign(x - 0.5f);
	float o = (1.0f + s) * 0.5f;
	return o - 0.5f * s * pow(max(2.0f * (o - s * x), 0.0f), k);
}

float3 BlackandWhite(float3 color)
{
	color = saturate(color);
	float3 hsl = svp_RGBToHSL(color);
	float lum = 1.0f - hsl.z;
	float k = 4.0f;

	float wr = svp_bw_curve(max(1.0f - abs(hsl.x * 6.0f), 0.0f), k) +
	           svp_bw_curve(max(1.0f - abs((hsl.x - 1.0f) * 6.0f), 0.0f), k);
	float wy = svp_bw_curve(max(1.0f - abs((hsl.x - 0.166667f) * 6.0f), 0.0f), k);
	float wg = svp_bw_curve(max(1.0f - abs((hsl.x - 0.333333f) * 6.0f), 0.0f), k);
	float wb = svp_bw_curve(max(1.0f - abs((hsl.x - 0.666667f) * 6.0f), 0.0f), k);
	float wm = svp_bw_curve(max(1.0f - abs((hsl.x - 0.833333f) * 6.0f), 0.0f), k);

	float sat = hsl.y * (1.0f - hsl.y) + hsl.y;
	float ret = hsl.z
		+ hsl.z * (wr * -0.4f + wy * 2.000001f + wg * 3.0f + wb * -0.6f + wm * -0.2f) * sat * lum;
	return saturate(ret).xxx;
}

float3 LevelsPass(float3 color)
{
	float3 inputGamma = float3(3.92f, 1.0f, 7.467f);
	return pow(abs(color), inputGamma);
}

float3 svp_simple_grain(float3 color, float2 tc, float amount, float intensity, float seed)
{
	float t = fmod(timers.x, 1000.0f) + seed;
	float2 p = floor(tc * screen_res.xy);
	float n = frac(sin(dot(p, float2(12.9898, 78.233)) + t * 19.31f) * 43758.5453f) * 2.0f - 1.0f;
	float lum = dot(color, 0.333333f);
	float w = saturate(1.0f - lum);
	return lerp(color, color + n * intensity * w, amount);
}

float3 Grain1(float3 color, float2 texcoord)
{
	return svp_simple_grain(color, texcoord, 0.35f, 0.18f, 1.7f);
}

float3 Grain2(float3 color, float2 texcoord)
{
	return svp_simple_grain(color, texcoord, 0.25f, 0.14f, 7.3f);
}

// -----------------------------------------------------------------------------
// Built-in thermal infrared helpers (self-contained fallback for thermal_utils.h)
// -----------------------------------------------------------------------------
#ifdef USE_MSAA
	#ifndef SM_5
		Texture2DMS<float4, MSAA_SAMPLES> s_heat;
	#else
		Texture2DMS<float4> s_heat;
	#endif
#else
	Texture2D s_heat;
#endif

#define COLOR_COLD_MIN 0.24
#define COLOR_COLD_MAX 0.36
#define COLOR_HOT 0.8
#define COLOR_SKY 0.1

float3 svp_normal_blur(float2 pos2d, int samples)
{
	float3 accum = float3(0.0, 0.0, 0.0);
	float step_px = max(float(samples) * 0.5, 1.0);
	int2 max_coord = max(int2(screen_res.xy) - 1, int2(0, 0));
	[unroll]
	for (int i = -2; i <= 2; i++)
	{
		[unroll]
		for (int j = -2; j <= 2; j++)
		{
			int2 coord = clamp(int2(pos2d + float2(i, j) * step_px), int2(0, 0), max_coord);
#ifdef USE_MSAA
			accum += gbuf_unpack_normal(s_position.Load(coord, 0).xy);
#else
			accum += gbuf_unpack_normal(s_position.Load(int3(coord, 0)).xy);
#endif
		}
	}
	return normalize(accum + float3(0.0, 0.0, 1e-5));
}

float infrared(gbuffer_data gbd, float2 HPos, float2 Tex0)
{
#ifdef USE_MSAA
	float3 hotness3 = s_heat.Load(int2(Tex0 * screen_res.xy), 0).rgb;
#else
	float3 hotness3 = s_heat.Load(int3(Tex0 * screen_res.xy, 0)).rgb;
#endif
	float hotness = max(hotness3.r, max(hotness3.g, hotness3.b));

	float depth = gbd.P.z;
	if (depth <= SKY_EPS)
		return COLOR_SKY;

	float hot_color = COLOR_COLD_MAX;
	if (hotness > 0.0)
	{
		int samples = (int)lerp(15.0, 4.0, smoothstep(0.0, 60.0, depth));
		float3 normal = svp_normal_blur(HPos, samples);
		float projection = dot(normal, float3(0.0, 0.0, -1.0));
		if (projection > 0.0f)
			hot_color = lerp(COLOR_COLD_MAX, COLOR_HOT, smoothstep(0.0, 1.0, projection));
	}

	float projection = dot(normalize(gbd.N + float3(0.0, 0.0, 1e-5)), float3(0.0, 0.0, -1.0));
	float mixed = lerp(COLOR_COLD_MIN, COLOR_COLD_MAX, projection);
	return lerp(mixed, hot_color, hotness);
}

// -----------------------------------------------------------------------------
// 3DSS constants & common scope utilities
// -----------------------------------------------------------------------------
#define REFLECTIONS_FACTOR 0.3
#define SPECULAR_FACTOR 2.0

#ifndef PI
#define PI 3.1415926
#endif

#define RT_NONE 0
#define RT_LED 1
#define RT_LED_MASKED 2
#define RT_ACOG 3
#define RT_SPECTER 4
#define RT_GIPERON 5
#define RT_SCREEN 6
#define RT_ADDITIVE 7
#define RT_FLAT_SCREEN 8
#define RT_DFP 9
#define RT_DFP_ALT 10
#define RT_DFP_3 11
#define RT_MARK_MAGNIFIER 12

#define IT_NONE 0
#define IT_NV 1
#define IT_THERMAL 2
#define IT_THERMAL_COLOR 3

#define ST_NVG_BLUR 0
#define ST_PARALLAX_SHADOW 1
#define ST_SEE_THROUGH 2
#define ST_THERMAL_PIXELATION 3
#define ST_CHROMATISM 4
#define ST_FUSION_OUTLINE 5

#define SETTING(settings, shift) (settings & (1 << shift))

#define SETTINGS (S3DS_BUS ? int(floor(bus_s3ds_lenscolor.w)) : int(floor(s3ds_param_4.w)))
#define IMAGE_TYPE int(floor(S3DS_IMAGE.x))
#define LENS_COLOR (S3DS_BUS ? bus_s3ds_lenscolor.xyz : s3ds_param_4.xyz)
#define RETICLE_TYPE int(floor(S3DS_IMAGE.y))

Texture2D s_inside;
Texture2D s_dirt;
Texture2D s_heat_map;
TextureCube s_reflection;

float4 sampleScopeTex(float2 tc) {
	return s_image.Sample(smp_base, SCOPECOORD_TO_TEXCOORD(tc));
}

float4 sample_shadow(float2 tc, float shadow_width)
{
	float a = smoothstep(0.5 - shadow_width, 0.5, distance(tc, float2(0.5, 0.5)));
	return float4(0, 0, 0, a);
}

float4 sample_zoom_switch_shadow(float2 tc)
{
	float shift = zoomPercent();
	float mid_fade = smoothstep(0.0, 0.04, shift) * smoothstep(1.0, 0.96, shift);
	if (mid_fade <= 0.001)
		return float4(0, 0, 0, 0);
	float a = smoothstep(1.0 - 0.1, 1.0, distance(tc, float2(0.5 + shift * 3.0, 0.5)));
	float b = smoothstep(1.0 - 0.4, 1.0, distance(tc, float2(-2.5 + shift * 3.0, 0.5)));
	return float4(0, 0, 0, a * b * mid_fade);
}

float2 project(float2 tc, float2 tangent, float distance, float size)
{
	float2 parallax_tc = tc - tangent * distance;
	parallax_tc.x = (parallax_tc.x + (size - 1.0) * 0.5) / max(size, 0.001);
	parallax_tc.y = (parallax_tc.y + (size - 1.0) * 0.5) / max(size, 0.001);
	return parallax_tc;
}

float2 svp_mark_adjust(float2 pos)
{
	int count = max(int(S3DS_MARK_COUNT), 1);
	int sides = 1;
	[unroll(6)]
	for (int k = 0; k < 6; ++k)
	{
		if (sides * sides < count)
			sides += 1;
	}
	int cur = max(int(S3DS_MARK_CURRENT), 0);
	float d_x = float(cur % sides);
	float d_y = float(cur / sides);
	float p_x = clamp(d_x + pos.x, d_x, d_x + 1.0) / float(sides);
	float p_y = clamp(d_y + pos.y, d_y, d_y + 1.0) / float(sides);
	return float2(p_x, p_y);
}

float4 blur_sample(float2 uv)
{
	float4 color = float4(0, 0, 0, 0);
	float blur_amount = 0.006;
	float dither_amount = 0.006;

	float2 offsets[9] = {
		float2(-1, -1), float2(0, -1), float2(1, -1),
		float2(-1,  0), float2(0,  0), float2(1,  0),
		float2(-1,  1), float2(0,  1), float2(1,  1)
	};
	float weights[9] = {
		1.0 / 16.0, 2.0 / 16.0, 1.0 / 16.0,
		2.0 / 16.0, 4.0 / 16.0, 2.0 / 16.0,
		1.0 / 16.0, 2.0 / 16.0, 1.0 / 16.0
	};

	float2 dither = float2(
		(frac(sin(dot(uv, float2(12.9898, 78.233))) * 43758.5453) - 0.5) * dither_amount,
		(frac(sin(dot(uv, float2(93.9898, 67.345))) * 43758.5453) - 0.5) * dither_amount
	);

	for (int i = 0; i < 9; i++)
	{
		color += s_image.Sample(smp_base, uv + offsets[i] * blur_amount + dither) * weights[i];
	}

	return color;
}

float3 chroma_sample(float2 lens_tc, float2 back_tc, float current_fov, float power)
{
	float3 color_sum = float3(0, 0, 0);
	float3 weight_sum = float3(0, 0, 0);

	for (int i = 0; i <= 16; ++i)
	{
		float step = i / 16.0;

		float2 delta = lens_tc - 0.5;
		float zoom_multiplier = min(1.0, 0.004 * (180.0 / max(current_fov, 1.0)));
		delta = sign(delta) * pow(abs(delta), 3.5) * (2.0 * power + zoom_multiplier);
		float2 coord = back_tc + (step - 0.5) * delta;

		float3 weight = float3(step, 1.0 - abs(step + step - 1.0), 1.0 - step);
		weight = lerp(float3(0.5, 0.5, 0.5), weight, 2.0);

		float3 color = s_image.Sample(smp_base, coord).rgb;
		color_sum += color * color * weight;

		weight_sum += weight;
	}

	return max(0.0001, sqrt(color_sum / weight_sum));
}

float3 back_image_sample(float2 lens_tc, float2 back_tc, float current_fov, float power, bool blur, bool chroma)
{
	if (blur) {
		return blur_sample(back_tc).rgb;
	}

	if (chroma && power > 0.0001) {
		return chroma_sample(lens_tc, back_tc, current_fov, power);
	}

	return s_image.Sample(smp_base, back_tc).rgb;
}

float3 apply_nvg(float2 tc, float3 img)
{
	if (S3DS_BUS && bus_s3ds_nvg.x >= 1.0)
	{
		int generation = clamp(int(bus_s3ds_nvg.x), 1, 4);
		float gain = max(bus_s3ds_nvg.y, 0.1);
		float3 tube_color = generation == 1
			? float3(0.7, 1.0, 0.6)
			: generation == 2
				? float3(0.5, 1.0, 0.4)
				: generation == 3
					? float3(0.2, 1.0, 0.9)
					: float3(1.0, 0.70, 0.40);
		float noise_strength = generation == 1 ? 0.15 : generation == 2 ? 0.10 : generation == 3 ? 0.08 : 0.0;
		float luma = dot(max(img, 0.0), float3(0.299, 0.587, 0.114)) * 4.0 * gain;
		float2 grain_tc = tc - fmod(tc, float2(3.0, 3.0) / max(screen_res.xy, float2(1.0, 1.0)));
		float grain = frac(sin(dot(grain_tc, float2(12.0, 78.0) + timers.x)) * 22738.0);
		luma = saturate(luma + (grain - 0.5) * 2.0 * noise_strength * sqrt(gain));
		return tube_color * luma;
	}

	img = BlackandWhite(img);
	img = Brightness(img, 0.45, 7);
	img = clamp(img, 0, 1);
	img = LevelsPass(img);
	img = Grain1(img, tc);
	img = Grain2(img, tc);
	return img;
}

float2 fisheye_shift(float2 uv, float progress, float2 center)
{
	uv -= center;
	float pSum = uv.x * uv.x + uv.y * uv.y;
	float multiplier = 10.0 * (1.0 - progress);
	float strength = 1.0 - multiplier * pSum;
	uv *= strength;
	uv += center;
	return uv;
}

float2 fisheye(float2 tc, float2 tangent)
{
	float FISHEYE_STRENGTH = -0.3;
	float FISHEYE_PROJECT = 2.0;

	float fish_power = 1.0 + FISHEYE_STRENGTH * length(tangent);
	float2 fished = fisheye_shift(tc, fish_power, project(float2(0.5, 0.5), tangent, FISHEYE_PROJECT, 1.0));
	return fished - tc;
}

float current_lum()
{
	float lum_min = 0.85;
	float lum_max = 2.0;
	float lum = s_tonemap.Load(int3(0, 0, 0)).x;
	return clamp(1.0 - (lum - lum_min) / (lum_max - lum_min), 0.0, 1.0);
}

float4 rgba_blend(float4 b, float4 a)
{
	float na = a.a + b.a * (1.0 - a.a);
	float3 nc = na > 0.0 ? (a.rgb * a.a + b.rgb * b.a * (1.0 - a.a)) / na : float3(0, 0, 0);
	return float4(nc, na);
}

float sample_vignette(float2 tc)
{
	float dist = length(tc - 0.5);
	float vig = saturate(1.0 - dist * 2.0);
	return pow(max(vig, 0.0001), dist * 1.0);
}

float4 sample_specular(float3 pnt, float3 normal, float3 light_direction)
{
	float w = pow(abs(dot(normalize(pnt + light_direction), normal)), 3072);
	return float4(L_sun_color.rgb * w, w);
}

float3 sample_lens_normalmap(float2 tc, float radius)
{
	float2 xy = (tc - 0.5) * 2.0;
	return float3(xy, sign(radius) * sqrt(max(pow(radius, 2.0) - dot(xy, xy), 0.0001)));
}

float3 sample_reflections(float2 tc, float parallax_factor, float radius, float dirt_factor, float3x3 TBNw_inv, float3 w_pos, float3 w_nrm, float lum, bool is_flat)
{
	float3 normalmap = sample_lens_normalmap(tc, radius);
	if (is_flat)
		normalmap = float3(0, 0, 1);
	float3 lensnormal = normalize(float3(dot(normalmap, TBNw_inv[0]), dot(normalmap, TBNw_inv[1]), dot(normalmap, TBNw_inv[2])));

	float3 reflections = s_reflection.SampleLevel(smp_base, reflect(normalize(normalize(w_pos - eye_position) - normalize(w_nrm) * parallax_factor), lensnormal), 0).rgb;
	if (!is_flat)
		reflections *= sample_vignette(tc);

	return reflections * normalize(0.3 + L_ambient.rgb + L_hemi_color.rgb);
}

float sample_reflections_weight(float dirt_factor, float3 w_pos, float3 w_nrm, float lum, bool see_through)
{
	float angle_factor = smoothstep(0.0, 0.03, (dot(normalize(w_pos - eye_position), normalize(w_nrm)) + 1.0) * 0.5);
	if (!see_through) {
		angle_factor = lerp(1.0, angle_factor, m_hud_params.x);
	}
	return
		angle_factor
		* smoothstep(0.0, 1.0, lum)
		* pow(saturate(1.0 - dirt_factor), 10.0)
		* REFLECTIONS_FACTOR;
}

float3 sample_specular(float2 tc, float parallax_factor, float radius, float specular_factor, float dirt_factor, float3x3 TBNw_inv, float3 w_pos, float3 w_nrm, bool see_through)
{
	float3 normalmap = sample_lens_normalmap(tc, radius);

	float angle_factor = smoothstep(0.0, 0.03, (dot(normalize(w_pos - eye_position), normalize(w_nrm)) + 1.0) * 0.5);

	float4 specular = sample_specular(
		normalize(normalize(w_pos - eye_position) - normalize(w_nrm) * parallax_factor),
		normalize(float3(dot(normalmap, TBNw_inv[0]), dot(normalmap, TBNw_inv[1]), dot(normalmap, TBNw_inv[2]))),
		normalize(L_sun_dir_w)
	) * 4.0;
	specular.w *= L_material.g * angle_factor;
	specular.w = min(1.0, specular.w);
	specular.w *= pow(saturate(1.0 - dirt_factor), 10.0);
	specular.w *= specular_factor;

	return specular.rgb * specular.a * normalize(0.3 + L_ambient.rgb + L_hemi_color.rgb);
}

float3 HSVtoRGB(float3 hsv)
{
	if (hsv.y == 0.0)
		return hsv.z;

	float i = floor(hsv.x * 6.0);
	float f = hsv.x * 6.0 - i;
	float p = hsv.z * (1.0 - hsv.y);
	float q = hsv.z * (1.0 - f * hsv.y);
	float t = hsv.z * (1.0 - (1.0 - f) * hsv.y);

	i = fmod(i, 6.0);

	if (i == 0.0)
		return float3(hsv.z, t, p);
	else if (i == 1.0)
		return float3(q, hsv.z, p);
	else if (i == 2.0)
		return float3(p, hsv.z, t);
	else if (i == 3.0)
		return float3(p, q, hsv.z);
	else if (i == 4.0)
		return float3(t, p, hsv.z);
	return float3(hsv.z, p, q);
}

float3 tonemap(float3 color, float3 v_pos)
{
	float fog = saturate(length(v_pos) * fog_params.w + fog_params.x);
	color = lerp(color, fog_color, fog);
	color = lerp(color, fog_color, saturate(fog * fog));

	color *= s_tonemap.Load(int3(0, 0, 0)).x;
	const float fWhiteIntensity = 1.7;
	const float fWhiteIntensitySQR = fWhiteIntensity * fWhiteIntensity;
	return (color * (1.0 + color / fWhiteIntensitySQR)) / (color + 1.0);
}

#endif
