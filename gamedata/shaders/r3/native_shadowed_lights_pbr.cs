#include "native_lighting_common.hlsli"

// Shadow-Atlas-Tested Dynamic Light PBR GGX Specular + Skin SSS Compute Pass
// Runs per shadowed-light batch while rt_smap_depth holds the exact atlas tiles for L_spot_s.
// Gives flashlights, shadowed campfires, and bunker lamps true GGX PBR highlights & soft shadow penumbras
// with zero specular light leakage through walls.

struct SNativeShadowedLight
{
    row_major float4x4 mWorldToShadow; // world-space -> atlas UVZ
    float4 posRange;                   // xyz = view-space pos, w = range
    float4 colorType;                  // xyz = linear RGB * intensity, w = type (0 = omnipart, 1 = spot)
    float4 dirCone;                    // xyz = view-space spot dir, w = cos(outerCone)
    float4 atlasBounds;                // xy = minUV, zw = maxUV
    float4 extra;                      // x = invCosDelta, y = invSmapSize, z = filterRadiusUV, w = depthBias
};

#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition : register(t0);
Texture2DMS<float4> tColor    : register(t1);
#else
Texture2D<float4> tPosition   : register(t0);
Texture2D<float4> tColor      : register(t1);
#endif
Texture2D<float>                       tShadowAtlas    : register(t2);
Texture3D<float4>                      tSTBN           : register(t3);
StructuredBuffer<SNativeShadowedLight> tShadowedLights : register(t4);

SamplerComparisonState smpShadowCmp : register(s1);

RWTexture2D<float4> uShadowedSpec : register(u0);

float SL_D_GGX(float NdotH, float alpha2)
{
    float denom = (NdotH * NdotH) * (alpha2 - 1.0f) + 1.0f;
    return alpha2 / max(NL_PI * denom * denom, 1e-6f);
}

float SL_V_SmithGGX(float NdotV, float NdotL, float alpha2)
{
    float lambdaV = NdotL * sqrt(max(NdotV * NdotV * (1.0f - alpha2) + alpha2, 1e-6f));
    float lambdaL = NdotV * sqrt(max(NdotL * NdotL * (1.0f - alpha2) + alpha2, 1e-6f));
    return 0.5f / max(lambdaV + lambdaL, 1e-5f);
}

float3 SL_F_Schlick(float VdotH, float3 F0)
{
    float f = pow(saturate(1.0f - VdotH), 5.0f);
    return F0 + (1.0f - F0) * f;
}

