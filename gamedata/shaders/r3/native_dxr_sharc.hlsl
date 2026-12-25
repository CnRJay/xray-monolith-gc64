// ============================================================================
// Native DX12 DXR 1.1 SHARC World-Space Radiance Hash Cache (SM 6.6 DXIL)
// ============================================================================
// Maintains a 262,144-entry camera-relative multi-LOD spatial hash table of
// world-space surface radiance for multi-bounce DXR Reflections & RTGI:
//   - CSUpdate:  Runs at 1/16th resolution (4x4 pixel tiles):
//                1) Injects live on-screen direct+indirect radiance from G-Buffer
//                2) Traces 1 bounce RayQuery per tile to populate off-screen cells
//                   with true bindless textured albedo + Sun + dynamic lights + prev SHARC
//   - CSResolve: Temporally blends newly accumulated cell radiance into the
//                persistent resolved buffer, decays stale cells, and clears accum.

#include "native_dxr_common.hlsli"

cbuffer DxrSharcRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_colSrvIdx;
    uint g_accumSrvIdx;
    uint g_mvSrvIdx;
    uint g_stbnSrvIdx;
    uint g_sharcHashUavIdx;
    uint g_sharcAccumUavIdx;
    uint g_sharcResolvedUavIdx;
    uint g_width;
    uint g_height;
    uint g_frameIndex;
    uint g_flags;         // bit0=stereoNormals, bit1=hemiSq (PBR accumulator)
    uint g_smpLinearWrapIdx;
    uint g_sharcResolvedSrvIdx; // CSUpdate: read-only previous resolved SHARC buffer for infinite-bounce feedback!
    uint g_pad1;
};

cbuffer DxrSharcPassCB : register(b1)
{
    row_major float4x4 mInvView;
    float4 vProjParams;
    float4 vScreenInv;    // 1/W, 1/H, tileW, tileH
};

cbuffer DxrSharcSceneCB : register(b2)
{
    DxrSceneCBData g_scene;
};

