#include "native_common.hlsli"

// Half-res 2x2 Bayer checkerboard 3D Volumetric Cloud Raymarcher
// Evaluates 1/4 of half-res pixels (= 1/16 full-res) per frame; native_clouds_temporal.cs reconstructs the rest

Texture3D<float2>   g_CloudNoise3D : register(t0);
Texture3D<float4>   g_STBN         : register(t1);
Texture2D<float2>   g_HiZ          : register(t2);

SamplerState g_SmpLinearWrap : register(s0);

RWTexture2D<float4> g_CloudRaw : register(u0); // rgb = scattered cloud radiance, a = transmittance (1 = clear sky)

static const float EARTH_RADIUS = 6371000.0f;

float Remap01(float v, float lo, float hi)
{
    return saturate((v - lo) / max(hi - lo, 1e-4f));
}

float HGPhase(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0f + g2 - 2.0f * g * cosTheta, 0.001f);
    return (1.0f - g2) / (4.0f * NATIVE_PI * pow(denom, 1.5f));
}

float DualLobePhase(float cosTheta)
{
    return lerp(HGPhase(cosTheta, 0.72f), HGPhase(cosTheta, -0.22f), 0.28f);
}

// Intersect ray from camera (0, EARTH_RADIUS, 0) against concentric spherical shell radius R
float IntersectSphereUp(float3 rayDir, float shellAlt)
{
    float r0 = EARTH_RADIUS;
    float r1 = EARTH_RADIUS + shellAlt;
    float b = r0 * rayDir.y;
    float c = r0 * r0 - r1 * r1;
    float disc = max(b * b - c, 0.0f);
    return -b + sqrt(disc);
}

float SampleCloudDensity(float3 worldPos, float heightFrac, float coverage, float detailWeight)
{
    // Height profile: flat cumulus base, billowing tapered top
    float hProfile = smoothstep(0.0f, 0.14f, heightFrac) * smoothstep(1.0f, 0.62f, heightFrac);
    if (hProfile <= 0.001f)
        return 0.0f;

    float2 windPos = worldPos.xz + vCloudWind.xy;

    // Large-scale weather macro modulation (creates natural clearings and cloud banks)
    float3 macroUVW = float3(windPos * 0.000095f, heightFrac * 0.45f);
    float macroShape = g_CloudNoise3D.SampleLevel(g_SmpLinearWrap, macroUVW, 0.0f).r;

    // Mid-scale billow shape
    float3 baseUVW = float3(windPos * 0.00026f, heightFrac * 0.85f + 0.12f);
    float2 baseSample = g_CloudNoise3D.SampleLevel(g_SmpLinearWrap, baseUVW, 0.0f).rg;

    float combined = baseSample.r * 0.68f + macroShape * 0.32f;

    // Higher anvil spreading when coverage is high (storm/overcast decks)
    float covH = lerp(coverage, min(coverage * 1.18f, 0.98f), smoothstep(0.55f, 0.92f, coverage) * smoothstep(0.25f, 0.85f, heightFrac));
    float baseDensity = Remap01(combined * hProfile, 1.0f - covH * 0.88f, 1.0f);
    if (baseDensity <= 0.001f)
        return 0.0f;

    if (detailWeight > 0.01f)
    {
        float3 detUVW = float3((windPos + float2(137.0f, -89.0f)) * 0.00115f, heightFrac * 2.2f);
        float det = g_CloudNoise3D.SampleLevel(g_SmpLinearWrap, detUVW, 0.0f).g;
        // Erode cloud edges with wispy Worley curls
        float erode = (1.0f - det) * 0.34f * detailWeight * lerp(0.55f, 1.0f, heightFrac);
        baseDensity = Remap01(baseDensity, erode, 1.0f);
    }

    return baseDensity * vSkyParams.w;
}

