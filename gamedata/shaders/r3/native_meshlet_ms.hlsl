// ============================================================================
// Native DX12 SM 6.6 Bindless Hardware Mesh Shader (AS/MS)
//   - Shadow Cascades (ortho directional frustum + normal-cone cull)
//   - Main G-Buffer Depth Z-Prepass (perspective frustum + cone + prev Hi-Z cull)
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
    uint g_flags;          // bit0 = coneCull, bit1 = ortho, bit2 = enablePrevHiZ
    uint g_hizSrvIdx;      // prev-frame Hi-Z SRV (R16G16_FLOAT: r=minZ, g=maxZ) when bit2 set
    float g_jitterX;       // TAA clip-space jitter X (perspective Z-prepass; 0 for ortho shadows)
    float g_jitterY;       // TAA clip-space jitter Y (perspective Z-prepass; 0 for ortho shadows)
    uint g_pad[7];
};

cbuffer MeshPassCB : register(b1)
{
    row_major float4x4 mViewProj;
    row_major float4x4 mPrevView;
    row_major float4x4 mPrevViewProj;
    float4 vFrustumPlanes[6];
    float4 vCameraPos;
    float4 vLightDir;
    float4 vHiZParams;     // x = width, y = height, z = maxMip, w = enableHiZ
    float4 vPrevProjScale; // x = abs(prevP11), y = abs(prevP22), z = prevProj._31, w = prevProj._32
};

struct SPayload
{
    uint meshletIndices[32];
};

groupshared SPayload s_payload;

// ----------------------------------------------------------------------------
// Amplification Shader: 32 meshlets/group, frustum + cone + prev-Hi-Z + wave pack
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

        // 3. Conservative previous-frame Hi-Z occlusion cull (perspective Z-prepass only)
        if (visible && ((g_flags & 4u) != 0u) && ((g_flags & 2u) == 0u) && vHiZParams.w > 0.5f)
        {
            float3 prevViewPos = mul(float4(center, 1.0f), mPrevView).xyz;
            float nearZ = prevViewPos.z - radius;
            float closestZ = nearZ - 0.65f;
            if (closestZ > 0.45f)
            {
                float farZ = prevViewPos.z + radius;
                float xMin = prevViewPos.x - radius;
                float xMax = prevViewPos.x + radius;
                float yMin = prevViewPos.y - radius;
                float yMax = prevViewPos.y + radius;

                float ndcMinX = vPrevProjScale.x * ((xMin < 0.0f) ? (xMin / nearZ) : (xMin / farZ)) + vPrevProjScale.z;
                float ndcMaxX = vPrevProjScale.x * ((xMax > 0.0f) ? (xMax / nearZ) : (xMax / farZ)) + vPrevProjScale.z;
                float ndcMinY = vPrevProjScale.y * ((yMin < 0.0f) ? (yMin / nearZ) : (yMin / farZ)) + vPrevProjScale.w;
                float ndcMaxY = vPrevProjScale.y * ((yMax > 0.0f) ? (yMax / nearZ) : (yMax / farZ)) + vPrevProjScale.w;

                float2 invHiZRes = 1.0f / max(vHiZParams.xy, float2(1.0f, 1.0f));
                float2 uvMin = float2(ndcMinX * 0.5f + 0.5f, 0.5f - ndcMaxY * 0.5f) - invHiZRes;
                float2 uvMax = float2(ndcMaxX * 0.5f + 0.5f, 0.5f - ndcMinY * 0.5f) + invHiZRes;

                if (uvMin.x > 0.002f && uvMin.y > 0.002f && uvMax.x < 0.998f && uvMax.y < 0.998f)
                {
                    // Map via mip-0 pixel coordinates shifted right by mip so non-POT resolutions
                    // (1080p, 1440p, ultrawide, DLSS/FSR) sample the exact 2^mip texels covering the rect.
                    int2 fullDims = max(int2(vHiZParams.xy), int2(1, 1));
                    int2 pixMin = clamp(int2(floor(uvMin * vHiZParams.xy)), int2(0, 0), fullDims - 1);
                    int2 pixMax = clamp(int2(floor(uvMax * vHiZParams.xy)), int2(0, 0), fullDims - 1);

                    float pxSpan = float(max(pixMax.x - pixMin.x + 1, pixMax.y - pixMin.y + 1));
                    int maxMip = (int)vHiZParams.z;
                    int mip = clamp((int)ceil(log2(max(pxSpan, 1.0f))), 0, maxMip);
                    int2 mipDims = max(fullDims >> mip, int2(1, 1));

                    int2 p0 = clamp(pixMin >> mip, int2(0, 0), mipDims - 1);
                    int2 p1 = clamp(pixMax >> mip, int2(0, 0), mipDims - 1);
                    if ((p1.x - p0.x > 1 || p1.y - p0.y > 1) && mip < maxMip)
                    {
                        mip += 1;
                        mipDims = max(fullDims >> mip, int2(1, 1));
                        p0 = clamp(pixMin >> mip, int2(0, 0), mipDims - 1);
                        p1 = clamp(pixMax >> mip, int2(0, 0), mipDims - 1);
                    }

                    Texture2D<float2> hizTex = ResourceDescriptorHeap[g_hizSrvIdx];
                    float maxOccluderZ = 0.0f;
                    [loop]
                    for (int py = p0.y; py <= p1.y; ++py)
                    {
                        [loop]
                        for (int px = p0.x; px <= p1.x; ++px)
                        {
                            maxOccluderZ = max(maxOccluderZ, hizTex.Load(int3(px, py, mip)).y);
                        }
                    }

                    // Reject only when clearly behind valid occluder (sky = huge depth)
                    if (maxOccluderZ > 0.01f && maxOccluderZ < 900.0f && closestZ > maxOccluderZ)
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
        float4 clipPos = mul(float4(p, 1.0f), mViewProj);
        // Match SSS 24 / Native TAA clip-space vertex jitter (O.hpos.xy += ssfx_jitter.xy * O.hpos.w)
        // on perspective G-Buffer Z-prepass so frontmost fragments match ModCompat VS coordinates.
        if ((g_flags & 2u) == 0u)
            clipPos.xy += float2(g_jitterX, g_jitterY) * clipPos.w;
        verts[gtid].pos = clipPos;
    }

    for (uint t = gtid; t < tCount; t += 64u)
    {
        uint pk = primIndices[m.packed.y + t];
        tris[t] = uint3(pk & 0xFFu, (pk >> 8u) & 0xFFu, (pk >> 16u) & 0xFFu);
    }
}
