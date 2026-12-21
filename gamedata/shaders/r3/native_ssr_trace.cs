#include "native_common.hlsli"

Texture2D<float2>   g_HiZ           : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t1);
Texture2DMS<float4> g_Diffuse       : register(t2);
Texture2DMS<float4> g_SceneColor    : register(t3);
Texture2DMS<float4> g_MotionVectors : register(t5);
#else
Texture2D<float4>   g_Position      : register(t1);
Texture2D<float4>   g_Diffuse       : register(t2);
Texture2D<float4>   g_SceneColor    : register(t3);
Texture2D<float4>   g_MotionVectors : register(t5);
#endif
Texture3D<float4>   g_STBN          : register(t4);
TextureCube<float4> g_Env0          : register(t6);
TextureCube<float4> g_Env1          : register(t7);
Texture2D<float4>   g_Tonemap       : register(t8);
Texture3D<float4>   g_WorldGiClip0  : register(t9);
Texture3D<float4>   g_WorldGiClip1  : register(t10);

cbuffer NativeWorldGISpecCB : register(b1)
{
    float4 vWgiClip0Origin; // xyz = origin, w = voxelXZ (0.5)
    float4 vWgiClip0Extra;  // x = voxelY (0.5), y = enabled (0/1), z = intensity, w = pad
    float4 vWgiClip1Origin; // xyz = origin, w = voxelXZ (2.0)
    float4 vWgiClip1Extra;  // x = voxelY (1.5), y = pad, z = pad, w = pad
};

SamplerState g_SmpPoint      : register(s0);
SamplerState g_SmpLinear     : register(s1);
SamplerState g_SmpLinearWrap : register(s2);

RWTexture2D<float4> g_SsrRaw  : register(u0); // rgb = reflection color, a = hit viewZ (0 for sky/miss)
RWTexture2D<float4> g_SsrMeta : register(u1); // r = reflectWeight, g = roughness, b = hitConfidence, a = hitDist

void BuildBasis(float3 n, out float3 t, out float3 b)
{
    float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float k = n.x * n.y * a;
    t = float3(1.0f + s * n.x * n.x * a, s * k, -s * n.x);
    b = float3(k, s + n.y * n.y * a, -n.y);
}

// Heitz 2018 Visible Normal Distribution Function (GGX VNDF) importance sampling
float3 SampleGGXVNDF(float3 Ve, float alpha, float2 u)
{
    float3 Vh = normalize(float3(alpha * Ve.x, alpha * Ve.y, Ve.z));
    float lensq = Vh.x * Vh.x + Vh.y * Vh.y;
    float3 T1 = (lensq > 1e-6f) ? (float3(-Vh.y, Vh.x, 0.0f) * rsqrt(lensq)) : float3(1.0f, 0.0f, 0.0f);
    float3 T2 = cross(Vh, T1);

    float r = sqrt(saturate(u.x));
    float phi = 2.0f * NATIVE_PI * u.y;
    float sPhi, cPhi;
    sincos(phi, sPhi, cPhi);
    float t1 = r * cPhi;
    float t2 = r * sPhi;
    float s = 0.5f * (1.0f + Vh.z);
    t2 = (1.0f - s) * sqrt(max(1.0f - t1 * t1, 0.0f)) + s * t2;

    float3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0f, 1.0f - t1 * t1 - t2 * t2)) * Vh;
    return normalize(float3(alpha * Nh.x, alpha * Nh.y, max(0.0f, Nh.z)));
}

// Exact physical Fresnel for dielectric water (IOR = 1.333)
float FresnelDielectric(float cosI, float ior)
{
    float g2 = ior * ior - 1.0f + cosI * cosI;
    if (g2 <= 0.0f)
        return 1.0f;
    float g = sqrt(g2);
    float A = (g - cosI) / max(g + cosI, 1e-5f);
    float B = (cosI * (g + cosI) - 1.0f) / max(cosI * (g - cosI) + 1.0f, 1e-5f);
    return saturate(0.5f * A * A * (1.0f + B * B));
}

float UnpackMtl(float mtlHemi)
{
    uint packed = asuint(mtlHemi);
    uint packedMtl = ((packed >> 21u) & 15u) + (((packed & 0x80000000u) == 0u) ? 0u : 16u);
    return float(packedMtl) * (1.0f / 31.0f) * 1.333333333f;
}

float3 SampleSceneColorBilinear(float2 uv, uint2 dims)
{
#ifdef USE_MSAA
    uint2 p = min(uint2(uv * float2(dims)), dims - 1u);
    return g_SceneColor.Load(int2(p), 0).rgb;
#else
    return g_SceneColor.SampleLevel(g_SmpLinear, uv, 0.0f).rgb;
#endif
}

