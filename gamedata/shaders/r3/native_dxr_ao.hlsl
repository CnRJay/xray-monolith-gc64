// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery Ambient Occlusion + SVGF (SM 6.6 DXIL)
// ============================================================================
// Features:
//  - Exact Atmos 2.69 / SSS 24 stereographic & spherical G-Buffer normal decode
//  - Cosine-weighted STBN-jittered hemisphere RayQuery trace (2 or 3 spp)
//  - True Bent Normal reconstruction + signed depth packing for disocclusion rejection
//  - Motion-vector temporal stabilization + depth/normal bilateral spatial filter

#include "native_dxr_common.hlsli"

cbuffer DxrAoRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_mvSrvIdx;
    uint g_stbnSrvIdx;
    uint g_inRawSrvIdx;
    uint g_outUavIdx;
    uint g_width;
    uint g_height;
    uint g_frameIndex;
    uint g_hasMv;
    uint g_histSrvIdx;
    uint g_smpLinearIdx;
    uint g_flags;       // bit0=stereoNormals, bit1=historyValid, bit2=dlssRR
    uint g_quality;     // 0=Perf (2spp), 1=High (2spp), 2=Ultra (3spp)
    uint g_pad0;
    uint g_pad1;
};

cbuffer DxrAoPassCB : register(b1)
{
    row_major float4x4 mInvView;
    row_major float4x4 mView;
    row_major float4x4 mPrevViewProj;
    float4 vProjParams;     // P00, P11, P20, P21
    float4 vAoParams;       // x = radius (m), y = intensity, z = maxDist (m), w = minOcc
    float4 vScreenInv;      // x = invW, y = invH, z = 0, w = 0
};

cbuffer DxrAoSceneCB : register(b2)
{
    DxrSceneCBData g_scene;
};

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4>  posTex = ResourceDescriptorHeap[g_posSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > vAoParams.z || isnan(viewZ) || isinf(viewZ))
    {
        outTex[id.xy] = float4(0.0f, 0.5f, 1.0f, 1.0f);
        return;
    }

    if (g_hasMv != 0u)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
        if (DxrIsHudTag(mvTex.Load(int3(id.xy, 0)).b))
        {
            outTex[id.xy] = float4(-viewZ, 0.5f, 1.0f, 1.0f);
            return;
        }
    }

    const uint isStereo = g_flags & 1u;
    float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float3 t, b;
    DxrBuildOrthonormalBasis(worldN, t, b);

    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];

    float bias = 0.035f + 0.0018f * viewZ;
    float3 origin = worldPos + worldN * bias;
    float radius = vAoParams.x;
    float invRadius = 1.0f / max(radius, 0.01f);

    float occSum = 0.0f;
    float3 bentWorld = worldN * 0.15f;
    uint tracedSpp = 1u;

    // Pure hardware RT Core closest-hit traversal (culls thin non-opaque foliage cards so AO stays
    // crisp without solid card-quad halos and skips expensive per-leaf alpha-test loops!)
    // Ray 0 (always traced)
    bool hit0 = false;
    {
        float4 rnd = stbnTex.Load(int4(id.x & 31u, id.y & 31u, g_frameIndex & 63u, 0));
        float phi = rnd.x * 6.2831853f;
        float cosTheta = sqrt(1.0f - rnd.y);
        float sinTheta = sqrt(rnd.y);
        float sPhi, cPhi;
        sincos(phi, sPhi, cPhi);
        float3 dir = normalize(t * (cPhi * sinTheta) + b * (sPhi * sinTheta) + worldN * cosTheta);

        RayDesc ray;
        ray.Origin    = origin;
        ray.Direction = dir;
        ray.TMin      = 0.02f;
        ray.TMax      = radius;

        RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
        q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
        q.Proceed();
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            hit0 = true;
            float atten = 1.0f - saturate(q.CommittedRayT() * invRadius);
            occSum += atten * atten;
            bentWorld += dir * (1.0f - atten);
        }
        else
        {
            bentWorld += dir;
        }
    }

    // Wave-coherent adaptive Ray 1 (High/Ultra): open unoccluded waves skip Ray 1 with zero divergence!
    bool hit1 = false;
    bool waveHasOcc0 = (g_quality >= 1u) && WaveActiveAnyTrue(hit0);
    if (waveHasOcc0)
    {
        tracedSpp = 2u;
        float4 rnd = stbnTex.Load(int4((id.x + 17u) & 31u, (id.y + 11u) & 31u, (g_frameIndex + 29u) & 63u, 0));
        float phi = rnd.x * 6.2831853f;
        float cosTheta = sqrt(1.0f - rnd.y);
        float sinTheta = sqrt(rnd.y);
        float sPhi, cPhi;
        sincos(phi, sPhi, cPhi);
        float3 dir = normalize(t * (cPhi * sinTheta) + b * (sPhi * sinTheta) + worldN * cosTheta);

        RayDesc ray;
        ray.Origin    = origin;
        ray.Direction = dir;
        ray.TMin      = 0.02f;
        ray.TMax      = radius;

        RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
        q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
        q.Proceed();
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            hit1 = true;
            float atten = 1.0f - saturate(q.CommittedRayT() * invRadius);
            occSum += atten * atten;
            bentWorld += dir * (1.0f - atten);
        }
        else
        {
            bentWorld += dir;
        }
    }

    // Wave-coherent adaptive Ray 2 (Ultra): full 3 SPP on near/mid-field occluded waves (<30m)
    if (g_quality >= 2u && waveHasOcc0 && WaveActiveAnyTrue((hit0 || hit1) && viewZ < 30.0f))
    {
        tracedSpp = 3u;
        float4 rnd = stbnTex.Load(int4((id.x + 34u) & 31u, (id.y + 22u) & 31u, (g_frameIndex + 58u) & 63u, 0));
        float phi = rnd.x * 6.2831853f;
        float cosTheta = sqrt(1.0f - rnd.y);
        float sinTheta = sqrt(rnd.y);
        float sPhi, cPhi;
        sincos(phi, sPhi, cPhi);
        float3 dir = normalize(t * (cPhi * sinTheta) + b * (sPhi * sinTheta) + worldN * cosTheta);

        RayDesc ray;
        ray.Origin    = origin;
        ray.Direction = dir;
        ray.TMin      = 0.02f;
        ray.TMax      = radius;

        RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
        q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
        q.Proceed();
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            float atten = 1.0f - saturate(q.CommittedRayT() * invRadius);
            occSum += atten * atten;
            bentWorld += dir * (1.0f - atten);
        }
        else
        {
            bentWorld += dir;
        }
    }

    float ao = saturate(1.0f - (occSum / float(tracedSpp)) * vAoParams.y);
    ao = max(ao, vAoParams.w);
    float3 bentView = normalize(mul(float4(normalize(bentWorld), 0.0f), mView).xyz);
    // .r = linear viewZ (for temporal depth rejection), .gb = bent normal xy, .a = AO visibility
    outTex[id.xy] = float4(viewZ, bentView.x * 0.5f + 0.5f, bentView.y * 0.5f + 0.5f, ao);
}

