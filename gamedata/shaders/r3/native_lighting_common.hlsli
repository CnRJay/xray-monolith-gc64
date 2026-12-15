#ifndef NATIVE_LIGHTING_COMMON_HLSLI
#define NATIVE_LIGHTING_COMMON_HLSLI

cbuffer NativeLightingCB : register(b0)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mProj;

    float4 vScreenParams;    // x = W, y = H, z = 1/W, w = 1/H
    float4 vProjParams;      // x = P00, y = P11, z = P20, w = P21
    float4 vClusterParams;   // x = gridX (16), y = gridY (9), z = gridZ (24), w = lightCount
    float4 vClusterDepth;    // x = zNear, y = zFar, z = logScale, w = logBias
};

float3 NL_ReconstructViewPos(float2 uv, float viewZ)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float vx = viewZ * (ndc.x - vProjParams.z) / max(abs(vProjParams.x), 1e-5f);
    float vy = viewZ * (ndc.y - vProjParams.w) / max(abs(vProjParams.y), 1e-5f);
    return float3(vx, vy, viewZ);
}

// Clustered light structure (shared between native_light_cull.cs, native_forward_lights.ps, World GI & froxels)
struct SNativeClusterLight
{
    float4 posRange;      // xyz = view-space position, w = range
    float4 colorType;     // xyz = linear RGB color * intensity, w = type (0 = point, 1 = spot)
    float4 dirCone;       // xyz = view-space spot forward dir, w = cos(outerCone)
    float4 spotExtra;     // x = invCosDelta, y = volumetricScale, z = specularScale, w = flags
};

#endif
