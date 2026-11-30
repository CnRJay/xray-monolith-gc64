#ifndef NATIVE_POST_COMMON_HLSLI
#define NATIVE_POST_COMMON_HLSLI

cbuffer NativePostCB : register(b0)
{
    float4 vScreenParams;   // x = W, y = H, z = 1/W, w = 1/H
    float4 vTileParams;     // x = tileW, y = tileH, z = 1/tileW, w = 1/tileH
    float4 vDofParams1;     // x = nearStart, y = farEnd, z = maxRadiusPx, w = activeWeight
    float4 vDofParams2;     // x = focusDist, y = cocScale, z = nearBlurScale, w = strength
    float4 vMblurParams;    // x = shutterScale, y = maxRadiusPx, z = frameIdxMod64, w = hudDepthCutoff
    float4 vVisorParams;    // x = rainWetness (0..1), y = rainRate (0..1), z = timeSec, w = strength
    float4 vVisorEnv;       // x = camPitchRad, y = skyLuma, z = isIndoors (0/1), w = hasPipLens (0/1)
};

static const float NP_PI = 3.14159265359f;
static const float NP_GOLDEN_ANGLE = 2.39996323f;

float4 NP_SampleSTBN(Texture3D<float4> stbn, uint2 pix, uint frameIdx)
{
    return stbn.Load(int4(int2(pix & 31u), int(frameIdx & 63u), 0));
}

float NP_Hash21(float2 p)
{
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

#endif
