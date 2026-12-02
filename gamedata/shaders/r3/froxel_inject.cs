#include "froxel_common.hlsli"

Texture2D<float4>   g_WindField : register(t0);
SamplerState        g_SmpLinear : register(s0);
RWTexture3D<float4> g_MediaOut  : register(u0);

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
    // Heavy storms create genuine atmospheric downpour haze and rolling visibility squalls
    float rainExtinction = rainRaw * 0.0014f + rainRaw * rainRaw * 0.0085f;
    float baseExtinction = (0.00035f + weatherFogRate * 0.65f + rainExtinction) * vFogColor.w * fogScatterHook;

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
    float valleyLayer = exp(-max(relHeight + 0.8f, 0.0f) * 0.22f) * smoothstep(0.32f, 0.78f, valleyNoise);
    float valleyMist = valleyLayer * vFroxelV2.y * (0.0018f + weatherFogRate * 0.55f + rainRaw * 0.0012f) * vFogColor.w;
    float gustDensityBoost = 1.0f + length(localWindBend) * 0.14f + localShockCrush * 0.45f;
    float noiseMod = lerp(0.68f - rainRaw * 0.12f, 1.42f + rainRaw * 0.35f, n) * gustDensityBoost;

    // Soft near-camera fade so fog never muddies weapon HUD / immediate foreground
    float camDist = length(worldPos - vCameraPos.xyz);
    float nearFade = smoothstep(0.6f, 4.5f, camDist);

    float extinction = (baseExtinction * heightFalloff * noiseMod + valleyMist) * nearFade;

    // Scattering albedo tinted subtly toward weather fog color
    float3 albedo = lerp(float3(0.88f, 0.90f, 0.92f), saturate(vFogColor.rgb * 1.15f + 0.15f), 0.45f);

    g_MediaOut[id] = float4(albedo, extinction);
}
