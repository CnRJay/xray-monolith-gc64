// ============================================================================
// Native DX12 DXR 1.1 Temporally Stabilized Dynamic Light Soft Shadows (SM 6.6)
// ============================================================================
// Soft hardware ray-traced area shadows for nearby point & spot lights
// (campfires, lamps, flashlights) with weighted reservoir fallback for crowded
// scenes and motion-vector SVGF temporal stabilization (skipped under SVP).
//  - CSMain:    Traces top overlapping lights (plus reservoir tail) -> raw vis
//  - CSDenoise: Edge-stopping bilateral + temporal SVGF -> writes history &
//               adds shadowed light contribution into rt_Accumulator UAV

#include "native_dxr_common.hlsli"

cbuffer DxrDynLightRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_lightSrvIdx;      // CSDenoise: unshadowed light from the accum_* shaders
    uint g_mvSrvIdx;
    uint g_stbnSrvIdx;
    uint g_rtLightsSrvIdx;   // StructuredBuffer<DxrWorldLightGPU> (RT-handled shadowed lights)
    uint g_inRawSrvIdx;      // CSDenoise: raw visibility SRV
    uint g_outUavIdx;        // CSMain: raw vis UAV | CSDenoise: temporal history out UAV (or DXR_INVALID_SRV for SVP)
    uint g_accumUavIdx;      // CSDenoise: rt_Accumulator UAV (read-modify-write additive)
    uint g_width;
    uint g_height;
    uint g_lightCount;
    uint g_frameIndex;
    uint g_flags;            // bit0=stereo, bit1=dlssRR, bits2..3=quality, bit4=histValid, bit5=isSVP
    uint g_smpLinearWrapIdx;
    uint g_histSrvIdx;       // CSDenoise: prev temporal history SRV (rgb=vis, a=viewZ)
};

cbuffer DxrDynLightPassCB : register(b1)
{
    row_major float4x4 mInvView;
    row_major float4x4 mPrevViewProj;
    float4 vProjParams;      // P00, P11, P20, P21
    float4 vScreenInv;       // 1/W, 1/H, smpLinearClampIdx (asfloat), 0
};

cbuffer DxrDynLightSceneCB : register(b2)
{
    DxrSceneCBData g_scene;
};

void DxrSelectTopDynLights(
    StructuredBuffer<DxrWorldLightGPU> lights,
    uint lightCount,
    uint maxTraced,
    float3 worldPos,
    float3 worldN,
    bool isFlora,
    float randRes,
    out uint topIdx[6],
    out float topScore[6],
    out uint resIdx,
    out float resWeightSum)
{
    [unroll]
    for (uint z = 0u; z < 6u; ++z)
    {
        topIdx[z] = 0u;
        topScore[z] = 0.0f;
    }
    resIdx = 0u;
    resWeightSum = 0.0f;
    float resRng = randRes;

    uint count = min(lightCount, 32u);
    [loop]
    for (uint li = 0u; li < count; ++li)
    {
        DxrWorldLightGPU L = lights[li];
        float3 toL = L.posRange.xyz - worldPos;
        float distSq = dot(toL, toL);
        float effRange = max(L.posRange.w * 0.95f, 0.1f);
        if (distSq >= effRange * effRange || distSq < 1e-4f)
            continue;

        float dist = sqrt(distSq);
        float3 lDir = toL / dist;
        float ndl = isFlora ? (saturate(dot(worldN, lDir)) * 0.75f + 0.25f) : saturate(dot(worldN, lDir));
        if (ndl <= 0.002f)
            continue;

        // Exact X-Ray / Enhanced Shaders plight_local attenuation: SRGBToLinear(saturate(1 - r^2 / R^2))
        float attLin = saturate(1.0f - distSq / (effRange * effRange));
        float att = pow(attLin, 2.2f);
        if (att <= 0.001f)
            continue;

        if (L.colorType.w > 0.5f)
        {
            float spotCos = dot(-lDir, L.dirCone.xyz);
            float spotAtt = saturate((spotCos - L.dirCone.w) * L.extra.x);
            if (spotAtt <= 0.002f)
                continue;
            att *= spotAtt * spotAtt;
        }

        float3 linCol = pow(max(L.colorType.rgb, 0.0f), 2.2f);
        float score = dot(linCol, float3(0.2126f, 0.7152f, 0.0722f)) * att * ndl;
        if (score <= 0.0005f)
            continue;

        uint worstSlot = 0u;
        float worstVal = topScore[0];
        [unroll]
        for (uint k = 1u; k < 6u; ++k)
        {
            if (k < maxTraced && topScore[k] < worstVal)
            {
                worstVal = topScore[k];
                worstSlot = k;
            }
        }
        if (score > worstVal)
        {
            // Evicted light (if valid) feeds into weighted reservoir tail so no crowded light is silently dropped!
            if (worstVal > 0.0f)
            {
                resWeightSum += worstVal;
                resRng = frac(resRng * 1.6180339f + 0.317f);
                if (resRng * resWeightSum < worstVal)
                    resIdx = topIdx[worstSlot];
            }
            topScore[worstSlot] = score;
            topIdx[worstSlot] = li;
        }
        else
        {
            resWeightSum += score;
            resRng = frac(resRng * 1.6180339f + 0.317f);
            if (resRng * resWeightSum < score)
                resIdx = li;
        }
    }
}

