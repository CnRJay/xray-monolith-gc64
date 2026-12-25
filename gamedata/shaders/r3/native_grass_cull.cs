// ============================================================================
// Native DX11 GPU-Driven Grass Compute Culler (Frustum + Distance + Dither + Hi-Z)
// ============================================================================
// Compacts surviving 32-byte DetailInstance records into a GPU-culled instance buffer
// and writes DrawIndexedInstancedIndirect arguments (5 uints = 20 bytes / bucket).

struct DetailInstance
{
    float3 pos;   // bytes  0..11: world position
    uint   q01;   // bytes 12..15: packed quaternion snorm16[0..1]
    uint   q2i;   // bytes 16..19: packed quaternion snorm16[2] + qidx
    uint   nxy;   // bytes 20..23: packed octahedral terrain normal
    uint   ach;   // bytes 24..27: low16 = alpha, byte2 = c_sun, byte3 = c_hemi
    float  scale; // bytes 28..31: uniform draw scale
};

struct GrassBucketMeta
{
    uint  srcBase;
    uint  srcCount;
    uint  dstBase;
    uint  indexCount;
    uint  startIndex;
    uint  baseVertex;
    uint  lod1Bucket; // 0xFFFFFFFF if no LOD1, else companion LOD1 bucket index
    float lod1DistSq; // squared camera distance threshold for LOD1
};

struct GrassActiveBlock
{
    uint  poolBlockId;
    uint  count;
    uint  slotHash;
    float slotDistSq;
    float spawnAlpha;
    float ssaScale;
    float keepP;
    float alphaInv;
};

cbuffer GrassCullCB : register(b0)
{
    row_major float4x4 mViewProj;
    row_major float4x4 mPrevView;
    row_major float4x4 mPrevViewProj;

    float4 vFrustumPlanes[6]; // xyz = inward unit normal, w = d (dot(n, p) + d >= -r)
    float4 vCameraPos;        // xyz = eye pos, w = pad
    float4 vFadeParams;       // x = mode (1=cam, 2=light), y = fadeDistSq, zw = lightXZ
    float4 vHiZParams;        // x = width, y = height, z = maxMip, w = hizEnabled (0/1)
    float4 vPrevProjScale;    // x = abs(prevProj._11), y = abs(prevProj._22), z = prevProj._31, w = prevProj._32
    uint4  vCounts;           // x = totalInstances, y = totalBuckets, z = flags (bit0=dither, bit1=forceLod1), w = primaryBuckets
    float4 vSsaParams;        // x = r_ssaDISCARD, y = r_ssaCHEAP, z = fade_start_ssa, w = ssaDiscardExp
    uint4  vResidentParams;   // x = nObj, y = activeBlockCount, z = noScale (0/1), w = pad
};

StructuredBuffer<DetailInstance>   t_srcInstances  : register(t0);
StructuredBuffer<GrassBucketMeta>  t_buckets       : register(t1);
Texture2D<float2>                  t_prevHiZ       : register(t2);
StructuredBuffer<DetailInstance>   t_poolInstances : register(t3);
StructuredBuffer<uint>             t_poolMeta      : register(t4);
StructuredBuffer<GrassActiveBlock> t_activeBlocks  : register(t5);
StructuredBuffer<uint>             t_bucketLookup  : register(t6);
StructuredBuffer<float>            t_objRadii      : register(t7);

RWStructuredBuffer<DetailInstance> u_culledInstances : register(u0);
RWByteAddressBuffer                u_indirectArgs    : register(u1);

