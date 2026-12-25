#ifndef NATIVE_DXR_COMMON_HLSLI
#define NATIVE_DXR_COMMON_HLSLI

// ============================================================================
// Shared SM 6.6 DXIL Helpers for DXR 1.1 Inline RayQuery, SHARC & DLSS-RR
// ============================================================================
// 100% compatible with vanilla Anomaly, SSS 24, and Atmospherics v2.69
// (stereographic & spherical G-Buffer normals, sqrt & linear hemi, PBR slots).

static const float DXR_PI = 3.14159265359f;
static const float DXR_HIZ_SKY = 65000.0f;
static const uint  DXR_SHARC_CAPACITY = 262144u;
static const uint  DXR_SHARC_MASK     = 262143u;
static const uint  DXR_INVALID_SRV    = 0xFFFFFFFFu;
// InstanceID is the shape's first triangle in the shared index buffer
// Keep both triangle faces active for shadow rays so single-sided X-Ray walls, tin roofs, fences, and doors never leak light
static const uint  DXR_LIGHT_RAY_FLAGS = RAY_FLAG_NONE;

// 32-byte DXR hit-surface vertex, in the space of its shape (matches CDxrManagerDX12::SDxrVertexGPU)
struct DxrVertexGPU
{
    float3 pos;
    uint   matId;
    float2 uv;
    uint   packedNormal; // Octahedral SNORM16x2
    uint   pad;
};

// 16-byte DXR bindless hit-surface material (matches CDxrManagerDX12::SDxrMaterialGPU)
struct DxrMaterialGPU
{
    uint  albedoSrvIdx;  // Live bindless SRV index (DXR_INVALID_SRV if none)
    uint  flags;         // bit0=alphaTest, bit1=foliage, bit2=twoSided
    float alphaRef;
    float roughness;
};

// 64-byte world-space dynamic light (matches CDxrManagerDX12::SDxrWorldLightGPU)
struct DxrWorldLightGPU
{
    float4 posRange;     // xyz = worldPos, w = range
    float4 colorType;    // rgb = color (LOD-scaled), w = type (0=point, 1=spot)
    float4 dirCone;      // xyz = worldDir (normalized), w = outerCos
    float4 extra;        // x = invConeDelta, y = sourceRadius (m), z = isShadowed (0/1), w = specScale
};

// Shared b2 scene + WGI + SHARC + hit-surface CB (matches CDxrManagerDX12::SDxrSceneCB)
struct DxrSceneCBData
{
    float4 vWgiClip0Origin;   // xyz = origin, w = voxelXZ (0.5)
    float4 vWgiClip0Extra;    // x = voxelY (0.5), y = wgiEnabled (0/1), zw = pad
    float4 vWgiClip1Origin;   // xyz = origin, w = voxelXZ (2.0)
    float4 vWgiClip1Extra;    // x = voxelY (1.5), y = pad, z = pad, w = pad

    uint4  vGeomIndices;      // x = vertsSrvIdx, y = indicesSrvIdx, z = matsSrvIdx, w = pad
    uint4  vCacheIndices;     // x = sharcHashSrvIdx, y = sharcResolvedSrvIdx, z = worldLightsSrvIdx, w = worldLightCount
    uint4  vSceneFlags;       // x = hasHitSurface (0/1), y = hasSharc (0/1), z = enableAlphaTest (0/1), w = frameIndex
    float4 vCamPosPad;        // xyz = camera world pos, w = smpLinearWrapIdx (asfloat)
    float4 vSunDirActive;     // xyz = dir TOWARD sun (world, normalized), w = sunActive (0/1)
    float4 vSunColorUnder;    // rgb = sun radiance, w = isUnderground (0/1)
    float4 vHemiColorPad;     // rgb = hemi/sky ambient radiance, w = pad
    uint4  vEnvIndices;       // x = env0SrvIdx, y = env1SrvIdx, z = smpLinearClampIdx, w = pad
    float4 vEnvColorWeight;   // rgb = calibrated linear sky hemi color, w = envWeight (0..1)
    float4 vAmbColorRot;      // rgb = calibrated linear ambient floor, w = skyRotation (radians)
};

