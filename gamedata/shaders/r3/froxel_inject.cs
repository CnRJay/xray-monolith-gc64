#include "froxel_common.hlsli"

Texture2D<float4>              g_WindField : register(t0);
StructuredBuffer<SFroxelLight> g_Lights    : register(t1);
SamplerState                   g_SmpLinear : register(s0);
RWTexture3D<float4>            g_MediaOut  : register(u0);

[numthreads(8, 8, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint3 dims = uint3(vGridParams.xyz);
    if (any(id >= dims))
        return;

    float jitter = FroxelIGN(id, vWindAndJitter.w);
    float3 worldPos = FroxelToWorldPos(id, jitter);

    // Sample live 256x256 GPU wind-field + blast/anomaly shockwave simulation
    float2 localWindBend = float2(0.0f, 0.0f);
    float localShockCrush = 0.0f;
    if (vWindFieldOrigin.w > 0.5f)
    {
        float2 wUV = (worldPos.xz - vWindFieldOrigin.xy) * vWindFieldOrigin.z + 0.5f;
        if (all(wUV >= 0.01f) && all(wUV <= 0.99f))
        {
            float4 wf = g_WindField.SampleLevel(g_SmpLinear, wUV, 0.0f);
            float groundWeight = exp(-max(worldPos.y - (vCameraPos.y - 2.0f), 0.0f) * 0.08f);
            localWindBend = wf.xy * groundWeight;
            localShockCrush = saturate(wf.z) * groundWeight;
        }
    }

    // Base weather fog density scaled into physically balanced extinction units (1/m)
    // Scale by fog_density / fog_far and Atmospherics ssfx_fog_scattering hookup
    float envFog = clamp(vFogParams.x, 0.0f, 2.0f);
    float fogFar = max(vFogParams.z, 50.0f);
    float weatherFogRate = clamp(envFog / fogFar, 0.0f, 0.015f);
    float rainRaw = saturate(vFogParams.w);
    float fogScatterHook = lerp(1.0f, vFroxelV2.w, 0.45f);
    // Heavy storms create genuine atmospheric downpour haze and rolling visibility squalls,
    // while crystal-clear mornings stay clean instead of adding a milky veil over combine_1's distance fog.
    float rainExtinction = rainRaw * 0.0014f + rainRaw * rainRaw * 0.0085f;
    float baseExtinction = (0.00010f + weatherFogRate * 0.32f + rainExtinction) * vFogColor.w * fogScatterHook;

    // Height-stratified valley & swamp mist (world elevation + camera-relative ground hug)
    float relHeight = worldPos.y - (vCameraPos.y - 1.6f);
    float heightFalloff = exp(-max(relHeight, -4.0f) * 0.045f);
    heightFalloff = clamp(heightFalloff, 0.15f, 1.35f);

    // Animated 3D curl-advected wind mist pockets + valley/swamp low-lying fog banks
    float windSpeed = clamp(vHemiColor.w * 0.08f, 0.15f, 1.5f) * (1.0f + rainRaw * 1.4f);
    float3 windDrift = float3(vWindAndJitter.x, 0.08f + rainRaw * 0.15f, vWindAndJitter.y) * (vAmbientColor.w * windSpeed);
    float3 samplePos = worldPos - float3(localWindBend.x, localShockCrush * 0.65f, localWindBend.y) * 2.2f;
    float n = Fbm3D(samplePos * 0.045f + windDrift);
    float valleyNoise = Fbm3D(samplePos * float3(0.018f, 0.055f, 0.018f) + windDrift * 0.65f + float3(5.3f, 0.0f, 11.7f));
    float valleyLayer = exp(-max(relHeight + 0.8f, 0.0f) * 0.22f) * smoothstep(0.35f, 0.80f, valleyNoise);
    float mistDriver = saturate(weatherFogRate * 165.0f + rainRaw * 1.35f);
    float valleyMist = valleyLayer * vFroxelV2.y * (0.00025f + mistDriver * 0.0016f + weatherFogRate * 0.42f + rainRaw * 0.0012f) * vFogColor.w;
    float gustDensityBoost = 1.0f + length(localWindBend) * 0.14f + localShockCrush * 0.45f;
    float noiseMod = lerp(0.68f - rainRaw * 0.12f, 1.42f + rainRaw * 0.35f, n) * gustDensityBoost;

    // Soft near-camera fade so fog never muddies weapon HUD / immediate foreground
    float camDist = length(worldPos - vCameraPos.xyz);
    float nearFade = smoothstep(0.6f, 4.5f, camDist);

    float extinction = (baseExtinction * heightFalloff * noiseMod + valleyMist) * nearFade;

    // Scattering albedo tinted subtly toward weather fog color
    float3 albedo = lerp(float3(0.88f, 0.90f, 0.92f), saturate(vFogColor.rgb * 1.15f + 0.15f), 0.45f);

    // Localized 3D Volumetric Smoke Plumes (campfires / burners) & Anomaly Mist Pockets
    uint numLights = min((uint)(vCascadeAndLights.z + 0.5f), 32u);
    if (numLights > 0u && camDist < 85.0f)
    {
        float localExt = 0.0f;
        float3 localTint = float3(0.0f, 0.0f, 0.0f);
        float tintWeight = 0.0f;
        float tSec = vAmbientColor.w;

        [loop]
        for (uint li = 0u; li < numLights; ++li)
        {
            SFroxelLight L = g_Lights[li];
            // Only point lights (campfires, barrel fires, electro/chemical/gravitational anomalies)
            if (L.spotParams.z > 0.5f)
                continue;

            float3 d = worldPos - L.posRange.xyz;
            float range = max(L.colorVol.w, 1.0f);
            float maxHoriz = min(range * 0.55f, 4.2f);
            if (dot(d.xz, d.xz) > (maxHoriz * maxHoriz * 2.25f) || d.y < -2.0f || d.y > 6.5f)
                continue;

            float3 lc = L.colorVol.rgb;
            float maxC = max(lc.r, max(lc.g, lc.b));
            if (maxC < 0.08f)
                continue;

            // 1. Warm orange/red fire light -> rising wind-bent 3D volumetric campfire smoke plume above flames
            bool isWarmFire = (lc.r > lc.g * 1.18f && lc.r > lc.b * 1.65f);
            if (isWarmFire && d.y > 0.85f && d.y < 6.0f)
            {
                float hNorm = saturate((d.y - 0.85f) / 5.15f);
                // Plume widens and bends smoothly downwind as it rises
                float2 windDriftXZ = (vWindAndJitter.xy * clamp(vHemiColor.w * 0.12f, 0.15f, 1.2f) + localWindBend * 0.55f) * (hNorm * 1.85f);
                float2 relXZ = d.xz - windDriftXZ;
                float plumeRad = lerp(0.40f, 1.85f, hNorm);
                float radial = 1.0f - saturate(length(relXZ) / plumeRad);
                if (radial > 0.01f)
                {
                    float billow = Fbm3D(worldPos * 0.75f - float3(vWindAndJitter.x * 0.4f, tSec * 0.85f, vWindAndJitter.y * 0.4f));
                    float vertEnv = smoothstep(0.0f, 0.24f, hNorm) * (1.0f - smoothstep(0.42f, 1.0f, hNorm));
                    float plume = radial * radial * vertEnv * smoothstep(0.32f, 0.84f, billow);
                    float addE = plume * 0.013f * clamp(vFogColor.w, 0.5f, 1.8f);
                    localExt += addE;
                    localTint += float3(0.86f, 0.87f, 0.90f) * addE;
                    tintWeight += addE;
                }
            }
            // 2. Vivid cyan/green/violet anomaly light -> swirling localized 3D anomaly mist pocket
            else if (lc.b > lc.r * 1.45f || (lc.g > lc.r * 1.28f && lc.g > lc.b * 1.25f))
            {
                float anomRad = clamp(range * 0.36f, 1.2f, 3.6f);
                float dist = length(d * float3(1.0f, 1.35f, 1.0f));
                if (dist < anomRad)
                {
                    float falloff = 1.0f - saturate(dist / anomRad);
                    float swirl = Fbm3D(worldPos * 0.65f + float3(tSec * 0.25f, -tSec * 0.35f, -tSec * 0.20f));
                    float pocket = falloff * falloff * smoothstep(0.25f, 0.85f, swirl);
                    float addE = pocket * 0.028f * clamp(vFogColor.w, 0.5f, 1.8f);
                    float3 normTint = saturate(lc / max(maxC, 0.01f) * 0.75f + 0.25f);
                    localExt += addE;
                    localTint += normTint * addE;
                    tintWeight += addE;
                }
            }
        }

        if (localExt > 1e-5f)
        {
            localExt *= nearFade;
            float3 avgTint = localTint / max(tintWeight, 1e-5f);
            float blendT = saturate(localExt / max(extinction + localExt, 1e-5f));
            albedo = lerp(albedo, avgTint, blendT * 0.65f);
            extinction += min(localExt, 0.085f);
        }
    }

    g_MediaOut[id] = float4(albedo, extinction);
}
