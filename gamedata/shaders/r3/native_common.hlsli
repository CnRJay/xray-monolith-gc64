#ifndef NATIVE_COMMON_HLSLI
#define NATIVE_COMMON_HLSLI

cbuffer NativeFrameCB : register(b0)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mProj;
    row_major float4x4 mPrevViewProj;
    row_major float4x4 mRainOccViewProj;
    row_major float4x4 mWaterWorld;

    float4 vScreenParams;   // x = W, y = H, z = 1/W, w = 1/H
    float4 vProjParams;     // x = P00, y = P11, z = P20, w = P21
    float4 vSunDirView;     // xyz = light travel dir in view space (sun -> scene), w = sunActive (0/1)
    float4 vGtaoParams;     // x = radius, y = intensity, z = sliceCount, w = stepsPerSlice
    float4 vGtaoExtra;      // x = maxDist, y = hudIntensity, z = temporalWeight, w = frameIndexMod64
    float4 vContactParams;  // x = rayLength, y = numSteps, z = thickness, w = hudRayLength
    float4 vHiZParams;      // x = srcW, y = srcH, z = dstW, w = dstH
    float4 vMisc;           // x = hizMipCount, y = isSVP, z = applyMode, w = contactStrength
    float4 vSsgiParams;     // x = halfW, y = halfH, z = 1/halfW, w = 1/halfH
    float4 vSsgiConfig;     // x = intensity, y = maxRadius, z = rayCount, w = stepCount
    float4 vSsgiExtra;      // x = maxDist, y = hudIntensity, z = atrousStep, w = temporalWeight
    float4 vSsrParams;      // x = intensity, y = skyIntensity, z = wpnIntensity, w = maxWpnIntensity
    float4 vSsrConfig;      // x = numSteps, y = maxRoughness, z = temporalWeight, w = envBlendWeight
    float4 vSsrEnv;         // xyz = hemiSkyColor (0 if underground), w = rainDensity
    float4 vSsrFog;         // x = fogNear, y = invFogRange, z = maxDist, w = isUnderground
    float4 vWetParams;      // x = wetness (0..1), y = rainDensity (0..1), z = puddleAmount, w = timeSec
    float4 vRainWind;       // x = windDirX, y = windDirZ, z = windSpeed (0..1), w = rainOccValid (0/1)
    float4 vRainColor;      // xyz = lit storm rain color, w = rainIntensityMult
    float4 vTaaParams;         // x = historyValid (0/1), y = rcasSharpness (0..1), z = jitterX_uv, w = jitterY_uv
    float4 vBloomParams;       // x = threshold, y = softKnee, z = intensity, w = filterRadius
    float4 vBloomPass;         // x = srcW, y = srcH, z = dstW, w = dstH
    float4 vSkyParams;         // x = skyBlend (0..1), y = cloudsEnabled (0/1), z = cloudCoverage (0..1), w = cloudDensityScale
    float4 vSkyColor;          // xyz = live weather sky_color, w = skyExposureScale
    float4 vCloudParams;       // x = halfW, y = halfH, z = frameIdx, w = temporalWeight (0..0.95)
    float4 vCloudColor;        // xyz = live weather sun_color, w = rainDensity (0..1)
    float4 vCloudWind;         // x = windOffsetX (m), y = windOffsetZ (m), z = cloudBaseAlt (m), w = cloudTopAlt (m)
    float4 vCloudShadowParams; // x = shadowOriginX, y = shadowOriginZ, z = shadowExtent (m), w = shadowStrength (0..1)
    float4 vSunDirWorld;       // xyz = world dir TOWARD sun (normalized), w = sunActive (0..1)
    float4 vFogColorWorld;     // xyz = live weather fog_color, w = fogFar
    float4 vExposureParams;    // x = middleGray, y = lowLum, z = adaptDt, w = tonemapAmount (0..1)
    float4 vTonemapParams;     // x = mode (1=AgX Filmic, 2=AgX Punchy), y = exposureMult, z = gamma, w = unused
    float4 vWaterParams1;      // x = waveStrength, y = turbidity, z = reflStrength, w = causticsStrength
    float4 vWaterParams2;      // x = ssrSteps, y = rainRippleScale, z = foamStrength, w = envBlendWeight
    float4 vWaterAmbient;      // xyz = live weather ambient color, w = isHDR10 (0/1)
    float4 vWaterFog;          // x = heightFogHeight, y = heightFogDensity, z = heightFogSunBlend, w = heightFogEnabled (0/1)
    float4 vPuddleParams;      // x = persistentLevel (0..1), y = puddleMaskValid (0/1), z = sunLuma, w = skyRotation
};

static const float NATIVE_PI = 3.14159265359f;
static const float NATIVE_HALF_PI = 1.57079632679f;
static const float HIZ_SKY_DEPTH = 65000.0f;

float3 UnpackGBufNormal(float2 enc)
{
    float2 theta;
    sincos(enc.x * 3.14159f, theta.x, theta.y);
    float2 phi = float2(sqrt(max(1.0f - enc.y * enc.y, 0.0f)), enc.y);
    float3 n = float3(theta.y * phi.x, theta.x * phi.x, phi.y);
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
}

