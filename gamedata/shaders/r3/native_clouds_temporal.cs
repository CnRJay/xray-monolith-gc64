#include "native_common.hlsli"

// Half-res Temporal Reconstruction & 3x3 Neighborhood Clamp for 2x2 Checkerboard 3D Volumetric Clouds

Texture2D<float4> g_CloudRaw  : register(t0);
Texture2D<float4> g_CloudPrev : register(t1);

SamplerState g_SmpLinear : register(s0);

RWTexture2D<float4> g_CloudOut : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vCloudParams.xy);
    if (any(id.xy >= halfDims))
        return;

    static const uint kBayer4[4] = { 0u, 3u, 1u, 2u };
    uint phase = kBayer4[uint(vCloudParams.z) & 3u];
    uint pxSlot = (id.x & 1u) | ((id.y & 1u) << 1u);
    bool updatedThisFrame = (pxSlot == phase) || (vCloudParams.w <= 0.01f);

    float2 uv = (float2(id.xy) + 0.5f) / vCloudParams.xy;

    // Reproject distant sky ray (at 5000m) through previous ViewProj for rotational camera stability
    float3 viewRay = normalize(ReconstructViewPos(uv, 1.0f));
    float3 worldRay = normalize(mul(viewRay, (float3x3)mInvView));
    float3 camPos = float3(mInvView._41, mInvView._42, mInvView._43);
    float4 prevClip = mul(float4(camPos + worldRay * 5000.0f, 1.0f), mPrevViewProj);

    bool validPrev = (vCloudParams.w > 0.01f) && (prevClip.w > 0.001f);
    float2 prevUv = float2(0.5f + 0.5f * (prevClip.x / max(prevClip.w, 1e-4f)),
                           0.5f - 0.5f * (prevClip.y / max(prevClip.w, 1e-4f)));
    if (any(prevUv < 0.0f) || any(prevUv > 1.0f))
        validPrev = false;

    float4 prev = validPrev ? g_CloudPrev.SampleLevel(g_SmpLinear, prevUv, 0.0f) : float4(0.0f, 0.0f, 0.0f, 1.0f);
    if (any(isnan(prev)) || any(isinf(prev)))
        validPrev = false;

    int2 maxCoord = int2(halfDims) - 1;

    if (updatedThisFrame)
    {
        float4 cur = g_CloudRaw.Load(int3(id.xy, 0));
        if (any(isnan(cur)) || any(isinf(cur)))
            cur = float4(0.0f, 0.0f, 0.0f, 1.0f);

        if (!validPrev)
        {
            g_CloudOut[id.xy] = cur;
            return;
        }

        // Gather local 3x3 previous bounds + current sample to clamp ghosting during fast turns/weather changes
        float4 cMin = cur;
        float4 cMax = cur;
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                int2 sc = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), maxCoord);
                float4 n = g_CloudPrev.Load(int3(sc, 0));
                cMin = min(cMin, n);
                cMax = max(cMax, n);
            }
        }

        float4 pad = (cMax - cMin) * 0.15f + 0.015f;
        float4 clampedPrev = clamp(prev, max(cMin - pad, 0.0f), cMax + pad);
        // Fast disocclusion recovery when newly uncovered sky transitions from occluded clear (a~1) to real cloud
        float disocc = saturate((prev.a - cur.a - 0.08f) * 6.0f);
        float blendW = lerp(vCloudParams.w, 0.20f, disocc);
        float4 resolved = lerp(cur, clampedPrev, blendW);
        g_CloudOut[id.xy] = float4(max(resolved.rgb, 0.0f), saturate(resolved.a));
    }
    else
    {
        uint2 quadBase = id.xy & ~1u;
        uint2 freshCoord = min(quadBase + uint2(phase & 1u, (phase >> 1u) & 1u), halfDims - 1u);
        float4 fresh = g_CloudRaw.Load(int3(freshCoord, 0));
        if (any(isnan(fresh)) || any(isinf(fresh)))
            fresh = float4(0.0f, 0.0f, 0.0f, 1.0f);

        if (validPrev)
        {
            // Gently relax non-updated pixel toward freshly marched quad neighbor when disoccluded
            float disocc = saturate((prev.a - fresh.a - 0.12f) * 5.0f);
            float4 outCol = lerp(prev, fresh, disocc * 0.75f);
            g_CloudOut[id.xy] = float4(max(outCol.rgb, 0.0f), saturate(outCol.a));
        }
        else
        {
            g_CloudOut[id.xy] = float4(max(fresh.rgb, 0.0f), saturate(fresh.a));
        }
    }
}
