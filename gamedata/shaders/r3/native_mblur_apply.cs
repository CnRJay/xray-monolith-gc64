#include "native_post_common.hlsli"

Texture2D<float4> tSceneColor : register(t0);
#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition : register(t1);
#else
Texture2D<float4> tPosition   : register(t1);
#endif
Texture2D<float4> tMotionVec  : register(t2);
Texture2D<float2> tTileMax    : register(t3);
Texture3D<float4> tSTBN       : register(t4);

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

    float4 centerCol = tSceneColor.Load(int3(pix, 0));
#ifdef MSAA_SAMPLES
    float centerZ = tPosition.Load(int2(pix), 0).z;
#else
    float centerZ = tPosition.Load(int3(pix, 0)).z;
#endif
    float2 uv0 = (float2(pix) + 0.5f) * vScreenParams.zw;
    float4 centerMv = tMotionVec.SampleLevel(smpLinearClamp, uv0, 0);

    // Strictly exclude HUD weapon/hands (viewZ < hudDepthCutoff) and PIP scope lens glass
    if ((centerZ > 0.005f && centerZ < vMblurParams.w) || (centerMv.w > 0.95f && vVisorEnv.w > 0.5f))
    {
        uSceneOut[pix] = centerCol;
        return;
    }

    // 3x3 NeighborMax from TileMax texture
    int2 tile = int2(pix / 16u);
    int2 maxTile = int2((int)vTileParams.x - 1, (int)vTileParams.y - 1);
    float2 domVel = float2(0.0f, 0.0f);
    float domLenSq = 0.0f;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2 nt = clamp(tile + int2(dx, dy), int2(0, 0), maxTile);
            float2 tv = tTileMax.Load(int3(nt, 0));
            float l2 = dot(tv, tv);
            if (l2 > domLenSq)
            {
                domLenSq = l2;
                domVel = tv;
            }
        }
    }

    // Scale velocity by shutter angle and clamp max blur radius in UV units
    float2 velUV = domVel * vMblurParams.x;
    float velPx = length(velUV * vScreenParams.xy);
    if (velPx < 0.75f)
    {
        uSceneOut[pix] = centerCol;
        return;
    }

    float maxPx = clamp(vMblurParams.y, 4.0f, 32.0f);
    if (velPx > maxPx)
        velUV *= (maxPx / velPx);

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float4 noise = NP_SampleSTBN(tSTBN, pix, (uint)vMblurParams.z);
    float jitter = noise.x - 0.5f;

    // 9-tap depth-aware McGuire reconstruction gather
    float3 sumCol = centerCol.rgb;
    float sumW = 1.0f;
    float cZ = (centerZ > 0.005f) ? centerZ : 1000.0f;

    [unroll]
    for (int s = -4; s <= 4; ++s)
    {
        if (s == 0)
            continue;
        float t = (float(s) + jitter) / 4.5f;
        float2 sUV = saturate(uv + velUV * t);
        int2 sPix = clamp(int2(sUV * vScreenParams.xy), int2(0, 0), int2(w - 1u, h - 1u));
#ifdef MSAA_SAMPLES
        float sZ = tPosition.Load(sPix, 0).z;
#else
        float sZ = tPosition.Load(int3(sPix, 0)).z;
#endif
        if (sZ > 0.005f && sZ < vMblurParams.w)
            continue; // never pull HUD weapon pixels into world blur

        float effSZ = (sZ > 0.005f) ? sZ : 1000.0f;
        float depthWeight = saturate(1.0f - abs(effSZ - cZ) / max(cZ * 0.25f, 0.5f));
        float sampleW = 0.25f + 0.75f * depthWeight;
        sumCol += tSceneColor.SampleLevel(smpLinearClamp, sUV, 0).rgb * sampleW;
        sumW += sampleW;
    }

    uSceneOut[pix] = float4(sumCol / max(sumW, 1e-4f), centerCol.a);
}
