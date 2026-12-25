#define SSFX_WIND_ISGRASS

#include "common.h"
#ifdef DT_HAS_SSS_CORE
	#include "check_screenspace.h"
#endif
#include "dt_instance_common.h"

float4 benders_pos[32];
float4 benders_setup;
int grass_align;

float4 consts; // {1/quant,1/quant,diffusescale,ambient}
float4 wave;   // cx,cy,cz,tm
float4 dir2D;

#if defined(DT_HAS_SSS_CORE) && defined(SSFX_WIND)
	#include "screenspace_wind.h"
#endif

v2p_shadow_direct_aref main(dt_v_detail v, uint instance_id : SV_InstanceID)
{
	v2p_shadow_direct_aref O;

	float4 m0, m1, m2, c0, data;
	dt_decode_instance(instance_id, m0, m1, m2, c0, data);

	// Transform pos to world coords
	float4 P;
	P.x = dot(m0, v.pos);
	P.y = dot(m1, v.pos);
	P.z = dot(m2, v.pos);
	P.w = 1.0f;

	float H = P.y - m1.w;

	// Force grass to go up
	P.xz = P.xz - 0.5f * data.xz * H * grass_align;

#if !defined(DT_HAS_SSS_CORE) || !defined(SSFX_WIND)
	float dp = calc_cyclic(dot(P, wave));
	float frac = v.misc.z * consts.x;
	float inten = H * dp;
	float2 result = calc_xz_wave(dir2D.xz * inten, frac);
	float4 pos = float4(P.x + result.x, P.y, P.z + result.y, 1.0f);
#else
	float3 wind_result = ssfx_wind_grass(P.xyz, H, ssfx_wind_setup(), false);
	float4 pos = float4(P.xyz + wind_result.xyz, 1.0f);
#endif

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
#endif
#endif

	O.hpos = mul(m_VP, pos);
	O.tc0  = (v.misc * consts).xy;

	return O;
}
FXVS;
