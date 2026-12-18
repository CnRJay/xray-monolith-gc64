#ifndef NATIVE_DXR_COMMON_HLSLI
#define NATIVE_DXR_COMMON_HLSLI

// ============================================================================
// Shared SM 6.6 DXIL Helpers for DXR 1.1 Inline RayQuery & DLSS-RR Guides
// ============================================================================
// 100% compatible with vanilla Anomaly, SSS 24, and Atmospherics v2.69
// (stereographic & spherical G-Buffer normals, sqrt & linear hemi, PBR slots).

static const float DXR_PI = 3.14159265359f;
static const float DXR_HIZ_SKY = 65000.0f;

float3 DxrUnpackViewNormal(float2 enc, uint isStereo)
{
    if (isStereo != 0u)
    {
        float k = dot(enc, enc);
        float3 n = float3(2.0f * enc, k - 1.0f) / max(1.0f + k, 1e-6f);
        float lenSq = dot(n, n);
        return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
    }
    float2 theta;
    sincos(enc.x * 3.14159f, theta.x, theta.y);
    float2 phi = float2(sqrt(max(1.0f - enc.y * enc.y, 0.0f)), enc.y);
    float3 n = float3(theta.y * phi.x, theta.x * phi.x, phi.y);
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
}

float DxrUnpackHemi(float mtlHemi, uint isHemiSq)
{
    float he = float((asuint(mtlHemi) >> 13u) & 255u) * (1.0f / 254.8f);
    return (isHemiSq != 0u) ? (he * he) : he;
}

float DxrUnpackMtl(float mtlHemi)
{
    uint packed = asuint(mtlHemi);
    uint packedMtl = ((packed >> 21u) & 15u) + (((packed & 0x80000000u) == 0u) ? 0u : 16u);
    return float(packedMtl) * (1.0f / 31.0f) * 1.333333333f;
}

bool DxrIsHudTag(float mvz)
{
    return abs(abs(mvz) - 1.0f) <= 0.05f;
}

bool DxrIsSkinnedTag(float mvz)
{
    return abs(mvz + 0.7f) < 0.05f;
}

bool DxrIsFloraTag(float mvz)
{
    return (mvz <= -0.45f && mvz >= -0.58f);
}

bool DxrIsFloraMtl(float mtl)
{
    return (abs(mtl - 0.47451f) <= 0.055f) || (abs(mtl - 0.15f) <= 0.045f) || (abs(mtl - 1.182796f) <= 0.032f);
}

bool DxrIsAtmosPbrWorldOrHud(float mtl, bool isHud)
{
    bool isWorldPbr = abs(mtl * (31.0f / 1.333333f) - 29.0f) < 0.25f;
    bool isHudPbr = isHud && (mtl < 0.032f);
    return isWorldPbr || isHudPbr;
}

uint DxrAtmosPbrCode(float4 gcol)
{
    uint3 k = (uint3)round(saturate(gcol.rgb) * 255.0f);
    return (k.r & 3u) | ((k.g & 3u) << 2u) | ((k.b & 3u) << 4u);
}

bool DxrAtmosPbrCloth(float4 gcol)
{
    return DxrAtmosPbrCode(gcol) == 31u;
}

float DxrAtmosPbrMetal(float4 gcol)
{
    uint c = DxrAtmosPbrCode(gcol);
    return ((c & 32u) || c == 31u) ? 0.0f : (float)c / 30.0f;
}

float3 DxrReconstructViewPos(float2 uv, float viewZ, float4 projParams)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float vx = viewZ * (ndc.x - projParams.z) / max(abs(projParams.x), 1e-5f);
    float vy = viewZ * (ndc.y - projParams.w) / max(abs(projParams.y), 1e-5f);
    return float3(vx, vy, viewZ);
}

float3 DxrProjectViewPosToUV(float3 viewPos, float4 projParams)
{
    float invZ = 1.0f / max(viewPos.z, 1e-4f);
    float ndcX = viewPos.x * projParams.x * invZ + projParams.z;
    float ndcY = viewPos.y * projParams.y * invZ + projParams.w;
    return float3(ndcX * 0.5f + 0.5f, 0.5f - ndcY * 0.5f, viewPos.z);
}

void DxrBuildOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float k = n.x * n.y * a;
    t = float3(1.0f + s * n.x * n.x * a, s * k, -s * n.x);
    b = float3(k, s + n.y * n.y * a, -n.y);
}

