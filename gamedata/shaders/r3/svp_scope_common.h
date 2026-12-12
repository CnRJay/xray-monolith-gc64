// PIP_COMPAT_PATCH svp_scope_common 20261211
// Self-contained True PIP scope common header (immune to external 3DSS header shadowing,
// supports both 3DSS v5+ Shader Bus lanes and legacy s3ds_param_* / markswitch_* uniforms).

#ifndef SVP_SCOPE_COMMON_H
#define SVP_SCOPE_COMMON_H

#include "common.h"
#include "scope_defines.h"

#define ASPECT_CORRECT_TC(tc) (tc - 0.5) * float2(output_res.x/output_res.y, 1.0) + 0.5;
#define ASPECT_UNCORRECT_TC(tc) (tc - 0.5) * float2(output_res.y/output_res.x, 1.0) + 0.5;

int scope_phase;
static int scope_active_phase;

struct Scope
{
	// SCOPECOORDS ------------
	// Range of -radius to +radius, around center.
	// To get a valid texture sample coordinate call: SCOPECOORD_TO_TEXCOORD
	float2 ffp;
	float2 sfp;

	float2 exit_pupil;
	float2 center;
	float radius;

	// TEXCOORDS --------------
	float4 hpos;
	float2 tc0;
	float3 w_P;
	float3 w_T;
	float3 w_B;
	float3 w_N;
	float4 v_P;
	float3 v_T;
	float3 v_B;
	float3 v_N;

	float2 ssp_jitter;  // screenspace jitter offset

	float4 dbg;
};
static Scope scope;

struct v_out {
	float4 hpos : SV_Position;
	float2 tc0 : TEXCOORD0;
	float3 w_P : POSITION0;
	float3 w_T : TANGENT0;
	float3 w_B : BINORMAL0;
	float3 w_N : NORMAL0;
	float4 v_P : POSITION1;
	float3 v_T : TANGENT1;
	float3 v_B : BINORMAL1;
	float3 v_N : NORMAL1;

	float2 ssp_jitter : TEXCOORD1;
};

Texture2D s_reticle;

float4 m_hud_params;
float4 m_hud_fov_params;
float4 ogse_c_screen;

// 3DSS v5+ Shader Bus lanes (zero when 3DSS v5+ is absent)
uniform float4 bus_s3ds_ready;
uniform float4 bus_s3ds_optics;
uniform float4 bus_s3ds_lens;
uniform float4 bus_s3ds_thermal;
uniform float4 bus_s3ds_zoom;
uniform float4 bus_s3ds_image;
uniform float4 bus_s3ds_fade;
uniform float4 bus_s3ds_lenscolor;
uniform float4 bus_s3ds_nvg;
uniform float4 bus_s3ds_mark;
uniform float4 bus_s3ds_marks;

// Legacy 3DSS / console uniforms
uniform float4 s3ds_param_1;
uniform float4 s3ds_param_2;
uniform float4 s3ds_param_3;
uniform float4 s3ds_param_4;
uniform float4 markswitch_current;
uniform float4 markswitch_count;
uniform float4 markswitch_color;
uniform float4 shader_param_6;
uniform float4 shader_param_8;

#define S3DS_BUS (bus_s3ds_ready.x > 0.5)
#define S3DS_OPTICS (S3DS_BUS ? bus_s3ds_optics : s3ds_param_1)
#define S3DS_LENS (S3DS_BUS ? bus_s3ds_lens : s3ds_param_2)
#define S3DS_IMAGE (S3DS_BUS ? bus_s3ds_image : s3ds_param_3)
#define S3DS_MARK_COLOR (S3DS_BUS ? bus_s3ds_mark.rgb : markswitch_color.rgb)
#define S3DS_MARK_CURRENT (S3DS_BUS ? bus_s3ds_marks.x : markswitch_current.x)
#define S3DS_MARK_COUNT (S3DS_BUS ? bus_s3ds_marks.y : markswitch_count.x)

uniform float4 output_res;

