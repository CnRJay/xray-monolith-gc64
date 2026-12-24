// ============================================================================
// Native DX12 DXR 1.1 Physical Sky + Multi-Bounce Global Illumination (SM 6.6)
// ============================================================================
// Real ray-traced diffuse sky & multi-bounce GI that replaces X-Ray's baked
// hemisphere/lightmap ambient (when r5_dxr_gi_replace=1):
//   - CSMain:    Half-res cosine-weighted hemisphere RayQuery (world + HUD!)
//                * Ray miss -> samples live Atmospherics sky dome cubemaps
//                * Ray hit  -> live on-screen direct + SHARC infinite-bounce OR
//                              off-screen bindless textured + shadowed Sun/lights + SHARC
//   - CSDenoise: Temporal SVGF reprojection (2x2 depth disocclusion + variance clamp)
//                + 1st edge-stopping bilateral filter (skipped under DLSS-RR)
//   - CSSpatial: 2nd A-Trous edge-stopping pass at stride 2 (skipped under DLSS-RR;
//                never feeds back into temporal history)
//   - CSApply:   Full-res joint-bilateral 2x2 upsample + seamless distant sky fade
//                + physical PBR albedo/metalness composite into rt_Accumulator UAV

#include "native_dxr_common.hlsli"

cbuffer DxrGiRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_colSrvIdx;
    uint g_accumSrvIdx;      // CSMain: accum SRV | CSApply: accum UAV
    uint g_mvSrvIdx;
    uint g_hizSrvIdx;
    uint g_stbnSrvIdx;
    uint g_aoSrvIdx;         // CSApply: XeGTAO / DXR AO SRV
    uint g_padIdx;
    uint g_inRawSrvIdx;      // CSDenoise/CSSpatial/CSApply: input half-res GI SRV
    uint g_histSrvIdx;       // CSDenoise: prev temporal half-res GI SRV
    uint g_outUavIdx;        // CSMain/CSDenoise/CSSpatial: output half-res GI UAV
    uint g_smpPointIdx;
    uint g_smpLinearIdx;
    uint g_smpLinearWrapIdx;
    uint g_flags;            // bit0=stereo, bit1=hemiSq, bit2=histValid, bit3=dlssRR, bits4..5=quality, bit6=replaceMode
};

cbuffer DxrGiPassCB : register(b1)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mPrevViewProj;
    float4 vFullParams;      // fullW, fullH, 1/fullW, 1/fullH
    float4 vHalfParams;      // halfW, halfH, 1/halfW, 1/halfH
    float4 vProjParams;      // P00, P11, P20, P21
    float4 vSunDirWorld;     // xyz = dir TOWARD sun, w = sunActive (0/1)
    float4 vSunColor;        // rgb = sun radiance, w = frameIndex
    float4 vSkyColor;        // rgb = sky radiance, w = isUnderground (0/1)
    float4 vParams;          // x = giBoost, y = maxRayDist, z = maxViewZ, w = giBounce
};

cbuffer DxrGiSceneCB : register(b2)
{
    DxrSceneCBData g_scene;
};