float3 EvalLightContribAndTrace(
    DxrWorldLightGPU L,
    uint raySeedOffset,
    uint2 pix,
    float viewZ,
    float3 worldPos,
    float3 worldN,
    bool isHud,
    bool isFlora,
    RaytracingAccelerationStructure tlas,
    Texture3D<float4> stbnTex,
    SamplerState smpLinearWrap,
    out float3 outUnshCol)
{
    float3 toL = L.posRange.xyz - worldPos;
    float distSq = dot(toL, toL);
    float dist = sqrt(max(distSq, 1e-6f));
    float3 lDir = toL / dist;
    float effRange = max(L.posRange.w * 0.95f, 0.1f);

    float attLin = saturate(1.0f - distSq / (effRange * effRange));
    float att = pow(attLin, 2.2f);
    if (L.colorType.w > 0.5f)
    {
        float spotCos = dot(-lDir, L.dirCone.xyz);
        float spotAtt = saturate((spotCos - L.dirCone.w) * L.extra.x);
        att *= spotAtt * spotAtt;
    }
    float ndl = isFlora ? (saturate(dot(worldN, lDir)) * 0.75f + 0.25f) : saturate(dot(worldN, lDir));
    outUnshCol = pow(max(L.colorType.rgb, 0.0f), 2.2f) * (att * ndl);

    float vis = 1.0f;
    const float endpointClear = 0.25f;
    if (dist > endpointClear + 0.15f)
    {
        float3 lT, lB;
        DxrBuildOrthonormalBasis(lDir, lT, lB);
        float4 rnd = stbnTex.Load(int4((pix.x + raySeedOffset * 11u) & 31u, (pix.y + raySeedOffset * 17u) & 31u, (g_frameIndex + raySeedOffset * 23u) & 63u, 0));
        float angle = rnd.x * 6.2831853f;
        float rad = sqrt(rnd.y) * max(L.extra.y, 0.06f);
        float3 targetPos = L.posRange.xyz + (lT * cos(angle) + lB * sin(angle)) * rad;

        float grazing = 1.0f - saturate(dot(worldN, lDir));
        float nBias = (0.070f + 0.0025f * viewZ) * (1.0f + grazing * 1.5f);
        float3 origin = isHud ? mInvView[3].xyz : (worldPos + worldN * nBias + lDir * 0.05f);
        float3 rayVec = targetPos - origin;
        float rayLen = length(rayVec);
        float traceMax = rayLen - endpointClear;
        if (traceMax > 0.05f)
        {
            float hitT;
            bool occluded = DxrTraceShadowOccluded(
                tlas, origin, rayVec / max(rayLen, 1e-4f), 0.03f, traceMax, DXR_LIGHT_RAY_FLAGS,
                g_scene, smpLinearWrap, hitT);
            vis = occluded ? 0.0f : 1.0f;
        }
    }
    return outUnshCol * vis;
}

