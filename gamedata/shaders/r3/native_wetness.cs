#include "native_common.hlsli"

#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t0);
Texture2DMS<float4> g_Diffuse       : register(t1);
Texture2DMS<float4> g_MotionVectors : register(t2);
#else
Texture2D<float4>   g_Position      : register(t0);
Texture2D<float4>   g_Diffuse       : register(t1);
Texture2D<float4>   g_MotionVectors : register(t2);
#endif
Texture2D<float>    g_RainOcc       : register(t3);

SamplerComparisonState g_SmpShadowCmp : register(s0);

RWTexture2D<float2> g_WetNormalOut : register(u0);
RWTexture2D<float4> g_WetColorOut  : register(u1);

float Hash21(float2 p)
{
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

float2 Hash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031f, 0.1030f, 0.0973f));
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.xx + p3.yz) * p3.zy);
}

float ValueNoise2D(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0f - 2.0f * f);

    float a = Hash21(i + float2(0.0f, 0.0f));
    float b = Hash21(i + float2(1.0f, 0.0f));
    float c = Hash21(i + float2(0.0f, 1.0f));
    float d = Hash21(i + float2(1.0f, 1.0f));

    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float PuddleFbm(float2 p)
{
    float v = 0.0f;
    float amp = 0.54f;
    const float2x2 rot = float2x2(0.80f, -0.60f, 0.60f, 0.80f);
    v += amp * ValueNoise2D(p);
    p = mul(rot, p) * 2.13f + float2(13.7f, 7.1f);
    amp *= 0.50f;
    v += amp * ValueNoise2D(p);
    p = mul(rot, p) * 2.07f + float2(5.3f, 19.4f);
    amp *= 0.46f;
    v += amp * ValueNoise2D(p);
    return v;
}

