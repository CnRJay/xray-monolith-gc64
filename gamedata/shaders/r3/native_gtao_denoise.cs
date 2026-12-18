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
    float4 mvCenter  = g_MotionVectors.Load(int2(id.xy), 0);
#else
    float4 centerPos = g_Position.Load(int3(id.xy, 0));
    float4 mvCenter  = g_MotionVectors.Load(int3(id.xy, 0));
#endif
    float centerZ = centerPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_GtaoResolved[id.xy] = float4(0.0f, 0.5f, 1.0f, 1.0f);
        return;
    }

    bool isHud = IsAtmosHudTag(mvCenter.b);
    bool isSkinned = (!isHud) && (abs(mvCenter.b + 0.7f) < 0.05f);

    float3 centerN = UnpackGBufNormal(centerPos.xy);
    int2 halfDims = max(int2(vHalfScreenParams.xy), int2(1, 1));
    int2 baseHp = clamp(int2(id.xy >> 1), int2(0, 0), halfDims - 1);
    float4 fallbackVal = g_GtaoRaw.Load(int3(baseHp, 0));

    float depthSigma = max(centerZ * 0.03f, 0.02f);
    float invDepthSigma = 1.0f / depthSigma;

    float4 sumVal = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float sumWeight = 0.0f;
    float minAO = 1.0f;
    float maxAO = 0.0f;
    bool hasValidAoBounds = false;

    // Full-res 3x3 half-res joint depth+normal bilateral upsample.
    // Never cross HUD/world boundaries so HUD weapons never bleed AO halos onto nearby walls or ground.
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2 hp = clamp(baseHp + int2(dx, dy), int2(0, 0), halfDims - 1);
            int2 sp = min(hp * 2, int2(dims) - 1);
#ifdef USE_MSAA
            float4 sPos = g_Position.Load(sp, 0);
            float  sMvZ = g_MotionVectors.Load(sp, 0).b;
#else
            float4 sPos = g_Position.Load(int3(sp, 0));
            float  sMvZ = g_MotionVectors.Load(int3(sp, 0)).b;
#endif
            float sZ = sPos.z;
            if (sZ <= 0.001f || IsAtmosHudTag(sMvZ) != isHud)
                continue;

            float3 sN = UnpackGBufNormal(sPos.xy);
            float wDepth = exp(-abs(sZ - centerZ) * invDepthSigma);
            float wNorm = pow(saturate(dot(centerN, sN)), 6.0f);
            float2 dPx = float2(sp - int2(id.xy));
            float wSpatial = exp(-dot(dPx, dPx) * 0.14f);
            float w = wSpatial * wDepth * wNorm;

            float4 sVal = g_GtaoRaw.Load(int3(hp, 0));
            sumVal += sVal * w;
            sumWeight += w;

            if (wDepth > 0.35f)
            {
                minAO = min(minAO, sVal.a);
                maxAO = max(maxAO, sVal.a);
                hasValidAoBounds = true;
            }
        }
    }

    float4 filtered = (sumWeight > 1e-4f) ? (sumVal / sumWeight) : fallbackVal;
    if (!hasValidAoBounds)
    {
        minAO = filtered.a;
        maxAO = filtered.a;
    }

    // Depth-rejected + motion-vector temporal stabilization (zero ghost trails behind moving guns or walking NPCs).
    // .r stores signed linear viewZ (negative for HUD, positive for world, 0 for sky/invalid).
    float temporalWeight = vGtaoExtra.z;
    if (temporalWeight > 0.001f && !isHud && !isSkinned)
    {
        float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
        float3 viewPos = ReconstructViewPos(uv, centerZ);
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
        if (prevClip.w > 0.05f)
        {
            float2 prevUv;
            if (dot(mvCenter.xy, mvCenter.xy) > 1e-10f)
            {
                prevUv = uv - mvCenter.xy;
            }
            else
            {
                float2 prevNdc = prevClip.xy / prevClip.w;
                prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            }

            if (all(prevUv > 0.0005f) && all(prevUv < 0.9995f))
            {
                // Verify 2x2 footprint in history buffer: reject immediately if any tap was HUD, sky,
                // or a different depth (e.g., gun/character disocclusion).
                float2 fPix = prevUv * float2(dims) - 0.5f;
                int2 p0 = clamp(int2(floor(fPix)), int2(0, 0), int2(dims) - 1);
                int2 p1 = min(p0 + int2(1, 1), int2(dims) - 1);
                float d00 = g_GtaoHistory.Load(int3(p0.x, p0.y, 0)).r;
                float d10 = g_GtaoHistory.Load(int3(p1.x, p0.y, 0)).r;
                float d01 = g_GtaoHistory.Load(int3(p0.x, p1.y, 0)).r;
                float d11 = g_GtaoHistory.Load(int3(p1.x, p1.y, 0)).r;

                float expectedPrevZ = prevClip.w;
                float minHistZ = min(min(d00, d10), min(d01, d11));
                float maxHistZ = max(max(d00, d10), max(d01, d11));
                float maxDepthErr = max(abs(minHistZ - expectedPrevZ), abs(maxHistZ - expectedPrevZ))
                                  / max(expectedPrevZ, 0.25f);

                if (minHistZ > 0.001f && maxDepthErr < 0.08f)
                {
                    float4 hist = g_GtaoHistory.SampleLevel(g_SmpLinear, prevUv, 0.0f);
                    if (!any(isnan(hist)) && !any(isinf(hist)))
                    {
                        float pad = 0.02f;
                        hist.a = clamp(hist.a, saturate(minAO - pad), saturate(maxAO + pad));
                        float2 vel = abs(prevUv - uv) * vScreenParams.xy;
                        float velReject = saturate(1.0f - length(vel) * 0.04f);
                        float depthReject = 1.0f - smoothstep(0.03f, 0.08f, maxDepthErr);
                        float wBlend = temporalWeight * velReject * depthReject;
                        filtered.a = lerp(filtered.a, hist.a, wBlend);
                    }
                }
            }
        }
    }

    float signedZ = isHud ? -centerZ : centerZ;
    g_GtaoResolved[id.xy] = float4(signedZ, saturate(filtered.gb), saturate(filtered.a));
}