[numthreads(8, 8, 1)]
void CSDenoiseAO(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4>  posTex = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4>  rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float centerZ = gpos.z;
    float4 centerVal = rawTex.Load(int3(id.xy, 0));
    if (centerZ <= 0.005f || centerZ > vAoParams.z || centerVal.r <= 0.005f)
    {
        outTex[id.xy] = float4(centerVal.r, 0.5f, 1.0f, 1.0f);
        return;
    }

    const uint isStereo = g_flags & 1u;
    const bool histValid = ((g_flags & 2u) != 0u);
    const bool dlssRR = ((g_flags & 4u) != 0u);

    float spatialAo = centerVal.a;
    float2 spatialBent = centerVal.gb;
    float minAo = centerVal.a;
    float maxAo = centerVal.a;

    // Open unoccluded waves skip the 9-tap bilateral spatial filter with zero divergence
    if (!WaveActiveAllTrue(centerVal.a >= 0.995f))
    {
        float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
        float zTol = max(0.05f, centerZ * 0.025f);
        float invZTolSq = 1.0f / (zTol * zTol);
        float sumAo = centerVal.a * 4.0f;
        float2 sumBent = centerVal.gb * 4.0f;
        float wSum = 4.0f;

        int stride = dlssRR ? 1 : ((g_quality >= 1u) ? 2 : 1);
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                int2 p = clamp(int2(id.xy) + int2(dx, dy) * stride, int2(0, 0), int2(int(g_width) - 1, int(g_height) - 1));
                float4 np = posTex.Load(int3(p, 0));
                if (np.z <= 0.005f)
                    continue;
                float dz = np.z - centerZ;
                float wZ = exp(-(dz * dz) * invZTolSq);
                float3 sN = DxrUnpackViewNormal(np.xy, isStereo);
                float wN = pow(saturate(dot(centerN, sN)), 6.0f);
                float wK = (dx == 0 || dy == 0) ? 2.0f : 1.0f;
                float w = wZ * wN * wK;
                float4 sv = rawTex.Load(int3(p, 0));
                if (sv.r > 0.005f)
                {
                    sumAo += sv.a * w;
                    sumBent += sv.gb * w;
                    wSum += w;
                    if (wZ > 0.4f)
                    {
                        minAo = min(minAo, sv.a);
                        maxAo = max(maxAo, sv.a);
                    }
                }
            }
        }

        spatialAo = saturate(sumAo / max(wSum, 1e-4f));
        spatialBent = sumBent / max(wSum, 1e-4f);
    }

    if (histValid)
    {
        float2 mvXY = float2(0.0f, 0.0f);
        bool isSkinned = false;
        if (g_hasMv != 0u)
        {
            Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
            float4 mv = mvTex.Load(int3(id.xy, 0));
            mvXY = mv.xy;
            isSkinned = DxrIsSkinnedTag(mv.b);
        }

        if (!isSkinned)
        {
            float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
            float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
            float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
            float2 prevUv;
            float prevExpectedZ;
            if (DxrComputePrevUV(uv, mvXY, worldPos, mPrevViewProj, prevUv, prevExpectedZ))
            {
                Texture2D<float4> histTex = ResourceDescriptorHeap[g_histSrvIdx];
                SamplerState smpLinear = SamplerDescriptorHeap[g_smpLinearIdx];

                float4 hd = histTex.GatherRed(smpLinear, prevUv);
                float minHZ = min(min(hd.x, hd.y), min(hd.z, hd.w));
                float maxHZ = max(max(hd.x, hd.y), max(hd.z, hd.w));
                float hTol = max(0.08f, prevExpectedZ * 0.045f);
                if (minHZ > 0.005f && abs(minHZ - prevExpectedZ) <= hTol && abs(maxHZ - prevExpectedZ) <= hTol)
                {
                    float4 hist = histTex.SampleLevel(smpLinear, prevUv, 0.0f);
                    float clampedAo = clamp(hist.a, max(minAo - 0.08f, 0.0f), min(maxAo + 0.08f, 1.0f));
                    float blend = dlssRR ? 0.50f : 0.72f;
                    spatialAo = lerp(spatialAo, clampedAo, blend);
                    spatialBent = lerp(spatialBent, hist.gb, blend);
                }
            }
        }
    }

    outTex[id.xy] = float4(centerZ, spatialBent.x, spatialBent.y, spatialAo);
}