float4 scope_w_ffp;
float4 scope_w_sfp;
float4 scope_w_eyepiece;
int scope_debug;

uniform int scope_svp;
float isSVPActive() { return scope_svp; }
float isSVPFrame() { return m_hud_params.w > 0.5; }

#define SCOPE_TO_FRAMEBUFFER_RATIO (isSVPFrame() ? 2.0 : 1.0)

float zoomRotateFactor() { return m_hud_params.x; }

float zoomFactor() {
	if (S3DS_BUS)
		return bus_s3ds_zoom.x;
	float frac_part = fmod(s3ds_param_2.w, 0.01);
	return (frac_part > 0.0005 && frac_part < 0.0095)
		? (s3ds_param_2.w - frac_part)
		: s3ds_param_2.w;
}

int min_zoom_1x() {
	return int(S3DS_LENS.z);
}

float mas_scale() {
	if (S3DS_BUS)
		return (bus_s3ds_zoom.y > 0.0001) ? bus_s3ds_zoom.y : 1.0;
	float frac_part = fmod(s3ds_param_2.w, 0.01);
	return (frac_part > 0.0005 && frac_part < 0.0095)
		? (frac_part * 1000.0)
		: 1.0;
}

uniform float4 shader_scope_params;
float curMag() { return shader_scope_params.x; }
float minMag() { return shader_scope_params.y; }
float maxMag() { return shader_scope_params.z; }
float mag_between_fovs(float current, float desired) {
	return 1.0 / (tan(desired/2.0) / tan(current/2.0));
}

float zoomPercent() {
	return minMag() == maxMag()
		? 0.0
		: saturate((curMag() - minMag()) / max(maxMag() - minMag(), 0.0001));
}

float digitalZoom() {
	return isSVPActive()
		? 1.0
		: max( 1.0
		     , mag_between_fovs( ogse_c_screen.x * (3.14159/180.0)
		                       , shader_scope_params.w));
}

float2 ndc2(float4 p) {
	return p.xy / p.w;
}

float hack_tex_angle;

float3x3 cotangent_frame(float3 N, float3 P, float2 uv)
{
	float3 dp1 = ddx(P);
	float3 dp2 = ddy(P);
	float2 duv1 = ddx(uv);
	float2 duv2 = ddy(uv);

	float3 dp2perp = cross(dp2, N);
	float3 dp1perp = cross(N, dp1);
	float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
	float3 B = dp2perp * duv1.y + dp1perp * duv2.y;

	float invmax = rsqrt(max(max(dot(T, T), dot(B, B)), 1e-10));
	return float3x3(T * invmax, B * invmax, N);
}

float2 SCOPECOORD_TO_TEXCOORD(float2 sc) {
	if (!isSVPActive() && (scope_active_phase & SCOPE_PHASE_IMAGE)) {
		// Fake pip mode coordinate projection
		float3x3 TBN = cotangent_frame(scope.v_N + 0.0039, scope.v_P.xyz + 0.0039, scope.tc0.xy);
		float3 V_tangent = normalize(float3(dot(-scope.v_P.xyz, TBN[0]), dot(-scope.v_P.xyz, TBN[1]), dot(-scope.v_P.xyz, TBN[2])));

		float zf = max(zoomFactor(), 1.0);
		float IMAGE_PROJECT = 0.8 * zf - 0.8;
		float IMAGE_SIZE = 0.2 * zf + 0.8;

		if (min_zoom_1x()) {
			IMAGE_PROJECT *= zoomPercent();
			IMAGE_SIZE = 1.0 + (IMAGE_SIZE - 1.0) * zoomPercent();
		}

		float2 screen_tc = (scope.hpos.xy - scope.ssp_jitter) * output_res.zw;
		float zoom = lerp(1.0, IMAGE_SIZE, zoomRotateFactor());
		float shift = lerp(0.0, IMAGE_PROJECT, zoomRotateFactor());
		float2 scope_tc = (1.0 / zoom) * (screen_tc.xy - 0.5) + 0.5;
		V_tangent.x = V_tangent.x / output_res.x * output_res.y;
		scope_tc = scope_tc + V_tangent.xy * mas_scale() * shift;
		return scope_tc;
	} else {
		return sc;
	}
}

