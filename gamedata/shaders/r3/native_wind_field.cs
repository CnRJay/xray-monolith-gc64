cbuffer NativeWindCB : register(b0)
{
    float4 vFieldOrigin;   // xy = world origin XZ, z = fieldWorldSize (128m), w = invFieldRes (1/256)
    float4 vWindGlobal;    // xy = windDir XZ, z = windSpeed (0..2), w = timeSec
    float4 vActorPos;      // xyz = actor world pos, w = actorMoveSpeed
    float4 vParams;        // x = dt, y = windStrength, z = rainDensity, w = shockCount
    float4 vShockwaves[4]; // xy = world XZ, z = currentRadius, w = impulseStrength
};

Texture2D<float4> tPrevField : register(t0);
RWTexture2D<float4> uWindOut : register(u0); // xy = bend XZ, z = crush/flatten, w = gust phase

float WindHash(float2 p)
{
    p = frac(p * float2(127.1f, 311.7f));
    p += dot(p, p + 19.19f);
    return frac(p.x * p.y);
}

float WindNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0f - 2.0f * f);
    float a = WindHash(i);
    float b = WindHash(i + float2(1.0f, 0.0f));
    float c = WindHash(i + float2(0.0f, 1.0f));
    float d = WindHash(i + float2(1.0f, 1.0f));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    if (pix.x >= 256u || pix.y >= 256u)
        return;

    float2 uv = (float2(pix) + 0.5f) * vFieldOrigin.w;
    float2 worldXZ = vFieldOrigin.xy + (uv - 0.5f) * vFieldOrigin.z;

    // 1. Traveling rolling wind waves + curl turbulence across grass/trees
    float t = vWindGlobal.w;
    float2 windDir = vWindGlobal.xy;
    float speed = max(vWindGlobal.z, 0.15f) * vParams.y;
    float2 drift = windDir * (t * (1.8f + speed * 2.4f));

    float gust1 = WindNoise(worldXZ * 0.045f - drift * 0.22f);
    float gust2 = WindNoise(worldXZ * 0.125f - drift * 0.55f + float2(13.7f, 7.3f));
    float wave = sin(dot(worldXZ, windDir) * 0.35f - t * (2.2f + speed * 1.8f) + gust1 * 4.2f) * 0.5f + 0.5f;
    float gustMag = (0.35f + 0.65f * (gust1 * 0.6f + gust2 * 0.4f)) * (0.65f + 0.35f * wave) * speed;

    // Slight cross-wind curl flutter perpendicular to primary wind direction
    float2 perp = float2(-windDir.y, windDir.x);
    float curl = (gust2 - 0.5f) * 0.45f * speed;
    float2 bend = windDir * gustMag + perp * curl;
    float crush = 0.0f;

    // 2. Interactive actor footstep/body bending
    float2 toActor = worldXZ - vActorPos.xz;
    float actorDist = length(toActor);
    if (actorDist < 2.2f)
    {
        float falloff = smoothstep(2.2f, 0.25f, actorDist);
        float2 pushDir = (actorDist > 1e-3f) ? (toActor / actorDist) : windDir;
        bend += pushDir * (falloff * (0.95f + saturate(vActorPos.w * 0.15f) * 0.65f));
        crush = max(crush, falloff * 0.85f);
    }

    // 3. Expanding grenade / anomaly shockwave rings
    uint shockCount = min((uint)vParams.w, 4u);
    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        if (s >= shockCount)
            break;
        float4 sw = vShockwaves[s];
        float2 d = worldXZ - sw.xy;
        float dist = length(d);
        float ring = exp(-abs(dist - sw.z) * 0.45f) * sw.w;
        if (ring > 0.01f)
        {
            float2 outDir = (dist > 1e-3f) ? (d / dist) : windDir;
            bend += outDir * (ring * 2.2f);
            crush = max(crush, saturate(ring * 1.15f));
        }
    }

    // Smooth elastic spring damping against previous frame wind field
    float4 prev = tPrevField.Load(int3(pix, 0));
    if (any(isnan(prev)) || any(isinf(prev)))
        prev = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float spring = saturate(vParams.x * 6.5f);
    float2 finalBend = lerp(prev.xy, clamp(bend, -2.5f, 2.5f), spring);
    float finalCrush = lerp(prev.z, saturate(crush), spring);

    uWindOut[pix] = float4(finalBend, finalCrush, frac(gustMag));
}
