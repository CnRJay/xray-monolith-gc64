#include "native_lighting_common.hlsli"

#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition : register(t0);
#else
Texture2D<float4> tPosition : register(t0);
#endif
Texture2D<float4> tPcssAccum : register(t1);

RWTexture2D<float2> uPcssResolved : register(u0); // r = denoised PCSS visibility, g = far-vista (Cascade 3) coverage

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    if (pix.x >= w || pix.y >= h)
        return;

#ifdef MSAA_SAMPLES
    float4 cPos = tPosition.Load(int2(pix), 0);
#else
    float4 cPos = tPosition.Load(int3(pix, 0));
#endif
    float cZ = cPos.z;
    float4 cAcc = tPcssAccum.Load(int3(pix, 0));
    float cVis = (cAcc.y > 0.01f) ? saturate(cAcc.x / cAcc.y) : 1.0f;
    // Far-vista fraction: 0 inside Cascades 0-2, smoothly ramps to 1 in Cascade 3 (160m-480m)
    float cVista = saturate(cAcc.z);

    if (cZ <= 0.01f || cZ > 1500.0f)
    {
        uPcssResolved[pix] = float2(1.0f, 0.0f);
        return;
    }

    float3 cN = NL_UnpackNormal(cPos.xy);
    float depthSigma = max(cZ * 0.035f, 0.04f);

    // Edge-preserving 3x3 bilateral denoise to smooth 1-spp Poisson STBN noise
    float visSum = cVis * 2.0f;
    float vistaSum = cVista * 2.0f;
    float wSum = 2.0f;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0)
                continue;
            int2 np = clamp(int2(pix) + int2(dx, dy), int2(0, 0), int2(w - 1, h - 1));
#ifdef MSAA_SAMPLES
            float4 nPos = tPosition.Load(np, 0);
#else
            float4 nPos = tPosition.Load(int3(np, 0));
#endif
            float nZ = nPos.z;
            float3 nN = NL_UnpackNormal(nPos.xy);
            float wDepth = exp(-abs(nZ - cZ) / depthSigma);
            float wNorm = pow(saturate(dot(cN, nN)), 6.0f);
            float wSpatial = (abs(dx) + abs(dy) == 1) ? 1.0f : 0.65f;
            float weight = wDepth * wNorm * wSpatial;

            float4 nAcc = tPcssAccum.Load(int3(np, 0));
            float nVis = (nAcc.y > 0.01f) ? saturate(nAcc.x / nAcc.y) : 1.0f;
            visSum += nVis * weight;
            vistaSum += saturate(nAcc.z) * weight;
            wSum += weight;
        }
    }

    float invW = 1.0f / max(wSum, 1e-4f);
    uPcssResolved[pix] = float2(saturate(visSum * invW), saturate(vistaSum * invW));
}