float3 SampleBackbuffer(float2 tc) {
	return s_image.Sample(smp_base, tc).rgb;
}

bool VALID(float2 scopecoord) {
	return distance(scopecoord, scope.center) < scope.radius
		&& zoomRotateFactor() > 0.5;
}

float dbg_wp(v_out v, float4 p, float d) {
	float2 screen_tc = (v.hpos.xy - v.ssp_jitter) * output_res.zw;
	float2 ffp_ndc = ndc2(mul(m_VP, p));
	float2 ffp_tc  = ffp_ndc * float2(0.5, -0.5) + 0.5;

	float2 ffp_tc_a = ASPECT_CORRECT_TC(ffp_tc);
	float2 screen_tc_a = ASPECT_CORRECT_TC(screen_tc);

	return distance(ffp_tc_a, screen_tc_a) < d ? 1.0 : 0.0;
}

float2 world_to_corrected_tc(v_out v, float4 w_P) {
	float2 ffp_ndc = ndc2(mul(m_VP, w_P));
	float2 ffp_tc  = ffp_ndc * float2(0.5, -0.5) + 0.5;

	return ASPECT_CORRECT_TC(ffp_tc);
}

Scope new_Scope(v_out v) {
	Scope s;

	s.ssp_jitter = v.ssp_jitter;

	float cm = .01;
	float eye_relief = S3DS_OPTICS.y * cm;
	if (eye_relief == 0) eye_relief = 2 * cm;

	float4 scope_w_exit = scope_w_eyepiece - (normalize(scope_w_sfp - scope_w_ffp) * eye_relief);

	float y = dbg_wp(v, scope_w_exit, 0.002);
	float r = dbg_wp(v, scope_w_eyepiece, .002);
	float g = dbg_wp(v, scope_w_ffp, .004);
	float b = dbg_wp(v, scope_w_sfp, .008);
	s.dbg = float4(r, g-r, b-(g+r), max(max(r,g),b));
	s.dbg = max(float4(y,y, 0, y), s.dbg);

	float2 eye_tc = world_to_corrected_tc(v, scope_w_eyepiece);

	float screen_delta  = max(length(ddy((v.hpos.xy - v.ssp_jitter) * output_res.zw)), 1e-6);
	float texture_delta = length(ddy(v.tc0.xy));
	float tc_multiplier = texture_delta / screen_delta;

	{
		float mag = max(curMag() / max(minMag(), 0.01), 0.01);
		// COMPUTE FFP
		float2 ffp_tc = world_to_corrected_tc(v, scope_w_ffp);
		float2 ffp_offset_tc = eye_tc - ffp_tc;

		s.ffp = (v.tc0 + ffp_offset_tc*tc_multiplier - 0.5) / mag + 0.5;
	}

	{
		// COMPUTE SFP
		float2 sfp_tc = world_to_corrected_tc(v, scope_w_sfp);
		float2 sfp_offset_tc = eye_tc - sfp_tc;
		s.sfp = v.tc0 + sfp_offset_tc*tc_multiplier;
	}

	{
		// COMPUTE EXIT PUPIL
		float2 exit_tc = world_to_corrected_tc(v, scope_w_exit);
		float2 exit_offset_tc = eye_tc - exit_tc;

		s.exit_pupil = v.tc0 + exit_offset_tc*tc_multiplier;
	}

	s.tc0 = v.tc0;
	s.w_P = v.w_P;
	s.w_T = v.w_T;
	s.w_B = v.w_B;
	s.w_N = v.w_N;
	s.v_P = v.v_P;
	s.v_T = v.v_T;
	s.v_B = v.v_B;
	s.v_N = v.v_N;
	s.hpos = float4(v.hpos.xy - v.ssp_jitter, v.hpos.z, v.hpos.w);
	s.center = float2(0.5, 0.5);
	s.radius = 0.5;

	return s;
}

#endif
