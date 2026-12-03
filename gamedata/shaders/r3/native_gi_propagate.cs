#include "native_gi_common.hlsli"

// Pass 2: Anisotropic 6-neighbor 3D Radiance Propagation (Multi-Bounce Diffusion).
// Propagates bounced light cleanly through open air and doorways while blocking light
// transmission across opposing-normal solid walls (prevents bunker/room light leaks).

Texture3D<float4>   tRadIn   : register(t0);
Texture3D<float4>   tNormIn  : register(t1);
RWTexture3D<float4> uRadOut  : register(u0);

static const int3 kDirs[6] = {
    int3( 1,  0,  0),
    int3(-1,  0,  0),
    int3( 0,  1,  0),
    int3( 0, -1,  0),
    int3( 0,  0,  1),
    int3( 0,  0, -1)
};

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= WGI_GRID_XZ || id.y >= WGI_GRID_Y || id.z >= WGI_GRID_XZ)
        return;

    float4 centerRad = tRadIn.Load(int4(id, 0));
    float4 centerNrm = tNormIn.Load(int4(id, 0));
    bool isSolid = (centerRad.a > 0.12f);
    float3 cN = centerNrm.xyz;
    float cNLenSq = dot(cN, cN);
    bool hasCN = isSolid && (cNLenSq > 0.04f);
    if (hasCN)
        cN *= rsqrt(cNLenSq);

    uint3 mask = uint3(WGI_GRID_XZ - 1u, WGI_GRID_Y - 1u, WGI_GRID_XZ - 1u);
    float3 gatherSum = float3(0.0f, 0.0f, 0.0f);
    float weightSum = 0.0f;

    [unroll]
    for (int d = 0; d < 6; ++d)
    {
        uint3 nid = (id + uint3(kDirs[d] + int3(WGI_GRID_XZ, WGI_GRID_Y, WGI_GRID_XZ))) & mask;
        float4 nRad = tRadIn.Load(int4(nid, 0));
        float4 nNrm = tNormIn.Load(int4(nid, 0));

        float3 dirToNeighbor = float3(kDirs[d]);
        float w = 1.0f;

        // If center is a solid surface, only gather from the front hemisphere of centerN (no rear-wall bleed)
        if (hasCN)
        {
            float front = dot(cN, dirToNeighbor);
            if (front <= 0.0f)
                continue;
            w *= saturate(front);
        }

        // If neighbor is a solid surface facing AWAY from center, block transmission through that wall!
        if (nRad.a > 0.20f)
        {
            float nLenSq = dot(nNrm.xyz, nNrm.xyz);
            if (nLenSq > 0.04f)
            {
                float3 nN = nNrm.xyz * rsqrt(nLenSq);
                float facing = dot(nN, -dirToNeighbor);
                if (facing < 0.05f)
                    continue;
                w *= saturate(facing);
            }
        }

        gatherSum += nRad.rgb * w;
        weightSum += w;
    }

    float3 diffused = (weightSum > 1e-3f) ? (gatherSum / max(weightSum, 2.8f)) : float3(0.0f, 0.0f, 0.0f);

    // Energy-conserving propagation:
    // - Solid voxels retain their direct injected exitance + subtle secondary bounce (< 1.0 prevents runaway!)
    // - Empty air voxels transport bounced light smoothly through open rooms without leaking around corners
    float bounceGain = clamp(vCascadeSel.z * 0.72f, 0.15f, 0.56f);
    float3 outRgb = isSolid
        ? max(centerRad.rgb, diffused * (bounceGain * 0.45f))
        : lerp(centerRad.rgb * 0.55f, diffused * bounceGain, 0.65f);

    uRadOut[id] = float4(clamp(outRgb, 0.0f, 6.0f), centerRad.a);
}
