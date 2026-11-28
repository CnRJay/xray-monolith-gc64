// One-time GPU generator for tileable 64x64x64 3D Perlin-Worley cloud shape & detail volume
// R = Perlin-Worley low-frequency cloud macro shape, G = high-frequency Worley erosion detail

RWTexture3D<unorm float2> g_OutCloudNoise : register(u0);

float3 Hash33(float3 p, float period)
{
    p = fmod(p + period * 64.0f, period);
    p = float3(
        dot(p, float3(127.1f, 311.7f, 74.7f)),
        dot(p, float3(269.5f, 183.3f, 246.1f)),
        dot(p, float3(113.5f, 271.9f, 124.6f))
    );
    return frac(sin(p) * 43758.5453123f);
}

float TileableWorley3D(float3 uvw, float freq)
{
    float3 p = uvw * freq;
    float3 cell = floor(p);
    float3 f = frac(p);

    float minDistSq = 1.0f;
    [unroll]
    for (int z = -1; z <= 1; ++z)
    {
        [unroll]
        for (int y = -1; y <= 1; ++y)
        {
            [unroll]
            for (int x = -1; x <= 1; ++x)
            {
                float3 offset = float3(x, y, z);
                float3 h = Hash33(cell + offset, freq);
                float3 d = offset + h - f;
                minDistSq = min(minDistSq, dot(d, d));
            }
        }
    }
    return 1.0f - saturate(sqrt(minDistSq));
}

float TileableValueNoise3D(float3 uvw, float freq)
{
    float3 p = uvw * freq;
    float3 cell = floor(p);
    float3 f = frac(p);
    float3 u = f * f * (3.0f - 2.0f * f);

    float c000 = Hash33(cell + float3(0, 0, 0), freq).x;
    float c100 = Hash33(cell + float3(1, 0, 0), freq).x;
    float c010 = Hash33(cell + float3(0, 1, 0), freq).x;
    float c110 = Hash33(cell + float3(1, 1, 0), freq).x;
    float c001 = Hash33(cell + float3(0, 0, 1), freq).x;
    float c101 = Hash33(cell + float3(1, 0, 1), freq).x;
    float c011 = Hash33(cell + float3(0, 1, 1), freq).x;
    float c111 = Hash33(cell + float3(1, 1, 1), freq).x;

    float x00 = lerp(c000, c100, u.x);
    float x10 = lerp(c010, c110, u.x);
    float x01 = lerp(c001, c101, u.x);
    float x11 = lerp(c011, c111, u.x);
    return lerp(lerp(x00, x10, u.y), lerp(x01, x11, u.y), u.z);
}

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= 64u))
        return;

    float3 uvw = (float3(id) + 0.5f) * (1.0f / 64.0f);

    // Multi-octave tileable FBM value noise + billowy Worley FBM
    float perlin =
        TileableValueNoise3D(uvw, 4.0f) * 0.55f +
        TileableValueNoise3D(uvw, 8.0f) * 0.30f +
        TileableValueNoise3D(uvw, 16.0f) * 0.15f;

    float w1 = TileableWorley3D(uvw, 4.0f);
    float w2 = TileableWorley3D(uvw, 8.0f);
    float w3 = TileableWorley3D(uvw, 16.0f);
    float worleyFbm = w1 * 0.625f + w2 * 0.25f + w3 * 0.125f;

    // Classic Schneider/Wrenninge Perlin-Worley remap for natural cumulus puffiness
    float shape = saturate(lerp(perlin, 1.0f, worleyFbm * 0.52f) * 0.72f + worleyFbm * 0.38f);
    float detail = saturate(w2 * 0.58f + w3 * 0.42f);

    g_OutCloudNoise[id] = float2(shape, detail);
}
