// ============================================================================
// Native DX12 DXR 1.1 Hybrid Ray-Traced Reflections (SM 6.6 DXIL Bindless)
// ============================================================================
// Combines fast Hi-Z Screen-Space Reflections (for live dynamic objects, NPCs,
// weapons, campfires) with Hardware DXR 1.1 Inline RayQuery off-screen tracing
// backed by our 2-Cascade 3D World GI Radiance Clipmap + calibrated live skybox!
// Also outputs exact Specular Hit Distance (meters) for NVIDIA DLSS Ray Reconstruction.

#include "native_dxr_common.hlsli"

cbuffer DxrReflRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_hizSrvIdx;
    uint g_posSrvIdx;
    uint g_colSrvIdx;
    uint g_sceneSrvIdx;
    uint g_mvSrvIdx;
    uint g_stbnSrvIdx;
    uint g_env0SrvIdx;
    uint g_env1SrvIdx;
    uint g_tonemapSrvIdx;
    uint g_wgiClip0SrvIdx;
    uint g_wgiClip1SrvIdx;
    uint g_outRawUavIdx;      // CSMain: R16G16B16A16F raw refl | CSResolve: resolved out UAV
    uint g_outMetaUavIdx;     // CSMain: R8G8B8A8 meta          | CSResolve: raw SRV
    uint g_outHitDistUavIdx;  // CSMain: R16F specular hitDist  | CSResolve: meta SRV
    uint g_extraIdx;          // CSResolve: prev resolved history SRV
};

cbuffer DxrReflPassCB : register(b1)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mProj;
    row_major float4x4 mPrevViewProj;

    float4 vScreenParams;     // x = W, y = H, z = 1/W, w = 1/H
    float4 vProjParams;       // P00, P11, P20, P21
    float4 vSsrParams;        // x = worldInt, y = skyInt, z = wpnInt, w = maxWpn
    float4 vSsrConfig;        // x = hizSteps, y = maxRoughness, z = temporalWeight, w = envBlend
    float4 vSsrEnv;           // xyz = hemiSkyColor, w = rainDensity
    float4 vSsrFog;           // x = fogNear, y = invFogRange, z = maxDist, w = isUnderground
    float4 vSsrExtra;         // x = sunLuma, y = skyRotation, z = frameMod64, w = hizMipCount
    float4 vSkyColor;         // xyz = live sky_color, w = flagsBits (asuint)
    float4 vFogColorWorld;    // xyz = live fog_color, w = fogFar
    uint4  vSamplers;         // x = pointClamp, y = linearClamp, z = linearWrap, w = quality
};

cbuffer DxrReflWgiCB : register(b2)
{
    DxrSceneCBData g_scene;
};