// ----------------------------------------------------------------------------
// Pass 1: Half-Res Cosine-Weighted Hemisphere Sky + Multi-Bounce RayQuery
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfParams.xy);
    uint2 fullDims = uint2(vFullParams.xy);
    if (any(id.xy >= halfDims))
        return;

    int2 fullPix = min(int2(id.xy * 2u), int2(fullDims) - 1);

    Texture2D<float4> posTex   = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> mvTex    = ResourceDescriptorHeap[g_mvSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(fullPix, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > vParams.z || isnan(viewZ) || isinf(viewZ))
    {
        outTex[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    const uint isStereo = g_flags & 1u;
    const uint quality = (g_flags >> 4u) & 3u;
    const bool replaceMode = ((g_flags & 64u) != 0u);
    const uint frameIdx = uint(vSunColor.w);

    float mvz = mvTex.Load(int3(fullPix, 0)).b;
    bool isHud = DxrIsHudTag(mvz);

    float2 uv = (float2(fullPix) + 0.5f) * vFullParams.zw;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    // HUD weapons sit in a separate near frustum and can poke into walls:
    // trace from camera world pos so guns/hands pick up real room darkening, window sky light & campfire bounce!
    float3 worldPos;
    float3 origin;
    if (isHud)
    {
        float3 camPos = mInvView[3].xyz;
        float3 camFwd = normalize(mInvView[2].xyz);
        worldPos = camPos + camFwd * 0.16f;
        origin = worldPos + worldN * 0.10f;
    }
    else
    {
        worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float bias = 0.055f + 0.0022f * viewZ;
        origin = worldPos + worldN * bias;
    }

    float3 T, B;
    DxrBuildOrthonormalBasis(worldN, T, B);

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
    Texture2D<float4> colTex   = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> accumTex = ResourceDescriptorHeap[g_accumSrvIdx];
    Texture2D<float2> hizTex   = ResourceDescriptorHeap[g_hizSrvIdx];
    Texture3D<float4> stbnTex  = ResourceDescriptorHeap[g_stbnSrvIdx];

    SamplerState smpPoint      = SamplerDescriptorHeap[g_smpPointIdx];
    SamplerState smpLinear     = SamplerDescriptorHeap[g_smpLinearIdx];
    SamplerState smpLinearWrap = SamplerDescriptorHeap[g_smpLinearWrapIdx];

    float maxRayDist = vParams.y;
    float bounceScale = max(vParams.w, 0.1f);
    // Low=1 spp, High=2 spp, Ultra=2 spp + wave-coherent adaptive 3rd ray on near/mid-field & high-variance tiles
    const uint baseSpp = min(isHud ? min(quality + 1u, 2u) : (quality + 1u), 2u);

    float3 radSum = float3(0.0f, 0.0f, 0.0f);
    float skySum = 0.0f;
    float lum0 = 0.0f;
    float lum1 = 0.0f;
    uint tracedSpp = 0u;

    [unroll]
    for (uint s = 0u; s < 3u; ++s)
    {
        if (s == 2u)
        {
            bool waveNeeds3 = (quality >= 2u) && WaveActiveAnyTrue(!isHud && (viewZ < 30.0f || abs(lum0 - lum1) > 0.12f));
            if (isHud || !waveNeeds3)
                break;
        }
        else if (s >= baseSpp)
        {
            break;
        }
        ++tracedSpp;

        float4 rnd = stbnTex.Load(int4((id.x + s * 19u) & 31u, (id.y + s * 13u) & 31u, (frameIdx + s * 31u) & 63u, 0));
        float phi = rnd.x * 6.2831853f;
        float cosTheta = sqrt(1.0f - rnd.y);
        float sinTheta = sqrt(rnd.y);
        float sPhi, cPhi;
        sincos(phi, sPhi, cPhi);
        float3 dir = normalize(T * (cPhi * sinTheta) + B * (sPhi * sinTheta) + worldN * cosTheta);

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = dir;
        ray.TMin = isHud ? 0.18f : 0.05f;
        ray.TMax = maxRayDist;

        bool hit = false;
        uint hitInst = 0u;
        uint hitPrim = 0u;
        float2 hitBary = float2(0.0f, 0.0f);
        float3x3 hitWorldToObj = float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
        float hitT = 0.0f;

        // Opaque secondary rays include real tree canopies + buildings + stalkers at 5-10x speed of alpha-test!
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

        float3 sampleRad = float3(0.0f, 0.0f, 0.0f);
        if (hit)
        {
            float3 hitWorld = origin + dir * hitT;
            float3 bounceRad = float3(0.0f, 0.0f, 0.0f);
            bool gotScreen = false;

            // 1. Check on-screen live direct + SHARC exitant radiance (view-independent parity with off-screen!)
            float3 hitView = mul(float4(hitWorld, 1.0f), mView).xyz;
            if (hitView.z > 0.2f)
            {
                float3 proj = DxrProjectViewPosToUV(hitView, vProjParams);
                if (all(proj.xy > 0.01f) && all(proj.xy < 0.99f))
                {
                    float scrZ = hizTex.SampleLevel(smpPoint, proj.xy, 0.0f).x;
                    if (abs(scrZ - hitView.z) < max(0.45f, hitView.z * 0.09f))
                    {
                        float3 hitAccum = max(accumTex.SampleLevel(smpLinear, proj.xy, 0.0f).rgb, 0.0f);
                        float3 hitAlbedo = pow(saturate(colTex.SampleLevel(smpLinear, proj.xy, 0.0f).rgb), 2.2f);
                        bool isPbrAccum = ((g_flags & 3u) != 0u);
                        float3 directHitRad = isPbrAccum ? hitAccum : (hitAlbedo * hitAccum);
                        // Sample hit surface's actual world normal from G-Buffer so SHARC bucket matches off-screen hits!
                        float2 hitEncN = posTex.SampleLevel(smpPoint, proj.xy, 0.0f).xy;
                        float3 hitViewN = DxrUnpackViewNormal(hitEncN, isStereo);
                        float3 hitWorldN = normalize(mul(float4(hitViewN, 0.0f), mInvView).xyz);
                        if (dot(hitWorldN, dir) > 0.0f)
                            hitWorldN = -hitWorldN;
                        // SHARC already stores exitant radiance L_o = albedo * (direct + indirect): never double-multiply albedo!
                        float4 hitSharc = DxrSharcQuery(hitWorld, hitWorldN, g_scene);
                        float3 cachedRad = hitSharc.rgb * saturate(hitSharc.w * 2.5f);
                        bounceRad = min(max(directHitRad, cachedRad), float3(6.0f, 6.0f, 6.0f));
                        gotScreen = true;
                    }
                }
            }

            // 2. Off-screen DXR hit: SHaRC-first fast path for mid/far hits (>=2.5m) with confident cached radiance
            //    (exact same exitant L_o as on-screen hits!), falling back to DxrEvaluateHitSurface on near-field/cold cells.
            if (!gotScreen && g_scene.vSceneFlags.x != 0u)
            {
                bool gotSharc = false;
                if (hitT >= 2.5f && g_scene.vSceneFlags.y != 0u)
                {
                    float4 cached = DxrQueryHitSurfaceSharc(
                        hitInst, hitPrim, hitBary, hitWorldToObj, hitWorld, dir, g_scene);
                    if (cached.w >= 0.35f)
                    {
                        bounceRad = cached.rgb;
                        gotSharc = true;
                    }
                }
                if (!gotSharc)
                {
                    float3 hitN;
                    bounceRad = DxrEvaluateHitSurface(
                        tlas, hitInst, hitPrim, hitBary, hitWorldToObj, hitWorld, dir, hitT,
                        g_scene, smpLinearWrap, (quality >= 1u), hitN);
                }
            }

            float distFade = 1.0f - smoothstep(maxRayDist * 0.78f, maxRayDist, hitT);
            sampleRad = bounceRad * (bounceScale * distFade);
            radSum += sampleRad;
        }
        else
        {
            // Ray escaped to open sky: sample live Atmospherics sky dome irradiance!
            skySum += 1.0f;
            if (replaceMode)
            {
                sampleRad = DxrSampleSkyDomeIrradiance(dir, g_scene);
                radSum += sampleRad;
            }
        }

        float sLum = dot(sampleRad, float3(0.2126f, 0.7152f, 0.0722f));
        if (s == 0u) lum0 = sLum;
        else if (s == 1u) lum1 = sLum;
    }

    float invSpp = 1.0f / float(max(tracedSpp, 1u));
    float3 outRad = clamp(radSum * invSpp, 0.0f, 8.0f);
    float outSky = saturate(skySum * invSpp);
    outTex[id.xy] = float4(outRad, outSky);
}

// ----------------------------------------------------------------------------
// Pass 2: Half-Res Temporal SVGF + 1st Edge-Stopping Bilateral Filter
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfParams.xy);
    uint2 fullDims = uint2(vFullParams.xy);
    if (any(id.xy >= halfDims))
        return;

    int2 fullPix = min(int2(id.xy * 2u), int2(fullDims) - 1);
    Texture2D<float4> posTex  = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> mvTex   = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture2D<float4> rawTex  = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(fullPix, 0));
    float centerZ = gpos.z;
    if (centerZ <= 0.005f || centerZ > vParams.z || isnan(centerZ) || isinf(centerZ))
    {
        outTex[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    const uint isStereo = g_flags & 1u;
    const bool histValid = ((g_flags & 4u) != 0u);
    const bool dlssRR = ((g_flags & 8u) != 0u);
    float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float4 cVal = rawTex.Load(int3(id.xy, 0));

    float4 filtered = cVal;
    float3 minRgb = cVal.rgb;
    float3 maxRgb = cVal.rgb;

    float invZTol = 1.0f / max(centerZ * 0.055f, 0.05f);
    float4 sumVal = cVal * 4.0f;
    float sumW = 4.0f;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0)
                continue;
            int2 hp = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), int2(halfDims) - 1);
            int2 fp = min(hp * 2, int2(fullDims) - 1);
            float4 sp = posTex.Load(int3(fp, 0));
            if (sp.z <= 0.005f)
                continue;
            float wZ = exp(-abs(sp.z - centerZ) * invZTol);
            float3 sN = DxrUnpackViewNormal(sp.xy, isStereo);
            float wN = pow(saturate(dot(centerN, sN)), 6.0f);
            float w = wZ * wN * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
            float4 sv = rawTex.Load(int3(hp, 0));
            if (!dlssRR)
            {
                sumVal += sv * w;
                sumW += w;
            }
            if (wZ > 0.35f && wN > 0.25f)
            {
                minRgb = min(minRgb, sv.rgb);
                maxRgb = max(maxRgb, sv.rgb);
            }
        }
    }

    if (!dlssRR)
        filtered = sumVal / max(sumW, 1e-4f);

    if (histValid)
    {
        float4 mv = mvTex.Load(int3(fullPix, 0));
        bool isHud = DxrIsHudTag(mv.b);
        bool isSkinned = DxrIsSkinnedTag(mv.b);
        Texture2D<float4> histTex = ResourceDescriptorHeap[g_histSrvIdx];
        SamplerState smpLinear = SamplerDescriptorHeap[g_smpLinearIdx];
        if (isHud)
        {
            // HUD stays screen-locked: light temporal smooth stabilizes weapon bounce without ghosting
            float2 uv = (float2(fullPix) + 0.5f) * vFullParams.zw;
            float4 hist = histTex.SampleLevel(smpLinear, uv, 0.0f);
            float3 pad = max((maxRgb - minRgb) * 0.35f, float3(0.04f, 0.04f, 0.04f));
            float3 clampedRgb = clamp(hist.rgb, max(minRgb - pad, 0.0f), maxRgb + pad);
            float blend = dlssRR ? 0.55f : 0.78f;
            filtered.rgb = lerp(filtered.rgb, clampedRgb, blend);
            filtered.a = lerp(filtered.a, hist.a, blend);
        }
        else
        {
            float2 uv = (float2(fullPix) + 0.5f) * vFullParams.zw;
            float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
            float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
            float2 prevUv;
            float prevZ;
            if (DxrComputePrevUV(uv, mv.xy, worldPos, mPrevViewProj, prevUv, prevZ))
            {
                float4 hist = histTex.SampleLevel(smpLinear, prevUv, 0.0f);
                float padScale = isSkinned ? 0.25f : 0.40f;
                float3 pad = max((maxRgb - minRgb) * padScale, float3(0.04f, 0.04f, 0.04f));
                float3 clampedRgb = clamp(hist.rgb, max(minRgb - pad, 0.0f), maxRgb + pad);
                float blend = dlssRR ? 0.60f : (isSkinned ? 0.74f : 0.88f);
                filtered.rgb = lerp(filtered.rgb, clampedRgb, blend);
                filtered.a = lerp(filtered.a, hist.a, blend * 0.85f);
            }
        }
    }

    if (any(isnan(filtered)) || any(isinf(filtered)))
        filtered = float4(0.0f, 0.0f, 0.0f, 1.0f);

    outTex[id.xy] = float4(clamp(filtered.rgb, 0.0f, 8.0f), saturate(filtered.a));
}