// Live rotated X-Ray upper-hemisphere skybox cubemap fallback (matches sky2.vs / sky2.ps exposure & tone curve!)
float3 SampleSkyFallback(float3 worldReflDir, float roughness, float hemiVis, bool isPuddle)
{
    if (vSsrFog.w > 0.5f)
        return float3(0.0f, 0.0f, 0.0f);

    float upMask = isPuddle ? smoothstep(-0.06f, 0.16f, worldReflDir.y) : smoothstep(-0.02f, 0.36f, worldReflDir.y);
    float skyVis = (isPuddle ? smoothstep(0.04f, 0.35f, hemiVis) : smoothstep(0.06f, 0.50f, hemiVis)) * upMask;
    if (skyVis <= 0.002f)
        return float3(0.0f, 0.0f, 0.0f);

    float3 d = normalize(float3(worldReflDir.x, max(worldReflDir.y, 0.015f), worldReflDir.z));

    // Rotate by sky_rotation and project onto X-Ray's upper-hemisphere skybox cubemap
    // (sky_s0/sky_s1 map y in [0..1] across cube y in [-1..+1]: d.y = d.y * 2 - 1!)
    float sRot, cRot;
    sincos(vSsrExtra.y, sRot, cRot);
    float3 skyDir = float3(d.x * cRot - d.z * sRot, d.y, d.x * sRot + d.z * cRot);
    float3 da = abs(skyDir);
    float3 domeDir = skyDir / max(da.x, max(da.y, da.z));
    domeDir.y = domeDir.y * 2.0f - 1.0f;

    float mip = isPuddle ? clamp(roughness * 2.0f, 0.0f, 1.5f) : clamp(roughness * 4.5f, 0.0f, 4.5f);
    float3 e0 = g_Env0.SampleLevel(g_SmpLinear, domeDir, mip).rgb;
    float3 e1 = g_Env1.SampleLevel(g_SmpLinear, domeDir, mip).rgb;
    float3 env = lerp(e0, e1, saturate(vSsrConfig.w));

    // Match sky2.vs / sky2.ps calibration (sky_color * 1.7 + unclamped s_tonemap + Reinhard shoulder)
    // so pitching down (sky exiting top of screen) never drops from bright liveSky into a dark fallback cliff.
    // Note: skyVis is applied once in finalReflectWeight (skyFallbackWeight), NOT multiplied into color here.
    float3 skyTint = max(vSkyColor.rgb, float3(0.002f, 0.002f, 0.002f)) * 1.7f;
    float3 cubeSky = env * skyTint;

    // Smoothly blend only the lowest horizon band into live weather fog (never wash out zenith blue sky)
    float horizonBlend = 1.0f - smoothstep(0.0f, 0.14f, d.y);
    cubeSky = lerp(cubeSky, vFogColorWorld.rgb * 1.35f, horizonBlend * 0.45f);

    float rawTm = g_Tonemap.Load(int3(0, 0, 0)).x;
    float tmScale = (isnan(rawTm) || isinf(rawTm)) ? 1.0f : clamp(rawTm, 0.35f, 2.5f);
    float3 exposedSky = cubeSky * tmScale;
    float3 tonemappedSky = (exposedSky * (1.0f + exposedSky * (1.0f / 2.89f))) / (exposedSky + 1.0f);

    // Gently rein in skybox reflection energy only on near-black midnight skies (zero penalty on overcast dusk/twilight)
    float skyLuma = dot(vSkyColor.rgb, float3(0.2126f, 0.7152f, 0.0722f));
    float nightSkyDamp = lerp(0.55f, 1.0f, smoothstep(0.008f, 0.055f, skyLuma));

    float3 sky = tonemappedSky * (vSsrParams.y * nightSkyDamp);
    return clamp(sky, 0.0f, 3.0f);
}

// World-Space Local Specular IBL from 2-cascade 3D Radiance Clipmap (used for indoor/non-puddle surfaces)
float4 SampleWgiClipmap(float3 worldPos)
{
    float3 vSize0 = float3(vWgiClip0Origin.w, vWgiClip0Extra.x, vWgiClip0Origin.w);
    float3 half0  = float3(32.0f, 16.0f, 32.0f) * vSize0;
    float3 rel0   = abs(worldPos - vWgiClip0Origin.xyz) / half0;
    float  maxR0  = max(rel0.x, max(rel0.y, rel0.z));
    float  w0     = (maxR0 < 0.96f) ? (1.0f - smoothstep(0.78f, 0.96f, maxR0)) : 0.0f;
    float4 c0     = (w0 > 0.01f)
        ? g_WorldGiClip0.SampleLevel(g_SmpLinearWrap, frac(worldPos / (vSize0 * float3(64.0f, 32.0f, 64.0f))), 0.0f)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (w0 >= 0.99f)
        return c0;

    float3 vSize1 = float3(vWgiClip1Origin.w, vWgiClip1Extra.x, vWgiClip1Origin.w);
    float3 half1  = float3(32.0f, 16.0f, 32.0f) * vSize1;
    float3 rel1   = abs(worldPos - vWgiClip1Origin.xyz) / half1;
    float  maxR1  = max(rel1.x, max(rel1.y, rel1.z));
    float  w1     = (maxR1 < 0.96f) ? (1.0f - smoothstep(0.78f, 0.96f, maxR1)) : 0.0f;
    float4 c1     = (w1 > 0.01f)
        ? g_WorldGiClip1.SampleLevel(g_SmpLinearWrap, frac(worldPos / (vSize1 * float3(64.0f, 32.0f, 64.0f))), 0.0f)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);
    return lerp(c1 * w1, c0, w0);
}

