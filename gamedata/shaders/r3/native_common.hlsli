#ifndef NATIVE_COMMON_HLSLI
#define NATIVE_COMMON_HLSLI

cbuffer NativeFrameCB : register(b0)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mProj;
    row_major float4x4 mPrevViewProj;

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

#endif