float2 PackGBufNormal(float3 n)
{
    float lenSq = dot(n, n);
    n = (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
    float2 xy = (abs(n.x) + abs(n.y) < 1e-5f) ? float2(1e-5f, 0.0f) : n.xy;
    return float2(atan2(xy.y, xy.x) / 3.14159f, clamp(n.z, -1.0f, 1.0f));
}

float UnpackGBufHemi(float mtlHemi)
{
    return float((asuint(mtlHemi) >> 13u) & 255u) * (1.0f / 254.8f);
}

float UnpackGBufMtl(float mtlHemi)
{
    uint packed = asuint(mtlHemi);
    uint packedMtl = ((packed >> 21u) & 15u) + (((packed & 0x80000000u) == 0u) ? 0u : 16u);
    return float(packedMtl) * (1.0f / 31.0f) * 1.333333333f;
}

bool IsFloraMtl(float mtl)
{
    // Supports vanilla Anomaly (0.4745 / 0.15), Enhanced Shaders, SSS, and Atmospherics v2.69
    // (slot 27 = 1.161290 legacy/pseudo-PBR flora AND slot 28 = 1.204301 ATMOS_FLORA_MS_PBR).
    return (abs(mtl - 0.47451f) <= 0.055f) || (abs(mtl - 0.15f) <= 0.045f) || (abs(mtl - 1.182796f) <= 0.032f);
}

bool IsAtmosHudTag(float mvz)
{
    return abs(abs(mvz) - 1.0f) <= 0.05f;
}

bool IsAtmosFloraTag(float mvz)
{
    return (mvz <= -0.45f && mvz >= -0.58f);
}

bool IsAtmosPbrWorldOrHud(float mtl, bool isHud)
{
    // Atmos 2.69 encodes true PBR in slot 29 (1.247312) for world and slot 0 (0.0) for HUD
    bool isWorldPbr = abs(mtl * (31.0f / 1.333333f) - 29.0f) < 0.25f;
    bool isHudPbr = isHud && (mtl < 0.032f);
    return isWorldPbr || isHudPbr;
}

uint AtmosPbrCode(float4 gcol)
{
    uint3 k = (uint3)round(saturate(gcol.rgb) * 255.0f);
    return (k.r & 3u) | ((k.g & 3u) << 2u) | ((k.b & 3u) << 4u);
}

bool AtmosPbrCloth(float4 gcol)
{
    return AtmosPbrCode(gcol) == 31u;
}

float AtmosPbrMetal(float4 gcol)
{
    uint c = AtmosPbrCode(gcol);
    return ((c & 32u) || c == 31u) ? 0.0f : (float)c / 30.0f;
}

float3 ReconstructViewPos(float2 uv, float viewZ)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float vx = viewZ * (ndc.x - vProjParams.z) / max(abs(vProjParams.x), 1e-5f);
    float vy = viewZ * (ndc.y - vProjParams.w) / max(abs(vProjParams.y), 1e-5f);
    return float3(vx, vy, viewZ);
}

float3 ProjectViewPosToUV(float3 viewPos)
{
    float invZ = 1.0f / max(viewPos.z, 1e-4f);
    float ndcX = viewPos.x * vProjParams.x * invZ + vProjParams.z;
    float ndcY = viewPos.y * vProjParams.y * invZ + vProjParams.w;
    return float3(ndcX * 0.5f + 0.5f, 0.5f - ndcY * 0.5f, viewPos.z);
}

// Fast acos approximation (Eberly / Intel XeGTAO)
float FastAcos(float x)
{
    float ax = abs(x);
    float res = -0.156583f * ax + NATIVE_HALF_PI;
    res *= sqrt(max(1.0f - ax, 0.0f));
    return (x >= 0.0f) ? res : (NATIVE_PI - res);
}

// Jimenez multi-bounce colored AO approximation
float3 MultiBounceAO(float visibility, float3 albedo)
{
    float3 a =  2.0404f * albedo - 0.3324f;
    float3 b = -4.7951f * albedo + 0.6417f;
    float3 c =  2.7552f * albedo + 0.6903f;
    float v = saturate(visibility);
    return saturate(v * ((v * a + b) * v + c));
}

// Spatiotemporal Blue Noise lookup (32x32x64 toroidal 3D Void-and-Cluster volume)
float4 SampleSTBN(Texture3D<float4> stbn, uint2 pix, uint frameIdx)
{
    return stbn.Load(int4(int2(pix & 31u), int(frameIdx & 63u), 0));
}

// Cached top-down orthographic rain occlusion query (1 = exposed to sky, 0 = under roof/bridge/indoors)
float SampleRainCover(Texture2D<float> rainOccTex, SamplerComparisonState cmpSmp, float3 worldPos, float heightBias)
{
    if (vSsrFog.w > 0.5f)
        return 0.0f;
    if (vRainWind.w < 0.5f)
        return 1.0f;

    float4 proj = mul(float4(worldPos + float3(0.0f, heightBias, 0.0f), 1.0f), mRainOccViewProj);
    float2 uv = float2(proj.x * 0.5f + 0.5f, 0.5f - proj.y * 0.5f);
    float z = proj.z;

    float2 edgeDist = min(uv, 1.0f - uv);
    float inBox = smoothstep(0.01f, 0.08f, min(edgeDist.x, edgeDist.y));
    if (inBox <= 0.001f || z <= 0.0f || z >= 1.0f)
        return 1.0f;

    const float texel = 1.0f / 512.0f;
    float vis = 0.0f;
    vis += rainOccTex.SampleCmpLevelZero(cmpSmp, uv + float2(-texel, -texel), z);
    vis += rainOccTex.SampleCmpLevelZero(cmpSmp, uv + float2( texel, -texel), z);
    vis += rainOccTex.SampleCmpLevelZero(cmpSmp, uv + float2(-texel,  texel), z);
    vis += rainOccTex.SampleCmpLevelZero(cmpSmp, uv + float2( texel,  texel), z);
    vis *= 0.25f;

    return lerp(1.0f, vis, inBox);
}

#endif