float4 SharcQueryPrevious(
    float3 worldPos,
    float3 worldN,
    RWStructuredBuffer<uint2> sharcHash,
    StructuredBuffer<float4> sharcResolved)
{
    uint lod = DxrSharcComputeLod(worldPos, g_scene.vCamPosPad.xyz);
    [unroll]
    for (uint passLod = 0u; passLod < 2u; ++passLod)
    {
        uint curLod = min(lod + passLod, 5u);
        uint keyLo, keyHi16, slotBase;
        DxrSharcBuildKey(worldPos, worldN, curLod, keyLo, keyHi16, slotBase);
        [unroll]
        for (uint probe = 0u; probe < 4u; ++probe)
        {
            uint idx = (slotBase + probe) & DXR_SHARC_MASK;
            uint2 entry = sharcHash[idx];
            if (entry.x == 0u)
                break;
            if (entry.x == keyLo && (entry.y & 0xFFFFu) == keyHi16)
            {
                float4 r = sharcResolved[idx];
                if (r.w > 0.05f)
                    return r;
            }
        }
    }
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

void SharcDeposit(
    float3 worldPos,
    float3 worldN,
    float3 radiance,
    uint frameIdx,
    RWStructuredBuffer<uint2> sharcHash,
    RWStructuredBuffer<uint4> sharcAccum)
{
    if (any(isnan(radiance)) || any(isinf(radiance)))
        return;
    radiance = clamp(radiance, 0.0f, 8.0f);

    uint lod = DxrSharcComputeLod(worldPos, g_scene.vCamPosPad.xyz);
    uint keyLo, keyHi16, slotBase;
    DxrSharcBuildKey(worldPos, worldN, lod, keyLo, keyHi16, slotBase);
    uint packedHi = keyHi16 | ((frameIdx & 0xFFFFu) << 16u);

    [unroll]
    for (uint probe = 0u; probe < 4u; ++probe)
    {
        uint idx = (slotBase + probe) & DXR_SHARC_MASK;
        uint prevLo = 0u;
        InterlockedCompareExchange(sharcHash[idx].x, 0u, keyLo, prevLo);

        if (prevLo == 0u || prevLo == keyLo)
        {
            // Claim or match the high 16-bit tag atomically (keyHi16 >= 1u guarantees
            // .y == 0u only while an initial claim is in flight, preventing duplicate slots).
            uint prevHi = 0u;
            InterlockedCompareExchange(sharcHash[idx].y, 0u, packedHi, prevHi);
            if (prevHi == 0u || (prevHi & 0xFFFFu) == keyHi16)
            {
                if (prevHi != 0u && prevHi != packedHi)
                {
                    uint ignored = 0u;
                    InterlockedCompareExchange(sharcHash[idx].y, prevHi, packedHi, ignored);
                }

                uint3 qRad = uint3(radiance * 512.0f + 0.5f);
                InterlockedAdd(sharcAccum[idx].x, qRad.x);
                InterlockedAdd(sharcAccum[idx].y, qRad.y);
                InterlockedAdd(sharcAccum[idx].z, qRad.z);
                InterlockedAdd(sharcAccum[idx].w, 1u);
                return;
            }
        }
    }
}

[numthreads(8, 8, 1)]
void CSUpdate(uint3 id : SV_DispatchThreadID)
{
    uint tileW = uint(vScreenInv.z);
    uint tileH = uint(vScreenInv.w);
    if (id.x >= tileW || id.y >= tileH)
        return;

    // Rotating 4x4 sub-pixel jitter visits every pixel in a tile over 16 frames
    uint jitterIdx = (g_frameIndex + (id.x * 7u) + (id.y * 13u)) & 15u;
    uint2 pix = id.xy * 4u + uint2(jitterIdx & 3u, jitterIdx >> 2u);
    if (pix.x >= g_width || pix.y >= g_height)
        return;

    Texture2D<float4> posTex   = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> mvTex    = ResourceDescriptorHeap[g_mvSrvIdx];

    float4 gpos = posTex.Load(int3(pix, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.02f || viewZ > 120.0f || isnan(viewZ) || isinf(viewZ))
        return;

    float mvz = mvTex.Load(int3(pix, 0)).b;
    if (DxrIsHudTag(mvz) || DxrIsSkinnedTag(mvz))
        return;

    Texture2D<float4> colTex   = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> accumTex = ResourceDescriptorHeap[g_accumSrvIdx];
    RWStructuredBuffer<uint2> sharcHash  = ResourceDescriptorHeap[g_sharcHashUavIdx];
    RWStructuredBuffer<uint4> sharcAccum = ResourceDescriptorHeap[g_sharcAccumUavIdx];

    float2 uv = (float2(pix) + 0.5f) * vScreenInv.xy;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, g_flags & 1u);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    // 1. Inject live on-screen direct surface radiance + sky/bounce sample from 1 hemisphere ray
    float3 accum = max(accumTex.Load(int3(pix, 0)).rgb, 0.0f);
    float3 albedo = pow(saturate(colTex.Load(int3(pix, 0)).rgb), 2.2f);
    bool isPbrAccum = ((g_flags & 3u) != 0u);
    float3 liveRad = isPbrAccum ? min(accum, float3(6.0f, 6.0f, 6.0f)) : min(albedo * accum, float3(6.0f, 6.0f, 6.0f));

    // 2. Trace 1 cosine-weighted world bounce ray to seed off-screen SHARC cells AND feed sky/multi-bounce back!
    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
    SamplerState smpLinearWrap = SamplerDescriptorHeap[g_smpLinearWrapIdx];
    StructuredBuffer<float4> sharcResolvedSrv = ResourceDescriptorHeap[g_sharcResolvedSrvIdx];

    float3 T, B;
    DxrBuildOrthonormalBasis(worldN, T, B);
    float4 rnd = stbnTex.Load(int4(id.x & 31u, id.y & 31u, g_frameIndex & 63u, 0));
    float phi = rnd.x * 6.2831853f;
    float cosTheta = sqrt(1.0f - rnd.y);
    float sinTheta = sqrt(rnd.y);
    float3 dir = normalize(T * (cos(phi) * sinTheta) + B * (sin(phi) * sinTheta) + worldN * cosTheta);

    RayDesc ray;
    ray.Origin    = worldPos + worldN * (0.06f + 0.002f * viewZ);
    ray.Direction = dir;
    ray.TMin      = 0.08f;
    ray.TMax      = 48.0f;

    bool hit = false;
    uint hitInst = 0u;
    uint hitPrim = 0u;
    float2 hitBary = float2(0.0f, 0.0f);
    float3x3 hitWorldToObj = float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
    float hitT = 0.0f;

    // Treat foliage cards as opaque on secondary diffuse bounce rays: avoids any-hit alpha testing
    // while preserving true canopy sky-blocking and green forest leaf bounce.
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        hit = true;
        hitInst = q.CommittedInstanceID();
        hitPrim = q.CommittedPrimitiveIndex();
        hitBary = q.CommittedTriangleBarycentrics();
        hitWorldToObj = (float3x3)q.CommittedWorldToObject3x4();
        hitT = q.CommittedRayT();
    }

    if (hit)
    {
        float3 hitWorld = ray.Origin + dir * hitT;
        float3 hitN;
        // Pure physical direct exitant radiance at hit point (shadowed sun + dynamic lights, ZERO fake sky!)
        float3 hitDirectRad = DxrEvaluateHitSurface(
            tlas, hitInst, hitPrim, hitBary, hitWorldToObj, hitWorld, dir, hitT,
            g_scene, smpLinearWrap, true, hitN);

        // Energy-conserving rendering equation: L_o(P) = L_direct(P) + albedo(P) * L_o(B)
        // where L_o(B) combines B's live direct radiance with its previous-frame multi-bounce SHARC cache.
        float4 prevHit = SharcQueryPrevious(hitWorld, hitN, sharcHash, sharcResolvedSrv);
        float3 prevHitRad = prevHit.rgb * saturate(prevHit.w * 2.5f);
        float3 hitExitant = max(hitDirectRad, prevHitRad);

        // Seed off-screen cell ONLY if cold or directly illuminated (never overwrite multi-bounce indirect cells
        // with a dark direct-only sample, and never inject fake sky into dark rooms!)
        float hitDirectLum = dot(hitDirectRad, float3(0.2126f, 0.7152f, 0.0722f));
        float prevHitLum   = dot(prevHitRad,   float3(0.2126f, 0.7152f, 0.0722f));
        if (prevHit.w < 0.05f || hitDirectLum > prevHitLum)
            SharcDeposit(hitWorld, hitN, hitExitant, g_frameIndex, sharcHash, sharcAccum);

        // Deposit physically energy-conserving bounce onto originating on-screen surface
        liveRad = clamp(liveRad + albedo * hitExitant, 0.0f, 8.0f);
    }
    else
    {
        // Ray escaped to open sky (outdoors or through a window!): deposit real live sky irradiance!
        float3 skyIrr = DxrSampleSkyDomeIrradiance(dir, g_scene);
        liveRad = clamp(liveRad + albedo * skyIrr, 0.0f, 8.0f);
    }

    SharcDeposit(worldPos, worldN, liveRad, g_frameIndex, sharcHash, sharcAccum);
}

