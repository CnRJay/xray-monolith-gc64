#include "native_common.hlsli"

// 256x256 World-Space Moving Cloud Shadow Map synced identically with native_clouds.cs

Texture3D<float2> g_CloudNoise3D : register(t0);
SamplerState g_SmpLinearWrap : register(s0);

RWTexture2D<unorm float> g_CloudShadowOut : register(u0);

float Remap01(float v, float lo, float hi)
{
    return saturate((v - lo) / max(hi - lo, 1e-4f));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= 256u))
        return;

    float2 uv = (float2(id.xy) + 0.5f) * (1.0f / 256.0f);
    float extent = vCloudShadowParams.z; // e.g. 1200m
    float2 worldXZ = vCloudShadowParams.xy + (uv - 0.5f) * extent;

    float3 toSun = vSunDirWorld.xyz;
    float sunY = max(toSun.y, 0.12f);
    float2 sunProjXZ = toSun.xz / sunY;

    float baseAlt = vCloudWind.z;
    float topAlt = vCloudWind.w;
    float coverage = vSkyParams.z;

    float od = 0.0f;
    [unroll]
    for (int s = 0; s < 4; ++s)
    {
        float hFrac = (float(s) + 0.5f) * 0.25f;
        float alt = lerp(baseAlt, topAlt, hFrac);
        float2 sampleXZ = worldXZ + sunProjXZ * alt + vCloudWind.xy;

        float hProfile = smoothstep(0.0f, 0.14f, hFrac) * smoothstep(1.0f, 0.62f, hFrac);
        float macroShape = g_CloudNoise3D.SampleLevel(g_SmpLinearWrap, float3(sampleXZ * 0.000095f, hFrac * 0.45f), 0.0f).r;
        float baseShape = g_CloudNoise3D.SampleLevel(g_SmpLinearWrap, float3(sampleXZ * 0.00026f, hFrac * 0.85f + 0.12f), 0.0f).r;
        float combined = baseShape * 0.68f + macroShape * 0.32f;

        float d = Remap01(combined * hProfile, 1.0f - coverage * 0.88f, 1.0f) * vSkyParams.w;
        od += d * 0.62f;
    }

    // Soften high-overcast solid sheet slightly so sunlit breaks still show crisp contrast
    float transmittance = exp(-od * 1.15f);
    g_CloudShadowOut[id.xy] = saturate(transmittance);
}