// ----------------------------------------------------------------------------
// Pass 3: 2nd A-Trous Edge-Stopping Spatial Pass (stride 2; skipped under DLSS-RR)
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSSpatial(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfParams.xy);
    uint2 fullDims = uint2(vFullParams.xy);
    if (any(id.xy >= halfDims))
        return;

    int2 fullPix = min(int2(id.xy * 2u), int2(fullDims) - 1);
    Texture2D<float4> posTex  = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> inTex   = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(fullPix, 0));
    float centerZ = gpos.z;
    float4 cVal = inTex.Load(int3(id.xy, 0));
    if (centerZ <= 0.005f || centerZ > vParams.z || isnan(centerZ) || isinf(centerZ))
    {
        outTex[id.xy] = cVal;
        return;
    }

    const uint isStereo = g_flags & 1u;
    float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float invZTol = 1.0f / max(centerZ * 0.050f, 0.04f);

    float4 sumVal = cVal * 4.0f;
    float sumW = 4.0f;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0)
                continue;
            int2 hp = clamp(int2(id.xy) + int2(dx, dy) * 2, int2(0, 0), int2(halfDims) - 1);
            int2 fp = min(hp * 2, int2(fullDims) - 1);
            float4 sp = posTex.Load(int3(fp, 0));
            if (sp.z <= 0.005f)
                continue;
            float wZ = exp(-abs(sp.z - centerZ) * invZTol);
            float3 sN = DxrUnpackViewNormal(sp.xy, isStereo);
            float wN = pow(saturate(dot(centerN, sN)), 8.0f);
            float w = wZ * wN * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
            sumVal += inTex.Load(int3(hp, 0)) * w;
            sumW += w;
        }
    }

    float4 res = sumVal / max(sumW, 1e-4f);
    if (any(isnan(res)) || any(isinf(res)))
        res = cVal;
    outTex[id.xy] = float4(clamp(res.rgb, 0.0f, 8.0f), saturate(res.a));
}