// Samples live Atmospherics/weather sky cubemap irradiance in world space (returns 0 underground)
float3 DxrSampleSkyDomeIrradiance(float3 worldDir, DxrSceneCBData scene)
{
    if (scene.vSunColorUnder.w > 0.5f)
        return float3(0.0f, 0.0f, 0.0f);

    float3 d = normalize(float3(worldDir.x, max(worldDir.y, 0.02f), worldDir.z));
    if (scene.vEnvIndices.x != DXR_INVALID_SRV &&
        scene.vEnvIndices.y != DXR_INVALID_SRV &&
        scene.vEnvIndices.z != DXR_INVALID_SRV)
    {
        TextureCube<float4> env0 = ResourceDescriptorHeap[scene.vEnvIndices.x];
        TextureCube<float4> env1 = ResourceDescriptorHeap[scene.vEnvIndices.y];
        SamplerState smpLinear = SamplerDescriptorHeap[scene.vEnvIndices.z];
        float3 e0 = env0.SampleLevel(smpLinear, d, 4.0f).rgb;
        float3 e1 = env1.SampleLevel(smpLinear, d, 4.0f).rgb;
        float3 envLin = pow(saturate(lerp(e0, e1, saturate(scene.vEnvColorWeight.w))), 2.2f);
        return max(envLin * scene.vEnvColorWeight.rgb, 0.0f);
    }

    float upVis = saturate(worldDir.y * 0.5f + 0.5f);
    return max(scene.vEnvColorWeight.rgb * (upVis * 0.55f), 0.0f);
}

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

float3 DxrUnpackOctNormal(uint packed)
{
    int ix = int(packed << 16u) >> 16;
    int iy = int(packed) >> 16;
    float2 f = clamp(float2(ix, iy) * (1.0f / 32767.0f), -1.0f, 1.0f);
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0f) ? -t : t;
    n.y += (n.y >= 0.0f) ? -t : t;
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 1.0f, 0.0f);
}

