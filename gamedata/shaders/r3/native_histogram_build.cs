#include "native_common.hlsli"

// 256-Bin Center-Weighted Log-Luminance Histogram Builder
// Reads rt_Bloom_1 (256x256) RGB using X-Ray's exact luminance scale (LUMINANCE_VECTOR * def_hdr)

Texture2D<float4>   g_BloomLum  : register(t0);
RWByteAddressBuffer g_Histogram : register(u0);

static const float HIST_MIN_LOG = -8.0f;
static const float HIST_MAX_LOG =  4.0f;
static const float HIST_INV_RANGE = 1.0f / (HIST_MAX_LOG - HIST_MIN_LOG);

groupshared uint gs_Hist[256];

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint gIdx : SV_GroupIndex)
{
    gs_Hist[gIdx] = 0u;
    GroupMemoryBarrierWithGroupSync();

    if (all(id.xy < 256u))
    {
        float3 rgb = max(g_BloomLum.Load(int3(id.xy, 0)).rgb, 0.0f);
        // Matches stock bloom_luminance_1.ps: dot(source, LUMINANCE_VECTOR * def_hdr) where def_hdr = 3.0
        float lum = dot(rgb, float3(0.3f, 0.38f, 0.22f) * 3.0f);
        float2 uv = (float2(id.xy) + 0.5f) * (1.0f / 256.0f);
        // Balanced center-weighted metering matching stock X-Ray luminance calibration while keeping
        // enough sky contribution so bright mornings/daylight skies never overexpose hands, foliage, or terrain.
        float2 d = float2(uv.x * 2.0f - 1.0f, (uv.y - 0.50f) * 2.0f);
        float skyDamp = lerp(0.75f, 1.0f, smoothstep(0.05f, 0.30f, uv.y));
        float w = exp(-dot(d, d) * 0.55f) * skyDamp;
        uint weightInt = max(1u, uint(w * 16.0f + 0.5f));

        if (isfinite(lum) && lum > 1e-5f)
        {
            float logLum = clamp((log2(lum) - HIST_MIN_LOG) * HIST_INV_RANGE, 0.0f, 1.0f);
            uint bin = min(255u, uint(logLum * 254.0f + 1.0f));
            InterlockedAdd(gs_Hist[bin], weightInt);
        }
        else
        {
            // Keep dark/zero 8-bit pixels center-weighted in bin 0 so sparse bright anomaly particles
            // on a dark scene cannot monopolize the histogram and cause a runaway blackout collapse.
            InterlockedAdd(gs_Hist[0], weightInt);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    uint count = gs_Hist[gIdx];
    if (count > 0u)
        g_Histogram.InterlockedAdd(gIdx * 4u, count);
}
