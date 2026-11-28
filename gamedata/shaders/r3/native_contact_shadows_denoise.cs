#include "native_common.hlsli"

Texture2D<float>    g_ContactRaw : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position   : register(t1);
#else
Texture2D<float4>   g_Position   : register(t1);
#endif

RWTexture2D<float> g_ContactOut : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

#ifdef USE_MSAA
    float4 centerPos = g_Position.Load(int2(id.xy), 0);
#else
    float4 centerPos = g_Position.Load(int3(id.xy, 0));
#endif

    float centerZ = centerPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_ContactOut[id.xy] = 1.0f;
        return;
    }

    float3 centerN = UnpackGBufNormal(centerPos.xy);
    float centerShadow = g_ContactRaw.Load(int3(id.xy, 0));

    float depthSigma = max(centerZ * 0.025f, 0.015f);
    float invDepthSigma = 1.0f / depthSigma;

    float sum = centerShadow * 2.0f;
    float weightSum = 2.0f;

    static const int2 kOffsets[8] = {
        int2(-1, -1), int2(0, -1), int2(1, -1),
        int2(-1,  0),              int2(1,  0),
        int2(-1,  1), int2(0,  1), int2(1,  1)
    };
    static const float kSpatial[8] = {
        0.5f, 1.0f, 0.5f,
        1.0f,       1.0f,
        0.5f, 1.0f, 0.5f
    };

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int2 sp = clamp(int2(id.xy) + kOffsets[i], int2(0, 0), int2(dims) - 1);
#ifdef USE_MSAA
        float4 sPos = g_Position.Load(sp, 0);
#else
        float4 sPos = g_Position.Load(int3(sp, 0));
#endif
        float sZ = sPos.z;
        if (sZ <= 0.001f)
            continue;

        float3 sN = UnpackGBufNormal(sPos.xy);
        float wDepth = exp(-abs(sZ - centerZ) * invDepthSigma);
        float wNorm = pow(saturate(dot(centerN, sN)), 8.0f);
        float w = kSpatial[i] * wDepth * wNorm;

        sum += g_ContactRaw.Load(int3(sp, 0)) * w;
        weightSum += w;
    }

    g_ContactOut[id.xy] = saturate(sum / max(weightSum, 1e-4f));
}
