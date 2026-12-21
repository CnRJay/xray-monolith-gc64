#include "native_gi_common.hlsli"

// Pass 1B: Quarter-res 4x4 Bayer screen-space surfel injection into World-Space Cascade 0 & Cascade 1.
// Populates both 3D clipmaps with true physical exitant radiance (linear albedo * direct lighting)
// and surface world normals for wall-leak-free 3D propagation.

#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition      : register(t0);
Texture2DMS<float4> tColor         : register(t1);
Texture2DMS<float4> tAccumulator   : register(t2);
Texture2DMS<float4> tMotionVectors : register(t3);
#else
Texture2D<float4>   tPosition      : register(t0);
Texture2D<float4>   tColor         : register(t1);
Texture2D<float4>   tAccumulator   : register(t2);
Texture2D<float4>   tMotionVectors : register(t3);
#endif

RWTexture3D<float4> uRad0  : register(u0);
RWTexture3D<float4> uNorm0 : register(u1);
RWTexture3D<float4> uRad1  : register(u2);
RWTexture3D<float4> uNorm1 : register(u3);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 fullDims = uint2(vScreenParams.xy);
    uint2 quarterDims = (fullDims + 3u) >> 2u;
    if (any(id.xy >= quarterDims))
        return;

    // 4x4 rotating offset covers 100% of screen pixels over 16 frames at 1/16th cost per frame
    uint f = uint(vParams.y) & 15u;
    uint2 sub = uint2((f * 5u + (id.y & 3u)) & 3u, ((f >> 2u) + (id.x & 3u) * 3u) & 3u);
    uint2 pix = min(id.xy * 4u + sub, fullDims - 1u);

#ifdef MSAA_SAMPLES
    float4 gpos = tPosition.Load(int2(pix), 0);
    float4 gcol = tColor.Load(int2(pix), 0);
    float4 gacc = tAccumulator.Load(int2(pix), 0);
    float  hudM = tMotionVectors.Load(int2(pix), 0).b;
#else
    float4 gpos = tPosition.Load(int3(pix, 0));
    float4 gcol = tColor.Load(int3(pix, 0));
    float4 gacc = tAccumulator.Load(int3(pix, 0));
    float  hudM = tMotionVectors.Load(int3(pix, 0)).b;
#endif

    float viewZ = gpos.z;
    if (viewZ <= 0.15f || viewZ > 110.0f || WGI_IsHudTag(hudM) || isnan(viewZ) || isinf(viewZ))
        return;

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = WGI_ReconstructViewPos(uv, viewZ);
    float3 viewN = WGI_UnpackNormal(gpos.xy);

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    // Physical diffuse exitance: linear albedo * direct lighting (soft-compressed against HDR fireflies
    // and high-albedo winter/snow packs so snow bounce never blows out overcast outdoor lighting).
    float3 albedoRaw = pow(saturate(gcol.rgb), 2.2f);
    float3 albedoLin = albedoRaw / (1.0f + albedoRaw * 0.65f);
    float3 directLit = max(gacc.rgb, 0.0f);
    float directLum = dot(directLit, float3(0.2126f, 0.7152f, 0.0722f));
    if (directLum > 2.5f)
        directLit *= (2.5f + (directLum - 2.5f) / (1.0f + (directLum - 2.5f) * 0.65f)) / directLum;

    // Include outdoor hemisphere sky bounce gently on exposed world surfaces.
    // Note: on Enhanced Shaders / Atmospherics, gacc.rgb is already post-albedo exitant radiance, so avoid
    // over-squaring directLit while keeping skyBounce physically scaled by albedoLin.
    float hemi = WGI_UnpackHemi(gpos.w);
    float3 skyBounce = (vSkyColor.w < 0.5f) ? (vSkyColor.rgb * (hemi * 0.28f)) : float3(0.0f, 0.0f, 0.0f);
    float3 directExitance = directLit * lerp(float3(1.0f, 1.0f, 1.0f), albedoLin, 0.35f);
    float3 exitance = clamp(directExitance + albedoLin * skyBounce, 0.0f, 4.5f);

    // Offset injection slightly along surface normal so opposite faces of thin 0.25m interior walls
    // quantize into SEPARATE voxels instead of fighting over the same voxel (stops wall bleed & flickering!)
    uint3 tex0;
    if (WGI_WorldToTexel(worldPos + worldN * 0.24f, 0u, tex0))
    {
        float4 prevR = uRad0[tex0];
        float4 prevN = uNorm0[tex0];
        bool oppFace = (prevN.w > 0.35f && dot(prevN.xyz, worldN) < -0.25f);
        if (!oppFace)
        {
            float alpha = (prevR.a < 0.05f) ? 0.65f : 0.10f;
            float3 newR = lerp(prevR.rgb, exitance, alpha);
            float  newO = max(prevR.a, 0.85f);
            float3 sumN = lerp(prevN.xyz, worldN, alpha);
            float  nLen = length(sumN);
            uRad0[tex0] = float4(newR, newO);
            uNorm0[tex0] = float4((nLen > 1e-4f) ? (sumN / nLen) : worldN, 1.0f);
        }
    }

    // Inject into Cascade 1 (mid 128m x 48m x 128m @ 2.0m x 1.5m x 2.0m)
    uint3 tex1;
    // Cascade 1 updates every other frame, so its blend rate is doubled to respond at the same speed
    if (vParams.w > 0.5f && WGI_WorldToTexel(worldPos + worldN * 0.70f, 1u, tex1))
    {
        float4 prevR = uRad1[tex1];
        float4 prevN = uNorm1[tex1];
        bool oppFace = (prevN.w > 0.35f && dot(prevN.xyz, worldN) < -0.25f);
        if (!oppFace)
        {
            float alpha = (prevR.a < 0.05f) ? 0.55f : 0.15f;
            float3 newR = lerp(prevR.rgb, exitance, alpha);
            float  newO = max(prevR.a, 0.78f);
            float3 sumN = lerp(prevN.xyz, worldN, alpha);
            float  nLen = length(sumN);
            uRad1[tex1] = float4(newR, newO);
            uNorm1[tex1] = float4((nLen > 1e-4f) ? (sumN / nLen) : worldN, 1.0f);
        }
    }
}