float3 SampleCalibratedSky(float3 worldReflDir, float roughness, float hemiVis, bool isPuddle)
{
    if (vSsrFog.w > 0.5f)
        return float3(0.0f, 0.0f, 0.0f);

    float upMask = isPuddle ? smoothstep(-0.06f, 0.16f, worldReflDir.y) : smoothstep(-0.02f, 0.36f, worldReflDir.y);
    float skyVis = (isPuddle ? smoothstep(0.04f, 0.35f, hemiVis) : smoothstep(0.06f, 0.50f, hemiVis)) * upMask;
    if (skyVis <= 0.002f)
        return float3(0.0f, 0.0f, 0.0f);

    float3 d = normalize(float3(worldReflDir.x, max(worldReflDir.y, 0.015f), worldReflDir.z));
    float sRot, cRot;
    sincos(vSsrExtra.y, sRot, cRot);
    float3 skyDir = float3(d.x * cRot - d.z * sRot, d.y, d.x * sRot + d.z * cRot);
    float3 da = abs(skyDir);
    float3 domeDir = skyDir / max(da.x, max(da.y, da.z));
    domeDir.y = domeDir.y * 2.0f - 1.0f;

    SamplerState smpLinear = SamplerDescriptorHeap[vSamplers.y];
    TextureCube<float4> env0 = ResourceDescriptorHeap[g_env0SrvIdx];
    TextureCube<float4> env1 = ResourceDescriptorHeap[g_env1SrvIdx];
    Texture2D<float4> tmTex  = ResourceDescriptorHeap[g_tonemapSrvIdx];

    float mip = isPuddle ? clamp(roughness * 2.0f, 0.0f, 1.5f) : clamp(roughness * 4.5f, 0.0f, 4.5f);
    float3 e0 = env0.SampleLevel(smpLinear, domeDir, mip).rgb;
    float3 e1 = env1.SampleLevel(smpLinear, domeDir, mip).rgb;
    float3 env = lerp(e0, e1, saturate(vSsrConfig.w));

    float3 skyTint = max(vSkyColor.rgb, float3(0.002f, 0.002f, 0.002f)) * 1.7f;
    float3 cubeSky = env * skyTint;
    float horizonBlend = 1.0f - smoothstep(0.0f, 0.14f, d.y);
    cubeSky = lerp(cubeSky, vFogColorWorld.rgb * 1.35f, horizonBlend * 0.45f);

    float rawTm = tmTex.Load(int3(0, 0, 0)).x;
    float tmScale = (isnan(rawTm) || isinf(rawTm)) ? 1.0f : clamp(rawTm, 0.35f, 2.5f);
    float3 exposedSky = cubeSky * tmScale;
    float3 tonemappedSky = (exposedSky * (1.0f + exposedSky * (1.0f / 2.89f))) / (exposedSky + 1.0f);

    float skyLuma = dot(vSkyColor.rgb, float3(0.2126f, 0.7152f, 0.0722f));
    float nightSkyDamp = lerp(0.55f, 1.0f, smoothstep(0.008f, 0.055f, skyLuma));
    return clamp(tonemappedSky * (vSsrParams.y * nightSkyDamp), 0.0f, 3.0f);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

    Texture2D<float2> hizTex   = ResourceDescriptorHeap[g_hizSrvIdx];
    Texture2D<float4> posTex   = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> colTex   = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> sceneTex = ResourceDescriptorHeap[g_sceneSrvIdx];
    Texture2D<float4> mvTex    = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture3D<float4> stbnTex  = ResourceDescriptorHeap[g_stbnSrvIdx];

    RWTexture2D<float4> outRaw     = ResourceDescriptorHeap[g_outRawUavIdx];
    RWTexture2D<float4> outMeta    = ResourceDescriptorHeap[g_outMetaUavIdx];
    RWTexture2D<float>  outHitDist = ResourceDescriptorHeap[g_outHitDistUavIdx];

    SamplerState smpPoint      = SamplerDescriptorHeap[vSamplers.x];
    SamplerState smpLinear     = SamplerDescriptorHeap[vSamplers.y];
    SamplerState smpLinearWrap = SamplerDescriptorHeap[vSamplers.z];

    const uint flags = asuint(vSkyColor.w);
    const uint isStereo = flags & 1u;
    const uint isHemiSq = (flags >> 1u) & 1u;

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float4 gcol = colTex.Load(int3(id.xy, 0));
    float hudMask = mvTex.Load(int3(id.xy, 0)).b;
    float gloss = gcol.a;
    float viewZ = gpos.z;

    if (viewZ <= 0.001f || viewZ >= vSsrFog.z || isnan(viewZ) || isinf(viewZ))
    {
        outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outMeta[id.xy] = float4(0.0f, 1.0f, 0.0f, 0.0f);
        outHitDist[id.xy] = 0.0f;
        return;
    }

    bool isHud = DxrIsHudTag(hudMask);
    float mtl = DxrUnpackMtl(gpos.w);
    bool isFlora = DxrIsFloraMtl(mtl) || DxrIsFloraTag(hudMask);
    bool isTerrain = (abs(mtl - 1.311828f) <= 0.030f) || (hudMask <= -0.25f && hudMask >= -0.35f);
    bool isAtmosPbrTerrain = (abs(mtl * (31.0f / 1.333333f) - 30.0f) < 0.25f);
    bool isAtmosCloth = (!isTerrain && !isFlora && DxrIsAtmosPbrWorldOrHud(mtl, isHud) && DxrAtmosPbrCloth(gcol));
    if (isAtmosCloth)
    {
        outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outMeta[id.xy] = float4(0.0f, 1.0f, 0.0f, 0.0f);
        outHitDist[id.xy] = 0.0f;
        return;
    }

    float roughness = clamp(1.0f - saturate(gloss * 1.05f), 0.02f, 0.98f);
    bool needExtTerrainCheck = (!isHud && isTerrain);
    bool maybeExtNonTerrainPuddle = (!isHud && !isTerrain && !isFlora && gloss > 0.72f);

    if (!needExtTerrainCheck && !maybeExtNonTerrainPuddle && (roughness > vSsrConfig.y || gloss < 0.16f))
    {
        outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
        outHitDist[id.xy] = 0.0f;
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float puddleMask = 0.0f;
    float puddleDepth = 0.0f;
    bool isPuddle = false;
    if (needExtTerrainCheck)
    {
        float extPuddle = 0.0f;
        if (isAtmosPbrTerrain)
        {
            uint a = f32tof16(gpos.x) & 0x7FFFu;
            uint span = (uint)clamp(13 - (int)(a >> 10), 1, 4);
            uint mBits = (1u << span) - 1u;
            extPuddle = (float)(a & mBits) / (float)mBits;
        }
        else
        {
            extPuddle = smoothstep(0.52f, 0.78f, gloss) * smoothstep(0.90f, 0.98f, worldN.y);
        }
        if (extPuddle <= 0.04f)
        {
            outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
            outMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
            outHitDist[id.xy] = 0.0f;
            return;
        }
        puddleMask = extPuddle;
        puddleDepth = extPuddle;
        isPuddle = true;
        roughness = lerp(roughness, 0.015f, smoothstep(0.04f, 0.35f, puddleMask));
    }
    else if (maybeExtNonTerrainPuddle)
    {
        float extPuddle = smoothstep(0.76f, 0.90f, gloss) * smoothstep(0.94f, 0.99f, worldN.y);
        if (extPuddle > 0.04f)
        {
            puddleMask = extPuddle;
            puddleDepth = extPuddle;
            isPuddle = true;
            roughness = lerp(roughness, 0.015f, smoothstep(0.04f, 0.35f, puddleMask));
        }
    }

    float3 viewDir = normalize(viewPos);
    float3 toCam = -viewDir;
    float nDotV = saturate(dot(viewN, toCam));
    float fogT = saturate((length(viewPos) - vSsrFog.x) * vSsrFog.y);
    float fogFade = (1.0f - fogT) * (1.0f - fogT);
    float distFade = 1.0f - smoothstep(vSsrFog.z * 0.72f, vSsrFog.z, viewZ);

    float waterFresnel = DxrFresnelDielectric(nDotV, 1.333f);
    float reflectWeight = 0.0f;
    float steepSceneFloor = 0.0f;
    float puddleSkyFloor = 0.0f;
    if (isPuddle)
    {
        steepSceneFloor = lerp(0.02f, 0.07f, puddleDepth);
        puddleSkyFloor  = lerp(0.015f, 0.055f, puddleDepth);
        float puddleFresnel = max(waterFresnel, steepSceneFloor);
        float depthWeight = lerp(0.35f, 1.0f, puddleDepth);
        reflectWeight = clamp(puddleMask * depthWeight * puddleFresnel * vSsrParams.x, 0.0f, 0.94f) * fogFade * distFade;
    }
    else
    {
        float schlick = lerp(0.03f, 1.0f, pow(1.0f - nDotV, 5.0f));
        float wetFresnel = lerp(schlick, waterFresnel, saturate(vSsrEnv.w * 0.5f + 0.35f));
        float worldSmoothGate = smoothstep(0.24f, 0.55f, gloss) * smoothstep(0.62f, 0.18f, roughness);
        float reflGloss = gloss * wetFresnel * (isFlora ? 0.16f : 1.0f);
        float worldMask = clamp(reflGloss * worldSmoothGate * vSsrParams.x * 1.05f, 0.0f, 0.84f);
        float wpnCap = vSsrParams.w + vSsrEnv.w * 0.12f;
        float wpnSmoothMask = smoothstep(0.58f, 0.22f, roughness);
        float wpnMask = clamp(gloss * schlick * vSsrParams.z * wpnSmoothMask, 0.0f, wpnCap);
        reflectWeight = (isHud ? wpnMask : worldMask) * fogFade * distFade;
        reflectWeight *= smoothstep(vSsrConfig.y, max(vSsrConfig.y - 0.14f, 0.05f), roughness);
    }

    float minReflectWeight = isPuddle ? 0.012f : 0.025f;
    if (reflectWeight < minReflectWeight)
    {
        outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
        outHitDist[id.xy] = 0.0f;
        return;
    }

    uint frameMod64 = uint(vSsrExtra.z);
    float4 noise = stbnTex.Load(int4(id.x & 31u, id.y & 31u, isHud ? 0 : (frameMod64 & 63u), 0));
    float3 reflDir;
    if (isHud || isPuddle)
    {
        reflDir = reflect(viewDir, viewN);
    }
    else
    {
        float3 T, B;
        DxrBuildOrthonormalBasis(viewN, T, B);
        float3 Ve = float3(dot(toCam, T), dot(toCam, B), max(dot(toCam, viewN), 0.02f));
        float ggxAlpha = clamp(roughness * roughness * 0.55f, 0.001f, 0.42f);
        float3 Hlocal = DxrSampleGGXVNDF(Ve, ggxAlpha, noise.xy);
        float3 Hview = normalize(T * Hlocal.x + B * Hlocal.y + viewN * Hlocal.z);
        reflDir = reflect(viewDir, Hview);
        if (dot(reflDir, viewN) < 0.02f)
            reflDir = reflect(viewDir, viewN);
    }

    float hemiVis = DxrUnpackHemi(gpos.w, isHemiSq);
    float3 worldRefl = normalize(mul(float4(reflDir, 0.0f), mInvView).xyz);
    float3 fallbackSky = SampleCalibratedSky(worldRefl, roughness, hemiVis, isPuddle);
    float skyFallbackWeight = isPuddle
        ? (smoothstep(0.04f, 0.35f, hemiVis) * smoothstep(-0.06f, 0.16f, worldRefl.y))
        : (smoothstep(0.06f, 0.50f, hemiVis) * smoothstep(-0.02f, 0.36f, worldRefl.y));

    if (isPuddle)
    {
        float3 curScene = sceneTex.Load(int3(id.xy, 0)).rgb;
        float sceneLum = dot(curScene, float3(0.2126f, 0.7152f, 0.0722f));
        float sunOut = smoothstep(0.05f, 0.18f, vSsrExtra.x);
        float litGround = smoothstep(0.02f, 0.16f, sceneLum);
        float shadowSkyMod = lerp(1.0f, lerp(0.55f, 1.0f, litGround), sunOut);
        float rainSkyMod = lerp(1.0f, 0.85f, saturate(vSsrEnv.w));
        fallbackSky *= shadowSkyMod * rainSkyMod;
    }

    // ------------------------------------------------------------------------
    // Stage 1: Fast Hi-Z Screen-Space Trace (captures dynamic NPCs, weapons, flames)
    // ------------------------------------------------------------------------
    bool hitFound = false;
    float3 hitColor = fallbackSky;
    float hitViewZ = 0.0f;
    float hitDistMeters = 100.0f;
    float hitConfidence = 0.0f;

    float cameraFade = smoothstep(-0.65f, -0.10f, reflDir.z);
    if (cameraFade > 0.01f)
    {
        float maxRayDist = isHud ? 12.0f : (isPuddle ? 95.0f : 70.0f);
        if (reflDir.z < -1e-4f)
        {
            float maxToNear = max((viewPos.z - 0.12f) / (-reflDir.z), 0.1f);
            maxRayDist = min(maxRayDist, maxToNear * 0.92f);
        }

        float normalBias = isHud ? 0.012f : (isPuddle ? (0.014f + viewZ * 0.0014f) : (0.03f + viewZ * 0.0025f));
        float3 rayOrigin = viewPos + viewN * normalBias;
        float3 rayEnd = rayOrigin + reflDir * maxRayDist;

        float3 startScr = DxrProjectViewPosToUV(rayOrigin, vProjParams);
        float3 endScr = DxrProjectViewPosToUV(rayEnd, vProjParams);
        float2 rayDeltaUV = endScr.xy - startScr.xy;

        float tMax = 1.0f;
        if (rayDeltaUV.x > 1e-5f)       tMax = min(tMax, (1.0f - startScr.x) / rayDeltaUV.x);
        else if (rayDeltaUV.x < -1e-5f) tMax = min(tMax, (0.0f - startScr.x) / rayDeltaUV.x);
        if (rayDeltaUV.y > 1e-5f)       tMax = min(tMax, (1.0f - startScr.y) / rayDeltaUV.y);
        else if (rayDeltaUV.y < -1e-5f) tMax = min(tMax, (0.0f - startScr.y) / rayDeltaUV.y);
        tMax = saturate(tMax);

        rayDeltaUV *= tMax;
        float startInvZ = 1.0f / max(rayOrigin.z, 0.05f);
        float endInvZ   = 1.0f / max(rayEnd.z, 0.05f);
        float deltaInvZ = (endInvZ - startInvZ) * tMax;

        uint numSteps = clamp(uint(vSsrConfig.x), 12u, 36u);
        float invSteps = 1.0f / float(numSteps);
        float maxMip = clamp(vSsrExtra.w - 1.0f, 0.0f, 2.0f);
        float prevT = 0.0f;

        [loop]
        for (uint s = 0; s < numSteps; ++s)
        {
            float tLin = (float(s) + 0.25f + noise.z * 0.65f) * invSteps;
            float t = lerp(tLin, tLin * tLin, 0.52f);
            float2 curUV = startScr.xy + rayDeltaUV * t;
            float curInvZ = startInvZ + deltaInvZ * t;
            if (any(curUV < 0.002f) || any(curUV > 0.998f) || curInvZ <= 1e-5f)
                break;
            float curZ = 1.0f / curInvZ;
            if (curZ <= 0.1f)
                break;

            float mip = (s > 3u) ? min(1.0f, maxMip) : 0.0f;
            float coarseZ = hizTex.SampleLevel(smpPoint, curUV, mip).x;
            if (coarseZ < curZ)
            {
                float sampleZ = hizTex.SampleLevel(smpPoint, curUV, 0.0f).x;
                uint2 samplePix = min(uint2(curUV * vScreenParams.xy), dims - 1u);
                float sampleHud = mvTex.Load(int3(samplePix, 0)).b;
                bool validOcc = (sampleZ < DXR_HIZ_SKY - 1.0f) && !DxrIsHudTag(sampleHud);
                float prevZ = 1.0f / max(startInvZ + deltaInvZ * prevT, 1e-5f);
                float thickness = 0.18f + sampleZ * 0.045f + abs(curZ - prevZ) * 0.25f;
                float delta = curZ - sampleZ;
                if (validOcc && delta > 0.002f && delta < thickness)
                {
                    float lo = prevT, hi = t;
                    [unroll]
                    for (int b = 0; b < 4; ++b)
                    {
                        float mid = 0.5f * (lo + hi);
                        float2 mUV = startScr.xy + rayDeltaUV * mid;
                        float mZRay = 1.0f / max(startInvZ + deltaInvZ * mid, 1e-5f);
                        float mZ = hizTex.SampleLevel(smpPoint, mUV, 0.0f).x;
                        if (mZ < mZRay) hi = mid; else lo = mid;
                    }
                    float2 hUV = startScr.xy + rayDeltaUV * hi;
                    float hZ = hizTex.SampleLevel(smpPoint, hUV, 0.0f).x;
                    float3 hitViewPos = DxrReconstructViewPos(hUV, hZ, vProjParams);
                    float2 edge = min(hUV, 1.0f - hUV);
                    float edgeFade = smoothstep(0.005f, 0.06f, min(edge.x, edge.y));
                    hitColor = clamp(sceneTex.SampleLevel(smpLinear, hUV, 0.0f).rgb, 0.0f, 12.0f);
                    hitViewZ = hZ;
                    hitDistMeters = length(hitViewPos - viewPos);
                    hitConfidence = edgeFade * cameraFade;
                    hitFound = (hitConfidence > 0.35f);
                    break;
                }
            }
            prevT = t;
        }
    }

    // ------------------------------------------------------------------------
    // Stage 2: Hardware DXR 1.1 Inline RayQuery (true off-screen & grazing reflections!)
    // ------------------------------------------------------------------------
    // Rough surfaces blur the result anyway: trace every other pixel per frame, CSResolve fills the rest (alpha -1)
    if (!hitFound && !isHud && !isPuddle && roughness > 0.2f && (flags & 4u) == 0u &&
        ((id.x + id.y + frameMod64) & 1u) != 0u)
    {
        outRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        outMeta[id.xy] = float4(saturate(reflectWeight), roughness, 0.0f, 0.0f);
        outHitDist[id.xy] = 0.0f;
        return;
    }

    if (!hitFound && !isHud)
    {
        RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
        float rayBias = 0.045f + 0.0020f * viewZ;
        RayDesc ray;
        ray.Origin = worldPos + worldN * rayBias;
        ray.Direction = worldRefl;
        ray.TMin = 0.03f;
        ray.TMax = min(vSsrFog.z, 110.0f);

        bool hit = false;
        uint hitInst = 0u;
        uint hitPrim = 0u;
        float2 hitBary = float2(0.0f, 0.0f);
        float3x3 hitWorldToObj = float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
        float rtDist = 0.0f;

        if (g_scene.vSceneFlags.z != 0u)
        {
            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(tlas, RAY_FLAG_NONE, 0x01u, ray);
            while (q.Proceed())
            {
                if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
                {
                    if (DxrAlphaTestCandidate(
                        q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                        q.CandidateTriangleBarycentrics(), g_scene, smpLinearWrap))
                    {
                        q.CommitNonOpaqueTriangleHit();
                    }
                }
            }
            if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            {
                hit = true;
                hitInst = q.CommittedInstanceID();
                hitPrim = q.CommittedPrimitiveIndex();
                hitBary = q.CommittedTriangleBarycentrics();
                hitWorldToObj = (float3x3)q.CommittedWorldToObject3x4();
                rtDist = q.CommittedRayT();
            }
        }
        else
        {
            RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
            q.TraceRayInline(tlas, RAY_FLAG_NONE, 0x01u, ray);
            q.Proceed();
            if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            {
                hit = true;
                hitInst = q.CommittedInstanceID();
                hitPrim = q.CommittedPrimitiveIndex();
                hitBary = q.CommittedTriangleBarycentrics();
                rtDist = q.CommittedRayT();
            }
        }

        if (hit)
        {
            float3 hitWorldPos = ray.Origin + worldRefl * rtDist;
            hitDistMeters = rtDist;

            // 1. Check if DXR hit point is actually on-screen (catches thin walls/disocclusions Hi-Z stepped over!)
            float3 hitView = mul(float4(hitWorldPos, 1.0f), mView).xyz;
            bool sampledScreen = false;
            float3 rtRad = float3(0.0f, 0.0f, 0.0f);

            if (hitView.z > 0.15f)
            {
                float3 proj = DxrProjectViewPosToUV(hitView, vProjParams);
                if (all(proj.xy > 0.01f) && all(proj.xy < 0.99f))
                {
                    float scrZ = hizTex.SampleLevel(smpPoint, proj.xy, 0.0f).x;
                    if (abs(scrZ - hitView.z) < max(0.35f, hitView.z * 0.08f))
                    {
                        rtRad = clamp(sceneTex.SampleLevel(smpLinear, proj.xy, 0.0f).rgb, 0.0f, 12.0f);
                        sampledScreen = true;
                        hitViewZ = hitView.z;
                    }
                }
            }

            // 2. Off-screen DXR hit: shade REAL bindless hit-surface texture + Sun + dynamic lights + SHARC!
            if (!sampledScreen)
            {
                if (g_scene.vSceneFlags.x != 0u)
                {
                    float3 hitN;
                    float3 linRad = DxrEvaluateHitSurface(
                        tlas, hitInst, hitPrim, hitBary, hitWorldToObj, hitWorldPos, worldRefl, rtDist,
                        g_scene, smpLinearWrap, (vSamplers.w >= 1u), hitN);

                    // Match live rt_Generic_0 exposure & tonemap space seamlessly
                    Texture2D<float4> tmTex = ResourceDescriptorHeap[g_tonemapSrvIdx];
                    float rawTm = tmTex.Load(int3(0, 0, 0)).x;
                    float tmScale = (isnan(rawTm) || isinf(rawTm)) ? 1.0f : clamp(rawTm, 0.35f, 2.5f);
                    float3 expRad = linRad * tmScale * 1.15f;
                    float3 tmRad = (expRad * (1.0f + expRad * (1.0f / 2.89f))) / (expRad + 1.0f);
                    rtRad = pow(saturate(tmRad), 1.0f / 2.2f);
                }
                else if (g_scene.vWgiClip0Extra.y > 0.5f)
                {
                    Texture3D<float4> clip0 = ResourceDescriptorHeap[g_wgiClip0SrvIdx];
                    Texture3D<float4> clip1 = ResourceDescriptorHeap[g_wgiClip1SrvIdx];
                    float4 clipRad = DxrSampleWorldClipmap(
                        hitWorldPos - worldRefl * 0.35f, clip0, clip1, smpLinearWrap,
                        g_scene.vWgiClip0Origin, g_scene.vWgiClip0Extra,
                        g_scene.vWgiClip1Origin, g_scene.vWgiClip1Extra);
                    rtRad = clipRad.rgb * 0.72f;
                }
                // Grounded ambient silhouette floor so distant shadowed buildings reflect realistically (never black void!)
                float3 ambFloor = (vSsrEnv.rgb * 0.16f + vFogColorWorld.rgb * 0.08f) * lerp(0.35f, 1.0f, hemiVis);
                rtRad = max(rtRad, ambFloor);
                hitViewZ = max(viewZ + rtDist * 0.5f, 0.5f);
            }

            // Apply live weather distance fog along the reflected ray
            float reflFog = saturate((rtDist - vSsrFog.x) * vSsrFog.y);
            rtRad = lerp(rtRad, vFogColorWorld.rgb * 0.85f, reflFog * 0.75f);

            // Blend seamlessly if Hi-Z had a partial edge hit
            hitColor = lerp(rtRad, hitColor, hitConfidence);
            hitConfidence = max(hitConfidence, 0.88f);
            hitFound = true;
        }
    }

    float finalWeight = reflectWeight;
    if (!hitFound)
    {
        finalWeight = reflectWeight * skyFallbackWeight;
        if (isPuddle)
        {
            float skyRatio = max(waterFresnel, puddleSkyFloor) / max(max(waterFresnel, steepSceneFloor), 1e-4f);
            finalWeight *= skyRatio;
        }
        hitColor = fallbackSky;
        hitViewZ = 0.0f;
        hitDistMeters = 100.0f;
    }
    else
    {
        hitColor = lerp(fallbackSky, hitColor, saturate(hitConfidence));
    }

    outRaw[id.xy] = float4(clamp(hitColor, 0.0f, 12.0f), hitViewZ);
    outMeta[id.xy] = float4(saturate(finalWeight), roughness, hitConfidence, saturate(hitDistMeters / 60.0f));
    outHitDist[id.xy] = hitDistMeters;
}

// ----------------------------------------------------------------------------
// Pass 2: Roughness-Adaptive Spatial Reuse + Temporal SVGF Resolve
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSResolve(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

    Texture2D<float4> rawTex  = ResourceDescriptorHeap[g_outMetaUavIdx];    // raw SRV
    Texture2D<float4> metaTex = ResourceDescriptorHeap[g_outHitDistUavIdx]; // meta SRV
    Texture2D<float4> posTex  = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> mvTex   = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture2D<float4> histTex = ResourceDescriptorHeap[g_extraIdx];
    RWTexture2D<float4> outRes = ResourceDescriptorHeap[g_outRawUavIdx];
    SamplerState smpLinear = SamplerDescriptorHeap[vSamplers.y];

    const uint flags = asuint(vSkyColor.w);
    const uint isStereo = flags & 1u;
    const bool dlssRR = ((flags & 4u) != 0u);

    float4 cRaw = rawTex.Load(int3(id.xy, 0));
    float4 cMeta = metaTex.Load(int3(id.xy, 0));
    float weight = cMeta.r;
    float roughness = cMeta.g;

    if (weight <= 0.002f)
    {
        outRes[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float centerZ = gpos.z;
    if (centerZ <= 0.001f)
    {
        outRes[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
    const bool untraced = cRaw.a < 0.0f; // Filled from the traced pixels next to it
    float4 sumC = untraced ? float4(0.0f, 0.0f, 0.0f, 0.0f) : float4(cRaw.rgb, weight) * 4.0f;
    float sumW = untraced ? 0.0f : 4.0f;
    float4 minC = untraced ? float4(1e4f, 1e4f, 1e4f, 1e4f) : float4(cRaw.rgb, weight);
    float4 maxC = untraced ? float4(0.0f, 0.0f, 0.0f, 0.0f) : minC;

    // Mirror puddles stay sharp and only average over time, rougher surfaces also blur. DLSS-RR does its own filtering
    const bool mirror = roughness < 0.06f;
    int radius = dlssRR ? 0 : ((roughness > 0.25f && !untraced) ? 2 : 1);
    if (radius > 0)
    {
        float invZTol = 1.0f / max(centerZ * 0.04f, 0.05f);
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                int2 p = clamp(int2(id.xy) + int2(dx, dy) * radius, int2(0, 0), int2(dims) - 1);
                float4 sm = metaTex.Load(int3(p, 0));
                if (sm.r <= 0.002f && (!untraced || sm.a < 0.99f)) // Rays that missed (far distance) still count
                    continue;
                float4 sp = posTex.Load(int3(p, 0));
                float wZ = exp(-abs(sp.z - centerZ) * invZTol);
                float3 sN = DxrUnpackViewNormal(sp.xy, isStereo);
                float wN = pow(saturate(dot(centerN, sN)), 10.0f);
                float wR = exp(-abs(sm.g - roughness) * 8.0f);
                float w = wZ * wN * wR * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
                float4 sr = rawTex.Load(int3(p, 0));
                if (sr.a < 0.0f)
                    continue;
                sr.a = sm.r;
                if (!mirror)
                {
                    sumC += sr * w;
                    sumW += w;
                }
                if (w > 0.25f)
                {
                    minC = min(minC, sr);
                    maxC = max(maxC, sr);
                }
            }
        }
    }

    float3 resolved = sumC.rgb / max(sumW, 1e-4f);
    if (untraced)
        weight = sumC.a / max(sumW, 1e-4f);
    const bool keepHistory = any(minC > maxC); // No traced pixel close enough
    if (keepHistory)
    {
        minC = float4(0.0f, 0.0f, 0.0f, 0.0f);
        maxC = float4(12.0f, 12.0f, 12.0f, 1.0f);
    }

    float temporalW = vSsrConfig.z * (dlssRR ? 0.55f : 1.0f);
    if (temporalW > 0.01f)
    {
        float4 mv = mvTex.Load(int3(id.xy, 0));
        if (!DxrIsHudTag(mv.b) && !DxrIsSkinnedTag(mv.b))
        {
            float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
            float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
            float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
            float2 prevUv;
            float prevZ;
            if (DxrComputePrevUV(uv, mv.xy, worldPos, mPrevViewProj, prevUv, prevZ))
            {
                float4 hist = histTex.SampleLevel(smpLinear, prevUv, 0.0f);
                if (hist.a > 0.005f)
                {
                    float4 pad = max((maxC - minC) * 0.25f, 0.04f);
                    float4 clampedHist = clamp(hist, max(minC - pad, 0.0f), maxC + pad);
                    float effBlend = temporalW * (mirror ? 1.0f : lerp(0.55f, 1.0f, smoothstep(0.05f, 0.35f, roughness)));
                    if (keepHistory)
                        effBlend = 1.0f;
                    resolved = lerp(resolved, clampedHist.rgb, effBlend);
                    weight = lerp(weight, clampedHist.a, effBlend);
                }
            }
        }
    }

    if (any(isnan(resolved)) || any(isinf(resolved)))
        resolved = float3(0.0f, 0.0f, 0.0f);

    outRes[id.xy] = float4(clamp(resolved, 0.0f, 12.0f), saturate(weight));
}
