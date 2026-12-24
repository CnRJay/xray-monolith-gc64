// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery Soft Sun Shadows + SVGF (SM 6.6 DXIL)
// ============================================================================
// Features:
//  - Exact Atmos 2.69 / SSS 24 stereographic & spherical G-Buffer normal decode
//  - STBN blue-noise soft solar disc penumbra with contact-hardening hit distance
//  - Motion-vector temporal accumulation + depth/normal disocclusion rejection
//  - Edge-stopping contact-hardening bilateral À-Trous spatial filter
//  - Automatic low-blur mode when NVIDIA DLSS Ray Reconstruction is active

#include "native_dxr_common.hlsli"

cbuffer DxrRootIndices : register(b0)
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
    uint g_histSrvIdx;      // Previous temporal shadow history (R16G16B16A16F: vis, viewZ, hitDist, age)
    uint g_smpLinearIdx;    // Linear clamp sampler index
    uint g_flags;           // bit0=stereoNormals, bit1=historyValid, bit2=dlssRR, bit3=step2
    uint g_quality;         // 0=Perf, 1=High, 2=Ultra
    uint g_contactSrvIdx;   // Optional Hi-Z Contact Shadow SRV (DXR_INVALID_SRV if unused; grounds grass & HUD)
    uint g_pad1;
};

cbuffer DxrShadowPassCB : register(b1)
{
    row_major float4x4 mInvView;
    row_major float4x4 mPrevViewProj;
    float4 vProjParams;     // P00, P11, P20, P21
    float4 vSunDirWorld;    // xyz = direction TOWARD sun (normalized), w = penumbraTanRadius
    float4 vParams;         // x = maxRayDist, y = shadowStrength, z = invW, w = invH
};

cbuffer DxrShadowSceneCB : register(b2)
{
    DxrSceneCBData g_scene;
};

// Output of CSMain (R16G16B16A16F):
//   r = raw visibility [1-strength .. 1]
//   g = linear viewZ (0 for sky/HUD)
//   b = normalized occluder distance (0 = tight contact, 1 = far penumbra)
//   a = valid flag (1 = traced, 0 = sky/backfacing)
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > vParams.x || isnan(viewZ) || isinf(viewZ))
    {
        outTex[id.xy] = float4(1.0f, 0.0f, 1.0f, 0.0f);
        return;
    }

    float4 mv = float4(0.0f, 0.0f, 0.0f, 0.0f);
    bool isHud = false;
    if (g_hasMv != 0u)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
        mv = mvTex.Load(int3(id.xy, 0));
        isHud = DxrIsHudTag(mv.b);
    }

    const uint isStereo = g_flags & 1u;
    float2 uv = (float2(id.xy) + 0.5f) * vParams.zw;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, isStereo);

    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float3 toSun = normalize(vSunDirWorld.xyz);
    if (!isHud && dot(worldN, toSun) <= 0.015f)
    {
        outTex[id.xy] = float4(1.0f, viewZ, 0.0f, 0.0f);
        return;
    }

    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];

    float3 t, b;
    DxrBuildOrthonormalBasis(toSun, t, b);

    float3 originBase;
    if (isHud)
    {
        // Trace HUD sun shadows from camera world position so weapons smoothly darken under roofs/trees
        float3 camPos = mInvView[3].xyz;
        float3 camFwd = normalize(mInvView[2].xyz);
        originBase = camPos + camFwd * 0.16f + worldN * 0.08f;
    }
    else
    {
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float nDotL = saturate(dot(worldN, toSun));
        float bias = (0.045f + 0.0022f * viewZ) * (1.0f + (1.0f - nDotL) * 1.5f);
        originBase = worldPos + worldN * bias;
    }

    SamplerState smpLinearWrap = SamplerDescriptorHeap[asuint(g_scene.vCamPosPad.w)];
    float maxTraceT = min(220.0f, vParams.x);

    // Ray 0 (always traced)
    float visSum = 0.0f;
    float hitDistSum = 0.0f;
    float hitCount = 0.0f;
    uint tracedSpp = 1u;

    bool occ0 = false;
    {
        float2 xi = stbnTex.Load(int4(id.x & 31u, id.y & 31u, g_frameIndex & 63u, 0)).xy;
        float angle = xi.x * 6.2831853f;
        float r = sqrt(xi.y) * vSunDirWorld.w;
        float sA, cA;
        sincos(angle, sA, cA);
        float3 rayDir = normalize(toSun + (t * cA + b * sA) * r);

        float hitT;
        occ0 = DxrTraceShadowOccluded(
            tlas, originBase + rayDir * 0.02f, rayDir, 0.01f, maxTraceT, DXR_LIGHT_RAY_FLAGS,
            g_scene, smpLinearWrap, hitT);

        if (occ0)
        {
            visSum += (1.0f - vParams.y);
            hitDistSum += hitT;
            hitCount += 1.0f;
        }
        else
        {
            visSum += 1.0f;
        }
    }

    // Wave-coherent penumbra-adaptive Ray 1 (Ultra):
    // Full 2 SPP on every shadow boundary, foliage edge, and penumbra tile;
    // uniformly sunlit or deep-umbra 8x4 waves skip Ray 1 with zero warp divergence!
    bool waveHasEdge = (g_quality >= 2u) && WaveActiveAnyTrue(!isHud && occ0) && WaveActiveAnyTrue(!isHud && !occ0);
    if (!isHud && waveHasEdge)
    {
        tracedSpp = 2u;
        float2 xi = stbnTex.Load(int4((id.x + 13u) & 31u, (id.y + 23u) & 31u, (g_frameIndex + 17u) & 63u, 0)).xy;
        float angle = xi.x * 6.2831853f;
        float r = sqrt(xi.y) * vSunDirWorld.w;
        float sA, cA;
        sincos(angle, sA, cA);
        float3 rayDir = normalize(toSun + (t * cA + b * sA) * r);

        float hitT;
        bool occ1 = DxrTraceShadowOccluded(
            tlas, originBase + rayDir * 0.02f, rayDir, 0.01f, maxTraceT, DXR_LIGHT_RAY_FLAGS,
            g_scene, smpLinearWrap, hitT);

        if (occ1)
        {
            visSum += (1.0f - vParams.y);
            hitDistSum += hitT;
            hitCount += 1.0f;
        }
        else
        {
            visSum += 1.0f;
        }
    }

    float vis = visSum / float(tracedSpp);
    float normHitDist = (hitCount > 0.0f) ? saturate((hitDistSum / hitCount) / 14.0f) : 0.35f;
    outTex[id.xy] = float4(vis, viewZ, normHitDist, 1.0f);
}