// How much open sky a mirrored ray really sees past the screen edge (1 = open). The clipmap remembers trees and
// buildings for a few seconds after they leave the view, so they keep blocking the sky instead of the ground
// flashing bright. The first metres above the surface are skipped, the ground and grass fill those voxels.
float TraceSkyVisibility(float3 originWorld, float3 worldRefl)
{
    if (vWgiClip0Extra.y < 0.5f || worldRefl.y < 0.02f)
        return 1.0f;

    float3 half0 = float3(32.0f * vWgiClip0Origin.w, 16.0f * vWgiClip0Extra.x, 32.0f * vWgiClip0Origin.w);
    float start = 1.2f / worldRefl.y;
    if (start > 50.0f)
        return 1.0f;
    float ratio = pow(60.0f / start, 1.0f / 9.0f);
    float dist = start;
    float vis = 1.0f;
    [loop]
    for (int s = 0; s < 10; ++s)
    {
        float3 p = originWorld + worldRefl * dist;
        float3 rel0 = abs(p - vWgiClip0Origin.xyz) / half0;
        float coarse = smoothstep(0.70f, 0.90f, max(rel0.x, max(rel0.y, rel0.z)));
        float clearFrom = lerp(1.0f, 2.6f, coarse);
        float clear = smoothstep(clearFrom, clearFrom * 1.6f, worldRefl.y * dist);
        if (clear > 0.0f)
        {
            float occ = smoothstep(0.03f, 0.30f, SampleWgiClipmap(p).a);
            vis *= 1.0f - occ * clear * 0.65f;
            if (vis < 0.05f)
                return 0.0f;
        }
        dist *= ratio;
    }
    return vis;
}