float3 DxrSampleGGXVNDF(float3 Ve, float alpha, float2 u)
{
    float3 Vh = normalize(float3(alpha * Ve.x, alpha * Ve.y, Ve.z));
    float lensq = Vh.x * Vh.x + Vh.y * Vh.y;
    float3 T1 = (lensq > 1e-6f) ? (float3(-Vh.y, Vh.x, 0.0f) * rsqrt(lensq)) : float3(1.0f, 0.0f, 0.0f);
    float3 T2 = cross(Vh, T1);

    float r = sqrt(saturate(u.x));
    float phi = 2.0f * DXR_PI * u.y;
    float sPhi, cPhi;
    sincos(phi, sPhi, cPhi);
    float t1 = r * cPhi;
    float t2 = r * sPhi;
    float s = 0.5f * (1.0f + Vh.z);
    t2 = (1.0f - s) * sqrt(max(1.0f - t1 * t1, 0.0f)) + s * t2;

    float3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0f, 1.0f - t1 * t1 - t2 * t2)) * Vh;
    return normalize(float3(alpha * Nh.x, alpha * Nh.y, max(0.0f, Nh.z)));
}

float DxrFresnelDielectric(float cosI, float ior)
{
    float g2 = ior * ior - 1.0f + cosI * cosI;
    if (g2 <= 0.0f)
        return 1.0f;
    float g = sqrt(g2);
    float A = (g - cosI) / max(g + cosI, 1e-5f);
    float B = (cosI * (g + cosI) - 1.0f) / max(cosI * (g - cosI) + 1.0f, 1e-5f);
    return saturate(0.5f * A * A * (1.0f + B * B));
}

// Compute previous-frame screen UV for a world position (preferring G-Buffer MV when non-zero)
bool DxrComputePrevUV(float2 uv, float2 mvXY, float3 worldPos, row_major float4x4 mPrevViewProj, out float2 prevUv, out float prevZ)
{
    float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
    prevZ = prevClip.w;
    if (prevClip.w <= 0.05f)
    {
        prevUv = uv;
        return false;
    }
    if (dot(mvXY, mvXY) > 1e-10f)
    {
        prevUv = uv - mvXY;
    }
    else
    {
        float2 prevNdc = prevClip.xy / prevClip.w;
        prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
    }
    return all(prevUv > 0.002f) && all(prevUv < 0.998f);
}

// Sample 2-cascade toroidal World GI 3D Radiance Clipmap at any world-space point
float4 DxrSampleWorldClipmap(
    float3 worldPos,
    Texture3D<float4> clip0,
    Texture3D<float4> clip1,
    SamplerState smpLinearWrap,
    float4 clip0Origin, float4 clip0Extra,
    float4 clip1Origin, float4 clip1Extra)
{
    float3 vSize0 = float3(clip0Origin.w, clip0Extra.x, clip0Origin.w);
    float3 half0  = float3(32.0f, 16.0f, 32.0f) * vSize0;
    float3 rel0   = abs(worldPos - clip0Origin.xyz) / half0;
    float  maxR0  = max(rel0.x, max(rel0.y, rel0.z));
    float  w0     = (maxR0 < 0.96f) ? (1.0f - smoothstep(0.76f, 0.96f, maxR0)) : 0.0f;
    float4 c0     = (w0 > 0.01f)
        ? clip0.SampleLevel(smpLinearWrap, frac(worldPos / (vSize0 * float3(64.0f, 32.0f, 64.0f))), 0.0f)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (w0 >= 0.99f)
        return c0;

    float3 vSize1 = float3(clip1Origin.w, clip1Extra.x, clip1Origin.w);
    float3 half1  = float3(32.0f, 16.0f, 32.0f) * vSize1;
    float3 rel1   = abs(worldPos - clip1Origin.xyz) / half1;
    float  maxR1  = max(rel1.x, max(rel1.y, rel1.z));
    float  w1     = (maxR1 < 0.96f) ? (1.0f - smoothstep(0.76f, 0.96f, maxR1)) : 0.0f;
    float4 c1     = (w1 > 0.01f)
        ? clip1.SampleLevel(smpLinearWrap, frac(worldPos / (vSize1 * float3(64.0f, 32.0f, 64.0f))), 0.0f)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);
    return lerp(c1 * w1, c0, w0);
}

#endif // NATIVE_DXR_COMMON_HLSLI
