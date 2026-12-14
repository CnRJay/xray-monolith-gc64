#include "native_common.hlsli"

Texture2D<float4>   g_SsrRaw     : register(t0);
Texture2D<float4>   g_SsrMeta    : register(t1);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t2);
Texture2DMS<float4> g_MotionVectors : register(t4);
#else
Texture2D<float4>   g_Position      : register(t2);
Texture2D<float4>   g_MotionVectors : register(t4);
#endif
Texture2D<float4>   g_SsrHistory    : register(t3);
Texture2D<float2>   g_PuddleMask    : register(t5);

SamplerState g_SmpLinear : register(s0);

RWTexture2D<float4> g_SsrResolved : register(u0); // rgb = resolved reflection, a = reflectWeight

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

    float4 meta = g_SsrMeta.Load(int3(id.xy, 0));
    float reflectWeight = meta.r;
    if (reflectWeight < 0.012f)
    {
        g_SsrResolved[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

#ifdef USE_MSAA
    float4 cPos = g_Position.Load(int2(id.xy), 0);
    float hudMask = g_MotionVectors.Load(int2(id.xy), 0).b;
#else
    float4 cPos = g_Position.Load(int3(id.xy, 0));
    float hudMask = g_MotionVectors.Load(int3(id.xy, 0)).b;
#endif
    float centerZ = cPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_SsrResolved[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float3 centerN = UnpackGBufNormal(cPos.xy);
    float4 centerRaw = g_SsrRaw.Load(int3(id.xy, 0));
    float roughness = meta.g;
    float puddleMask = (vPuddleParams.y > 0.5f) ? g_PuddleMask.Load(int3(id.xy, 0)).r : 0.0f;

    const bool isHud = (hudMask > 0.5f);
    const bool isMirrorPuddle = (!isHud && roughness < 0.06f && (puddleMask > 0.25f || vPuddleParams.y <= 0.5f));

    // Mirror puddles stay pixel-for-pixel razor sharp (skip spatial blur!); rough surfaces gather smoothly
    int stride = (!isHud && roughness > 0.28f) ? 2 : 1;
    float spatialMix = isMirrorPuddle ? 0.0f : smoothstep(0.06f, 0.26f, roughness);
    if (isHud)
        spatialMix = max(spatialMix, 0.80f);
    float invDepthSigma = 1.0f / max(centerZ * 0.035f, 0.025f);

    float3 sumRgb = centerRaw.rgb * 1.5f;
    float sumW = 1.5f;
    float3 m1 = centerRaw.rgb;
    float3 m2 = centerRaw.rgb * centerRaw.rgb;
    float mW = 1.0f;

    static const int2 kOff[8] = {
        int2(-1, -1), int2(0, -1), int2(1, -1),
        int2(-1,  0),              int2(1,  0),
        int2(-1,  1), int2(0,  1), int2(1,  1)
    };
    static const float kBase[8] = {
        0.5f, 1.0f, 0.5f,
        1.0f,       1.0f,
        0.5f, 1.0f, 0.5f
    };

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int2 sp = clamp(int2(id.xy) + kOff[i] * stride, int2(0, 0), int2(dims) - 1);
        float4 sMeta = g_SsrMeta.Load(int3(sp, 0));
        if (sMeta.r < 0.012f)
            continue;

#ifdef USE_MSAA
        float4 sPos = g_Position.Load(sp, 0);
#else
        float4 sPos = g_Position.Load(int3(sp, 0));
#endif
        if (sPos.z <= 0.001f)
            continue;

        float3 sN = UnpackGBufNormal(sPos.xy);
        float wDepth = exp(-abs(sPos.z - centerZ) * invDepthSigma);
        float wNorm = pow(saturate(dot(centerN, sN)), isHud ? 4.0f : 12.0f);
        float wRough = exp(-abs(sMeta.g - roughness) * 6.0f);
        float w = kBase[i] * wDepth * wNorm * wRough;

        float3 sRgb = g_SsrRaw.Load(int3(sp, 0)).rgb;
        if (!isMirrorPuddle)
        {
            float sw = w * lerp(0.25f, 1.0f, spatialMix);
            sumRgb += sRgb * sw;
            sumW += sw;
        }

        m1 += sRgb * w;
        m2 += sRgb * sRgb * w;
        mW += w;
    }

    float3 spatialRgb = isMirrorPuddle ? centerRaw.rgb : (sumRgb / max(sumW, 1e-4f));
    float3 mean = m1 / max(mW, 1e-4f);
    float3 stddev = sqrt(max(m2 / max(mW, 1e-4f) - mean * mean, 0.0f));

    float3 resolved = spatialRgb;
    float temporalMax = isMirrorPuddle ? min(vSsrConfig.z, 0.42f) : vSsrConfig.z;

    // Reflection-parallax temporal reprojection using reflected hit distance (prevents puddle smearing)
    if (temporalMax > 0.001f && !isHud)
    {
        float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
        float3 viewPos = ReconstructViewPos(uv, centerZ);
        float hitDist = meta.a * 50.0f;
        float3 reprojViewPos = viewPos + normalize(viewPos) * hitDist;
        float3 worldPos = mul(float4(reprojViewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);

        if (prevClip.w > 0.05f)
        {
            float2 prevNdc = prevClip.xy / prevClip.w;
            float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            if (all(prevUv > 0.004f) && all(prevUv < 0.996f))
            {
                float4 hist = g_SsrHistory.SampleLevel(g_SmpLinear, prevUv, 0.0f);
                if (!any(isnan(hist)) && !any(isinf(hist)) && hist.a > 0.01f)
                {
                    float clampSigma = isMirrorPuddle ? 0.95f : 1.4f;
                    float3 clipMin = max(mean - stddev * clampSigma, 0.0f);
                    float3 clipMax = mean + stddev * clampSigma + 0.015f;
                    float3 clampedHist = clamp(hist.rgb, clipMin, clipMax);

                    float2 velPx = abs(prevUv - uv) * vScreenParams.xy;
                    float velReject = saturate(1.0f - length(velPx) * (isMirrorPuddle ? 0.05f : 0.025f));
                    float wBlend = temporalMax * velReject;
                    resolved = lerp(resolved, clampedHist, wBlend);
                }
            }
        }
    }

    if (any(isnan(resolved)) || any(isinf(resolved)))
        resolved = float3(0.0f, 0.0f, 0.0f);

    g_SsrResolved[id.xy] = float4(clamp(resolved, 0.0f, 16.0f), saturate(reflectWeight));
}