[numthreads(64, 1, 1)]
void CSResolve(uint3 id : SV_DispatchThreadID)
{
    uint idx = id.x;
    if (idx >= DXR_SHARC_CAPACITY)
        return;

    RWStructuredBuffer<uint2>  sharcHash     = ResourceDescriptorHeap[g_sharcHashUavIdx];
    RWStructuredBuffer<uint4>  sharcAccum    = ResourceDescriptorHeap[g_sharcAccumUavIdx];
    RWStructuredBuffer<float4> sharcResolved = ResourceDescriptorHeap[g_sharcResolvedUavIdx];

    uint2 h = sharcHash[idx];
    if (h.x == 0u)
        return;

    uint4 acc = sharcAccum[idx];
    sharcAccum[idx] = uint4(0u, 0u, 0u, 0u);

    uint lastFrame = h.y >> 16u;
    uint age = (g_frameIndex - lastFrame) & 0xFFFFu;

    if (acc.w > 0u)
    {
        float3 sampleRad = float3(acc.xyz) / (512.0f * float(acc.w));
        float4 prev = sharcResolved[idx];
        float blend = (prev.w < 0.05f) ? 1.0f : 0.24f;
        float3 nextRad = lerp(prev.rgb, sampleRad, blend);
        float nextW = min(prev.w + 0.25f, 1.0f);
        sharcResolved[idx] = float4(clamp(nextRad, 0.0f, 8.0f), nextW);
    }
    else if (age > 360u)
    {
        // Evict stale cells after ~3-4 seconds so looking up/down in an interior never loses room cache
        sharcHash[idx] = uint2(0u, 0u);
        sharcResolved[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

[numthreads(64, 1, 1)]
void CSClear(uint3 id : SV_DispatchThreadID)
{
    uint idx = id.x;
    if (idx >= DXR_SHARC_CAPACITY)
        return;

    RWStructuredBuffer<uint2>  sharcHash     = ResourceDescriptorHeap[g_sharcHashUavIdx];
    RWStructuredBuffer<uint4>  sharcAccum    = ResourceDescriptorHeap[g_sharcAccumUavIdx];
    RWStructuredBuffer<float4> sharcResolved = ResourceDescriptorHeap[g_sharcResolvedUavIdx];

    sharcHash[idx]     = uint2(0u, 0u);
    sharcAccum[idx]    = uint4(0u, 0u, 0u, 0u);
    sharcResolved[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
}
