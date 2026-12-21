#include "native_gi_common.hlsli"

// Pass 1A: Toroidal slice eviction (prevents wraparound ghosting as player moves),
// gentle temporal decay, and off-screen dynamic light relighting for populated voxels.

Texture3D<float4>           tRadPrev  : register(t0);
Texture3D<float4>           tNormPrev : register(t1);
StructuredBuffer<SWgiLight> tLights   : register(t2);

RWTexture3D<float4> uRadOut  : register(u0);
RWTexture3D<float4> uNormOut : register(u1);

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= WGI_GRID_XZ || id.y >= WGI_GRID_Y || id.z >= WGI_GRID_XZ)
        return;

    // Full clear on level load / camera teleport
    if (vCascadeSel.y > 0.5f)
    {
        uRadOut[id] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        uNormOut[id] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    uint cascade = uint(vCascadeSel.x + 0.5f);
    float3 worldPos = WGI_TexelToWorld(id, cascade);

    // Check whether this toroidal slot crossed the previous clipmap boundary
    float3 prevOrigin = WGI_ClipPrevOrigin(cascade);
    float3 vSize = WGI_VoxelSize(cascade);
    float3 halfWorld = float3(float(WGI_GRID_XZ) * 0.5f, float(WGI_GRID_Y) * 0.5f, float(WGI_GRID_XZ) * 0.5f) * vSize;
    float3 deltaPrev = abs(worldPos - prevOrigin);
    if (any(deltaPrev >= halfWorld - vSize * 0.5f))
    {
        uRadOut[id] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        uNormOut[id] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float4 rad = tRadPrev.Load(int4(id, 0));
    float4 nrm = tNormPrev.Load(int4(id, 0));
    if (any(isnan(rad)) || any(isinf(rad))) rad = float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (any(isnan(nrm)) || any(isinf(nrm))) nrm = float4(0.0f, 0.0f, 0.0f, 0.0f);

    // Smooth temporal persistence so off-screen rooms & campfires remain lit in world-space memory
    float decay = clamp(vCascadeSel.w, 0.80f, 0.998f);
    rad.rgb *= decay;
    rad.a   *= vCascadeSel.z;
    nrm.w   *= vCascadeSel.z;

    // Re-illuminate populated solid voxels from live dynamic lights (even when completely behind the camera!)
    uint numLights = min(uint(vParams.z), 48u);
    if (rad.a > 0.06f && numLights > 0u)
    {
        float3 vN = nrm.xyz;
        float nLenSq = dot(vN, vN);
        bool hasNormal = (nLenSq > 0.04f);
        if (hasNormal)
            vN *= rsqrt(nLenSq);

        float3 viewPos = mul(float4(worldPos, 1.0f), mView).xyz;
        float3 viewN = hasNormal ? normalize(mul(float4(vN, 0.0f), mView).xyz) : float3(0.0f, 1.0f, 0.0f);

        float3 dynAdd = float3(0.0f, 0.0f, 0.0f);
        [loop]
        for (uint k = 0u; k < numLights; ++k)
        {
            SWgiLight L = tLights[k];
            // Never inject shadowed lights (campfires, flashlights, bunker spots) without a shadow test:
            // screen-space surfel injection already captures their exact shadowed bounce from rt_Accumulator,
            // whereas unshadowed 3D injection leaks light straight through solid brick walls into dark rooms.
            if (L.spotExtra.w > 0.5f)
                continue;
            float3 toLight = L.posRange.xyz - viewPos;
            float distSq = dot(toLight, toLight);
            float range = L.posRange.w;
            float rangeSq = range * range;
            if (distSq >= rangeSq)
                continue;

            float invDist = rsqrt(max(distSq, 0.08f));
            float3 lDir = toLight * invDist;
            float ndl = hasNormal ? saturate(dot(viewN, lDir)) : 0.30f;
            if (ndl <= 0.08f)
                continue;

            float atten = saturate(1.0f - distSq / max(rangeSq, 1e-3f));
            atten = (atten * atten) / (1.0f + distSq * 0.45f);

            if (L.colorType.w > 0.5f)
            {
                float cosAng = dot(-lDir, L.dirCone.xyz);
                if (cosAng <= L.dirCone.w)
                    continue;
                float cone = saturate((cosAng - L.dirCone.w) * L.spotExtra.x);
                atten *= cone * cone;
            }

            // Modulate with conservative diffuse albedo approximation for subtle off-screen persistence
            dynAdd += min(L.colorType.rgb * (atten * ndl * 0.14f), float3(0.85f, 0.85f, 0.85f));
        }

        // Inject smoothly without runaway accumulation
        rad.rgb = max(rad.rgb, min(dynAdd, float3(1.4f, 1.4f, 1.4f)));
    }

    uRadOut[id] = clamp(rad, float4(0.0f, 0.0f, 0.0f, 0.0f), float4(8.0f, 8.0f, 8.0f, 1.0f));
    uNormOut[id] = nrm;
}
