#include "native_common.hlsli"

Texture2D<float4>   g_SsgiIn   : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position : register(t1);
#else
Texture2D<float4>   g_Position : register(t1);
#endif

RWTexture2D<float4> g_SsgiOut : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vSsgiParams.xy);
    if (any(id.xy >= halfDims))
        return;

    uint2 fullDims = uint2(vScreenParams.xy);
    uint2 fullPix = min(id.xy * 2u, fullDims - 1u);

#ifdef USE_MSAA
    float4 cPos = g_Position.Load(int2(fullPix), 0);
#else
    float4 cPos = g_Position.Load(int3(fullPix, 0));
#endif

    float centerZ = cPos.z;
    float4 centerSample = g_SsgiIn.Load(int3(id.xy, 0));
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_SsgiOut[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float3 centerN = UnpackGBufNormal(cPos.xy);
    float centerLum = dot(centerSample.rgb, float3(0.3f, 0.59f, 0.11f));

    int step = max(int(vSsgiExtra.z + 0.5f), 1);
    float invDepthSigma = 1.0f / max(centerZ * 0.04f * float(step), 0.03f);
    float invLumSigma = 1.0f / max(centerLum * 0.85f + 0.15f, 0.15f);

    float3 sumRgb = centerSample.rgb * 1.0f;
    float sumWeight = 1.0f;

    static const int2 kOff[8] = {
        int2(-1, -1), int2(0, -1), int2(1, -1),
        int2(-1,  0),              int2(1,  0),
        int2(-1,  1), int2(0,  1), int2(1,  1)
    };
    static const float kKernel[8] = {
        0.25f, 0.5f, 0.25f,
        0.5f,        0.5f,
        0.25f, 0.5f, 0.25f
    };

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int2 sp = clamp(int2(id.xy) + kOff[i] * step, int2(0, 0), int2(halfDims) - 1);
        uint2 sFull = min(uint2(sp) * 2u, fullDims - 1u);

#ifdef USE_MSAA
        float4 sPos = g_Position.Load(int2(sFull), 0);
#else
        float4 sPos = g_Position.Load(int3(sFull, 0));
#endif
        if (sPos.z <= 0.001f)
            continue;

        float3 sN = UnpackGBufNormal(sPos.xy);
        float wDepth = exp(-abs(sPos.z - centerZ) * invDepthSigma);
        float wNorm = pow(saturate(dot(centerN, sN)), 12.0f);

        float3 sRgb = g_SsgiIn.Load(int3(sp, 0)).rgb;
        float sLum = dot(sRgb, float3(0.3f, 0.59f, 0.11f));
        float wLum = exp(-abs(sLum - centerLum) * invLumSigma);

        float w = kKernel[i] * wDepth * wNorm * wLum;
        sumRgb += sRgb * w;
        sumWeight += w;
    }

    float3 outRgb = sumRgb / max(sumWeight, 1e-4f);
    if (any(isnan(outRgb)) || any(isinf(outRgb)))
        outRgb = float3(0.0f, 0.0f, 0.0f);

    g_SsgiOut[id.xy] = float4(clamp(outRgb, 0.0f, 16.0f), centerSample.a);
}