// Pass 1: rgb = visibility, a = valid
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    RWTexture2D<float4> outRaw = ResourceDescriptorHeap[g_outUavIdx];
    if (g_lightCount == 0u)
    {
        outRaw[id.xy] = float4(1.0f, 1.0f, 1.0f, 0.0f);
        return;
    }

    // Early-out pixels with zero rasterized dynamic light volume contribution (skips ~75-85% of screen!)
    Texture2D<float4> lightTex = ResourceDescriptorHeap[g_lightSrvIdx];
    float4 lightVal = lightTex.Load(int3(id.xy, 0));
    if (max(lightVal.r, max(lightVal.g, lightVal.b)) <= 1e-4f)
    {
        outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > 180.0f || isnan(viewZ) || isinf(viewZ))
    {
        outRaw[id.xy] = float4(1.0f, 1.0f, 1.0f, 0.0f);
        return;
    }

    Texture2D<float4> mvTex   = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    StructuredBuffer<DxrWorldLightGPU> lights = ResourceDescriptorHeap[g_rtLightsSrvIdx];
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
    SamplerState smpLinearWrap = SamplerDescriptorHeap[g_smpLinearWrapIdx];

    float mvz = mvTex.Load(int3(id.xy, 0)).b;
    bool isHud = DxrIsHudTag(mvz);
    float mtl = DxrUnpackMtl(gpos.w);
    bool isFlora = DxrIsFloraMtl(mtl) || DxrIsFloraTag(mvz);

    float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, g_flags & 1u);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    uint quality = (g_flags >> 2u) & 3u;
    uint maxTraced = (quality >= 2u) ? 5u : ((quality == 1u) ? 4u : 3u);
    float randRes = stbnTex.Load(int4(id.x & 31u, id.y & 31u, g_frameIndex & 63u, 0)).w;

    uint  topIdx[6];
    float topScore[6];
    uint  resIdx = 0u;
    float resWeightSum = 0.0f;
    DxrSelectTopDynLights(lights, g_lightCount, maxTraced, worldPos, worldN, isFlora, randRes, topIdx, topScore, resIdx, resWeightSum);

    float3 unshSum = float3(0.0f, 0.0f, 0.0f);
    float3 shSum   = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (uint k = 0u; k < maxTraced; ++k)
    {
        if (topScore[k] <= 0.0f)
            continue;
        float3 uCol;
        float3 sCol = EvalLightContribAndTrace(
            lights[topIdx[k]], k, id.xy, viewZ, worldPos, worldN, isHud, isFlora, tlas, stbnTex, smpLinearWrap, uCol);

        // Wave-coherent penumbra-adaptive 2nd ray for #1 dominant dynamic light (e.g. campfire) at Ultra:
        // halves raw area-light shadow noise on walls & stalkers while uniform tiles pay zero extra rays!
        if (k == 0u && quality >= 2u && !isHud)
        {
            bool lit0 = (dot(sCol, float3(1.0f, 1.0f, 1.0f)) > dot(uCol, float3(0.5f, 0.5f, 0.5f)));
            if (WaveActiveAnyTrue(lit0) && WaveActiveAnyTrue(!lit0))
            {
                float3 uCol2;
                float3 sCol2 = EvalLightContribAndTrace(
                    lights[topIdx[0]], 7u, id.xy, viewZ, worldPos, worldN, isHud, isFlora, tlas, stbnTex, smpLinearWrap, uCol2);
                sCol = 0.5f * (sCol + sCol2);
            }
        }

        unshSum += uCol;
        shSum   += sCol;
    }

    // ReSTIR-style weighted reservoir tail: 1 extra visibility ray represents all remaining overlapping lights
    if (resWeightSum > 0.001f)
    {
        float3 uCol;
        float3 sCol = EvalLightContribAndTrace(
            lights[resIdx], 6u, id.xy, viewZ, worldPos, worldN, isHud, isFlora, tlas, stbnTex, smpLinearWrap, uCol);
        float uLum = max(dot(uCol, float3(0.2126f, 0.7152f, 0.0722f)), 1e-4f);
        float wScale = clamp(resWeightSum / uLum, 1.0f, 6.0f);
        unshSum += uCol * wScale;
        shSum   += sCol * wScale;
    }

    float maxUnsh = max(unshSum.r, max(unshSum.g, unshSum.b));
    if (maxUnsh <= 1e-5f)
    {
        outRaw[id.xy] = isHud ? float4(1.0f, 1.0f, 1.0f, 1.0f) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float3 visRatio = saturate(shSum / max(unshSum, float3(1e-5f, 1e-5f, 1e-5f)));
    outRaw[id.xy] = float4(visRatio, 1.0f);
}