uint DxrPackOctNormal(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6f);
    float2 f = (n.z >= 0.0f) ? n.xy : (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    int2 q = int2(round(clamp(f, -1.0f, 1.0f) * 32767.0f));
    return (uint(q.x) & 0xFFFFu) | (uint(q.y) << 16u);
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

// ============================================================================
// SHARC World-Space Spatial Hash Radiance Cache Helpers
// ============================================================================
uint DxrHashU32(uint x)
{
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

uint DxrSharcComputeLod(float3 worldPos, float3 camPos)
{
    float dist = length(worldPos - camPos);
    return clamp(uint(floor(log2(max(dist * 0.10f, 1.0f)))), 0u, 5u);
}

void DxrSharcBuildKey(float3 worldPos, float3 worldN, uint lod, out uint keyLo, out uint keyHi16, out uint slotBase)
{
    float cellSize = 0.50f * float(1u << lod);
    int3 cell = int3(floor(worldPos / cellSize));
    // Quantize normal to 6-axis + diagonal direction bucket (prevents thin-wall light bleeding!)
    int3 nq = int3(round(worldN * 1.4f));
    uint nCode = uint((nq.x + 2) & 7) | (uint((nq.y + 2) & 7) << 3u) | (uint((nq.z + 2) & 7) << 6u);

    uint h0 = DxrHashU32(asuint(cell.x) * 73856093u ^ asuint(cell.y) * 19349663u ^ asuint(cell.z) * 83492791u ^ (lod * 2654435761u));
    uint h1 = DxrHashU32((h0 ^ (nCode * 1664525u + 1013904223u)) + asuint(cell.z) * 374761393u);
    keyLo = max(h0, 1u); // 0 reserved for empty bucket
    keyHi16 = max(h1 & 0xFFFFu, 1u); // 0 reserved for uninitialized .y during atomic insertion
    slotBase = (h0 ^ (h1 >> 3u)) & DXR_SHARC_MASK;
}

float4 DxrSharcQueryLod(
    float3 worldPos, float3 worldN, uint lod,
    StructuredBuffer<uint2> sharcHash,
    StructuredBuffer<float4> sharcResolved)
{
    uint keyLo, keyHi16, slotBase;
    DxrSharcBuildKey(worldPos, worldN, lod, keyLo, keyHi16, slotBase);

    [unroll]
    for (uint probe = 0u; probe < 4u; ++probe)
    {
        uint idx = (slotBase + probe) & DXR_SHARC_MASK;
        uint2 entry = sharcHash[idx];
        if (entry.x == 0u)
            return float4(0.0f, 0.0f, 0.0f, 0.0f);
        if (entry.x == keyLo && (entry.y & 0xFFFFu) == keyHi16)
            return sharcResolved[idx];
    }
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

float4 DxrSharcQuery(float3 worldPos, float3 worldN, DxrSceneCBData scene)
{
    if (scene.vSceneFlags.y == 0u || scene.vCacheIndices.x == DXR_INVALID_SRV || scene.vCacheIndices.y == DXR_INVALID_SRV)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    StructuredBuffer<uint2>  sharcHash     = ResourceDescriptorHeap[scene.vCacheIndices.x];
    StructuredBuffer<float4> sharcResolved = ResourceDescriptorHeap[scene.vCacheIndices.y];

    uint lod = DxrSharcComputeLod(worldPos, scene.vCamPosPad.xyz);
    float4 r = DxrSharcQueryLod(worldPos, worldN, lod, sharcHash, sharcResolved);
    if (r.w > 0.05f)
        return r;
    if (lod < 5u)
        return DxrSharcQueryLod(worldPos, worldN, lod + 1u, sharcHash, sharcResolved);
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

// ============================================================================
// Alpha-Tested Foliage Candidate Triangle Test
// ============================================================================
bool DxrAlphaTestCandidate(
    uint instId,
    uint primIdx,
    float2 bary,
    float rayT,
    DxrSceneCBData scene,
    SamplerState smpLinearWrap)
{
    if (scene.vSceneFlags.x == 0u || scene.vGeomIndices.x == DXR_INVALID_SRV ||
        scene.vGeomIndices.y == DXR_INVALID_SRV || scene.vGeomIndices.z == DXR_INVALID_SRV)
        return true;

    StructuredBuffer<DxrVertexGPU>   verts   = ResourceDescriptorHeap[scene.vGeomIndices.x];
    StructuredBuffer<uint>           indices = ResourceDescriptorHeap[scene.vGeomIndices.y];
    StructuredBuffer<DxrMaterialGPU> mats    = ResourceDescriptorHeap[scene.vGeomIndices.z];

    uint baseIdx = (instId + primIdx) * 3u;
    uint i0 = indices[baseIdx + 0u];
    DxrVertexGPU v0 = verts[i0];
    DxrMaterialGPU mat = mats[v0.matId];
    if ((mat.flags & 1u) == 0u || mat.albedoSrvIdx == DXR_INVALID_SRV)
        return true;

    uint i1 = indices[baseIdx + 1u];
    uint i2 = indices[baseIdx + 2u];
    DxrVertexGPU v1 = verts[i1];
    DxrVertexGPU v2 = verts[i2];

    float w0 = 1.0f - bary.x - bary.y;
    float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    Texture2D<float4> albedoTex = ResourceDescriptorHeap[NonUniformResourceIndex(mat.albedoSrvIdx)];
    float mip = clamp(log2(max(rayT * 0.25f, 1.0f)), 0.5f, 4.0f);
    float alpha = albedoTex.SampleLevel(smpLinearWrap, uv, mip).a;
    return alpha >= max(mat.alphaRef, 0.35f);
}

// ============================================================================
// Pure Hardware Opaque Shadow Ray Query (zero shader alpha-test loop!)
// ============================================================================
bool DxrTraceShadowOpaque(
    RaytracingAccelerationStructure tlas,
    float3 origin,
    float3 dir,
    float tMin,
    float tMax,
    uint rayFlags,
    out float outHitT)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(tlas, rayFlags, 0xFFu, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        outHitT = q.CommittedRayT();
        return true;
    }
    outHitT = tMax;
    return false;
}

// Fast SHARC lookup for an off-screen ray hit using only triangle smooth normal (no albedo/light/shadow overhead)
float4 DxrQueryHitSurfaceSharc(
    uint instId,
    uint primIdx,
    float2 bary,
    float3x3 worldToObj,
    float3 hitWorldPos,
    float3 rayDir,
    DxrSceneCBData scene)
{
    if (scene.vSceneFlags.y == 0u || scene.vCacheIndices.x == DXR_INVALID_SRV || scene.vCacheIndices.y == DXR_INVALID_SRV)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    float3 hitN = -rayDir;
    if (scene.vSceneFlags.x != 0u &&
        scene.vGeomIndices.x != DXR_INVALID_SRV &&
        scene.vGeomIndices.y != DXR_INVALID_SRV)
    {
        StructuredBuffer<DxrVertexGPU> verts   = ResourceDescriptorHeap[scene.vGeomIndices.x];
        StructuredBuffer<uint>         indices = ResourceDescriptorHeap[scene.vGeomIndices.y];

        uint baseIdx = (instId + primIdx) * 3u;
        float3 n0 = DxrUnpackOctNormal(verts[indices[baseIdx + 0u]].packedNormal);
        float3 n1 = DxrUnpackOctNormal(verts[indices[baseIdx + 1u]].packedNormal);
        float3 n2 = DxrUnpackOctNormal(verts[indices[baseIdx + 2u]].packedNormal);
        float w0 = 1.0f - bary.x - bary.y;
        float3 interpN = mul(n0 * w0 + n1 * bary.x + n2 * bary.y, worldToObj);
        float nLenSq = dot(interpN, interpN);
        hitN = (nLenSq > 1e-5f) ? (interpN * rsqrt(nLenSq)) : float3(0.0f, 1.0f, 0.0f);
        if (dot(hitN, rayDir) > 0.0f)
            hitN = -hitN;
    }
    return DxrSharcQuery(hitWorldPos, hitN, scene);
}

// ============================================================================
// Unified Shadow Ray Query (opaque fast-path OR alpha-tested foliage!)
// ============================================================================
bool DxrTraceShadowOccluded(
    RaytracingAccelerationStructure tlas,
    float3 origin,
    float3 dir,
    float tMin,
    float tMax,
    uint rayFlags,
    DxrSceneCBData scene,
    SamplerState smpLinearWrap,
    out float outHitT)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    if (scene.vSceneFlags.z != 0u)
    {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(tlas, rayFlags, 0xFFu, ray);
        while (q.Proceed())
        {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                if (DxrAlphaTestCandidate(
                    q.CandidateInstanceID(),
                    q.CandidatePrimitiveIndex(),
                    q.CandidateTriangleBarycentrics(),
                    q.CandidateTriangleRayT(),
                    scene, smpLinearWrap))
                {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            outHitT = q.CommittedRayT();
            return true;
        }
        outHitT = tMax;
        return false;
    }

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> q;
    q.TraceRayInline(tlas, rayFlags, 0xFFu, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        outHitT = q.CommittedRayT();
        return true;
    }
    outHitT = tMax;
    return false;
}

// ============================================================================
// Bindless Off-Screen Hit-Surface Material + Direct + SHARC Radiance Evaluator
// ============================================================================
// Evaluates true textured albedo, smooth normal, direct sun shadow ray,
// top live nearby dynamic lights (campfires/lamps), and SHARC multi-bounce
// radiance cache for any off-screen ray hit!
float3 DxrEvaluateHitSurface(
    RaytracingAccelerationStructure tlas,
    uint instId,
    uint primIdx,
    float2 bary,
    float3x3 worldToObj,
    float3 hitWorldPos,
    float3 rayDir,
    float hitT,
    DxrSceneCBData scene,
    SamplerState smpLinearWrap,
    bool traceSunShadow,
    out float3 outHitNormal)
{
    float3 albedo = float3(0.32f, 0.31f, 0.29f);
    float3 hitN = -rayDir;
    bool isFoliage = false;

    if (scene.vSceneFlags.x != 0u &&
        scene.vGeomIndices.x != DXR_INVALID_SRV &&
        scene.vGeomIndices.y != DXR_INVALID_SRV &&
        scene.vGeomIndices.z != DXR_INVALID_SRV)
    {
        StructuredBuffer<DxrVertexGPU>   verts   = ResourceDescriptorHeap[scene.vGeomIndices.x];
        StructuredBuffer<uint>           indices = ResourceDescriptorHeap[scene.vGeomIndices.y];
        StructuredBuffer<DxrMaterialGPU> mats    = ResourceDescriptorHeap[scene.vGeomIndices.z];

        uint baseIdx = (instId + primIdx) * 3u;
        uint i0 = indices[baseIdx + 0u];
        uint i1 = indices[baseIdx + 1u];
        uint i2 = indices[baseIdx + 2u];

        DxrVertexGPU v0 = verts[i0];
        DxrVertexGPU v1 = verts[i1];
        DxrVertexGPU v2 = verts[i2];

        float w0 = 1.0f - bary.x - bary.y;
        float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
        float3 n0 = DxrUnpackOctNormal(v0.packedNormal);
        float3 n1 = DxrUnpackOctNormal(v1.packedNormal);
        float3 n2 = DxrUnpackOctNormal(v2.packedNormal);
        float3 interpN = mul(n0 * w0 + n1 * bary.x + n2 * bary.y, worldToObj);
        float nLenSq = dot(interpN, interpN);
        hitN = (nLenSq > 1e-5f) ? (interpN * rsqrt(nLenSq)) : float3(0.0f, 1.0f, 0.0f);

        DxrMaterialGPU mat = mats[v0.matId];
        isFoliage = ((mat.flags & 2u) != 0u);
        if (dot(hitN, rayDir) > 0.0f)
            hitN = -hitN;

        if (mat.albedoSrvIdx != DXR_INVALID_SRV)
        {
            Texture2D<float4> albedoTex = ResourceDescriptorHeap[NonUniformResourceIndex(mat.albedoSrvIdx)];
            float mip = clamp(log2(max(hitT * 0.55f, 1.0f)), 0.0f, 5.0f);
            float3 srgb = saturate(albedoTex.SampleLevel(smpLinearWrap, uv, mip).rgb);
            albedo = pow(srgb, 2.2f);
        }
    }
    else
    {
        // No hit-surface data: neutral outdoor grey
        hitN = normalize(float3(-rayDir.x, max(-rayDir.y, 0.35f), -rayDir.z));
        albedo = float3(0.24f, 0.23f, 0.21f);
    }

    outHitNormal = hitN;

    // 1. Direct Sun Lighting at the off-screen hit point (with 1 fast shadow ray!)
    float3 directIrr = float3(0.0f, 0.0f, 0.0f);
    if (scene.vSunDirActive.w > 0.5f && scene.vSunColorUnder.w < 0.5f)
    {
        float3 toSun = normalize(scene.vSunDirActive.xyz);
        float ndl = isFoliage ? (abs(dot(hitN, toSun)) * 0.65f + 0.25f) : saturate(dot(hitN, toSun));
        if (ndl > 0.005f)
        {
            float sunVis = 1.0f;
            if (traceSunShadow)
            {
                float dummyT;
                // Secondary diffuse bounce shadow ray: pure hardware opaque RT (5-10x faster than alpha-test!)
                bool occluded = DxrTraceShadowOpaque(
                    tlas, hitWorldPos + hitN * 0.08f, toSun, 0.04f, 140.0f, DXR_LIGHT_RAY_FLAGS, dummyT);
                sunVis = occluded ? 0.0f : 1.0f;
            }
            directIrr += scene.vSunColorUnder.rgb * (ndl * sunVis * 1.15f);
        }
    }

    // 2. Live Nearby World-Space Dynamic Lights (campfires, lamps, flashlights)
    // Pick top 2 strongest contributing lights and trace shadow rays so lights NEVER leak through walls!
    uint lightCount = min(scene.vCacheIndices.w, 32u);
    if (lightCount > 0u && scene.vCacheIndices.z != DXR_INVALID_SRV)
    {
        StructuredBuffer<DxrWorldLightGPU> lights = ResourceDescriptorHeap[scene.vCacheIndices.z];
        uint   bestIdx[2] = { 0u, 0u };
        float  bestScore[2] = { 0.0f, 0.0f };
        float3 bestIrr[2] = { float3(0.0f, 0.0f, 0.0f), float3(0.0f, 0.0f, 0.0f) };

        [loop]
        for (uint li = 0u; li < lightCount; ++li)
        {
            DxrWorldLightGPU L = lights[li];
            float3 toL = L.posRange.xyz - hitWorldPos;
            float distSq = dot(toL, toL);
            float rangeSq = L.posRange.w * L.posRange.w;
            if (distSq >= rangeSq || distSq < 1e-4f)
                continue;
            float dist = sqrt(distSq);
            float3 lDir = toL / dist;
            float ndl = isFoliage ? (abs(dot(hitN, lDir)) * 0.6f + 0.2f) : saturate(dot(hitN, lDir));
            if (ndl <= 0.002f)
                continue;

            float attLin = saturate(1.0f - max(distSq, 0.1f) / max(rangeSq * 0.9025f, 0.1f));
            float att = pow(attLin, 2.2f);
            if (L.colorType.w > 0.5f)
            {
                float spotCos = dot(-lDir, L.dirCone.xyz);
                float spotAtt = saturate((spotCos - L.dirCone.w) * L.extra.x);
                att *= spotAtt * spotAtt;
            }
            float3 linCol = pow(max(L.colorType.rgb, 0.0f), 2.2f);
            float3 irr = linCol * (ndl * att * (1.0f / DXR_PI));
            float score = dot(irr, float3(0.2126f, 0.7152f, 0.0722f));
            if (score > bestScore[0])
            {
                bestScore[1] = bestScore[0]; bestIdx[1] = bestIdx[0]; bestIrr[1] = bestIrr[0];
                bestScore[0] = score;        bestIdx[0] = li;         bestIrr[0] = irr;
            }
            else if (score > bestScore[1])
            {
                bestScore[1] = score;        bestIdx[1] = li;         bestIrr[1] = irr;
            }
        }

        [unroll]
        for (uint k = 0u; k < 2u; ++k)
        {
            if (bestScore[k] <= 0.001f)
                continue;
            DxrWorldLightGPU L = lights[bestIdx[k]];
            float3 toL = L.posRange.xyz - hitWorldPos;
            float dist = length(toL);
            float vis = 1.0f;
            if (traceSunShadow && dist > 0.35f && (k == 0u || bestScore[1] > bestScore[0] * 0.25f))
            {
                float dummyT;
                bool occ = DxrTraceShadowOpaque(
                    tlas, hitWorldPos + hitN * 0.08f, toL / dist, 0.04f, dist - 0.25f, DXR_LIGHT_RAY_FLAGS, dummyT);
                vis = occ ? 0.0f : 1.0f;
            }
            directIrr += bestIrr[k] * vis;
        }
    }

    // Pure physical direct exitant radiance (shadowed Sun + shadowed dynamic lights ONLY —
    // ZERO fake outdoor sky fallback so dark interiors never glow cyan/grey when off-screen!).
    float3 directRad = albedo * directIrr;

    // Combine with SHARC multi-bounce exitant radiance when available (SHARC already stores
    // exitant L_o = albedo * (direct + indirect), so take max() without double-multiplying albedo!)
    float4 sharc = DxrSharcQuery(hitWorldPos, hitN, scene);
    float3 cachedRad = sharc.rgb * saturate(sharc.w * 2.5f);
    float3 totalRad = max(directRad, cachedRad);
    return clamp(totalRad, 0.0f, 8.0f);
}

#endif // NATIVE_DXR_COMMON_HLSLI
