#ifndef NATIVE_GI_COMMON_HLSLI
#define NATIVE_GI_COMMON_HLSLI

static const float WGI_PI = 3.14159265359f;
static const uint  WGI_GRID_XZ = 64u;
static const uint  WGI_GRID_Y  = 32u;

cbuffer NativeWorldGICB : register(b0)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mProj;

    float4 vScreenParams;   // x = W, y = H, z = 1/W, w = 1/H
    float4 vHalfParams;     // x = halfW, y = halfH, z = 1/halfW, w = 1/halfH
    float4 vProjParams;     // x = P00, y = P11, z = P20, w = P21

    // World-space integer-snapped clipmap centers + voxel sizes
    // Cascade 0: 64x32x64 @ (0.5m, 0.5m, 0.5m) -> 32m x 16m x 32m
    // Cascade 1: 64x32x64 @ (2.0m, 1.5m, 2.0m) -> 128m x 48m x 128m
    float4 vClip0Origin;    // xyz = integer cell origin (world meters), w = voxelSizeXZ (0.5)
    float4 vClip0Prev;      // xyz = prev integer cell origin, w = voxelSizeY (0.5)
    float4 vClip1Origin;    // xyz = integer cell origin (world meters), w = voxelSizeXZ (2.0)
    float4 vClip1Prev;      // xyz = prev integer cell origin, w = voxelSizeY (1.5)

    float4 vSunDirWorld;    // xyz = dir TOWARD sun, w = sunActive (0/1)
    float4 vSunColor;       // rgb = linear sun radiance, w = rainDensity
    float4 vSkyColor;       // rgb = linear outdoor sky/hemi radiance, w = underground (0/1)
    float4 vParams;         // x = intensity, y = frameIdx, z = numLights, w = inject into cascade 1 this frame (0/1)
    float4 vCascadeSel;     // x = activeCascade (0/1), y = forceClear (0/1), z = propagateBounce (decay pass: occupancy decay), w = decayRate

    row_major float4x4 mPrevViewProj;
    float4 vTemporal;       // x = history weight (0 = no history), y = noise slice, zw = unused
};

// Matches SNativeClusterLightGPU from CNativeLighting (view-space positions/dirs)
struct SWgiLight
{
    float4 posRange;   // xyz = view-space position, w = range
    float4 colorType;  // xyz = linear RGB * intensity, w = type (0=point, 1=spot)
    float4 dirCone;    // xyz = view-space spot dir, w = cos(outerCone)
    float4 spotExtra;  // x = invCosDelta, y = volumetricScale, z = specularScale, w = flags
};

float3 WGI_UnpackNormal(float2 enc)
{
#if defined(GBUF_NORMAL_STEREOGRAPHIC) || defined(NATIVE_GBUF_STEREOGRAPHIC)
    float k = dot(enc, enc);
    float3 n = float3(2.0f * enc, k - 1.0f) / max(1.0f + k, 1e-6f);
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
#else
    float2 theta;
    sincos(enc.x * 3.14159f, theta.x, theta.y);
    float2 phi = float2(sqrt(max(1.0f - enc.y * enc.y, 0.0f)), enc.y);
    float3 n = float3(theta.y * phi.x, theta.x * phi.x, phi.y);
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
#endif
}

float WGI_UnpackHemi(float mtlHemi)
{
    float he = float((asuint(mtlHemi) >> 13u) & 255u) * (1.0f / 254.8f);
#if defined(GBUF_HEMI_SQRT) || defined(NATIVE_GBUF_HEMI_SQ)
    return he * he;
#else
    return he;
#endif
}

bool WGI_IsHudTag(float mvz)
{
    return abs(abs(mvz) - 1.0f) <= 0.05f;
}

float3 WGI_ReconstructViewPos(float2 uv, float viewZ)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float vx = viewZ * (ndc.x - vProjParams.z) / max(abs(vProjParams.x), 1e-5f);
    float vy = viewZ * (ndc.y - vProjParams.w) / max(abs(vProjParams.y), 1e-5f);
    return float3(vx, vy, viewZ);
}

float3 WGI_VoxelSize(uint cascade)
{
    return (cascade == 0u)
        ? float3(vClip0Origin.w, vClip0Prev.w, vClip0Origin.w)
        : float3(vClip1Origin.w, vClip1Prev.w, vClip1Origin.w);
}

float3 WGI_ClipOrigin(uint cascade)
{
    return (cascade == 0u) ? vClip0Origin.xyz : vClip1Origin.xyz;
}

float3 WGI_ClipPrevOrigin(uint cascade)
{
    return (cascade == 0u) ? vClip0Prev.xyz : vClip1Prev.xyz;
}

// Map world position -> toroidal integer voxel index; returns false if outside cascade bounds
bool WGI_WorldToTexel(float3 worldPos, uint cascade, out uint3 outTexel)
{
    float3 vSize = WGI_VoxelSize(cascade);
    float3 origin = WGI_ClipOrigin(cascade);
    float3 rel = (worldPos - origin) / vSize;
    int3 cell = int3(floor(rel));
    int3 halfExt = int3(int(WGI_GRID_XZ / 2u), int(WGI_GRID_Y / 2u), int(WGI_GRID_XZ / 2u));

    if (any(cell < -halfExt) || any(cell >= halfExt))
    {
        outTexel = uint3(0u, 0u, 0u);
        return false;
    }

    int3 worldCell = int3(floor(worldPos / vSize));
    outTexel = uint3(
        uint(worldCell.x) & (WGI_GRID_XZ - 1u),
        uint(worldCell.y) & (WGI_GRID_Y  - 1u),
        uint(worldCell.z) & (WGI_GRID_XZ - 1u));
    return true;
}

// Reconstruct world-space center of a toroidal texel in the active cascade
float3 WGI_TexelToWorld(uint3 texel, uint cascade)
{
    float3 vSize = WGI_VoxelSize(cascade);
    float3 origin = WGI_ClipOrigin(cascade);
    int3 originCell = int3(round(origin / vSize));
    int3 halfExt = int3(int(WGI_GRID_XZ / 2u), int(WGI_GRID_Y / 2u), int(WGI_GRID_XZ / 2u));
    int3 minCell = originCell - halfExt;

    int3 mask = int3(int(WGI_GRID_XZ - 1u), int(WGI_GRID_Y - 1u), int(WGI_GRID_XZ - 1u));
    int3 offset = (int3(texel) - minCell) & mask;
    int3 worldCell = minCell + offset;
    return (float3(worldCell) + 0.5f) * vSize;
}

// Compute toroidal UVW for hardware 3D trilinear sampling (TextureAddress = WRAP!) + edge fade factor
float WGI_WorldToWrapUVW(float3 worldPos, uint cascade, out float3 outUVW)
{
    float3 vSize = WGI_VoxelSize(cascade);
    float3 origin = WGI_ClipOrigin(cascade);
    float3 halfWorld = float3(float(WGI_GRID_XZ) * 0.5f, float(WGI_GRID_Y) * 0.5f, float(WGI_GRID_XZ) * 0.5f) * vSize;

    float3 relNorm = abs(worldPos - origin) / halfWorld;
    float maxRel = max(relNorm.x, max(relNorm.y, relNorm.z));
    if (maxRel >= 0.97f)
    {
        outUVW = float3(0.0f, 0.0f, 0.0f);
        return 0.0f;
    }

    float3 worldCoord = worldPos / (vSize * float3(float(WGI_GRID_XZ), float(WGI_GRID_Y), float(WGI_GRID_XZ)));
    outUVW = frac(worldCoord);
    return 1.0f - smoothstep(0.78f, 0.97f, maxRel);
}

#endif