// Single procedural concentric expanding raindrop ring layer (returns XZ normal perturbation)
float2 RainRippleLayer(float2 worldXZ, float scale, float timeSec, float phaseOffset)
{
    float2 uv = worldXZ * scale;
    float2 cell = floor(uv);
    float2 local = frac(uv);

    float2 accum = float2(0.0f, 0.0f);
    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            float2 c = cell + float2(ox, oy);
            float2 rnd = Hash22(c + phaseOffset);
            float t = frac(timeSec * (0.95f + rnd.x * 0.55f) + rnd.y);

            float2 center = float2(ox, oy) + 0.18f + 0.64f * rnd;
            float2 delta = local - center;
            float dist = length(delta);

            float ringRadius = t * 0.68f;
            float band = dist - ringRadius;
            float env = exp(-band * band * 68.0f) * (1.0f - t) * (1.0f - t) * smoothstep(0.0f, 0.07f, t);
            float wave = sin(band * 42.0f) * env;

            float2 dir = delta * rsqrt(max(dist * dist, 1e-4f));
            accum += dir * wave;
        }
    }
    return accum;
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

    float viewZ = gpos.z;
    float wetness = saturate(vWetParams.x);
    float rainDens = saturate(vWetParams.y);
    float puddleAmt = clamp(vWetParams.z, 0.0f, 2.0f);
    float timeSec = vWetParams.w;

    // Pass-through for sky, invalid depth, HUD weapons, or dry conditions
    if (viewZ <= 0.001f || viewZ >= 240.0f || hudMask > 0.5f || viewZ < 1.35f ||
        wetness < 0.003f || isnan(viewZ) || isinf(viewZ))
    {
        g_WetNormalOut[id.xy] = gpos.xy;
        g_WetColorOut[id.xy] = gcol;
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackGBufNormal(gpos.xy);

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float hemi = UnpackGBufHemi(gpos.w);
    float mtl = UnpackGBufMtl(gpos.w);
    bool isFlora = (abs(mtl - 0.5f) <= 0.06f) || (abs(mtl - 0.15f) <= 0.05f);

    // Distance fade so distant mountains/horizon stay clean
    float distFade = 1.0f - smoothstep(140.0f, 235.0f, viewZ);

    // Top-down cached rain occlusion map keeps interiors, sheds, bridges, and overhangs dry
    float skyCover = SampleRainCover(g_RainOcc, g_SmpShadowCmp, worldPos, 0.35f);
    // Secondary subtle hemi gate protects tight recessed ledges/window sills
    float cover = skyCover * smoothstep(0.015f, 0.12f, hemi) * distFade;

    if (cover < 0.005f)
    {
        g_WetNormalOut[id.xy] = gpos.xy;
        g_WetColorOut[id.xy] = gcol;
        return;
    }

    float3 albedo = gcol.rgb;
    float gloss = gcol.a;

    if (isFlora)
    {
        // Gentle darkening + mild sheen on rain-soaked leaves/grass (no plastic puddles)
        float leafWet = saturate(wetness * 1.2f) * cover;
        albedo *= lerp(1.0f, 0.84f, leafWet);
        gloss = max(gloss, 0.18f * leafWet);
        g_WetNormalOut[id.xy] = gpos.xy;
        g_WetColorOut[id.xy] = float4(albedo, saturate(gloss));
        return;
    }

    // ------------------------------------------------------------------------
    // Stage 1: Physically-Based Porosity Wetness (darkening + wet film gloss)
    // ------------------------------------------------------------------------
    float upExposure = saturate(worldN.y * 1.35f + 0.25f);
    float wetSurf = saturate(wetness * 1.55f) * cover * upExposure;
    float porosity = saturate(1.0f - gloss * 1.45f);

    // gcol.rgb is sRGB-encoded: avoid pow() in sRGB space which crushes dark shaded dirt toward black
    // after combine_1 converts sRGB->linear. Darken midtone stone/brick/concrete ~20-24% in sRGB
    // (~40% linear) while keeping dark soil/mud readable in overcast shade.
    float baseLuma = dot(albedo, float3(0.299f, 0.587f, 0.114f));
    float darkScale = lerp(0.90f, 0.78f, smoothstep(0.06f, 0.35f, baseLuma));
    float3 darkAlbedo = albedo * darkScale;
    float3 chromaDeep = lerp(float3(baseLuma, baseLuma, baseLuma) * darkScale, darkAlbedo, 1.08f);
    darkAlbedo = lerp(darkAlbedo, max(chromaDeep, 0.0f), smoothstep(0.08f, 0.25f, baseLuma));
    albedo = lerp(albedo, darkAlbedo, porosity * wetSurf * 0.85f);

    // Wet surface gloss ramps up smoothly with wetness
    float wetGlossTarget = lerp(0.36f, 0.58f, saturate(wetness * 0.85f + rainDens * 0.35f));
    gloss = lerp(gloss, max(gloss, wetGlossTarget), wetSurf * 0.82f);

    // ------------------------------------------------------------------------
    // Stage 2: Dynamic Puddle Nucleation, Expansion & Drying on Flat Surfaces
    // ------------------------------------------------------------------------
    float flatSlope = smoothstep(0.84f, 0.965f, worldN.y);
    float puddleMask = 0.0f;
    float puddleDepth = 0.0f;
    float dampRing = 0.0f;

    if (flatSlope > 0.005f && puddleAmt > 0.005f)
    {
        // Multi-scale world-space depressions (macro 4-9m basins + meso 1.5m ruts + fine cracks)
        float macroCavity = PuddleFbm(worldPos.xz * 0.13f);
        float detailCavity = ValueNoise2D(worldPos.xz * 1.45f);
        float lum = dot(gcol.rgb, float3(0.299f, 0.587f, 0.114f));
        // Darker crevices and tracks fill slightly earlier than bright ridges
        float cavityHeight = macroCavity * 0.78f + detailCavity * 0.12f + lum * 0.10f;

        // Water level rises continuously as rain accumulates (0.08 -> 1.0) and recedes while drying
        float waterLevel = smoothstep(0.08f, 0.96f, wetness) * (0.68f * puddleAmt);
        float rawDepth = (waterLevel - cavityHeight) * flatSlope * cover;

        // Damp darkened ring forms just ahead of the expanding puddle edge (and lingers while drying)
        float dampBand = smoothstep(-0.085f, 0.015f, rawDepth) * smoothstep(0.05f, 0.25f, wetness) * flatSlope * cover;
        puddleMask = smoothstep(0.0f, 0.048f, rawDepth);
        puddleDepth = saturate(rawDepth * 4.2f);
        dampRing = saturate(dampBand - puddleMask);

        // Damp ring darkens porous ground gently around puddle shoreline (sRGB-calibrated)
        albedo *= lerp(1.0f, 0.90f, dampRing * porosity);
        gloss = lerp(gloss, max(gloss, 0.56f), dampRing * 0.7f);

        // Standing water absorbs light subtly without crushing shaded mud below readability
        float3 puddleTint = lerp(float3(0.93f, 0.94f, 0.96f), float3(0.83f, 0.85f, 0.89f), puddleDepth);
        albedo = lerp(albedo, albedo * puddleTint, puddleMask * 0.65f);

        // High puddle gloss feeds directly into Milestone 3 Stochastic Hi-Z GGX SSR + specular lights
        float puddleGloss = lerp(0.82f, 0.95f, puddleDepth);
        gloss = lerp(gloss, max(gloss, puddleGloss), puddleMask);
    }

    // ------------------------------------------------------------------------
    // Stage 3: Mirror-Flat Water Normals + Procedural Concentric Raindrop Ripples
    //          + Vertical Wall Water Film Streaks
    // ------------------------------------------------------------------------
    float3 finalWorldN = worldN;
    float rippleDistFade = 1.0f - smoothstep(14.0f, 34.0f, viewZ);

    if (puddleMask > 0.01f)
    {
        float2 rippleN = float2(0.0f, 0.0f);
        if (rainDens > 0.02f && rippleDistFade > 0.01f)
        {
            float rainStr = saturate(rainDens * 1.35f) * rippleDistFade * cover;
            // 2-3 staggered world-space concentric ring grids (dense in heavy downpours)
            rippleN += RainRippleLayer(worldPos.xz, 1.85f, timeSec * 1.15f, 0.0f) * 0.55f;
            rippleN += RainRippleLayer(worldPos.xz + float2(7.3f, 3.1f), 2.95f, timeSec * 1.45f, 19.3f) * 0.45f;
            if (rainDens > 0.45f)
                rippleN += RainRippleLayer(worldPos.xz + float2(2.7f, 11.4f), 4.40f, timeSec * 1.75f, 41.7f) * 0.35f;

            // Gentle wind-driven capillary micro-waves across puddle surface
            float windWave = sin(dot(worldPos.xz, vRainWind.xy * 11.0f) + timeSec * (5.0f + vRainWind.z * 6.0f)) * 0.03f * vRainWind.z;
            rippleN += vRainWind.xy * windWave;
            rippleN *= rainStr * 0.24f;
        }

        float3 waterWorldN = normalize(float3(rippleN.x, 1.0f, rippleN.y));
        // Smoothly level underlying bumps to flat water as puddle deepens
        float flattenAmt = saturate(puddleMask * (0.78f + 0.22f * puddleDepth));
        finalWorldN = normalize(lerp(finalWorldN, waterWorldN, flattenAmt));
    }
    else if (rainDens > 0.05f && rippleDistFade > 0.01f)
    {
        // Vertical & steep wall rain film streaks running downward on exposed concrete/metal/vehicles
        float wallMask = smoothstep(0.75f, 0.35f, abs(worldN.y)) * smoothstep(-0.15f, 0.05f, worldN.y) * cover * rippleDistFade;
        if (wallMask > 0.02f)
        {
            float2 wallCoord = (abs(worldN.x) > abs(worldN.z)) ? worldPos.zy : worldPos.xy;
            float colId = floor(wallCoord.x * 16.0f);
            float colRand = Hash21(float2(colId, 17.3f));
            float scrollY = wallCoord.y * 1.6f + timeSec * (1.1f + colRand * 1.5f) * (0.4f + rainDens * 0.8f);
            float streak = ValueNoise2D(float2(wallCoord.x * 16.0f, scrollY));
            float streakMask = smoothstep(0.62f, 0.90f, streak) * wallMask * saturate(rainDens * 1.2f);

            gloss = lerp(gloss, max(gloss, 0.68f), streakMask * 0.65f);
            float streakBump = (streak - 0.72f) * streakMask * 0.16f;
            finalWorldN = normalize(finalWorldN + float3(streakBump * worldN.z, -abs(streakBump) * 0.5f, -streakBump * worldN.x));
        }
    }

    float3 finalViewN = normalize(mul(float4(finalWorldN, 0.0f), mView).xyz);
    g_WetNormalOut[id.xy] = PackGBufNormal(finalViewN);
    g_WetColorOut[id.xy] = float4(saturate(albedo), saturate(gloss));
}
