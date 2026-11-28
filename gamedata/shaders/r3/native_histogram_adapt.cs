#include "native_common.hlsli"

// Single-Group 256-Bin Percentile-Trimmed Log-Luminance Auto-Exposure Adaptation
// Trims bottom 15% dark floor & top 12% glare spikes so campfires/sky glances never pump exposure

Texture2D<float4>   g_PrevLumTex  : register(t0);
RWByteAddressBuffer g_Histogram   : register(u0);
RWTexture2D<float>  g_ExposureOut : register(u1);

static const float HIST_MIN_LOG = -8.0f;
static const float HIST_MAX_LOG =  4.0f;

groupshared uint gs_Count[256];

[numthreads(256, 1, 1)]
void main(uint gIdx : SV_GroupIndex)
{
    uint c = g_Histogram.Load(gIdx * 4u);
    gs_Count[gIdx] = c;
    // Clear histogram bin in-place for the next frame
    g_Histogram.Store(gIdx * 4u, 0u);
    GroupMemoryBarrierWithGroupSync();

    if (gIdx == 0u)
    {
        float totalWeight = 0.0f;
        [loop]
        for (uint i = 1u; i < 256u; ++i)
            totalWeight += float(gs_Count[i]);

        float middleGray = max(vExposureParams.x, 0.05f);
        float lowLum = max(vExposureParams.y, 0.01f);
        float adaptDt = saturate(vExposureParams.z);
        float tmAmount = saturate(vExposureParams.w);

        float avgLum = lowLum;
        if (totalWeight > 1.0f)
        {
            // Trim darkest 15% and brightest 12% outliers
            float loCut = totalWeight * 0.15f;
            float hiCut = totalWeight * 0.88f;
            float accumW = 0.0f;
            float keptW = 0.0f;
            float keptLogSum = 0.0f;

            [loop]
            for (uint i = 1u; i < 256u; ++i)
            {
                float w = float(gs_Count[i]);
                if (w <= 0.0f)
                    continue;
                float nextW = accumW + w;
                float segLo = max(accumW, loCut);
                float segHi = min(nextW, hiCut);
                if (segHi > segLo)
                {
                    float keep = segHi - segLo;
                    float binLog = HIST_MIN_LOG + ((float(i) - 0.5f) / 255.0f) * (HIST_MAX_LOG - HIST_MIN_LOG);
                    keptLogSum += binLog * keep;
                    keptW += keep;
                }
                accumW = nextW;
            }

            if (keptW > 1e-3f)
                avgLum = exp2(keptLogSum / keptW);
        }

        // Compute X-Ray compatible exposure scale (middleGray / adapted_lum)
        float targetScale = middleGray / max(avgLum, lowLum);
        targetScale = lerp(1.0f, targetScale, tmAmount);
        targetScale = clamp(targetScale, 0.18f, 4.5f);

        float prevScale = g_PrevLumTex.Load(int3(0, 0, 0)).x;
        if (!isfinite(prevScale) || prevScale < 0.05f || prevScale > 10.0f)
            prevScale = targetScale;

        // Asymmetric human-eye adaptation: bright-to-dark dilates smoothly, dark-to-bright contracts faster
        float speedMult = (targetScale < prevScale) ? 1.55f : 0.78f;
        float alpha = saturate(1.0f - exp(-adaptDt * speedMult * 3.5f));
        float adapted = lerp(prevScale, targetScale, alpha);

        g_ExposureOut[uint2(0, 0)] = clamp(adapted, 0.18f, 4.5f);
    }
}