// ----------------------------------------------------------------------------
// Pass 4: Full-Res Joint-Bilateral 2x2 Upsample + Physical Composite -> rt_Accumulator
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSApply(uint3 id : SV_DispatchThreadID)
{
    uint2 fullDims = uint2(vFullParams.xy);
    uint2 halfDims = uint2(vHalfParams.xy);
    if (any(id.xy >= fullDims))
        return;

    Texture2D<float4> posTex   = ResourceDescriptorHeap[g_posSrvIdx];
    float4 cPos = posTex.Load(int3(id.xy, 0));
    float centerZ = cPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
        return;

    const uint isStereo = g_flags & 1u;
    const uint isHemiSq = (g_flags >> 1u) & 1u;
    const bool replaceMode = ((g_flags & 64u) != 0u);

    Texture2D<float4> colTex   = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> mvTex    = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture2D<float4> giTex    = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> accTex = ResourceDescriptorHeap[g_accumSrvIdx];

    float4 gcol = colTex.Load(int3(id.xy, 0));
    float mvz = mvTex.Load(int3(id.xy, 0)).b;
    bool isHud = DxrIsHudTag(mvz);

    float3 centerViewN = DxrUnpackViewNormal(cPos.xy, isStereo);
    float3 worldN = normalize(mul(float4(centerViewN, 0.0f), mInvView).xyz);

    float mtl = DxrUnpackMtl(cPos.w);
    float hemi = DxrUnpackHemi(cPos.w, isHemiSq);
    bool isFlora = DxrIsFloraMtl(mtl) || DxrIsFloraTag(mvz);

    // Joint-bilateral 2x2 upsample of half-res denoised RT irradiance
    float3 rtIrr = float3(0.0f, 0.0f, 0.0f);
    if (centerZ < vParams.z)
    {
        float2 halfCoord = (float2(id.xy) + 0.5f) * 0.5f - 0.5f;
        int2 baseHalf = int2(floor(halfCoord));
        float2 fracHalf = frac(halfCoord);

        float invDepthSigma = 1.0f / max(centerZ * 0.045f, 0.03f);
        float3 sumRgb = float3(0.0f, 0.0f, 0.0f);
        float sumW = 0.0f;

        [unroll]
        for (int dy = 0; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = 0; dx <= 1; ++dx)
            {
                int2 hp = clamp(baseHalf + int2(dx, dy), int2(0, 0), int2(halfDims) - 1);
                int2 fp = min(hp * 2, int2(fullDims) - 1);
                float4 sPos = posTex.Load(int3(fp, 0));
                float wBil = ((dx == 0) ? (1.0f - fracHalf.x) : fracHalf.x)
                           * ((dy == 0) ? (1.0f - fracHalf.y) : fracHalf.y);
                float wDepth = (sPos.z > 0.001f) ? exp(-abs(sPos.z - centerZ) * invDepthSigma) : 0.0f;
                float3 sN = DxrUnpackViewNormal(sPos.xy, isStereo);
                float wNorm = pow(saturate(dot(centerViewN, sN)), 6.0f);
                float w = max(wBil * wDepth * wNorm, 1e-5f);
                sumRgb += giTex.Load(int3(hp, 0)).rgb * w;
                sumW += w;
            }
        }
        rtIrr = sumRgb / max(sumW, 1e-4f);
    }

    // Fine micro-crevice grounding from XeGTAO / DXR AO (subtle in replaceMode since RT already computes macro/mid occlusion)
    float ao = 1.0f;
    if (g_aoSrvIdx != DXR_INVALID_SRV)
    {
        Texture2D<float4> aoTex = ResourceDescriptorHeap[g_aoSrvIdx];
        SamplerState smpLinear = SamplerDescriptorHeap[g_smpLinearIdx];
        float2 uv = (float2(id.xy) + 0.5f) * vFullParams.zw;
        ao = saturate(aoTex.SampleLevel(smpLinear, uv, 0.0f).a);
    }

    float3 albedoLin = pow(saturate(gcol.rgb), 2.2f);
    // Respect Atmos PBR metalness so metallic surfaces don't pick up fake diffuse ambient
    if (DxrIsAtmosPbrWorldOrHud(mtl, isHud))
    {
        float metal = DxrAtmosPbrMetal(gcol);
        albedoLin *= (1.0f - metal * 0.92f);
    }

    float giBoost = max(vParams.x, 0.05f);
    float3 outGi = float3(0.0f, 0.0f, 0.0f);

    if (replaceMode)
    {
        // Seamless distant horizon sky fallback past maxViewZ so far hills never turn black
        float3 farSkyIrr = DxrSampleSkyDomeIrradiance(worldN, g_scene) * saturate(hemi * 1.15f);
        float farFade = isHud ? 0.0f : smoothstep(vParams.z * 0.78f, vParams.z, centerZ);
        float3 finalIrr = lerp(rtIrr, farSkyIrr, farFade);

        // Micro-crevice grounding + subtle underground/night adaptation floor (never harsh digital zero)
        float crevice = isHud ? lerp(0.82f, 1.0f, ao) : lerp(0.62f, 1.0f, ao);
        float3 minFloor = g_scene.vAmbColorRot.rgb * 0.14f;
        float floraBoost = isFlora ? 1.12f : 1.0f;
        outGi = (finalIrr * crevice + minFloor) * albedoLin * (giBoost * floraBoost);
    }
    else
    {
        // Legacy additive A/B comparison mode (r5_dxr_gi_replace 0)
        if (centerZ >= vParams.z || isHud)
            return;
        float outdoorDamp = lerp(1.0f, 0.24f, smoothstep(0.25f, 0.72f, hemi));
        float floraDamp = isFlora ? 0.35f : 1.0f;
        float crevice = lerp(0.10f, 1.0f, ao * ao);
        float3 albSoft = albedoLin / (1.0f + albedoLin * 0.65f);
        outGi = rtIrr * (0.85f * outdoorDamp * floraDamp * giBoost) * albSoft * crevice;
    }

    if (any(isnan(outGi)) || any(isinf(outGi)))
        return;

    float4 curAccum = accTex[id.xy];
    accTex[id.xy] = float4(curAccum.rgb + clamp(outGi, 0.0f, 6.0f), curAccum.a);
}
