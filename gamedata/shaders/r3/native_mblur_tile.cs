#include "native_post_common.hlsli"

Texture2D<float4> tMotionVec : register(t0);
SamplerState smpLinearClamp  : register(s0);
RWTexture2D<float2> uTileMax : register(u0);

// McGuire Tile-Max velocity reduction (16x16 tiles -> dominant motion vector per tile)
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 tile = dtid.xy;
    uint tw = (uint)vTileParams.x;
    uint th = (uint)vTileParams.y;
    if (tile.x >= tw || tile.y >= th)
        return;

    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    uint2 basePix = tile * 16u;

    float2 maxVel = float2(0.0f, 0.0f);
    float maxLenSq = 0.0f;

    // Stride-2 sub-grid (8x8 taps per 16x16 tile) UV-sampled for DLSS/FSR resolution independence
    for (uint y = 0; y < 16; y += 2)
    {
        uint py = min(basePix.y + y, h - 1u);
        for (uint x = 0; x < 16; x += 2)
        {
            uint px = min(basePix.x + x, w - 1u);
            float2 suv = (float2(px, py) + 0.5f) * vScreenParams.zw;
            float4 mv = tMotionVec.SampleLevel(smpLinearClamp, suv, 0);
            // Ignore PIP reactive lens pixels in tile max
            if (mv.w > 0.95f && vVisorEnv.w > 0.5f)
                continue;
            float2 v = mv.xy;
            float lenSq = dot(v, v);
            if (lenSq > maxLenSq)
            {
                maxLenSq = lenSq;
                maxVel = v;
            }
        }
    }

    uTileMax[tile] = maxVel;
}