float LightMarch(float3 pos, float3 toSun, float baseAlt, float topAlt, float coverage)
{
    float invThick = 1.0f / max(topAlt - baseAlt, 100.0f);
    float stepLen = (topAlt - baseAlt) * 0.14f;
    float od = 0.0f;
    float3 p = pos;

    [unroll]
    for (int s = 0; s < 5; ++s)
    {
        float dist = stepLen * (float(s) + 0.65f) * (1.0f + float(s) * 0.35f);
        p = pos + toSun * dist;
        float h = saturate((p.y - baseAlt) * invThick);
        if (h >= 0.999f)
            break;
        od += SampleCloudDensity(p, h, coverage, 0.0f) * stepLen * 0.0022f;
    }

    return od;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vCloudParams.xy);
    if (any(id.xy >= halfDims))
        return;

    // 2x2 Bayer checkerboard: only march 1 pixel per 2x2 quad each frame (4-frame full cycle)
    static const uint kBayer4[4] = { 0u, 3u, 1u, 2u };
    uint bayerSlot = kBayer4[uint(vCloudParams.z) & 3u];
    uint pxSlot = (id.x & 1u) | ((id.y & 1u) << 1u);
    if (pxSlot != bayerSlot && vCloudParams.w > 0.01f)
        return;

    // Early out if the 2x2 full-res block is completely occluded by opaque WORLD geometry (Hi-Z mip 1 max depth < sky).
    // Never early-out behind foreground HUD weapons/scopes (depth <= 2.5m) so clouds remain seamlessly populated when
    // scoping out or swinging the rifle across the sky (prevents circular scope cutouts in cloud temporal history).
    uint2 hizMip1Max = uint2(max(1u, uint(vScreenParams.x) >> 1u) - 1u, max(1u, uint(vScreenParams.y) >> 1u) - 1u);
    float2 hiz = g_HiZ.Load(int3(min(id.xy, hizMip1Max), 1));
    if (hiz.y > 2.5f && hiz.y < HIZ_SKY_DEPTH * 0.5f)
    {
        g_CloudRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) / vCloudParams.xy;

    // Reconstruct world-space view ray
    float3 viewRay = normalize(ReconstructViewPos(uv, 1.0f));
    float3 rayDir = normalize(mul(viewRay, (float3x3)mInvView));

    // Below horizon: no clouds
    if (rayDir.y < 0.008f)
    {
        g_CloudRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    float baseAlt = vCloudWind.z;
    float topAlt = vCloudWind.w;
    float invThick = 1.0f / max(topAlt - baseAlt, 100.0f);

    float tStart = IntersectSphereUp(rayDir, baseAlt);
    float tEnd = IntersectSphereUp(rayDir, topAlt);
    tEnd = min(tEnd, tStart + 26000.0f);

    float rayLen = max(tEnd - tStart, 100.0f);
    const int NUM_STEPS = 28;
    float stepSize = rayLen / float(NUM_STEPS);

    // STBN spatiotemporal blue noise jitter removes step banding completely
    float jitter = SampleSTBN(g_STBN, id.xy, uint(vCloudParams.z)).r;
    float t = tStart + jitter * stepSize;

    float3 camPos = float3(mInvView._41, mInvView._42, mInvView._43);
    float3 toSun = vSunDirWorld.xyz;
    float sunActive = vSunDirWorld.w;
    float rainDens = vCloudColor.w;
    float coverage = vSkyParams.z;

    float cosTheta = dot(rayDir, toSun);
    float phase = min(DualLobePhase(cosTheta), 0.72f);

    // Direct sunlight + weather-balanced ambient sky & dark storm base colors
    float3 sunLight = vCloudColor.rgb * (sunActive * lerp(1.15f, 0.55f, rainDens));
    float3 skyTopAmb = max(vSkyColor.rgb, vSsrEnv.rgb) * lerp(0.85f, 0.40f, rainDens);
    float3 skyBotAmb = lerp(vFogColorWorld.rgb * 0.52f, vSsrEnv.rgb * 0.28f, rainDens);

    float3 accumLight = float3(0.0f, 0.0f, 0.0f);
    float transmittance = 1.0f;

    [loop]
    for (int i = 0; i < NUM_STEPS; ++i)
    {
        if (transmittance < 0.025f)
            break;

        float3 p = camPos + rayDir * t;
        // Approximate spherical altitude above ground
        float alt = length(float3(p.x - camPos.x, EARTH_RADIUS + max(p.y, 0.0f), p.z - camPos.z)) - EARTH_RADIUS;
        float hFrac = saturate((alt - baseAlt) * invThick);

        float dens = SampleCloudDensity(p, hFrac, coverage, 1.0f);
        if (dens > 0.002f)
        {
            float lightOD = LightMarch(p, toSun, baseAlt, topAlt, coverage);

            // Multi-scattering approximation (Schneider/Ozvolumes 2-octave Beer + Powder edge brightening)
            float beer = max(exp(-lightOD * 1.15f), exp(-lightOD * 0.24f) * 0.32f);
            float powder = lerp(1.0f, 1.0f - exp(-lightOD * 2.2f), saturate(0.65f - cosTheta * 0.45f));
            float directEnergy = beer * (0.45f + 0.55f * powder);

            // Height-dependent ambient scattering (bright sunlit tops, dark moody rain cloud bases)
            float3 ambient = lerp(skyBotAmb, skyTopAmb, saturate(hFrac * 0.85f + 0.15f));
            ambient *= lerp(0.55f, 1.0f, exp(-dens * 1.4f));

            float3 stepScat = sunLight * (directEnergy * phase * 1.15f) + ambient * (0.72f + 0.28f * hFrac);

            // Energy-conserving analytical integration across the step (Sebastien Hillaire / Frostbite)
            float sigmaT = dens * 0.0028f;
            float stepTrans = exp(-sigmaT * stepSize);
            float3 integ = (stepScat - stepScat * stepTrans) / max(sigmaT, 1e-5f);
            accumLight += transmittance * integ * sigmaT;
            transmittance *= stepTrans;
        }

        t += stepSize;
    }

    // Soft highlight roll-off preserves wispy cloud structure and silver-lining detail directly in front of the sun
    accumLight = max(accumLight, 0.0f);
    accumLight = accumLight / (1.0f + accumLight * 0.35f);

    // Distance atmospheric horizon fade so distant clouds merge naturally into weather/mod skybox horizons
    float horizonFade = smoothstep(0.03f, 0.20f, rayDir.y);
    float distFade = exp(-tStart * 0.000048f);
    float finalOpacity = (1.0f - transmittance) * horizonFade * lerp(0.32f, 1.0f, distFade);

    // Blend distant cloud radiance toward weather horizon fog color
    float3 horizonColor = lerp(vFogColorWorld.rgb, vSkyColor.rgb, 0.32f);
    accumLight = lerp(horizonColor * finalOpacity, accumLight * horizonFade, lerp(0.38f, 1.0f, distFade));

    g_CloudRaw[id.xy] = float4(max(accumLight, 0.0f), saturate(1.0f - finalOpacity));
}
