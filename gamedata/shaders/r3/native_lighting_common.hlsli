#ifndef NATIVE_LIGHTING_COMMON_HLSLI
#define NATIVE_LIGHTING_COMMON_HLSLI

cbuffer NativeLightingCB : register(b0)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mProj;
    row_major float4x4 mShadow;          // view -> current cascade shadow UVZ
    row_major float4x4 mShadowPrev;      // view -> previous cascade shadow UVZ

    float4 vScreenParams;    // x = W, y = H, z = 1/W, w = 1/H
    float4 vProjParams;      // x = P00, y = P11, z = P20, w = P21
    float4 vSunDirView;      // xyz = dir TOWARD sun in view space, w = sunActive (0/1)
    float4 vSunColor;        // xyz = linear sun color, w = sunIntensity
    float4 vPcssParams;      // x = cascadeIdx (0/1/2), y = smapSize, z = lightRadius, w = softness
    float4 vPcssExtra;       // x = cascadeWorldSize, y = frameIdxMod64, z = hasPrevCascade, w = zBias
    float4 vPbrParams;       // x = ggxStrength, y = foliageSssStrength, z = pomStrength, w = pomMaxDist
    float4 vClusterParams;   // x = gridX (16), y = gridY (9), z = gridZ (24), w = lightCount
    float4 vClusterDepth;    // x = zNear, y = zFar, z = logScale, w = logBias
    float4 vMisc;            // x = isSVP, y = isMSAA, z = hasContactSrv, w = hasCloudSrv
    float4 vCompositeFlags;  // x = enableSSR, y = enablePBR, z = enableClustered, w = enablePOM
};

static const float NL_PI = 3.14159265359f;
static const float NL_MAT_FLORA = 0.47451f;

bool NL_IsFloraMtl(float mtl)
{
    // Supports vanilla Anomaly, Enhanced Shaders, SSS, and Atmospherics v2.69 (slots 27 & 28)
    return (abs(mtl - NL_MAT_FLORA) <= 0.055f) || (abs(mtl - 0.15f) <= 0.045f) || (abs(mtl - 1.182796f) <= 0.032f);
}

bool NL_IsAtmosPbrWorldOrHud(float mtl)
{
    return (abs(mtl * (31.0f / 1.333333f) - 29.0f) < 0.25f) || (mtl < 0.032f);
}

uint NL_AtmosPbrCode(float4 gcol)
{
    uint3 k = (uint3)round(saturate(gcol.rgb) * 255.0f);
    return (k.r & 3u) | ((k.g & 3u) << 2u) | ((k.b & 3u) << 4u);
}

bool NL_AtmosPbrCloth(float4 gcol)
{
    return NL_AtmosPbrCode(gcol) == 31u;
}

float NL_AtmosPbrMetal(float4 gcol)
{
    uint c = NL_AtmosPbrCode(gcol);
    return ((c & 32u) || c == 31u) ? 0.0f : (float)c / 30.0f;
}

float3 NL_UnpackNormal(float2 enc)
{
    float2 theta;
    sincos(enc.x * 3.14159f, theta.x, theta.y);
    float2 phi = float2(sqrt(max(1.0f - enc.y * enc.y, 0.0f)), enc.y);
    float3 n = float3(theta.y * phi.x, theta.x * phi.x, phi.y);
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
}

float NL_UnpackMtl(float mtlHemi)
{
    uint packed = asuint(mtlHemi);
    uint packedMtl = ((packed >> 21u) & 15u) + (((packed & 0x80000000u) == 0u) ? 0u : 16u);
    return float(packedMtl) * (1.0f / 31.0f) * 1.333333333f;
}

float NL_UnpackHemi(float mtlHemi)
{
    return float((asuint(mtlHemi) >> 13u) & 255u) * (1.0f / 254.8f);
}

float3 NL_ReconstructViewPos(float2 uv, float viewZ)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float vx = viewZ * (ndc.x - vProjParams.z) / max(abs(vProjParams.x), 1e-5f);
    float vy = viewZ * (ndc.y - vProjParams.w) / max(abs(vProjParams.y), 1e-5f);
    return float3(vx, vy, viewZ);
}

float4 NL_SampleSTBN(Texture3D<float4> stbn, uint2 pix, uint frameIdx)
{
    return stbn.Load(int4(int2(pix & 31u), int(frameIdx & 63u), 0));
}

// 16-sample Vogel/Poisson disk for PCSS blocker search & variable-penumbra PCF
static const float2 kPoisson16[16] =
{
    float2(-0.94201624f, -0.39906216f),
    float2( 0.94558609f, -0.76890725f),
    float2(-0.09418410f, -0.92938870f),
    float2( 0.34495938f,  0.29387760f),
    float2(-0.91588581f,  0.45771432f),
    float2(-0.81544232f, -0.87912464f),
    float2(-0.38277543f,  0.27676845f),
    float2( 0.97484398f,  0.75648379f),
    float2( 0.44323325f, -0.97511554f),
    float2( 0.53742981f, -0.47373420f),
    float2(-0.26496911f, -0.41893023f),
    float2( 0.79197514f,  0.19090188f),
    float2(-0.24188840f,  0.99706507f),
    float2(-0.81409955f,  0.91437590f),
    float2( 0.19984126f,  0.78641367f),
    float2( 0.14383161f, -0.14100790f)
};

// Clustered light structure (shared between native_light_cull.cs, native_clustered_lighting.cs, water & froxels)
struct SNativeClusterLight
{
    float4 posRange;      // xyz = view-space position, w = range
    float4 colorType;     // xyz = linear RGB color * intensity, w = type (0 = point, 1 = spot)
    float4 dirCone;       // xyz = view-space spot forward dir, w = cos(outerCone)
    float4 spotExtra;     // x = invCosDelta, y = volumetricScale, z = specularScale, w = flags
};

#endif
