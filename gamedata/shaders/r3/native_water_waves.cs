#include "native_common.hlsli"

RWTexture2D<float4> g_WaterWavesOut : register(u0);

static const float WATER_TWO_PI = 6.28318530718f;

float2 WaterHash22(float2 p)
{
    p = float2(dot(p, float2(127.1f, 311.7f)), dot(p, float2(269.5f, 183.3f)));
    return frac(sin(p) * 43758.5453f);
}

// Seamlessly tileable animated Voronoi caustics in [0, 1)^2 with integer cell period
float TileableCaustics(float2 uv, float period, float t)
{
    float2 gv = uv * period;
    float2 cell = floor(gv);
    float2 f = frac(gv);

    float d1 = 8.0f;
    float d2 = 8.0f;

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            float2 neighbor = float2(float(x), float(y));
            float2 wrappedCell = fmod(cell + neighbor + period, period);
            float2 h = WaterHash22(wrappedCell);
            float2 pt = 0.5f + 0.42f * sin(t * (0.9f + h.x * 0.6f) + WATER_TWO_PI * h);
            float2 diff = neighbor + pt - f;
            float dist = dot(diff, diff);
            if (dist < d1)
            {
                d2 = d1;
                d1 = dist;
            }
            else if (dist < d2)
            {
                d2 = dist;
            }
        }
    }

    // Crisp bright cell ridges where two Voronoi waves converge
    float edge = sqrt(d2) - sqrt(d1);
    return saturate(exp(-edge * 6.5f));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint res = 512u;
    if (id.x >= res || id.y >= res)
        return;

    float2 uv = (float2(id.xy) + 0.5f) / float(res);
    float t = vWetParams.w;
    float windSpeed = saturate(vRainWind.z);
    float rain = saturate(vWetParams.y);
    float speedScale = 0.75f + windSpeed * 1.15f + rain * 0.35f;

    // 8 tileable directional trochoidal wave harmonics (integer k vectors => 100% seamless wrap!)
    static const float4 kWaves[8] =
    {
        float4( 1.0f,  2.0f, 0.22f,  0.80f),
        float4(-2.0f,  1.0f, 0.19f,  0.98f),
        float4( 2.0f,  3.0f, 0.13f,  1.25f),
        float4(-3.0f,  2.0f, 0.11f, -1.40f),
        float4( 4.0f, -1.0f, 0.080f, 1.75f),
        float4( 1.0f, -5.0f, 0.068f, 2.00f),
        float4(-5.0f, -4.0f, 0.052f, 2.35f),
        float4( 7.0f,  5.0f, 0.040f, -2.80f)
    };

    float height = 0.0f;
    float2 grad = float2(0.0f, 0.0f);
    float curvature = 0.0f;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 k = kWaves[i].xy;
        float amp = kWaves[i].z * (0.72f + 0.58f * windSpeed + 0.18f * rain);
        float omega = kWaves[i].w * speedScale;
        float phase = WATER_TWO_PI * dot(k, uv) + t * omega + float(i) * 1.37f;

        float s, c;
        sincos(phase, s, c);

        // Trochoidal sharpening: slightly sharper crests and smoother troughs
        float h = s + 0.15f * (s * s - 0.5f);
        float dhdphi = c + 0.30f * s * c;

        height += amp * h;
        grad += (amp * dhdphi) * k;
        curvature += amp * (-s);
    }

    // Scale gradient into physically balanced tangent-space slope (avoids oily over-steep crests)
    float2 normalSlope = grad * 0.115f;

    // Dual-layer seamlessly-tileable animated Voronoi caustics
    float2 windFlow = float2(vRainWind.x, vRainWind.y) * (t * (0.04f + 0.06f * windSpeed));
    float c1 = TileableCaustics(frac(uv + windFlow), 6.0f, t * 1.15f);
    float c2 = TileableCaustics(frac(uv - windFlow * 0.7f + float2(0.37f, 0.61f)), 10.0f, t * 1.55f);
    float caustics = saturate((c1 * 0.65f + c2 * 0.55f) * (0.85f + 0.25f * saturate(curvature + 0.5f)));
    caustics = pow(caustics, 1.35f);

    g_WaterWavesOut[id.xy] = float4(normalSlope.x, normalSlope.y, clamp(height, -1.5f, 1.5f), caustics);
}
