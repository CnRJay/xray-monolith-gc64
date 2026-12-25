#define SSFX_WIND_ISGRASS

#include "common.h"
#ifdef DT_HAS_SSS_CORE
	#include "check_screenspace.h"
#endif
#if defined(DT_HAS_SSS_MV) || defined(DT_HAS_MV_HEADER)
	#include "screenspace_mvectors.h"
#endif
#include "dt_instance_common.h"

uniform float4 ssfx_floravariation; // Grass Int, Grass Freq, Foliage Int, Foliage Freq

float4 grass_anim_prev;

float4 benders_prevpos[32]; // Prev Frame
float4 benders_pos[32];     // Current Frame
float4 benders_setup;
int grass_align;

float4 consts; // {1/quant,1/quant,diffusescale,ambient}
float4 wave;   // cx,cy,cz,tm
float4 dir2D;
float4 wind;

#if defined(DT_HAS_SSS_CORE) && defined(SSFX_WIND)
	#include "screenspace_wind.h"
#endif

v2p_bumped main(dt_v_detail v, uint instance_id : SV_InstanceID)
{
	v2p_bumped O;

	float4 m0, m1, m2, c0, data;
	dt_decode_instance(instance_id, m0, m1, m2, c0, data);

	// Transform pos to world coords
	float4 P;
	P.x = dot(m0, v.pos);
	P.y = dot(m1, v.pos);
	P.z = dot(m2, v.pos);
	P.w = 1.0f;

	float H = P.y - m1.w; // height of vertex (scaled)

	// Force grass to go up
	P.xz = P.xz - 0.5f * data.xz * H * grass_align;

	float4 P_prev = P;

#if !defined(DT_HAS_SSS_CORE) || !defined(SSFX_WIND)
	float dp = calc_cyclic(dot(P, wave));
	float frac = v.misc.z * consts.x;
	float inten = H * dp;
	float2 result = calc_xz_wave(dir2D.xz * inten, frac);

	float4 pos = float4(P.x + result.x, P.y, P.z + result.y, 1.0f);
#else
	float3 wind_result = ssfx_wind_grass(P.xyz, H, ssfx_wind_setup(), false);
	float4 pos = float4(P.xyz + wind_result.xyz, 1.0f);

	// Prev Position
	P_prev = float4(P.xyz + ssfx_wind_grass(P.xyz, H, ssfx_wind_setup(), true), 1.0f);
#endif

	// INTERACTIVE GRASS - SSS Update 15.4
#if defined(DT_HAS_SSS_CORE) && defined(SSFX_INTER_GRASS)
#if SSFX_INT_GRASS > 0
	for (int b = 0; b < SSFX_INT_GRASS + 1; b++)
	{
		float3 dir = benders_pos[b + 16].xyz;
		float3 rstr = float3(benders_pos[b].w, benders_pos[b + 16].ww);
		bool non_dynamic = rstr.x <= 0 ? true : false;
		float dist = distance(pos.xz, benders_pos[b].xz);
		float height_limit = 1.0f - saturate(abs(pos.y - benders_pos[b].y) / (non_dynamic ? 2.0f : rstr.x));
		height_limit *= H;

		rstr.x = non_dynamic ? benders_setup.x : rstr.x;
		rstr.yz *= non_dynamic ? benders_setup.yz : 1.0f;

		float bend = 1.0f - saturate(dist / (rstr.x + 0.001f));
		float3 bend_vec = pos.xyz - benders_pos[b].xyz;
		float bend_len = length(bend_vec);
		float3 bend_dir = (bend_len > 1e-4f) ? (bend_vec * (bend / bend_len)) : float3(0.0f, 0.0f, 0.0f);
		float3 dir_limit = dir.y >= -1 ? saturate(dot(bend_dir.xyz, dir.xyz) * 5.0f) : 1.0f;

		bend_dir.xz *= dir_limit.xz;

		pos.xz += bend_dir.xz * 2.0f * rstr.yy * height_limit;
		pos.y  -= bend * 0.6f * rstr.z * height_limit * dir_limit.y;
	}

	// Prev Frame
	for (int p = 0; p < SSFX_INT_GRASS + 1; p++)
	{
		float3 dir = benders_prevpos[p + 16].xyz;
		float3 rstr = float3(benders_prevpos[p].w, benders_prevpos[p + 16].ww);
		bool non_dynamic = rstr.x <= 0 ? true : false;
		float dist = distance(P_prev.xz, benders_prevpos[p].xz);
		float height_limit = 1.0f - saturate(abs(P_prev.y - benders_prevpos[p].y) / (non_dynamic ? 2.0f : rstr.x));
		height_limit *= H;

		rstr.x = non_dynamic ? benders_setup.x : rstr.x;
		rstr.yz *= non_dynamic ? benders_setup.yz : 1.0f;

		float bend = 1.0f - saturate(dist / (rstr.x + 0.001f));
		float3 bend_vec = P_prev.xyz - benders_prevpos[p].xyz;
		float bend_len = length(bend_vec);
		float3 bend_dir = (bend_len > 1e-4f) ? (bend_vec * (bend / bend_len)) : float3(0.0f, 0.0f, 0.0f);
		float3 dir_limit = dir.y >= -1 ? saturate(dot(bend_dir.xyz, dir.xyz) * 5.0f) : 1.0f;

		bend_dir.xz *= dir_limit.xz;

		P_prev.xz += bend_dir.xz * 2.0f * rstr.yy * height_limit;
		P_prev.y  -= bend * 0.6f * rstr.z * height_limit * dir_limit.y;
	}
#endif
#endif

	// Terrain normal in view space
	float3 N = mul((float3x3)m_WV, data.xyz);

	float3x3 xform = 0;
	xform[0].z = N.x;
	xform[1].z = N.y;
	xform[2].z = N.z;

	// Grass fade alpha
	xform[0].x = data.w;

	// Atmospherics RC8.2 blade orientation (ignored cleanly by stock SSS / ES deffer_grass.ps)
	float2 blade_x = normalize(float2(m0.x, m2.x) + float2(1e-6f, 0.0f));
	xform[1].x = blade_x.x;
	xform[1].y = blade_x.y;

	O.M1 = xform[0];
	O.M2 = xform[1];
	O.M3 = xform[2];

	// Eye-space pos / hemi
	float hemi  = clamp(c0.w, 0.05f, 1.0f);
	float3 Pe   = mul(m_V, pos).xyz;
	O.tcdh      = float4((v.misc * consts).xyyy);
	O.hpos      = mul(m_VP, pos);
	O.position  = float4(Pe, hemi);

#ifdef DT_HAS_SSS_MV
	// Motion vectors
	O.vel_curr  = O.hpos;
	O.vel_prev  = mul(m_vp_prev, P_prev);
#endif
#ifdef DT_HAS_SSS_EXTRA
	// Flora variation
#ifdef DT_HAS_SSS_CORE
	float dt_flora_var = hash12(floor((P.xz + m0.xx * 2.0f) * ssfx_floravariation.y));
#else
	float2 dt_fp = floor((P.xz + m0.xx * 2.0f) * ssfx_floravariation.y);
	float3 dt_p3 = frac(float3(dt_fp.xyx) * 0.1031f);
	dt_p3 += dot(dt_p3, dt_p3.yzx + 33.33f);
	float dt_flora_var = frac((dt_p3.x + dt_p3.y) * dt_p3.z);
#endif
	O.sss_extra = float4(0, data.w, dt_flora_var, H);
#endif
#ifdef SSFX_MV_LOADED
	// TAA Jitter
	O.hpos.xy = ssfx_taa_jitter(O.hpos);
#endif

#if defined(USE_R2_STATIC_SUN) && !defined(USE_LM_HEMI)
	O.tcdh.w = hemi * c_sun.x + c_sun.y;
#endif

	return O;
}
FXVS;
