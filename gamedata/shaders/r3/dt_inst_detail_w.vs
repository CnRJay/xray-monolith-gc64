#include "common.h"
#if defined(DT_HAS_SSS_MV) || defined(DT_HAS_MV_HEADER)
	#include "screenspace_mvectors.h"
#endif
#include "dt_instance_common.h"

uniform float4 consts; // {1/quant,1/quant,diffusescale,ambient}
uniform float4 wave;   // cx,cy,cz,tm
uniform float4 dir2D;
#ifdef DT_HAS_SSS_MV
uniform float4 wave_prev;
uniform float4 dir2D_prev;
#endif

v2p_flat main(dt_v_detail v, uint instance_id : SV_InstanceID)
{
	v2p_flat O;

	float4 m0, m1, m2, c0, data;
	dt_decode_instance(instance_id, m0, m1, m2, c0, data);

	// Transform pos to world coords
	float4 P;
	P.x = dot(m0, v.pos);
	P.y = dot(m1, v.pos);
	P.z = dot(m2, v.pos);
	P.w = 1.0f;

	// Wave effect
	float base  = m1.w;
	float dp    = calc_cyclic(dot(P, wave));
	float H     = P.y - base;
	float frac  = v.misc.z * consts.x;
	float inten = H * dp;
	float2 res  = calc_xz_wave(dir2D.xz * inten, frac);
	float4 pos  = float4(P.x + res.x, P.y, P.z + res.y, 1.0f);

	// Normal in world coords
	float3 norm;
	norm.x = pos.x - m0.w;
	norm.y = pos.y - m1.w + 0.75f;
	norm.z = pos.z - m2.w;

	// Final out
	float4 Pp   = mul(m_WVP, pos);
	O.hpos      = Pp;
	float3 orig = mul((float3x3)m_WV, normalize(norm));

#ifdef DT_HAS_SSS_MV
	float dp_prev   = calc_cyclic(dot(P, wave_prev));
	float2 res_prev = calc_xz_wave(dir2D_prev.xz * (H * dp_prev), frac);
	float4 pos_prev = float4(P.x + res_prev.x, P.y, P.z + res_prev.y, 1.0f);
	O.vel_curr      = O.hpos;
	O.vel_prev      = mul(m_vp_prev, pos_prev);
#endif
#ifdef SSFX_MV_LOADED
	// TAA Jitter
	O.hpos.xy = ssfx_taa_jitter(O.hpos);
#endif

	O.N        = lerp(orig, mul((float3x3)m_WV, v.pos.xyz), 0.25f);
	float3 Pe  = mul(m_WV, pos).xyz;
	O.tcdh     = float4((v.misc * consts).xyyy);

#if defined(USE_R2_STATIC_SUN)
	O.tcdh.w   = c0.x;
#endif

	O.position = float4(Pe, c0.w);

	return O;
}
FXVS;
