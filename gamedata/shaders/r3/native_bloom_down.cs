#include "native_common.hlsli"

Texture2D<float4> g_BloomSrc : register(t0);
// Mip 0 only. Unbound slots read as zero, which leaves the scene highlights untouched.
Texture2D<float4> g_Emissive : register(t1); // self-lit surfaces
Texture2D<float2> g_HiZ      : register(t2); // sky and HUD hold HIZ_SKY_DEPTH
Texture2D<float4> g_MotionVectors : register(t3); // b = HUD tag
SamplerState g_SmpLinear     : register(s0);

RWTexture2D<float4> g_BloomDst : register(u0);

float3 SanitizeTap(float3 c)
{
    // max(NaN, 0) -> 0 per DXBC/IEEE maxNum, then min clamps +Inf cleanly even without /Gis
    c = max(c, 0.0f);
    return min(c, 12.0f);
}

// The scene is already tonemapped and clipped to display range, so white caps at 1.0 and a plain
// threshold never sees a highlight. Undo the shoulder to recover how far above white it was.
float3 ExpandHighlights(float3 c)
{
    c = saturate(max(c, 0.0f));
    float3 lin = (c <= 0.04045f) ? (c / 12.92f) : pow((c + 0.055f) / 1.055f, 2.4f);
    float q = max(lin.r, max(lin.g, lin.b));
    if (q <= 0.8f)
        return lin;
    float p = min(0.04f / max(1.0f - q, 1e-4f) + 0.6f, 12.0f);
    return lin * (p / q);
}

float KarisWeight(float3 c)
{
    float l = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    return 1.0f / (1.0f + max(l, 0.0f));
}

float3 SoftThreshold(float3 c, float threshold, float knee)
{
    c = SanitizeTap(c);
    float br = max(c.r, max(c.g, c.b));
    float rq = clamp(br - threshold + knee, 0.0f, 2.0f * knee);
    rq = (rq * rq) / max(4.0f * knee, 1e-5f);
    float contrib = max(rq, br - threshold) / max(br, 1e-4f);
    return c * max(contrib, 0.0f);
}

// 13-tap Call of Duty / Jimenez downsample with 5-group Karis average on mip 0
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dstDims = uint2(vBloomPass.zw);
    if (any(id.xy >= dstDims))
        return;

    float2 invSrc = 1.0f / max(vBloomPass.xy, 1.0f);
    float2 uv = (float2(id.xy) + 0.5f) / max(vBloomPass.zw, 1.0f);

    float3 a = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2(-2.0f, -2.0f) * invSrc, 0.0f).rgb);
    float3 b = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 0.0f, -2.0f) * invSrc, 0.0f).rgb);
    float3 c = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 2.0f, -2.0f) * invSrc, 0.0f).rgb);

    float3 d = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2(-1.0f, -1.0f) * invSrc, 0.0f).rgb);
    float3 e = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 1.0f, -1.0f) * invSrc, 0.0f).rgb);

    float3 f = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2(-2.0f,  0.0f) * invSrc, 0.0f).rgb);
    float3 g = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv,                                 0.0f).rgb);
    float3 h = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 2.0f,  0.0f) * invSrc, 0.0f).rgb);

    float3 i = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2(-1.0f,  1.0f) * invSrc, 0.0f).rgb);
    float3 j = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 1.0f,  1.0f) * invSrc, 0.0f).rgb);

    float3 k = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2(-2.0f,  2.0f) * invSrc, 0.0f).rgb);
    float3 l = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 0.0f,  2.0f) * invSrc, 0.0f).rgb);
    float3 m = SanitizeTap(g_BloomSrc.SampleLevel(g_SmpLinear, uv + float2( 2.0f,  2.0f) * invSrc, 0.0f).rgb);

    float3 outColor;
    if (vMisc.z > 0.5f)
    {
        // Mip 0: soft-knee extraction + 5-group Karis average kills sub-pixel specular fireflies
        float thr = vBloomParams.x;
        float knee = vBloomParams.y;

        a = ExpandHighlights(a); b = ExpandHighlights(b); c = ExpandHighlights(c);
        d = ExpandHighlights(d); e = ExpandHighlights(e);
        f = ExpandHighlights(f); g = ExpandHighlights(g); h = ExpandHighlights(h);
        i = ExpandHighlights(i); j = ExpandHighlights(j);
        k = ExpandHighlights(k); l = ExpandHighlights(l); m = ExpandHighlights(m);

        // Lamps, screens and anomalies glow even when they are dimmer than the threshold
        uint2 srcPix = min(uint2(uv * vBloomPass.xy), uint2(vBloomPass.xy) - 1u);
        bool isHud = IsAtmosHudTag(g_MotionVectors.Load(int3(srcPix, 0)).b);
        bool isSky = !isHud && g_HiZ.Load(int3(srcPix, 0)).x >= HIZ_SKY_DEPTH * 0.99f;

        float4 em = g_Emissive.SampleLevel(g_SmpLinear, uv + float2(-1.0f, -1.0f) * invSrc, 0.0f)
                  + g_Emissive.SampleLevel(g_SmpLinear, uv + float2( 1.0f, -1.0f) * invSrc, 0.0f)
                  + g_Emissive.SampleLevel(g_SmpLinear, uv + float2(-1.0f,  1.0f) * invSrc, 0.0f)
                  + g_Emissive.SampleLevel(g_SmpLinear, uv + float2( 1.0f,  1.0f) * invSrc, 0.0f);
        float emWeight = saturate((max(em.r, max(em.g, em.b)) + em.a) * 0.25f) * (isHud ? 0.01f : 1.0f);
        float3 emissive = min((d + e + i + j) * (0.25f * 3.0f * emWeight), 12.0f);

        a = SoftThreshold(a, thr, knee); b = SoftThreshold(b, thr, knee); c = SoftThreshold(c, thr, knee);
        d = SoftThreshold(d, thr, knee); e = SoftThreshold(e, thr, knee);
        f = SoftThreshold(f, thr, knee); g = SoftThreshold(g, thr, knee); h = SoftThreshold(h, thr, knee);
        i = SoftThreshold(i, thr, knee); j = SoftThreshold(j, thr, knee);
        k = SoftThreshold(k, thr, knee); l = SoftThreshold(l, thr, knee); m = SoftThreshold(m, thr, knee);

        float3 g0 = (d + e + i + j) * 0.25f;
        float3 g1 = (a + b + f + g) * 0.25f;
        float3 g2 = (b + c + g + h) * 0.25f;
        float3 g3 = (f + g + k + l) * 0.25f;
        float3 g4 = (g + h + l + m) * 0.25f;

        float w0 = KarisWeight(g0) * 0.500f;
        float w1 = KarisWeight(g1) * 0.125f;
        float w2 = KarisWeight(g2) * 0.125f;
        float w3 = KarisWeight(g3) * 0.125f;
        float w4 = KarisWeight(g4) * 0.125f;

        outColor = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / max(w0 + w1 + w2 + w3 + w4, 1e-4f);
        outColor = max(outColor * (isSky ? vMisc.w : 1.0f), emissive);
    }
    else
    {
        outColor  = (d + e + i + j) * 0.125f;
        outColor += (a + c + k + m) * 0.03125f;
        outColor += (b + f + h + l) * 0.0625f;
        outColor += g * 0.125f;
    }

    if (any(isnan(outColor)) || any(isinf(outColor)))
        outColor = float3(0.0f, 0.0f, 0.0f);

    g_BloomDst[id.xy] = float4(max(outColor, 0.0f), 1.0f);
}
