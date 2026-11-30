#include "native_post_common.hlsli"

Texture2D<float4> tSceneColor : register(t0);
Texture2D<float2> tCocDepth   : register(t1);
Texture3D<float4> tSTBN       : register(t2);

SamplerState smpLinearClamp : register(s0);

RWTexture2D<float4> uSceneOut : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    if (pix.x >= w || pix.y >= h)
        return;

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float4 centerCol = tSceneColor.Load(int3(pix, 0));
    float2 centerCocZ = tCocDepth.Load(int3(pix, 0));
    float centerCoc = centerCocZ.x;
    float centerZ = centerCocZ.y;
    float absCenterCoc = abs(centerCoc);

    float maxRadiusPx = clamp(vDofParams1.z, 2.0f, 20.0f);
    // Early-out sharp pixels only after checking tiny foreground bleed possibility
    if (absCenterCoc < 0.015f && vDofParams2.z <= 0.01f)
    {
        uSceneOut[pix] = centerCol;
        return;
    }

    float4 noise = NP_SampleSTBN(tSTBN, pix, (uint)vMblurParams.z);
    float startAngle = noise.x * (2.0f * NP_PI);

    // 16-tap Vogel/Golden-Angle circular Bokeh disk with depth-gated foreground bleed prevention
    float3 accumCol = centerCol.rgb;
    float accumWeight = 1.0f;

    float sampleRadiusPx = max(absCenterCoc, 0.25f * saturate(vDofParams2.z)) * maxRadiusPx;
    [unroll]
    for (int i = 0; i < 16; ++i)
    {
        float rNorm = sqrt((float(i) + 0.5f) / 16.0f);
        float theta = float(i) * NP_GOLDEN_ANGLE + startAngle;
        float sA, cA;
        sincos(theta, sA, cA);
        float2 offsetUV = float2(cA, sA) * (rNorm * sampleRadiusPx) * vScreenParams.zw;
        float2 sUV = saturate(uv + offsetUV);

        float2 sCocZ = tCocDepth.SampleLevel(smpLinearClamp, sUV, 0);
        float sCoc = sCocZ.x;
        float sZ = sCocZ.y;
        float absSCoc = abs(sCoc);

        // Foreground samples (closer than center and blurred) may bleed over background;
        // background samples must NOT bleed over sharp foreground weapon/sights!
        float fgBleed = (sCoc < -0.02f && sZ < centerZ - 0.05f) ? saturate(absSCoc * 1.35f) : 0.0f;
        float bgAccept = (sZ >= centerZ - 0.15f) ? saturate(min(absCenterCoc, absSCoc) * 2.0f) : 0.0f;
        float tapW = max(fgBleed, bgAccept);

        // Skip taps outside the sample's own CoC radius
        float requiredR = max(absCenterCoc, fgBleed);
        tapW *= smoothstep(requiredR + 0.08f, requiredR - 0.08f, rNorm * (sampleRadiusPx / max(maxRadiusPx, 1.0f)));

        if (tapW > 0.001f)
        {
            float3 sCol = tSceneColor.SampleLevel(smpLinearClamp, sUV, 0).rgb;
            // Subtle bokeh highlight weighting for specular lights
            float luma = dot(sCol, float3(0.2126f, 0.7152f, 0.0722f));
            float bokehW = tapW * (1.0f + saturate(luma - 0.85f) * 0.45f);
            accumCol += sCol * bokehW;
            accumWeight += bokehW;
        }
    }

    uSceneOut[pix] = float4(accumCol / max(accumWeight, 1e-4f), centerCol.a);
}