// ----------------------------------------------------------------------------
// Pass 2: Temporal SVGF Reprojection + Neighborhood Variance Clamping
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSTemporal(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 cur = rawTex.Load(int3(id.xy, 0));
    float centerZ = cur.g;
    if (centerZ <= 0.005f || cur.a < 0.5f)
    {
        outTex[id.xy] = float4(1.0f, centerZ, 0.0f, 0.0f);
        return;
    }

    const bool histValid = ((g_flags & 2u) != 0u);
    const bool dlssRR = ((g_flags & 4u) != 0u);
    if (!histValid)
    {
        outTex[id.xy] = float4(cur.r, centerZ, cur.b, 1.0f);
        return;
    }

    float2 mvXY = float2(0.0f, 0.0f);
    bool isSkinned = false;
    bool isHud = false;
    if (g_hasMv != 0u)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
        float4 mv = mvTex.Load(int3(id.xy, 0));
        mvXY = mv.xy;
        isSkinned = DxrIsSkinnedTag(mv.b);
        isHud = DxrIsHudTag(mv.b);
    }

    if (isHud)
    {
        outTex[id.xy] = float4(cur.r, centerZ, cur.b, 1.0f);
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) * vParams.zw;
    float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;

    float2 prevUv;
    float prevExpectedZ;
    if (!DxrComputePrevUV(uv, mvXY, worldPos, mPrevViewProj, prevUv, prevExpectedZ))
    {
        outTex[id.xy] = float4(cur.r, centerZ, cur.b, 1.0f);
        return;
    }

    Texture2D<float4> histTex = ResourceDescriptorHeap[g_histSrvIdx];
    SamplerState smpLinear = SamplerDescriptorHeap[g_smpLinearIdx];

    // Check 2x2 depth consistency in history buffer with single GatherGreen op
    float4 hd = histTex.GatherGreen(smpLinear, prevUv);
    float minHZ = min(min(hd.x, hd.y), min(hd.z, hd.w));
    float maxHZ = max(max(hd.x, hd.y), max(hd.z, hd.w));
    float zTol = max(0.08f, prevExpectedZ * (isSkinned ? 0.060f : 0.045f));
    if (minHZ <= 0.005f || abs(minHZ - prevExpectedZ) > zTol || abs(maxHZ - prevExpectedZ) > zTol)
    {
        outTex[id.xy] = float4(cur.r, centerZ, cur.b, 1.0f);
        return;
    }

    // Compute 3x3 local mean & variance for responsive clamping (unconditional to avoid 8x4 tile-seam popping)
    float m1 = 0.0f, m2 = 0.0f, wN = 0.0f;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2 q = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), int2(int(g_width) - 1, int(g_height) - 1));
            float4 s = rawTex.Load(int3(q, 0));
            if (s.g > 0.005f && abs(s.g - centerZ) < max(0.08f, centerZ * 0.035f))
            {
                m1 += s.r;
                m2 += s.r * s.r;
                wN += 1.0f;
            }
        }
    }
    float mean = (wN > 0.5f) ? (m1 / wN) : cur.r;
    float stdDev = sqrt(max((wN > 0.5f ? (m2 / wN) : cur.r * cur.r) - mean * mean, 0.0f));
    float sigmaScale = isSkinned ? 1.35f : 1.75f;
    float clampPad   = isSkinned ? 0.06f : 0.08f;
    float clampMin = saturate(mean - sigmaScale * stdDev - clampPad);
    float clampMax = saturate(mean + sigmaScale * stdDev + clampPad);

    float4 hist = histTex.SampleLevel(smpLinear, prevUv, 0.0f);
    float histVis = clamp(hist.r, clampMin, clampMax);
    float maxBlend = dlssRR ? 0.55f : (isSkinned ? 0.72f : 0.90f);
    float age = min(hist.a + 1.0f, 16.0f);
    float blend = min(maxBlend, (age - 1.0f) / max(age, 1.0f));

    float outVis = lerp(cur.r, histVis, blend);
    float outDist = lerp(cur.b, hist.b, blend * 0.6f);
    outTex[id.xy] = float4(outVis, centerZ, outDist, age);
}

