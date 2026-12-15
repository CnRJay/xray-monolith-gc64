// ============================================================================
// Native DX12 SM 6.6 Bindless Hardware Mesh Shader (AS/MS) — Shadow Cascades
// ============================================================================
// Compiled via DXC (as_6_6 + ms_6_6) on DX12 Mesh Shader Tier 1 GPUs.
// Uses Root Signature B (16 inline bindless descriptor indices + b1 Pass CB)
// with SM 6.6 ResourceDescriptorHeap[] direct heap indexing & Wave Intrinsics.

struct HwMeshletGPU
{
    float4 boundSphere;    // xyz = world center, w = radius
    float4 coneAxisCutoff; // xyz = outward normal cone axis, w = sin(halfAngle) (>= 1.0 disables cone cull)
    uint4  packed;         // x = vertOffset, y = primOffset, z = vertCount (<= 64), w = triCount (<= 126)
};

cbuffer BindlessIndices : register(b0)
{
    uint g_meshletSrvIdx;
    uint g_posSrvIdx;
    uint g_vertIdxSrvIdx;
    uint g_primIdxSrvIdx;
    uint g_meshletCount;
    uint g_flags;          // bit0 = coneCull, bit1 = ortho
    uint g_pad[10];
};

cbuffer MeshPassCB : register(b1)
{
    row_major float4x4 mViewProj;
    float4 vFrustumPlanes[6];
    float4 vCameraPos;
    float4 vLightDir;
};

struct SPayload
{
    uint meshletIndices[32];
};

groupshared SPayload s_payload;

// ----------------------------------------------------------------------------
// Amplification Shader: 32 meshlets per group, frustum + cone cull + wave pack
// ----------------------------------------------------------------------------
[numthreads(32, 1, 1)]
void ASMain(uint gtid : SV_GroupThreadID, uint dtid : SV_DispatchThreadID)
{
    bool visible = false;
    if (dtid < g_meshletCount)
    {
        StructuredBuffer<HwMeshletGPU> meshlets = ResourceDescriptorHeap[g_meshletSrvIdx];
        HwMeshletGPU m = meshlets[dtid];
        float3 center = m.boundSphere.xyz;
        float radius = m.boundSphere.w;

        visible = (m.packed.w > 0u);

        // 1. 6-plane frustum cull
        [unroll]
        for (uint p = 0u; p < 6u; ++p)
        {
            float4 pl = vFrustumPlanes[p];
            if (dot(pl.xyz, center) + pl.w < -radius)
            {
                visible = false;
                break;
            }
        }

        // 2. Normal-cone backface cull
        if (visible && ((g_flags & 1u) != 0u) && m.coneAxisCutoff.w < 0.96f)
        {
            float3 coneAxis = m.coneAxisCutoff.xyz;
            float sinHalf = m.coneAxisCutoff.w;
            if ((g_flags & 2u) != 0u)
            {
                if (dot(coneAxis, vLightDir.xyz) > sinHalf + 0.02f)
                    visible = false;
            }
            else
            {
                float3 toCenter = center - vCameraPos.xyz;
                float dist = length(toCenter);
                if (dist > radius + 0.05f)
                {
                    if (dot(coneAxis, toCenter / dist) > (sinHalf + (radius / dist) + 0.03f))
                        visible = false;
                }
            }
        }
    }

    if (visible)
    {
        uint outIdx = WavePrefixCountBits(visible);
        s_payload.meshletIndices[outIdx] = dtid;
    }

    uint visibleCount = WaveActiveCountBits(visible);
    DispatchMesh(visibleCount, 1, 1, s_payload);
}

struct SOutVert
{
    float4 pos : SV_Position;
};

// ----------------------------------------------------------------------------
// Mesh Shader: 64 threads emit up to 64 vertices & 126 triangles directly
// ----------------------------------------------------------------------------
[numthreads(64, 1, 1)]
[outputtopology("triangle")]
void MSMain(
    uint gtid : SV_GroupThreadID,
    uint gid  : SV_GroupID,
    in payload SPayload payload,
    out vertices SOutVert verts[64],
    out indices uint3 tris[126])
{
    uint meshletId = payload.meshletIndices[gid];
    StructuredBuffer<HwMeshletGPU> meshlets = ResourceDescriptorHeap[g_meshletSrvIdx];
    StructuredBuffer<float3>       positions = ResourceDescriptorHeap[g_posSrvIdx];
    StructuredBuffer<uint>         vertIndices = ResourceDescriptorHeap[g_vertIdxSrvIdx];
    StructuredBuffer<uint>         primIndices = ResourceDescriptorHeap[g_primIdxSrvIdx];

    HwMeshletGPU m = meshlets[meshletId];
    uint vCount = min(m.packed.z, 64u);
    uint tCount = min(m.packed.w, 126u);
    SetMeshOutputCounts(vCount, tCount);

    if (gtid < vCount)
    {
        uint vIdx = vertIndices[m.packed.x + gtid];
        float3 p = positions[vIdx];
        verts[gtid].pos = mul(float4(p, 1.0f), mViewProj);
    }

    for (uint t = gtid; t < tCount; t += 64u)
    {
        uint pk = primIndices[m.packed.y + t];
        tris[t] = uint3(pk & 0xFFu, (pk >> 8u) & 0xFFu, (pk >> 16u) & 0xFFu);
    }
}