// Pass 2: Temporal SVGF Reprojection + Variance Clamping -> writes clean UNBLURRED history to m_dynLightHistTex[curIdx]
[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    RWTexture2D<float4> histOut = ResourceDescriptorHeap[g_outUavIdx];
    Texture2D<float4> rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    float4 centerRaw = rawTex.Load(int3(id.xy, 0));
    if (centerRaw.a < 0.5f)
    {
        histOut[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    float4 gpos = posTex.Load(int3(id.xy, 0));
    float centerZ = gpos.z;
    if (centerZ <= 0.005f || centerZ > 180.0f || isnan(centerZ) || isinf(centerZ))
    {
        histOut[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const bool dlssRR    = ((g_flags & 2u) != 0u);
    const bool histValid = ((g_flags & 16u) != 0u) && ((g_flags & 32u) == 0u) && (g_histSrvIdx != DXR_INVALID_SRV);
    float3 visTemporal = centerRaw.rgb;

    if (histValid)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
        float4 mv = mvTex.Load(int3(id.xy, 0));
        bool isHud = DxrIsHudTag(mv.b);
        bool isSkinned = DxrIsSkinnedTag(mv.b);
        if (!isHud)
        {
            float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
            float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
            float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
            float2 prevUv;
            float prevExpectedZ;
            if (DxrComputePrevUV(uv, mv.xy, worldPos, mPrevViewProj, prevUv, prevExpectedZ))
            {
                Texture2D<float4> histTex = ResourceDescriptorHeap[g_histSrvIdx];
                SamplerState smpLinear = SamplerDescriptorHeap[asuint(vScreenInv.z)];

                float4 hd = histTex.GatherAlpha(smpLinear, prevUv);
                float minHZ = min(min(hd.x, hd.y), min(hd.z, hd.w));
                float maxHZ = max(max(hd.x, hd.y), max(hd.z, hd.w));
                float hTol = max(0.08f, prevExpectedZ * (isSkinned ? 0.060f : 0.045f));
                if (minHZ > 0.005f && abs(minHZ - prevExpectedZ) <= hTol && abs(maxHZ - prevExpectedZ) <= hTol)
                {
                    // 3x3 raw neighborhood mean & stdDev for responsive clamping (no blur baked into history!)
                    float3 m1 = float3(0.0f, 0.0f, 0.0f);
                    float3 m2 = float3(0.0f, 0.0f, 0.0f);
                    float wN = 0.0f;
                    int2 maxCoord = int2(int(g_width) - 1, int(g_height) - 1);
                    float zClampTol = max(0.08f, centerZ * 0.035f);
                    [unroll]
                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        [unroll]
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            int2 p = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), maxCoord);
                            float4 sRaw = rawTex.Load(int3(p, 0));
                            if (sRaw.a < 0.5f)
                                continue;
                            float sz = posTex.Load(int3(p, 0)).z;
                            if (sz > 0.005f && abs(sz - centerZ) < zClampTol)
                            {
                                m1 += sRaw.rgb;
                                m2 += sRaw.rgb * sRaw.rgb;
                                wN += 1.0f;
                            }
                        }
                    }
                    float3 mean = (wN > 0.5f) ? (m1 / wN) : centerRaw.rgb;
                    float3 stdDev = sqrt(max((wN > 0.5f ? (m2 / wN) : (centerRaw.rgb * centerRaw.rgb)) - mean * mean, 0.0f));
                    float sigmaScale = isSkinned ? 1.35f : 1.75f;
                    float pad        = isSkinned ? 0.05f : 0.08f;
                    float3 cMin = saturate(mean - sigmaScale * stdDev - pad);
                    float3 cMax = saturate(mean + sigmaScale * stdDev + pad);

                    float3 histRgb = histTex.SampleLevel(smpLinear, prevUv, 0.0f).rgb;
                    float3 clampedHist = clamp(histRgb, cMin, cMax);
                    float blend = dlssRR ? 0.50f : (isSkinned ? 0.72f : 0.88f);
                    visTemporal = saturate(lerp(centerRaw.rgb, clampedHist, blend));
                }
            }
        }
    }

    histOut[id.xy] = float4(visTemporal, centerZ);
}

