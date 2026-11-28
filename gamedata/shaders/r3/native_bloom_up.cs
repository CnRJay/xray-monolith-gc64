#include "native_common.hlsli"

Texture2D<float4> g_BloomLow  : register(t0);
Texture2D<float4> g_BloomHigh : register(t1);
SamplerState g_SmpLinear      : register(s0);

RWTexture2D<float4> g_BloomOut : register(u0);

// 9-tap progressive tent filter upsample (energy-conserving Dual-Kawase pyramid)
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dstDims = uint2(vBloomPass.zw);
    if (any(id.xy >= dstDims))
        return;

    float2 invLow = 1.0f / max(vBloomPass.xy, 1.0f);
    float2 uv = (float2(id.xy) + 0.5f) / max(vBloomPass.zw, 1.0f);
    float r = clamp(vBloomParams.w, 0.5f, 2.5f);
    float2 d = invLow * r;

    float3 sum = float3(0.0f, 0.0f, 0.0f);
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2(-d.x, -d.y), 0.0f).rgb * 1.0f;
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2( 0.0f, -d.y), 0.0f).rgb * 2.0f;
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2( d.x, -d.y), 0.0f).rgb * 1.0f;

    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2(-d.x,  0.0f), 0.0f).rgb * 2.0f;
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv,                       0.0f).rgb * 4.0f;
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2( d.x,  0.0f), 0.0f).rgb * 2.0f;

    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2(-d.x,  d.y), 0.0f).rgb * 1.0f;
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2( 0.0f,  d.y), 0.0f).rgb * 2.0f;
    sum += g_BloomLow.SampleLevel(g_SmpLinear, uv + float2( d.x,  d.y), 0.0f).rgb * 1.0f;

    float3 upsampled = sum * (1.0f / 16.0f);
    float3 high = g_BloomHigh.Load(int3(id.xy, 0)).rgb;

    float3 res = high * 0.45f + upsampled * 0.65f;
    if (any(isnan(res)) || any(isinf(res)))
        res = float3(0.0f, 0.0f, 0.0f);

    g_BloomOut[id.xy] = float4(max(res, 0.0f), 1.0f);
}
