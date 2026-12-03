#ifndef DT_INSTANCE_COMMON_H_INCLUDED
#define DT_INSTANCE_COMMON_H_INCLUDED

// Self-contained detail vertex input matching CDetailManager's vertHW (D3DDECLTYPE_FLOAT3 + D3DDECLTYPE_SHORT4).
// Declared locally so mods altering common_iostructs.h's v_detail cannot break compilation or vertex layout.
struct dt_v_detail
{
	float4 pos  : POSITION;  // (float, float, float, 1)
	int4   misc : TEXCOORD0; // (u(Q), v(Q), frac, mid)
};

// X-Ray Monolith 32-byte GPU Grass Instancing record (matches InstanceHW / hw_InstanceStride == 32)
// Bound by CDetailManager::hw_Render_dump on VS slot t3 (DETAIL_INSTANCE_SRV_SLOT).
struct DetailInstance
{
	float3 pos;   // bytes  0..11: world position (M._41, M._42, M._43)
	uint   q01;   // bytes 12..15: low16 = s16 q[0], high16 = s16 q[1]
	uint   q2i;   // bytes 16..19: low16 = s16 q[2], high16 = u16 qidx (0..3)
	uint   nxy;   // bytes 20..23: low16 = u16 nx,   high16 = u16 ny (octahedral terrain normal)
	uint   ach;   // bytes 24..27: low16 = u16 alpha, byte2 = u8 c_sun, byte3 = u8 c_hemi
	float  scale; // bytes 28..31: uniform draw scale (scale_calculated)
};

StructuredBuffer<DetailInstance> dt_instances : register(t3);
uniform float4 dt_instance_base; // x = base index in dt_instances for this draw call
uniform float4 dt_fade_params;   // x=1: camera fade (y = fade_distance^2); x=2: light fade (zw = light_pos.xz)

void dt_decode_instance(
	uint instance_id,
	out float4 m0,
	out float4 m1,
	out float4 m2,
	out float4 c0,
	out float4 data)
{
	DetailInstance inst = dt_instances[uint(dt_instance_base.x) + instance_id];

	// Smallest-three snorm16 quaternion decode (46340.95 = 32767 * sqrt(2))
	float3 s = float3(
		float((int)(inst.q01 << 16) >> 16),
		float((int)inst.q01 >> 16),
		float((int)(inst.q2i << 16) >> 16)
	) * (1.0f / 46340.95f);

	uint qidx = inst.q2i >> 16;
	float dropped = sqrt(saturate(1.0f - dot(s, s)));

	float4 q;
	if (qidx == 0u)      q = float4(dropped, s.x, s.y, s.z);
	else if (qidx == 1u) q = float4(s.x, dropped, s.y, s.z);
	else if (qidx == 2u) q = float4(s.x, s.y, dropped, s.z);
	else                 q = float4(s.x, s.y, s.z, dropped);

	// Distance / light shadow fade (exact match to legacy hw_Render_dump)
	float fade_scale = 1.0f;
	if (dt_fade_params.x > 1.5f)
	{
		float2 d_xz = inst.pos.xz - dt_fade_params.zw;
		fade_scale = saturate(1.0f - dot(d_xz, d_xz) * 0.005f);
	}
	else if (dt_fade_params.x > 0.5f)
	{
		float3 d_cam = inst.pos.xyz - eye_position.xyz;
		float dist_sq = dot(d_cam, d_cam);
		if (dist_sq > dt_fade_params.y)
			fade_scale = saturate(1.0f - (dist_sq - dt_fade_params.y) * 0.005f);
	}

	float sc = inst.scale * fade_scale;

	// Rebuild transposed basis rows (m0, m1, m2) matching legacy c_storage:
	// m0 = (M._11, M._21, M._31, M._41), etc., where M = R^T for quaternion q.
	float xx = q.x * q.x;
	float yy = q.y * q.y;
	float zz = q.z * q.z;
	float xy = q.x * q.y;
	float xz = q.x * q.z;
	float yz = q.y * q.z;
	float xw = q.x * q.w;
	float yw = q.y * q.w;
	float zw = q.z * q.w;

	m0 = float4(float3(1.0f - 2.0f * (yy + zz), 2.0f * (xy - zw),        2.0f * (xz + yw))        * sc, inst.pos.x);
	m1 = float4(float3(2.0f * (xy + zw),        1.0f - 2.0f * (xx + zz), 2.0f * (yz - xw))        * sc, inst.pos.y);
	m2 = float4(float3(2.0f * (xz - yw),        2.0f * (yz + xw),        1.0f - 2.0f * (xx + yy)) * sc, inst.pos.z);

	// Octahedral unorm16 terrain normal decode
	float2 e = float2(float(inst.nxy & 0xFFFFu), float(inst.nxy >> 16)) * (2.0f / 65535.0f) - 1.0f;
	float3 tn = float3(e.x, e.y, 1.0f - abs(e.x) - abs(e.y));
	if (tn.z < 0.0f)
		tn.xy = (1.0f - abs(tn.yx)) * float2(tn.x >= 0.0f ? 1.0f : -1.0f, tn.y >= 0.0f ? 1.0f : -1.0f);
	tn = normalize(tn);

	float dt_alpha = float(inst.ach & 0xFFFFu) * (1.0f / 65535.0f);
	float c_sun    = float((inst.ach >> 16) & 0xFFu) * (1.0f / 255.0f);
	float c_hemi   = float((inst.ach >> 24) & 0xFFu) * (1.0f / 255.0f);

	data = float4(tn, dt_alpha);
	c0   = float4(c_sun, c_sun, c_sun, c_hemi);
}

#endif
