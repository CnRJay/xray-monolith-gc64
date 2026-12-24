// Poses skeleton meshes (stalkers, mutants, doors, props) for the ray tracing scene

#include "native_dxr_common.hlsli"

cbuffer DxrSkinRootConstants : register(b0)
{
    uint g_srcSrvIdx; // Rest pose: matId = 4x8 bit bone indices, pad = 4x8 bit weights
    uint g_dstUavIdx; // Shared hit-surface vertices
    uint g_srcFirst;
    uint g_dstFirst;
    uint g_count;
    uint g_matId;
};

cbuffer DxrSkinPalette : register(b1)
{
    row_major float3x4 g_bones[256];
};

[numthreads(64, 1, 1)]
void CSMain(uint id : SV_DispatchThreadID)
{
    if (id >= g_count)
        return;

    StructuredBuffer<DxrVertexGPU>   src = ResourceDescriptorHeap[g_srcSrvIdx];
    RWStructuredBuffer<DxrVertexGPU> dst = ResourceDescriptorHeap[g_dstUavIdx];

    DxrVertexGPU v = src[g_srcFirst + id];
    float3 n = DxrUnpackOctNormal(v.packedNormal);
    float3x4 m = (float3x4)0;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
        m += g_bones[(v.matId >> (i * 8u)) & 255u] * (float((v.pad >> (i * 8u)) & 255u) / 255.0f);

    v.pos = mul(m, float4(v.pos, 1.0f));
    v.packedNormal = DxrPackOctNormal(mul((float3x3)m, n));
    v.matId = g_matId;
    v.pad = 0u;
    dst[g_dstFirst + id] = v;
}