// ----------------------------------------------------------------------------
// Pass 3: Contact-Hardening Depth+Normal Edge-Stopping Spatial Filter -> R8
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float centerZ = gpos.z;
    float4 centerVal = rawTex.Load(int3(id.xy, 0));
    if (centerZ <= 0.005f || centerZ > vParams.x || centerVal.g <= 0.005f)
    {
        outTex[id.xy] = 1.0f;
        return;
    }

    const uint isStereo = g_flags & 1u;
    const bool dlssRR = ((g_flags & 4u) != 0u);
    float outVis = saturate(centerVal.r);

    if (!dlssRR)
    {
        float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
        float zTol = max(0.05f, centerZ * 0.022f);
        float invZTolSq = 1.0f / (zTol * zTol);
        int2 maxCoord = int2(int(g_width) - 1, int(g_height) - 1);

        float sum = centerVal.r * 4.0f;
        float wSum = 4.0f;

        // Dense 3x3 stride-1 core (zero checkerboard holes, razor-sharp contact shadows)
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                int2 p = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), maxCoord);
                float4 np = posTex.Load(int3(p, 0));
                if (np.z <= 0.005f)
                    continue;
                float dz = np.z - centerZ;
                float wZ = exp(-(dz * dz) * invZTolSq);
                float3 sN = DxrUnpackViewNormal(np.xy, isStereo);
                float wN = pow(saturate(dot(centerN, sN)), 8.0f);
                float wK = (dx == 0 || dy == 0) ? 2.0f : 1.0f;
                float w = wZ * wN * wK;
                sum += rawTex.Load(int3(p, 0)).r * w;
                wSum += w;
            }
        }

        // Contact-hardening wide ring: add 4 cardinal +/-2px taps for soft penumbras or freshly disoccluded pixels
        if (g_quality >= 1u && (centerVal.b > 0.22f || centerVal.a < 4.5f))
        {
            static const int2 kOuter[4] = { int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2) };
            float outerW = (centerVal.a < 4.5f) ? 1.5f : saturate((centerVal.b - 0.18f) * 3.0f);
            [unroll]
            for (uint oi = 0u; oi < 4u; ++oi)
            {
                int2 p = clamp(int2(id.xy) + kOuter[oi], int2(0, 0), maxCoord);
                float4 np = posTex.Load(int3(p, 0));
                if (np.z <= 0.005f)
                    continue;
                float dz = np.z - centerZ;
                float wZ = exp(-(dz * dz) * invZTolSq);
                float3 sN = DxrUnpackViewNormal(np.xy, isStereo);
                float wN = pow(saturate(dot(centerN, sN)), 8.0f);
                float w = wZ * wN * outerW;
                sum += rawTex.Load(int3(p, 0)).r * w;
                wSum += w;
            }
        }
        outVis = saturate(sum / max(wSum, 1e-4f));
    }

    // Grass blades and HUD weapons stay out of the TLAS: merge Hi-Z contact shadows strictly on flora & HUD
    // so world geometry stays 100% pure hardware RT while grass & guns keep razor-sharp micro-shadows!
    if (g_contactSrvIdx != DXR_INVALID_SRV)
    {
        float mvz = 0.0f;
        if (g_hasMv != 0u)
        {
            Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
            mvz = mvTex.Load(int3(id.xy, 0)).b;
        }
        float mtl = DxrUnpackMtl(gpos.w);
        bool isFloraOrHud = DxrIsHudTag(mvz) || DxrIsFloraMtl(mtl) || DxrIsFloraTag(mvz);
        if (isFloraOrHud)
        {
            Texture2D<float4> contactTex = ResourceDescriptorHeap[g_contactSrvIdx];
            float cVis = saturate(contactTex.Load(int3(id.xy, 0)).r);
            outVis = min(outVis, cVis);
        }
    }

    outTex[id.xy] = outVis;
}
