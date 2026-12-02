#include "native_common.hlsli"

Texture2D<float4>   g_GtaoRaw     : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t1);
Texture2DMS<float4> g_MotionVectors : register(t3);
#else
Texture2D<float4>   g_Position      : register(t1);
Texture2D<float4>   g_MotionVectors : register(t3);
#endif
Texture2D<float4>   g_GtaoHistory   : register(t2);

SamplerState g_SmpLinear : register(s0);

RWTexture2D<float4> g_GtaoResolved : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

#ifdef USE_MSAA
    float4 centerPos = g_Position.Load(int2(id.xy), 0);
    float hudMask = g_MotionVectors.Load(int2(id.xy), 0).b;
#else
    float4 centerPos = g_Position.Load(int3(id.xy, 0));
    float hudMask = g_MotionVectors.Load(int3(id.xy, 0)).b;
#endif
    float centerZ = centerPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_GtaoResolved[id.xy] = float4(0.5f, 0.5f, 1.0f, 1.0f);
        return;
    }

    float3 centerN = UnpackGBufNormal(centerPos.xy);
    float4 centerVal = g_GtaoRaw.Load(int3(id.xy, 0));

    float depthSigma = max(centerZ * 0.03f, 0.02f);
    float invDepthSigma = 1.0f / depthSigma;

    float4 sumVal = centerVal * 2.0f;
    float sumWeight = 2.0f;
    float minAO = centerVal.a;
    float maxAO = centerVal.a;

    static const int2 kOffsets[8] = {
        int2(-1, -1), int2(0, -1), int2(1, -1),
        int2(-1,  0),              int2(1,  0),
        int2(-1,  1), int2(0,  1), int2(1,  1)
    };
    static const float kSpatial[8] = {
        0.55f, 1.0f, 0.55f,
        1.0f,        1.0f,
        0.55f, 1.0f, 0.55f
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
        float wNorm = pow(saturate(dot(centerN, sN)), 6.0f);
        float w = kSpatial[i] * wDepth * wNorm;

        float4 sVal = g_GtaoRaw.Load(int3(sp, 0));
        sumVal += sVal * w;
        sumWeight += w;

        if (wDepth > 0.35f)
        {
            minAO = min(minAO, sVal.a);
            maxAO = max(maxAO, sVal.a);
        }
    }

    float4 filtered = sumVal / max(sumWeight, 1e-4f);

    // Lightweight temporal stabilization with tight spatial neighborhood clamping (zero ghosting)
    float temporalWeight = vGtaoExtra.z;
    if (temporalWeight > 0.001f && hudMask <= 0.5f)
    {
        float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
        float3 viewPos = ReconstructViewPos(uv, centerZ);
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
        if (prevClip.w > 0.05f)
        {
            float2 prevNdc = prevClip.xy / prevClip.w;
            float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            if (all(prevUv > 0.002f) && all(prevUv < 0.998f))
            {
                float4 hist = g_GtaoHistory.SampleLevel(g_SmpLinear, prevUv, 0.0f);
                if (!any(isnan(hist)) && !any(isinf(hist)))
                {
                    float pad = 0.06f;
                    hist.a = clamp(hist.a, saturate(minAO - pad), saturate(maxAO + pad));
                    float2 vel = abs(prevUv - uv) * vScreenParams.xy;
                    float velReject = saturate(1.0f - length(vel) * 0.03f);
                    float wBlend = temporalWeight * velReject;
                    filtered.a = lerp(filtered.a, hist.a, wBlend);
                    filtered.rgb = normalize(lerp(filtered.rgb * 2.0f - 1.0f, hist.rgb * 2.0f - 1.0f, wBlend * 0.6f)) * 0.5f + 0.5f;
                }
            }
        }
    }

    g_GtaoResolved[id.xy] = float4(saturate(filtered.rgb), saturate(filtered.a));
}