float SL_SkinMask(float3 albedoSrgb, float gloss, bool isFoliage)
{
    if (isFoliage || gloss > 0.38f)
        return 0.0f;
    float rg = albedoSrgb.r - albedoSrgb.g;
    float gb = albedoSrgb.g - albedoSrgb.b;
    float luma = dot(albedoSrgb, float3(0.299f, 0.587f, 0.114f));
    return smoothstep(0.03f, 0.14f, rg) * smoothstep(0.01f, 0.10f, gb)
         * smoothstep(0.14f, 0.30f, luma) * (1.0f - smoothstep(0.75f, 0.92f, luma));
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    if (pix.x >= w || pix.y >= h)
        return;

    bool firstBatch = (vPcssParams.x < 0.5f);
    float3 accum = firstBatch ? float3(0.0f, 0.0f, 0.0f) : uShadowedSpec[pix].rgb;

#ifdef MSAA_SAMPLES
    float4 gpos = tPosition.Load(int2(pix), 0);
    float4 gcol = tColor.Load(int2(pix), 0);
#else
    float4 gpos = tPosition.Load(int3(pix, 0));
    float4 gcol = tColor.Load(int3(pix, 0));
#endif
    float viewZ = gpos.z;
    // Skip sky, far pixels, and HUD foreground geometry (HUD weapons use HUD projection space,
    // so projecting them into world shadow atlases via world mProj creates mismatched shadow/color seams).
    if (viewZ <= 0.55f || viewZ > 110.0f)
    {
        if (firstBatch)
            uShadowedSpec[pix] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }
    float hudFade = smoothstep(0.55f, 0.85f, viewZ);

    float gloss = saturate(gcol.a);
    float mtl = NL_UnpackMtl(gpos.w);
    bool isFoliage = NL_IsFloraMtl(mtl);
    float skinMask = SL_SkinMask(gcol.rgb, gloss, isFoliage);

    if (gloss <= 0.14f && skinMask <= 0.02f)
    {
        if (firstBatch)
            uShadowedSpec[pix] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = NL_ReconstructViewPos(uv, viewZ);
    float3 N = NL_UnpackNormal(gpos.xy);
    float3 V = normalize(-viewPos);
    float NdotV = max(dot(N, V), 1e-4f);

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(N, 0.0f), mInvView).xyz);

    float3 albedoLin = pow(saturate(gcol.rgb), 2.2f);
    bool isTerrain = (abs(mtl - 1.311828f) <= 0.030f);
    bool isAtmosPbrTerrain = (abs(mtl * (31.0f / 1.333333f) - 30.0f) < 0.25f);
    float terrainPuddle = 0.0f;
    if (isTerrain)
    {
        if (isAtmosPbrTerrain)
        {
            uint a = f32tof16(gpos.x) & 0x7FFFu;
            uint span = (uint)clamp(13 - (int)(a >> 10), 1, 4);
            uint mBits = (1u << span) - 1u;
            terrainPuddle = (float)(a & mBits) / (float)mBits;
        }
        else
        {
            terrainPuddle = saturate((gloss - 0.45f) / 0.35f) * smoothstep(0.84f, 0.95f, worldN.y);
        }
    }
    bool isFlatWater = (terrainPuddle > 0.15f) || (!isTerrain && worldN.y > 0.955f && gloss > 0.76f);
    float rough = isFlatWater ? 0.055f : clamp(1.0f - gloss * 0.88f, 0.09f, 0.92f);
    if (isTerrain && !isFlatWater)
        rough = max(rough, 0.42f);
    // Terrain, standing water puddles, and Atmos PBR cloth are strictly dielectric; Atmos PBR materials use exact authored metallic
    bool isAtmosPbrMat = (!isTerrain && !isFoliage && NL_IsAtmosPbrWorldOrHud(mtl));
    if (isAtmosPbrMat && NL_AtmosPbrCloth(gcol))
        rough = max(rough, 0.65f);
    float alpha = rough * rough;
    float alpha2 = alpha * alpha;
    float metallic = (isTerrain || isFlatWater) ? 0.0f
        : (isAtmosPbrMat ? NL_AtmosPbrMetal(gcol)
            : (saturate((gloss - 0.55f) * 1.6f) * smoothstep(0.08f, 0.35f, max(albedoLin.r, max(albedoLin.g, albedoLin.b)))));
    float3 F0 = isFlatWater ? float3(0.02f, 0.02f, 0.02f) : lerp(float3(0.04f, 0.04f, 0.04f), albedoLin, metallic * 0.65f);
    float msComp = 1.0f + rough * 0.28f;

    // Use temporally stable spatial blue-noise rotation (frame 0) so shadowed dynamic light speculars
    // stay rock-solid without per-frame noise shimmer along shadow edges.
    float4 noise = NL_SampleSTBN(tSTBN, pix, 0u);
    float angle = noise.x * (2.0f * NL_PI);
    float sA, cA;
    sincos(angle, sA, cA);
    float2x2 rot = float2x2(cA, -sA, sA, cA);

    uint lightCount = min((uint)(vClusterParams.w + 0.5f), 16u);
    float3 addSum = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (uint k = 0u; k < lightCount; ++k)
    {
        SNativeShadowedLight L = tShadowedLights[k];
        float3 toLight = L.posRange.xyz - viewPos;
        float distSq = dot(toLight, toLight);
        float range = L.posRange.w;
        float rangeSq = range * range;
        if (distSq >= rangeSq)
            continue;

        float invDist = rsqrt(max(distSq, 1e-4f));
        float3 lDir = toLight * invDist;
        float rawNdotL = dot(N, lDir);
        if (rawNdotL <= -0.25f)
            continue;

        float atten = saturate(1.0f - distSq / max(rangeSq, 1e-4f));
        atten = (atten * atten) / (1.0f + distSq * 0.25f);

        if (L.colorType.w > 0.5f)
        {
            float cosAng = dot(-lDir, L.dirCone.xyz);
            if (cosAng <= L.dirCone.w)
                continue;
            float cone = saturate((cosAng - L.dirCone.w) * L.extra.x);
            atten *= cone * cone;
        }
        if (atten <= 0.002f)
            continue;

        // Project onto this light's exact shadow-atlas tile
        float slopeBias = saturate(1.0f - max(rawNdotL, 0.0f));
        float3 biasedWorld = worldPos + worldN * (0.025f + 0.045f * slopeBias);
        float4 sc = mul(float4(biasedWorld, 1.0f), L.mWorldToShadow);
        if (sc.w <= 1e-4f)
            continue;
        float3 suv = sc.xyz / sc.w;
        if (suv.x < L.atlasBounds.x || suv.x > L.atlasBounds.z ||
            suv.y < L.atlasBounds.y || suv.y > L.atlasBounds.w ||
            suv.z <= 0.0f || suv.z >= 1.0f)
            continue;

        // Soft border fade inside atlas tile prevents double-brightening seams on 6-face omnipart campfires
        float2 tileSize = max(L.atlasBounds.zw - L.atlasBounds.xy, 1e-4f);
        float2 tileNorm = (suv.xy - L.atlasBounds.xy) / tileSize;
        float2 edgeDist = min(tileNorm, 1.0f - tileNorm);
        float tileEdgeFade = (L.colorType.w > 0.5f) ? 1.0f : smoothstep(0.0f, 0.035f, min(edgeDist.x, edgeDist.y));

        // 8-tap STBN-rotated soft shadow test clamped strictly within the light's atlas tile
        float recZ = suv.z - L.extra.w * (1.0f + 1.4f * slopeBias);
        float fRad = L.extra.z * lerp(0.75f, 1.35f, saturate(sqrt(distSq) / max(range, 1.0f)));
        float visSum = 0.0f;
        [unroll]
        for (int s = 0; s < 8; ++s)
        {
            float2 off = mul(kPoisson16[s * 2], rot) * fRad;
            float2 tapUV = clamp(suv.xy + off, L.atlasBounds.xy, L.atlasBounds.zw);
            visSum += tShadowAtlas.SampleCmpLevelZero(smpShadowCmp, tapUV, recZ);
        }
        float shadowVis = (visSum * 0.125f) * tileEdgeFade;
        if (shadowVis <= 0.005f)
            continue;

        float3 lightRad = L.colorType.rgb * (atten * shadowVis);

        // Energy-conserving GGX specular highlight
        if (rawNdotL > 0.01f && gloss > 0.14f)
        {
            float NdotL = saturate(rawNdotL);
            float3 H = normalize(V + lDir);
            float NdotH = saturate(dot(N, H));
            float VdotH = saturate(dot(V, H));
            float D = SL_D_GGX(NdotH, alpha2);
            float Vis = SL_V_SmithGGX(NdotV, NdotL, alpha2);
            float3 F = SL_F_Schlick(VdotH, F0);
            float3 ggx = (D * Vis * msComp) * F * NdotL * lightRad;
            addSum += min(ggx * 0.19f, float3(1.6f, 1.6f, 1.6f));
        }

        // Subtle warm skin subsurface wrap under flashlights & campfires
        if (skinMask > 0.02f && viewZ < 24.0f)
        {
            float wrap = saturate((rawNdotL + 0.35f) / 1.35f) * (1.0f - saturate(rawNdotL * 1.4f));
            float3 sss = albedoLin * float3(1.0f, 0.32f, 0.16f) * lightRad * (wrap * skinMask * 0.18f);
            addSum += min(sss, float3(0.22f, 0.09f, 0.05f));
        }
    }

    uShadowedSpec[pix] = float4(min(accum + addSum * hudFade, float3(3.0f, 3.0f, 3.0f)), 1.0f);
}
