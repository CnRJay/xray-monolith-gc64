#include "native_common.hlsli"

Texture2D<float2>   g_HiZSrc : register(t0);
RWTexture2D<float2> g_HiZDst : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 srcDims = uint2(vHiZParams.xy);
    uint2 dstDims = uint2(vHiZParams.zw);
    if (any(id.xy >= dstDims))
        return;

    uint2 base = id.xy * 2u;
    uint2 p00 = min(base + uint2(0u, 0u), srcDims - 1u);
    uint2 p10 = min(base + uint2(1u, 0u), srcDims - 1u);
    uint2 p01 = min(base + uint2(0u, 1u), srcDims - 1u);
    uint2 p11 = min(base + uint2(1u, 1u), srcDims - 1u);

    float2 a = g_HiZSrc.Load(int3(p00, 0));
    float2 b = g_HiZSrc.Load(int3(p10, 0));
    float2 c = g_HiZSrc.Load(int3(p01, 0));
    float2 d = g_HiZSrc.Load(int3(p11, 0));

    float mn = min(min(a.x, b.x), min(c.x, d.x));
    float mx = max(max(a.y, b.y), max(c.y, d.y));
    g_HiZDst[id.xy] = float2(mn, mx);
}
