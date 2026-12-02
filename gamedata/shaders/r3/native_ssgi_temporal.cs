#include "native_common.hlsli"

Texture2D<float4>   g_SsgiRaw     : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t1);
Texture2DMS<float4> g_MotionVectors : register(t3);
#else
Texture2D<float4>   g_Position      : register(t1);
Texture2D<float4>   g_MotionVectors : register(t3);
#endif
Texture2D<float4>   g_SsgiHistory   : register(t2);

SamplerState g_SmpLinear : register(s0);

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
    float hudMask = g_MotionVectors.Load(int2(fullPix), 0).b;
#else
    float4 cPos = g_Position.Load(int3(fullPix, 0));
    float hudMask = g_MotionVectors.Load(int3(fullPix, 0)).b;
#endif

    float centerZ = cPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_SsgiOut[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float3 centerN = UnpackGBufNormal(cPos.xy);
    float3 curVal = g_SsgiRaw.Load(int3(id.xy, 0)).rgb;

    // 3x3 depth-guided neighborhood moments for SVGF-lite variance clipping (prevents flashlight/fire trails)
    float3 m1 = curVal;
    float3 m2 = curVal * curVal;
    float weightSum = 1.0f;
    float invDepthSigma = 1.0f / max(centerZ * 0.05f, 0.04f);

    static const int2 kOff[8] = {
        int2(-1, -1), int2(0, -1), int2(1, -1),
        int2(-1,  0),              int2(1,  0),
        int2(-1,  1), int2(0,  1), int2(1,  1)
    };

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int2 sp = clamp(int2(id.xy) + kOff[i], int2(0, 0), int2(halfDims) - 1);
        uint2 sFull = min(uint2(sp) * 2u, fullDims - 1u);
#ifdef USE_MSAA
        float4 sPos = g_Position.Load(int2(sFull), 0);
#else
        float4 sPos = g_Position.Load(int3(sFull, 0));
#endif
        if (sPos.z <= 0.001f)
            continue;

        float3 sN = UnpackGBufNormal(sPos.xy);
        float w = exp(-abs(sPos.z - centerZ) * invDepthSigma) * pow(saturate(dot(centerN, sN)), 4.0f);
        float3 v = g_SsgiRaw.Load(int3(sp, 0)).rgb;
        m1 += v * w;
        m2 += v * v * w;
        weightSum += w;
    }

    float3 mean = m1 / max(weightSum, 1e-4f);
    float3 variance = max(m2 / max(weightSum, 1e-4f) - mean * mean, 0.0f);
    float3 stddev = sqrt(variance);

    // Seed with spatial mean on frame 0 / disocclusions; HUD weapons use full 3x3 depth-guided mean for flicker-free bounce
    const bool isHud = (hudMask > 0.5f);
    float3 resolved = isHud ? mean : lerp(curVal, mean, 0.35f);
    float histLen = 1.0f;

    float temporalMax = vSsgiExtra.w;
    if (temporalMax > 0.001f && !isHud)
    {
        float2 uv = (float2(fullPix) + 0.5f) * vScreenParams.zw;
        float3 viewPos = ReconstructViewPos(uv, centerZ);
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
        if (prevClip.w > 0.05f)
        {
            float2 prevNdc = prevClip.xy / prevClip.w;
            float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            if (all(prevUv > 0.004f) && all(prevUv < 0.996f))
            {
                float4 hist = g_SsgiHistory.SampleLevel(g_SmpLinear, prevUv, 0.0f);
                if (!any(isnan(hist)) && !any(isinf(hist)) && hist.a > 0.5f)
                {
                    float3 clipMin = max(mean - stddev * 1.65f, 0.0f);
                    float3 clipMax = mean + stddev * 1.65f + 0.02f;
                    float3 clampedHist = clamp(hist.rgb, clipMin, clipMax);

                    float2 velPx = abs(prevUv - uv) * vScreenParams.xy;
                    float velFactor = saturate(1.0f - length(velPx) * 0.015f);

                    histLen = min(hist.a + 1.0f, 12.0f);
                    float alpha = max(1.0f / histLen, 1.0f - temporalMax * velFactor);
                    resolved = lerp(clampedHist, resolved, alpha);
                }
            }
        }
    }

    g_SsgiOut[id.xy] = float4(clamp(resolved, 0.0f, 16.0f), histLen);
}