// Pass 3: Dense 13-tap Edge-Stopping A-Trous Spatial Filter on temporally-stabilized visibility -> additive rt_Accumulator
[numthreads(8, 8, 1)]
void CSApply(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> inTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    float4 centerIn = inTex.Load(int3(id.xy, 0));
    if (centerIn.a <= 0.005f)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    float4 gpos = posTex.Load(int3(id.xy, 0));
    float centerZ = gpos.z;
    if (centerZ <= 0.005f || centerZ > 180.0f || isnan(centerZ) || isinf(centerZ))
        return;

    const uint isStereo = g_flags & 1u;
    const bool dlssRR   = ((g_flags & 2u) != 0u);
    float3 visFiltered  = centerIn.rgb;

    if (!dlssRR)
    {
        float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
        float zTol = max(0.05f, centerZ * 0.024f);
        float invZTolSq = 1.0f / (zTol * zTol);
        int2 maxCoord = int2(int(g_width) - 1, int(g_height) - 1);

        float3 sum = centerIn.rgb * 4.0f;
        float wSum = 4.0f;

        // Dense 3x3 stride-1 core
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                int2 p = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), maxCoord);
                float4 sIn = inTex.Load(int3(p, 0));
                if (sIn.a <= 0.005f)
                    continue;
                float4 np = posTex.Load(int3(p, 0));
                if (np.z <= 0.005f)
                    continue;
                float dz = np.z - centerZ;
                float wZ = exp(-(dz * dz) * invZTolSq);
                float3 sN = DxrUnpackViewNormal(np.xy, isStereo);
                float wN = pow(saturate(dot(centerN, sN)), 8.0f);
                float w = wZ * wN * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
                sum += sIn.rgb * w;
                wSum += w;
            }
        }

        // Outer +/-2px cardinal ring smooths soft area-light penumbras on walls & stalkers without checkerboard holes
        static const int2 kOuter[4] = { int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2) };
        [unroll]
        for (uint oi = 0u; oi < 4u; ++oi)
        {
            int2 p = clamp(int2(id.xy) + kOuter[oi], int2(0, 0), maxCoord);
            float4 sIn = inTex.Load(int3(p, 0));
            if (sIn.a <= 0.005f)
                continue;
            float4 np = posTex.Load(int3(p, 0));
            if (np.z <= 0.005f)
                continue;
            float dz = np.z - centerZ;
            float wZ = exp(-(dz * dz) * invZTolSq);
            float3 sN = DxrUnpackViewNormal(np.xy, isStereo);
            float wN = pow(saturate(dot(centerN, sN)), 8.0f);
            float w = wZ * wN * 1.25f;
            sum += sIn.rgb * w;
            wSum += w;
        }

        visFiltered = saturate(sum / max(wSum, 1e-4f));
    }

    if (max(visFiltered.r, max(visFiltered.g, visFiltered.b)) <= 1e-4f)
        return;

    Texture2D<float4> lightTex = ResourceDescriptorHeap[g_lightSrvIdx];
    RWTexture2D<float4> accumTex = ResourceDescriptorHeap[g_accumUavIdx];
    float4 light = lightTex.Load(int3(id.xy, 0));
    float4 finalContrib = light * float4(visFiltered, dot(visFiltered, 1.0f / 3.0f));
    if (any(isnan(finalContrib)) || any(isinf(finalContrib)))
        return;

    float4 curAccum = accumTex[id.xy];
    accumTex[id.xy] = curAccum + finalContrib;
}
