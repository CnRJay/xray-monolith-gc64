// ============================================================================
// Native DX11 GPU Meshlet Compute Cluster Culler (Frustum + Cone + Hi-Z)
// ============================================================================
// Culls 128-triangle static level meshlets (64 threads per meshlet group) and
// compacts surviving triangle indices into a raw R32_UINT hardware Index Buffer
// paired with DrawIndexedInstancedIndirect arguments (20 bytes / visual).

struct MeshletGPU
{
    float4 boundSphere;    // xyz = world center, w = radius
    float4 coneAxisCutoff; // xyz = outward unit normal cone axis, w = sin(halfAngle) (>= 1.0 disables backface cull)
    uint4  ranges;         // x = srcIndexOffset, y = indexCount (<= 384), z = visualId, w = outIndexBase
};

struct VisualMetaGPU
{
    uint outIndexBase;
    uint maxIndexCount;
    uint baseVertex;
    uint pad;
};

cbuffer MeshletCullCB : register(b0)
{
    row_major float4x4 mViewProj;
    row_major float4x4 mPrevView;
    row_major float4x4 mPrevViewProj;

    float4 vFrustumPlanes[6]; // xyz = inward unit normal, w = d
    float4 vCameraPos;        // xyz = eye pos, w = pad
    float4 vLightDir;         // xyz = ortho light dir (when ortho mode), w = pad
    float4 vHiZParams;        // x = width, y = height, z = maxMip, w = hizEnabled (0/1)
    float4 vPrevProjScale;    // x = abs(prevProj._11), y = abs(prevProj._22), z = prevProj._31, w = prevProj._32
    uint4  vCounts;           // x = meshletCount, y = visualCount, z = gridStrideX, w = flags (bit0=cone, bit1=ortho)
};

StructuredBuffer<MeshletGPU>    t_meshlets    : register(t0);
StructuredBuffer<uint>          t_srcIndices  : register(t1);
StructuredBuffer<VisualMetaGPU> t_visualMeta  : register(t2);
Texture2D<float2>               t_prevHiZ     : register(t3);

RWByteAddressBuffer u_culledIB     : register(u0);
RWByteAddressBuffer u_indirectArgs : register(u1);

// Entry 1: Clear DrawIndexedInstancedIndirect arguments for all meshlet-enabled static visuals
[numthreads(64, 1, 1)]
void CSClearVisualArgs(uint3 tid : SV_DispatchThreadID)
{
    uint v = tid.x;
    if (v >= vCounts.y)
        return;

    VisualMetaGPU meta = t_visualMeta[v];
    uint byteOff = v * 20u;
    u_indirectArgs.Store(byteOff + 0u,  0u);               // IndexCountPerInstance (atomically incremented)
    u_indirectArgs.Store(byteOff + 4u,  1u);               // InstanceCount = 1
    u_indirectArgs.Store(byteOff + 8u,  meta.outIndexBase);// StartIndexLocation
    u_indirectArgs.Store(byteOff + 12u, meta.baseVertex);  // BaseVertexLocation
    u_indirectArgs.Store(byteOff + 16u, 0u);               // StartInstanceLocation
}