float4 TraceWorldGiSpecular(float3 originWorld, float3 worldRefl)
{
    static const float kSpecDists[4] = { 1.15f, 2.85f, 6.50f, 14.0f };
    float3 accumRad = float3(0.0f, 0.0f, 0.0f);
    float trans = 1.0f;
    [unroll]
    for (int s = 0; s < 4; ++s)
    {
        float4 vox = SampleWgiClipmap(originWorld + worldRefl * kSpecDists[s]);
        float occ = saturate(vox.a * 0.78f);
        accumRad += trans * vox.rgb * (0.35f + 0.65f * occ);
        trans *= (1.0f - occ * 0.85f);
        if (trans < 0.05f)
            break;
    }
    return float4(clamp(accumRad * 0.42f, 0.0f, 2.5f), saturate(trans));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

#ifdef USE_MSAA
    float4 gpos = g_Position.Load(int2(id.xy), 0);
    float4 gcol = g_Diffuse.Load(int2(id.xy), 0);
    float hudMask = g_MotionVectors.Load(int2(id.xy), 0).b;
#else
    float4 gpos = g_Position.Load(int3(id.xy, 0));
    float4 gcol = g_Diffuse.Load(int3(id.xy, 0));
    float hudMask = g_MotionVectors.Load(int3(id.xy, 0)).b;
#endif
    float gloss = gcol.a;

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ >= vSsrFog.z || isnan(viewZ) || isinf(viewZ))
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, 1.0f, 0.0f, 0.0f);
        return;
    }

    float puddleMask = 0.0f;
    float puddleDepth = 0.0f;
    bool isHud = IsAtmosHudTag(hudMask);
    bool isPuddle = false;

    float mtl = UnpackMtl(gpos.w);
    bool isFlora = IsFloraMtl(mtl) || IsAtmosFloraTag(hudMask);
    // Terrain sentinel covers Atmos 2.69 terrain (mtl 1.2903 / 1.3333) AND standalone SSS24 terrain (velocity.b = -0.3)
    bool isTerrain = (abs(mtl - 1.311828f) <= 0.030f) || IsSsfxTerrainTag(hudMask);
    bool isAtmosPbrTerrain = (abs(mtl * (31.0f / 1.333333f) - 30.0f) < 0.25f);
    bool isAtmosCloth = (!isTerrain && !isFlora && IsAtmosPbrWorldOrHud(mtl, isHud) && AtmosPbrCloth(gcol));
    if (isAtmosCloth)
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, 1.0f, 0.0f, 0.0f);
        return;
    }

    float roughness = clamp(1.0f - saturate(gloss * 1.05f), 0.02f, 0.98f);

    // Decode shader-pack (Atmos 2.69 / SSS 24) terrain puddles accurately and skip SSR on non-puddle
    // wet terrain so bumpy mud/gravel roads never get noisy grazing sky sheen.
    bool needExtTerrainCheck = (!isHud && isTerrain);
    bool maybeExtNonTerrainPuddle = (!isHud && !isTerrain && !isFlora && gloss > 0.72f);

    if (!needExtTerrainCheck && !maybeExtNonTerrainPuddle && (roughness > vSsrConfig.y || gloss < 0.16f))
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackGBufNormal(gpos.xy);
    if (needExtTerrainCheck)
    {
        float extPuddle = 0.0f;
        if (isAtmosPbrTerrain)
        {
            // Atmos 2.69 PBR terrain packs exact puddle mask into the LSBs of G-Buffer normal.x
            uint a = f32tof16(gpos.x) & 0x7FFFu;
            uint span = (uint)clamp(13 - (int)(a >> 10), 1, 4);
            uint mBits = (1u << span) - 1u;
            extPuddle = (float)(a & mBits) / (float)mBits;
        }
        else
        {
            // Atmos 2.69 pseudo-PBR & SSS24 terrain encode standing puddles in gloss [0.52 .. 0.80]
            // with normals flattened upward (worldN.y > 0.90), separating them from damp bumpy dirt/mud.
            float3 worldN = normalize(mul(viewN, (float3x3)mInvView));
            extPuddle = smoothstep(0.52f, 0.78f, gloss) * smoothstep(0.90f, 0.98f, worldN.y);
        }

        if (extPuddle <= 0.04f)
        {
            g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
            g_SsrMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
            return;
        }

        puddleMask = extPuddle;
        puddleDepth = extPuddle;
        isPuddle = true;
        roughness = lerp(roughness, 0.015f, smoothstep(0.04f, 0.35f, puddleMask));
    }
    else if (maybeExtNonTerrainPuddle)
    {
        // Flat standing water on non-terrain surfaces (asphalt/concrete)
        float3 worldN = normalize(mul(viewN, (float3x3)mInvView));
        float extPuddle = smoothstep(0.76f, 0.90f, gloss) * smoothstep(0.94f, 0.99f, worldN.y);
        if (extPuddle > 0.04f)
        {
            puddleMask = extPuddle;
            puddleDepth = extPuddle;
            isPuddle = true;
            roughness = lerp(roughness, 0.015f, smoothstep(0.04f, 0.35f, puddleMask));
        }
    }
    float3 viewDir = normalize(viewPos);
    float3 toCam = -viewDir;

    float nDotV = saturate(dot(viewN, toCam));

    float fogT = saturate((length(viewPos) - vSsrFog.x) * vSsrFog.y);
    float fogFade = (1.0f - fogT) * (1.0f - fogT);
    float distFade = 1.0f - smoothstep(vSsrFog.z * 0.72f, vSsrFog.z, viewZ);

    float waterFresnel = FresnelDielectric(nDotV, 1.333f);
    float reflectWeight = 0.0f;
    float steepSceneFloor = 0.0f;
    float puddleSkyFloor = 0.0f;

    if (isPuddle)
    {
        // Depth-graded physical water optics (IOR 1.333):
        //  - Steep lookdown: translucent water so mud/dirt/stones show underneath (no flooded mirror sheet)
        //  - Shallow grazing angles: crisp mirror reflection driven by physical dielectric Fresnel
        steepSceneFloor = lerp(0.02f, 0.07f, puddleDepth);
        puddleSkyFloor  = lerp(0.015f, 0.055f, puddleDepth);
        float puddleFresnel = max(waterFresnel, steepSceneFloor);
        float depthWeight = lerp(0.35f, 1.0f, puddleDepth);
        reflectWeight = clamp(puddleMask * depthWeight * puddleFresnel * vSsrParams.x, 0.0f, 0.94f) * fogFade * distFade;
    }
    else
    {
        // Real grazing-angle Fresnel on genuinely smooth/wet roofs, metal, concrete, and asphalt
        // (attenuate rough bumpy surfaces so rough mud/gravel/plaster never get noisy grazing sky static)
        float schlick = lerp(0.03f, 1.0f, pow(1.0f - nDotV, 5.0f));
        float wetFresnel = lerp(schlick, waterFresnel, saturate(vSsrEnv.w * 0.5f + 0.35f));
        float worldSmoothGate = smoothstep(0.24f, 0.55f, gloss) * smoothstep(0.62f, 0.18f, roughness);
        float reflGloss = gloss * wetFresnel * (isFlora ? 0.16f : 1.0f);
        float worldMask = clamp(reflGloss * worldSmoothGate * vSsrParams.x * 1.05f, 0.0f, 0.84f);
        float wpnCap = vSsrParams.w + vSsrEnv.w * 0.12f;
        float wpnSmoothMask = smoothstep(0.58f, 0.22f, roughness);
        float wpnMask = clamp(gloss * schlick * vSsrParams.z * wpnSmoothMask, 0.0f, wpnCap);

        reflectWeight = (isHud ? wpnMask : worldMask) * fogFade * distFade;
        reflectWeight *= smoothstep(vSsrConfig.y, max(vSsrConfig.y - 0.14f, 0.05f), roughness);
    }

    float minReflectWeight = isPuddle ? 0.012f : 0.025f;
    if (reflectWeight < minReflectWeight)
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
        return;
    }

    // Pure zero-jitter mirror ray for standing-water puddles & HUD; GGX VNDF for rough wet/metallic surfaces
    float4 noise = (isHud || isPuddle) ? SampleSTBN(g_STBN, id.xy, 0u) : SampleSTBN(g_STBN, id.xy, uint(vGtaoExtra.w));
    float3 reflDir;
    if (isHud || isPuddle)
    {
        reflDir = reflect(viewDir, viewN);
    }
    else
    {
        float3 T, B;
        BuildBasis(viewN, T, B);
        float3 Ve = float3(dot(toCam, T), dot(toCam, B), max(dot(toCam, viewN), 0.02f));
        float ggxAlpha = clamp(roughness * roughness * 0.55f, 0.001f, 0.42f);
        float3 Hlocal = SampleGGXVNDF(Ve, ggxAlpha, noise.xy);
        float3 Hview = normalize(T * Hlocal.x + B * Hlocal.y + viewN * Hlocal.z);
        reflDir = reflect(viewDir, Hview);

        if (dot(reflDir, viewN) < 0.02f)
            reflDir = reflect(viewDir, viewN);
    }

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);
    float hemiVis = UnpackGBufHemi(gpos.w);
    float3 worldRefl = normalize(mul(float4(reflDir, 0.0f), mInvView).xyz);

    float3 fallbackSky = SampleSkyFallback(worldRefl, roughness, hemiVis, isPuddle);
    float skyFallbackWeight = isPuddle
        ? (smoothstep(0.04f, 0.35f, hemiVis) * smoothstep(-0.06f, 0.16f, worldRefl.y))
        : (smoothstep(0.06f, 0.50f, hemiVis) * smoothstep(-0.02f, 0.36f, worldRefl.y));

    // Gentle shadow-sky grounding on sunlit days (keeps blue sky & clouds vivid while avoiding bright white
    // puddles inside deep building shadows; local object reflections are NEVER dimmed!)
    float shadowSkyMod = 1.0f;
    float rainSkyMod = 1.0f;
    if (isPuddle)
    {
#ifdef USE_MSAA
        float3 curScene = g_SceneColor.Load(int2(id.xy), 0).rgb;
#else
        float3 curScene = g_SceneColor.Load(int3(id.xy, 0)).rgb;
#endif
        float sceneLum = dot(curScene, float3(0.2126f, 0.7152f, 0.0722f));
        float sunOut = smoothstep(0.05f, 0.18f, vSsrExtra.x);
        float litGround = smoothstep(0.02f, 0.16f, sceneLum);
        shadowSkyMod = lerp(1.0f, lerp(0.55f, 1.0f, litGround), sunOut);
        rainSkyMod = lerp(1.0f, 0.85f, saturate(vSsrEnv.w));
        fallbackSky *= shadowSkyMod * rainSkyMod;
    }

    // World-Space Local Specular IBL for indoor/sheltered glossy non-puddle surfaces and weapons.
    // On open outdoor upward-facing wet roads (high hemiVis + worldN.y), dark roadside/ground voxels
    // must NOT overwrite sky reflections and darken asphalt below its diffuse color.
    if (!isPuddle && vWgiClip0Extra.y > 0.5f && viewZ < 32.0f && gloss > 0.30f && reflectWeight > 0.05f)
    {
        float outdoorRoadMask = isHud ? 0.0f : (smoothstep(0.25f, 0.60f, hemiVis) * smoothstep(0.70f, 0.90f, worldN.y));
        float wgiApply = 1.0f - outdoorRoadMask;
        if (wgiApply > 0.01f)
        {
            float3 wgiStart = isHud
                ? (float3(mInvView._41, mInvView._42, mInvView._43) + worldN * 0.30f)
                : (worldPos + worldN * 0.22f + worldRefl * 0.25f);
            float4 localIbl = TraceWorldGiSpecular(wgiStart, worldRefl);
            float localOcc = saturate(1.0f - localIbl.a) * wgiApply;
            float glossGate = smoothstep(0.18f, 0.48f, gloss);
            float iblLuma = dot(localIbl.rgb, float3(0.2126f, 0.7152f, 0.0722f));
            float iblWeightGate = saturate(iblLuma * 4.5f);
            float skyTrans = lerp(1.0f, localIbl.a, wgiApply);
            fallbackSky = localIbl.rgb * (glossGate * wgiApply) + fallbackSky * skyTrans;
            skyFallbackWeight = max(skyFallbackWeight * skyTrans, localOcc * 0.55f * glossGate * iblWeightGate);
        }
    }

    // Puddles and open wet ground only, sheltered surfaces already use the clipmap above
    float skyOpenMask = isHud ? 0.0f : (isPuddle ? 1.0f
        : smoothstep(0.25f, 0.60f, hemiVis) * smoothstep(0.70f, 0.90f, worldN.y));

    // Rays pointing strongly toward the camera cannot reliably hit on-screen surfaces
    float cameraFade = smoothstep(-0.72f, -0.15f, reflDir.z);
    if (cameraFade <= 0.01f)
    {
        float missWeight = reflectWeight * skyFallbackWeight;
        if (isPuddle)
        {
            float skyRatio = max(waterFresnel, puddleSkyFloor) / max(max(waterFresnel, steepSceneFloor), 1e-4f);
            missWeight *= skyRatio;
        }
        if (skyOpenMask > 0.01f && missWeight > 0.004f)
            missWeight *= lerp(1.0f, TraceSkyVisibility(worldPos, worldRefl), skyOpenMask);
        g_SsrRaw[id.xy] = float4(fallbackSky, 0.0f);
        g_SsrMeta[id.xy] = float4(missWeight, roughness, 0.0f, 0.0f);
        return;
    }

    // Initialize screen-space ray with PERSPECTIVE-EXACT (uv, 1/z) interpolation!
    // In perspective projection, screen UV and 1/viewZ are strictly linear along any 3D ray.
    float maxRayDist = isHud ? 12.0f : (isPuddle ? 120.0f : 90.0f);
    if (reflDir.z < -1e-4f)
    {
        float maxToNear = max((viewPos.z - 0.12f) / (-reflDir.z), 0.1f);
        maxRayDist = min(maxRayDist, maxToNear * 0.92f);
    }

    float normalBias = isHud ? 0.012f : (isPuddle ? (0.014f + viewZ * 0.0014f) : (0.03f + viewZ * 0.0025f));
    float3 rayOrigin = viewPos + viewN * normalBias;
    float3 rayEnd = rayOrigin + reflDir * maxRayDist;

    float3 startScr = ProjectViewPosToUV(rayOrigin);
    float3 endScr = ProjectViewPosToUV(rayEnd);
    float2 rayDeltaUV = endScr.xy - startScr.xy;

    // Clip screen ray to [0, 1] UV box so every step covers visible screen pixels
    float tMax = 1.0f;
    if (rayDeltaUV.x > 1e-5f)       tMax = min(tMax, (1.0f - startScr.x) / rayDeltaUV.x);
    else if (rayDeltaUV.x < -1e-5f) tMax = min(tMax, (0.0f - startScr.x) / rayDeltaUV.x);
    if (rayDeltaUV.y > 1e-5f)       tMax = min(tMax, (1.0f - startScr.y) / rayDeltaUV.y);
    else if (rayDeltaUV.y < -1e-5f) tMax = min(tMax, (0.0f - startScr.y) / rayDeltaUV.y);
    tMax = saturate(tMax);

    rayDeltaUV *= tMax;
    float startInvZ = 1.0f / max(rayOrigin.z, 0.05f);
    float endInvZ   = 1.0f / max(rayEnd.z, 0.05f);
    float deltaInvZ = (endInvZ - startInvZ) * tMax;

    uint baseSteps = uint(clamp(vSsrConfig.x, 12.0f, 48.0f));
    uint numSteps = isPuddle
        ? min(baseSteps + (baseSteps >> 1), 60u)
        : ((!isHud && (roughness > 0.30f || viewZ > 40.0f)) ? max(10u, baseSteps >> 1) : baseSteps);
    float invSteps = 1.0f / float(numSteps);
    float maxMip = clamp(vMisc.x - 1.0f, 0.0f, isPuddle ? 2.0f : 3.0f);

    bool hitFound = false;
    float2 hitUV = float2(0.0f, 0.0f);
    float hitZ = 0.0f;
    float hitT = 1.0f;
    float prevT = 0.0f;

    [loop]
    for (uint s = 0; s < numSteps; ++s)
    {
        float jitter = isPuddle ? (0.15f + noise.z * 0.55f) : (0.25f + noise.z * 0.75f);
        float tLin = (float(s) + jitter) * invSteps;
        // Quadratic near-field clustering captures crisp shoreline contact of grass/boots/fences + full distant trees/houses
        float t = lerp(tLin, tLin * tLin, isPuddle ? 0.55f : 0.50f);

        float2 curUV = startScr.xy + rayDeltaUV * t;
        float curInvZ = startInvZ + deltaInvZ * t;
        if (any(curUV < 0.001f) || any(curUV > 0.999f) || curInvZ <= 1e-5f)
            break;
        float curZ = 1.0f / curInvZ;
        if (curZ <= 0.1f)
            break;

        float stepPx = length(rayDeltaUV * vScreenParams.xy) * max(t - prevT, invSteps * 0.5f);
        float mip = (isPuddle && tLin < 0.45f) ? 0.0f
            : ((s > 3u) ? clamp(floor(log2(max(stepPx, 1.0f))) - 1.0f, 0.0f, maxMip) : 0.0f);

        float coarseZ = g_HiZ.SampleLevel(g_SmpPoint, curUV, mip).x;
        if (coarseZ < curZ)
        {
            float sampleZ = g_HiZ.SampleLevel(g_SmpPoint, curUV, 0.0f).x;
            uint2 samplePix = min(uint2(curUV * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
            float sampleHud = g_MotionVectors.Load(int2(samplePix), 0).b;
#else
            float sampleHud = g_MotionVectors.Load(int3(samplePix, 0)).b;
#endif
            bool validOccluder = (sampleZ < HIZ_SKY_DEPTH - 1.0f) && !IsAtmosHudTag(sampleHud);
            float prevZ = 1.0f / max(startInvZ + deltaInvZ * prevT, 1e-5f);
            float stepZSpan = abs(curZ - prevZ);
            float thickness = (isPuddle ? 0.20f : 0.16f) + sampleZ * 0.045f + stepZSpan * 0.25f;
            float delta = curZ - sampleZ;

            if (validOccluder && delta > 0.002f && delta < thickness)
            {
                // 5-step perspective-exact binary search on Mip 0 eliminates banding completely
                float lo = prevT;
                float hi = t;
                [unroll]
                for (int b = 0; b < 5; ++b)
                {
                    float mid = 0.5f * (lo + hi);
                    float2 midUV = startScr.xy + rayDeltaUV * mid;
                    float midZRay = 1.0f / max(startInvZ + deltaInvZ * mid, 1e-5f);
                    float midZ = g_HiZ.SampleLevel(g_SmpPoint, midUV, 0.0f).x;
                    uint2 midPix = min(uint2(midUV * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
                    float midHud = g_MotionVectors.Load(int2(midPix), 0).b;
#else
                    float midHud = g_MotionVectors.Load(int3(midPix, 0)).b;
#endif
                    if (midZ < midZRay && !IsAtmosHudTag(midHud))
                        hi = mid;
                    else
                        lo = mid;
                }

                float2 refUV = startScr.xy + rayDeltaUV * hi;
                float refZRay = 1.0f / max(startInvZ + deltaInvZ * hi, 1e-5f);
                float refZ = g_HiZ.SampleLevel(g_SmpPoint, refUV, 0.0f).x;
                uint2 refPix = min(uint2(refUV * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
                float refHud = g_MotionVectors.Load(int2(refPix), 0).b;
#else
                float refHud = g_MotionVectors.Load(int3(refPix, 0)).b;
#endif
                if (refZ < HIZ_SKY_DEPTH - 1.0f && !IsAtmosHudTag(refHud) && abs(refZRay - refZ) < thickness * 1.4f)
                {
                    // World-Y plane guard on puddles and wet horizontal roads: reject impossible below-surface self-intersections
                    bool aboveWater = true;
                    if (isPuddle || (!isHud && worldN.y > 0.85f))
                    {
                        float3 hitView = ReconstructViewPos(refUV, refZ);
                        float hitWorldY = dot(float4(hitView, 1.0f), float4(mInvView._12, mInvView._22, mInvView._32, mInvView._42));
                        aboveWater = (hitWorldY >= worldPos.y - (isPuddle ? 0.04f : 0.08f));
                    }

                    if (aboveWater)
                    {
                        hitFound = true;
                        hitUV = refUV;
                        hitZ = refZ;
                        hitT = hi;
                        break;
                    }
                }
            }
        }
        prevT = t;
    }

    float3 outColor = fallbackSky;
    float hitConfidence = 0.0f;
    float hitDist = 0.0f;
    float skySeen = 0.0f; // how surely the reflected sky itself is on screen
    float3 hitColor = float3(0.0f, 0.0f, 0.0f);
    bool hitOnScreenSky = false;

    if (hitFound)
    {
        float3 hitScene = SampleSceneColorBilinear(hitUV, dims);
        float2 edge = min(hitUV, 1.0f - hitUV);
        float edgeFade = saturate(min(edge.x, edge.y) * 14.0f);
        float rayFade = 1.0f - smoothstep(0.86f, 1.0f, hitT);
        hitConfidence = saturate(edgeFade * rayFade * cameraFade);

        hitColor = hitScene;
        outColor = lerp(fallbackSky, hitScene, hitConfidence);

        float3 hitViewPos = ReconstructViewPos(hitUV, hitZ);
        hitDist = length(hitViewPos - viewPos);
    }
    else if (isPuddle && reflDir.z > 0.04f && vSsrFog.w < 0.5f)
    {
        // Live on-screen sky & 3D volumetric cloud hit test: reflects the actual blue sky & drifting clouds!
        float3 skyProj = ProjectViewPosToUV(viewPos + reflDir * 4000.0f);
        if (all(skyProj.xy > 0.004f) && all(skyProj.xy < 0.996f))
        {
            float skyZ = g_HiZ.SampleLevel(g_SmpPoint, skyProj.xy, 0.0f).x;
            uint2 skyPix = min(uint2(skyProj.xy * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
            float skyHud = g_MotionVectors.Load(int2(skyPix), 0).b;
#else
            float skyHud = g_MotionVectors.Load(int3(skyPix, 0)).b;
#endif
            if (skyZ >= HIZ_SKY_DEPTH * 0.5f && !IsAtmosHudTag(skyHud))
            {
                float3 liveSky = SampleSceneColorBilinear(skyProj.xy, dims);
                if (!any(isnan(liveSky)) && !any(isinf(liveSky)))
                {
                    float2 skyEdge = min(skyProj.xy, 1.0f - skyProj.xy);
                    float skyFade = smoothstep(0.008f, 0.16f, skyEdge.x) * smoothstep(0.008f, 0.16f, skyEdge.y);
                    // Apply identical shadowSkyMod * rainSkyMod to liveSky and fallbackSky so pitch transitions are seamless
                    outColor = lerp(fallbackSky, liveSky * (shadowSkyMod * rainSkyMod), skyFade * 0.96f);
                    hitOnScreenSky = true;
                    skySeen = skyFade;
                    hitDist = 50.0f;
                }
            }
        }
    }

    float skyVisible = 1.0f;
    if (skyOpenMask > 0.01f && hitConfidence < 0.98f && skySeen < 0.98f && skyFallbackWeight > 0.01f)
    {
        skyVisible = lerp(1.0f, TraceSkyVisibility(worldPos, worldRefl), skyOpenMask * (1.0f - skySeen));
        if (hitFound)
            outColor = lerp(fallbackSky, hitColor, hitConfidence / max(hitConfidence + (1.0f - hitConfidence) * skyVisible, 1e-3f));
    }

    if (any(isnan(outColor)) || any(isinf(outColor)))
        outColor = fallbackSky;

    if (isHud)
    {
        float peak = max(outColor.r, max(outColor.g, outColor.b));
        outColor *= 1.0f / (1.0f + peak * 0.45f);
        outColor = min(outColor, float3(1.5f, 1.5f, 1.5f));
    }

    float finalReflectWeight;
    if (isPuddle)
    {
        // Keep sky weight consistent across on-screen vs off-screen sky so pitching down never drops reflection alpha
        float skyW = hitOnScreenSky ? max(skyFallbackWeight, smoothstep(0.04f, 0.35f, hemiVis)) : skyFallbackWeight;
        float skyRatio = max(waterFresnel, puddleSkyFloor) / max(max(waterFresnel, steepSceneFloor), 1e-4f);
        finalReflectWeight = reflectWeight * lerp(skyW * skyRatio * skyVisible, 1.0f, hitConfidence);
    }
    else
    {
        finalReflectWeight = reflectWeight * lerp(skyFallbackWeight * skyVisible, 1.0f, hitConfidence);
    }

    g_SsrRaw[id.xy] = float4(clamp(outColor, 0.0f, 16.0f), hitZ);
    g_SsrMeta[id.xy] = float4(finalReflectWeight, roughness, hitConfidence, saturate(hitDist * 0.02f));
}