// Matches CPU dm_grass_instance_hash(x, z) for stable density-curve thinning
float GrassInstanceHash(float2 xz)
{
    int ix = int(floor(xz.x * 137.0f));
    int iz = int(floor(xz.y * 137.0f));
    uint h = (uint(ix) * 73856093u) ^ (uint(iz) * 19349663u);
    h ^= h >> 13u;
    h *= 0x85EBCA6Bu;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

// Deterministic spatial hash in [0, 1) for stable stochastic distance thinning
float HashWorldXZ(float2 xz)
{
    uint2 p = asuint(floor(xz * 8.0f));
    uint h = p.x * 1664525u + p.y * 1013904223u;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

// Entry 1: Initialize DrawIndexedInstancedIndirect args for each (var_id, object) bucket
[numthreads(64, 1, 1)]
void CSClearArgs(uint3 tid : SV_DispatchThreadID)
{
    uint b = tid.x;
    if (b >= vCounts.y)
        return;

    GrassBucketMeta meta = t_buckets[b];
    uint byteOff = b * 20u;
    u_indirectArgs.Store(byteOff + 0u,  meta.indexCount);
    u_indirectArgs.Store(byteOff + 4u,  0u); // InstanceCount (atomically incremented by CSCullGrass)
    u_indirectArgs.Store(byteOff + 8u,  meta.startIndex);
    u_indirectArgs.Store(byteOff + 12u, meta.baseVertex);
    u_indirectArgs.Store(byteOff + 16u, 0u); // StartInstanceLocation
}

// Binary search bucket owning global instance index
uint FindBucket(uint instIdx, uint bucketCount)
{
    uint lo = 0u;
    uint hi = bucketCount;
    [loop]
    while (lo + 1u < hi)
    {
        uint mid = (lo + hi) >> 1u;
        if (instIdx >= t_buckets[mid].srcBase)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

// Conservative previous-frame Hi-Z occlusion test (returns true if definitely occluded)
bool IsOccludedByPrevHiZ(float3 sphereCenter, float radius)
{
    if (vHiZParams.w < 0.5f)
        return false;

    float4 prevView = mul(float4(sphereCenter, 1.0f), mPrevView);
    float zNear = prevView.z - radius;
    float closestZ = zNear - 0.55f;
    // Never cull anything near or behind the previous-frame near plane
    if (closestZ <= 0.45f)
        return false;

    // Exact conservative NDC bounds of the view-space cube enclosing the bounding sphere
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

    // Conservative disocclusion rule: if footprint touches or leaves previous screen,
    // pass immediately so fast mouse turns never suffer 1-frame pop-in!
    if (uvMin.x < 0.002f || uvMin.y < 0.002f || uvMax.x > 0.998f || uvMax.y > 0.998f)
        return false;

    int2 fullDims = max(int2(vHiZParams.xy), int2(1, 1));
    int2 pixMin = clamp(int2(floor(uvMin * vHiZParams.xy)), int2(0, 0), fullDims - 1);
    int2 pixMax = clamp(int2(floor(uvMax * vHiZParams.xy)), int2(0, 0), fullDims - 1);

    float spanPx = float(max(pixMax.x - pixMin.x + 1, pixMax.y - pixMin.y + 1));
    int maxMip = int(vHiZParams.z);
    int mip = clamp(int(ceil(log2(max(spanPx, 1.0f)))), 0, maxMip);

    int2 mipDims = max(fullDims >> mip, int2(1, 1));
    int2 pMin = clamp(pixMin >> mip, int2(0, 0), mipDims - 1);
    int2 pMax = clamp(pixMax >> mip, int2(0, 0), mipDims - 1);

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

// Entry 2: Cull all packed grass instances in parallel and compact survivors
[numthreads(64, 1, 1)]
void CSCullGrass(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= vCounts.x || vCounts.w == 0u)
        return;

    DetailInstance inst = t_srcInstances[idx];

    // 1. Alpha & scale quick reject
    uint alphaU16 = inst.ach & 0xFFFFu;
    if (alphaU16 == 0u || inst.scale <= 0.001f)
        return;

    // 2. Distance / light fade cull + optional stochastic thinning in outer fade band
    float3 dCam = inst.pos.xyz - vCameraPos.xyz;
    float camDistSq = dot(dCam, dCam);
    float fadeScale = 1.0f;
    if (vFadeParams.x > 1.5f)
    {
        float2 dXZ = inst.pos.xz - vFadeParams.zw;
        fadeScale = saturate(1.0f - dot(dXZ, dXZ) * 0.005f);
    }
    else if (vFadeParams.x > 0.5f)
    {
        if (camDistSq > vFadeParams.y)
            fadeScale = saturate(1.0f - (camDistSq - vFadeParams.y) * 0.005f);
    }

    if (fadeScale <= 0.01f)
        return;

    float tuHash = HashWorldXZ(inst.pos.xz);
    if ((vCounts.z & 1u) != 0u && fadeScale < 0.99f)
    {
        // Stochastic distance thinning: drops outer-band tufts cleanly before VS/PS
        if (tuHash > saturate(fadeScale * 1.15f))
            return;
    }

    // 3. Per-tuft 6-plane frustum cull (conservative radius covering swaying tall grass)
    float radius = max(0.55f, inst.scale * 0.85f + 0.35f);
    float3 center = inst.pos.xyz + float3(0.0f, radius * 0.55f, 0.0f);

    [unroll]
    for (uint p = 0u; p < 6u; ++p)
    {
        float4 pl = vFrustumPlanes[p];
        if (dot(pl.xyz, center) + pl.w < -radius)
            return;
    }

    // 4. Conservative previous-frame Hi-Z occlusion cull (main view only)
    if (IsOccludedByPrevHiZ(center, radius))
        return;

    // 5. Find owning primary bucket and route to LOD0 or companion LOD1 bucket
    uint b = FindBucket(idx, vCounts.w);
    GrassBucketMeta meta = t_buckets[b];
    if (idx < meta.srcBase || idx >= (meta.srcBase + meta.srcCount))
        return;

    uint targetBucket = b;
    if (meta.lod1Bucket != 0xFFFFFFFFu)
    {
        bool useLod1 = ((vCounts.z & 2u) != 0u);
        if (!useLod1)
        {
            // +/-15% hash-dithered distance band avoids a visible LOD seam
            float thresh = meta.lod1DistSq * (0.85f + 0.30f * tuHash);
            useLod1 = (camDistSq > thresh);
        }
        if (useLod1)
            targetBucket = meta.lod1Bucket;
    }

    GrassBucketMeta dstMeta = meta;
    if (targetBucket != b)
        dstMeta = t_buckets[targetBucket];
    uint localSlot = 0u;
    u_indirectArgs.InterlockedAdd(targetBucket * 20u + 4u, 1u, localSlot);
    if (localSlot < dstMeta.srcCount)
    {
        u_culledInstances[dstMeta.dstBase + localSlot] = inst;
    }
    else
    {
        u_indirectArgs.InterlockedMin(targetBucket * 20u + 4u, dstMeta.srcCount);
    }
}

// Entry 3: GPU-resident 64-instance block culler (1 threadgroup = 1 resident 64-tuft block)
[numthreads(64, 1, 1)]
void CSCullGrassResident(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID)
{
    if (groupID.x >= vResidentParams.y || vResidentParams.x == 0u)
        return;

    GrassActiveBlock blk = t_activeBlocks[groupID.x];
    if (localID.x >= blk.count)
        return;

    uint poolIdx = blk.poolBlockId * 64u + localID.x;
    DetailInstance inst = t_poolInstances[poolIdx];
    uint packedMeta = t_poolMeta[poolIdx];

    uint objId     = packedMeta & 0x3FFFu;
    uint baseVisId = (packedMeta >> 14u) & 3u;
    uint itemIdx   = packedMeta >> 16u;
    if (objId >= vResidentParams.x)
        return;

    // 1. Dynamic distance scale, SSA discard, and probabilistic SSA fade
    float scale = (vResidentParams.z != 0u) ? inst.scale : (inst.scale * blk.alphaInv);
    if (scale <= 0.001f || blk.spawnAlpha <= 0.001f)
        return;

    float R = t_objRadii[objId];
    float Rq_drcp = (R * R / max(blk.slotDistSq, 1e-4f)) * blk.ssaScale;
    float ssa = (vResidentParams.z != 0u) ? scale : (scale * scale * Rq_drcp);
    if (ssa < vSsaParams.x)
        return;

    if (ssa < vSsaParams.z && vSsaParams.z > vSsaParams.x)
    {
        float survival = saturate((ssa - vSsaParams.x) / (vSsaParams.z - vSsaParams.x));
        uint bladeHash = blk.slotHash ^ (itemIdx * 0x9E3779B9u);
        float val = float(bladeHash) * (1.0f / 4294967296.0f);
        if (val > pow(max(survival, 1e-6f), max(vSsaParams.w, 1e-4f)))
            return;
    }

    // 2. Stable density-curve thinning
    if (blk.keepP < 1.0f && GrassInstanceHash(inst.pos.xz) > blk.keepP)
        return;

    // 3. Wave-to-still demotion + O(1) bucket lookup
    uint effVisId = (ssa > vSsaParams.y) ? baseVisId : 0u;
    uint b = t_bucketLookup[effVisId * vResidentParams.x + objId];
    if (b == 0xFFFFFFFFu || b >= vCounts.w)
        return;

    // 4. Distance / light fade cull + optional outer-band dither thinning
    float3 dCam = inst.pos.xyz - vCameraPos.xyz;
    float camDistSq = dot(dCam, dCam);
    float fadeScale = 1.0f;
    if (vFadeParams.x > 1.5f)
    {
        float2 dXZ = inst.pos.xz - vFadeParams.zw;
        fadeScale = saturate(1.0f - dot(dXZ, dXZ) * 0.005f);
    }
    else if (vFadeParams.x > 0.5f)
    {
        if (camDistSq > vFadeParams.y)
            fadeScale = saturate(1.0f - (camDistSq - vFadeParams.y) * 0.005f);
    }
    if (fadeScale <= 0.01f)
        return;

    float tuHash = HashWorldXZ(inst.pos.xz);
    if ((vCounts.z & 1u) != 0u && fadeScale < 0.99f)
    {
        if (tuHash > saturate(fadeScale * 1.15f))
            return;
    }

    // 5. Per-tuft 6-plane frustum cull
    float radius = max(0.55f, scale * 0.85f + 0.35f);
    float3 center = inst.pos.xyz + float3(0.0f, radius * 0.55f, 0.0f);

    [unroll]
    for (uint p = 0u; p < 6u; ++p)
    {
        float4 pl = vFrustumPlanes[p];
        if (dot(pl.xyz, center) + pl.w < -radius)
            return;
    }

    // 6. Conservative previous-frame Hi-Z occlusion cull (main view only)
    if (IsOccludedByPrevHiZ(center, radius))
        return;

    // 7. Route to LOD0 or companion LOD1 bucket and write dynamic scale + spawn alpha
    GrassBucketMeta meta = t_buckets[b];
    uint targetBucket = b;
    if (meta.lod1Bucket != 0xFFFFFFFFu)
    {
        bool useLod1 = ((vCounts.z & 2u) != 0u);
        if (!useLod1)
        {
            float thresh = meta.lod1DistSq * (0.85f + 0.30f * tuHash);
            useLod1 = (camDistSq > thresh);
        }
        if (useLod1)
            targetBucket = meta.lod1Bucket;
    }

    GrassBucketMeta dstMeta = meta;
    if (targetBucket != b)
        dstMeta = t_buckets[targetBucket];

    inst.scale = scale;
    uint alphaU16 = uint(saturate(blk.spawnAlpha) * 65535.0f + 0.5f);
    inst.ach = (inst.ach & 0xFFFF0000u) | (alphaU16 & 0xFFFFu);

    uint localSlot = 0u;
    u_indirectArgs.InterlockedAdd(targetBucket * 20u + 4u, 1u, localSlot);
    if (localSlot < dstMeta.srcCount)
    {
        u_culledInstances[dstMeta.dstBase + localSlot] = inst;
    }
    else
    {
        u_indirectArgs.InterlockedMin(targetBucket * 20u + 4u, dstMeta.srcCount);
    }
}