bool IsMeshletOccludedByPrevHiZ(float3 sphereCenter, float radius)
{
    if (vHiZParams.w < 0.5f)
        return false;

    float4 prevView = mul(float4(sphereCenter, 1.0f), mPrevView);
    float zNear = prevView.z - radius;
    float closestZ = zNear - 0.65f;
    if (closestZ <= 0.45f)
        return false;

    // Exact conservative NDC bounds of the view-space cube enclosing the bounding sphere.
    // Dividing by prevView.z instead of zNear underestimates nearby indoor walls/doorways by 2-3x.
    float zFar = prevView.z + radius;
    float xMin = prevView.x - radius;
    float xMax = prevView.x + radius;
    float yMin = prevView.y - radius;
    float yMax = prevView.y + radius;

    float ndcMinX = vPrevProjScale.x * ((xMin < 0.0f) ? (xMin / zNear) : (xMin / zFar)) + vPrevProjScale.z;
    float ndcMaxX = vPrevProjScale.x * ((xMax > 0.0f) ? (xMax / zNear) : (xMax / zFar)) + vPrevProjScale.z;
    float ndcMinY = vPrevProjScale.y * ((yMin < 0.0f) ? (yMin / zNear) : (yMin / zFar)) + vPrevProjScale.w;
    float ndcMaxY = vPrevProjScale.y * ((yMax > 0.0f) ? (yMax / zNear) : (yMax / zFar)) + vPrevProjScale.w;

    float2 invHiZRes = 1.0f / max(vHiZParams.xy, float2(1.0f, 1.0f));
    float2 uvMin = float2(ndcMinX * 0.5f + 0.5f, 0.5f - ndcMaxY * 0.5f) - invHiZRes;
    float2 uvMax = float2(ndcMaxX * 0.5f + 0.5f, 0.5f - ndcMinY * 0.5f) + invHiZRes;

    // Conservative disocclusion rule: pass if touching or outside previous screen bounds
    if (uvMin.x < 0.002f || uvMin.y < 0.002f || uvMax.x > 0.998f || uvMax.y > 0.998f)
        return false;

    // Map via mip-0 pixel coordinates shifted right by mip so non-POT resolutions
    // (1080p, 1440p, ultrawide, DLSS/FSR) sample the exact 2^mip texels covering the rect.
    int2 fullDims = max(int2(vHiZParams.xy), int2(1, 1));
    int2 pixMin = clamp(int2(floor(uvMin * vHiZParams.xy)), int2(0, 0), fullDims - 1);
    int2 pixMax = clamp(int2(floor(uvMax * vHiZParams.xy)), int2(0, 0), fullDims - 1);

    float spanPx = float(max(pixMax.x - pixMin.x + 1, pixMax.y - pixMin.y + 1));
    int maxMip = int(vHiZParams.z);
    int mip = clamp(int(ceil(log2(max(spanPx, 1.0f)))), 0, maxMip);

    int2 mipDims = max(fullDims >> mip, int2(1, 1));
    int2 pMin = clamp(pixMin >> mip, int2(0, 0), mipDims - 1);
    int2 pMax = clamp(pixMax >> mip, int2(0, 0), mipDims - 1);

    // Never skip interior texels (e.g. a narrow doorway between two walls): bump mip when > 2x2
    if ((pMax.x - pMin.x > 1 || pMax.y - pMin.y > 1) && mip < maxMip)
    {
        mip += 1;
        mipDims = max(fullDims >> mip, int2(1, 1));
        pMin = clamp(pixMin >> mip, int2(0, 0), mipDims - 1);
        pMax = clamp(pixMax >> mip, int2(0, 0), mipDims - 1);
    }

    float maxOccluderZ = 0.0f;
    [loop]
    for (int py = pMin.y; py <= pMax.y; ++py)
    {
        [loop]
        for (int px = pMin.x; px <= pMax.x; ++px)
        {
            maxOccluderZ = max(maxOccluderZ, t_prevHiZ.Load(int3(px, py, mip)).y);
        }
    }

    return closestZ > maxOccluderZ;
}

groupshared uint s_writeIndexStart;
groupshared uint s_srcIndexOffset;
groupshared uint s_indexCount;

// Entry 2: 1 threadgroup (64 threads) per meshlet — thread 0 culls, all 64 copy surviving indices
[numthreads(64, 1, 1)]
void CSCullMeshlets(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID)
{
    uint mIdx = groupID.y * vCounts.z + groupID.x;
    if (mIdx >= vCounts.x)
        return;

    if (localID.x == 0u)
    {
        s_writeIndexStart = 0xFFFFFFFFu;
        MeshletGPU m = t_meshlets[mIdx];
        float3 center = m.boundSphere.xyz;
        float radius = m.boundSphere.w;
        bool visible = true;

        // 1. 6-plane frustum test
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

        // 2. Sphere-conservative normal-cone backface test (LH CW outward normals)
        if (visible && ((vCounts.w & 1u) != 0u) && m.coneAxisCutoff.w < 0.96f)
        {
            float3 coneAxis = m.coneAxisCutoff.xyz;
            float sinHalf = m.coneAxisCutoff.w;
            if ((vCounts.w & 2u) != 0u)
            {
                // Ortho directional view (sun shadow cascade)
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

        // 3. Conservative previous-frame Hi-Z occlusion test
        if (visible && IsMeshletOccludedByPrevHiZ(center, radius))
            visible = false;

        if (visible && m.ranges.y > 0u)
        {
            uint localStart = 0u;
            u_indirectArgs.InterlockedAdd(m.ranges.z * 20u + 0u, m.ranges.y, localStart);
            s_writeIndexStart = m.ranges.w + localStart;
            s_srcIndexOffset = m.ranges.x;
            s_indexCount = m.ranges.y;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    uint dstStart = s_writeIndexStart;
    if (dstStart == 0xFFFFFFFFu)
        return;

    uint srcStart = s_srcIndexOffset;
    uint count = s_indexCount;
    for (uint i = localID.x; i < count; i += 64u)
    {
        uint vIdx = t_srcIndices[srcStart + i];
        u_culledIB.Store((dstStart + i) * 4u, vIdx);
    }
}
