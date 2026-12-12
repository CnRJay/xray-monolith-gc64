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

RWTexture2D<float2> g_WetNormalOut  : register(u0);
RWTexture2D<float4> g_WetColorOut   : register(u1);
RWTexture2D<float2> g_PuddleMaskOut : register(u2); // r = puddleMask (0..1), g = puddleDepth (0..1)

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
    p = mul(rot, p) * 2.07f + float2(13.7f, 7.1f);
    amp *= 0.50f;
    v += amp * ValueNoise2D(p);
    p = mul(rot, p) * 2.03f + float2(5.3f, 19.4f);
    amp *= 0.46f;
    v += amp * ValueNoise2D(p);
    return v;
}

// Atmospherics v2.69 PBR terrain LSB encoding compatibility: preserves bump_share bits and
// writes our exact puddleMask so combine_1/hmodel/lmodel never read random noise bits on PBR terrain.
uint TerrainHalfLsb(uint h, uint bits, uint n)
{
    uint m  = (1u << n) - 1u;
    uint a  = clamp(h & 0x7FFFu, 0x0400u, 0x3BFFu);
    uint lo = (a & ~m) | (bits & m);
    lo      = (lo > a) ? lo - (m + 1u) : lo;
    uint hi = lo + m + 1u;
    bool useLo = (hi > 0x3BFFu) || (lo >= 0x0400u && (a - lo) <= (hi - a));
    return (h & 0x8000u) | (useLo ? lo : hi);
}

float2 EncodeAtmosTerrainPuddleBits(float2 packedN, float2 origPackedN, float water)
{
    uint share = (f32tof16(origPackedN.y) >> 1u) & 7u;
    uint p = (uint)round(saturate(water) * 15.0f);
    uint2 h = f32tof16(packedN);
    return f16tof32(uint2(
        TerrainHalfLsb(h.x, p & 7u, 3u),
        TerrainHalfLsb(h.y, ((p >> 3u) & 1u) | (share << 1u), 4u)));
}

float LoadViewZClamped(int2 pix, int2 maxPix)
{
    pix = clamp(pix, int2(0, 0), maxPix);
#ifdef USE_MSAA
    return g_Position.Load(pix, 0).z;
#else
    return g_Position.Load(int3(pix, 0)).z;
#endif
}

float LoadWorldYAt(int2 pix, int2 maxPix, out float outZ)
{
    pix = clamp(pix, int2(0, 0), maxPix);
    outZ = LoadViewZClamped(pix, maxPix);
    if (outZ <= 0.01f || outZ >= 450.0f)
        return -1e6f;
    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 vp = ReconstructViewPos(uv, outZ);
    return dot(float4(vp, 1.0f), float4(mInvView._12, mInvView._22, mInvView._32, mInvView._42));
}

// Reconstruct wide macro geometric normal (immune to POM mud clods!) AND measure local 3D height
// relief relative to the surrounding ground plane so raised rocks/stones/ridges stick DRY out of
// puddles while recessed mud ruts, tracks, and hollows fill naturally with deep liquid water!
void ComputeMacroGroundFrame(int2 pix, int2 maxPix, float3 centerViewPos, float3 centerWorldPos,
                             out float3 geoWorldN, out float planeCont, out float localRelief)
{
    float viewZ = centerViewPos.z;
    // Wide pixel stride (~14-24cm world footprint up close) bridges right over POM mud clods & pebbles
    int stride = clamp(int(64.0f / max(viewZ, 1.2f)), 2, 12);

    float zL, zR, zU, zD;
    float yL = LoadWorldYAt(pix + int2(-stride, 0), maxPix, zL);
    float yR = LoadWorldYAt(pix + int2( stride, 0), maxPix, zR);
    float yU = LoadWorldYAt(pix + int2(0, -stride), maxPix, zU);
    float yD = LoadWorldYAt(pix + int2(0,  stride), maxPix, zD);

    float maxJump = max(viewZ * 0.09f, 0.22f);
    float dL = (yL > -1e5f) ? abs(zL - viewZ) : 1e6f;
    float dR = (yR > -1e5f) ? abs(zR - viewZ) : 1e6f;
    float dU = (yU > -1e5f) ? abs(zU - viewZ) : 1e6f;
    float dD = (yD > -1e5f) ? abs(zD - viewZ) : 1e6f;

    if (min(dL, dR) > maxJump || min(dU, dD) > maxJump)
    {
        geoWorldN = float3(0.0f, 0.0f, 0.0f);
        planeCont = 0.0f;
        localRelief = 0.0f;
        return;
    }

    float2 invDims = vScreenParams.zw;
    float3 dPx;
    if (dL < maxJump && dR < maxJump)
    {
        float2 uvR = (float2(clamp(pix + int2( stride, 0), int2(0, 0), maxPix)) + 0.5f) * invDims;
        float2 uvL = (float2(clamp(pix + int2(-stride, 0), int2(0, 0), maxPix)) + 0.5f) * invDims;
        dPx = ReconstructViewPos(uvR, zR) - ReconstructViewPos(uvL, zL);
    }
    else if (dR <= dL)
    {
        float2 uvR = (float2(clamp(pix + int2(stride, 0), int2(0, 0), maxPix)) + 0.5f) * invDims;
        dPx = ReconstructViewPos(uvR, zR) - centerViewPos;
    }
    else
    {
        float2 uvL = (float2(clamp(pix + int2(-stride, 0), int2(0, 0), maxPix)) + 0.5f) * invDims;
        dPx = centerViewPos - ReconstructViewPos(uvL, zL);
    }

    float3 dPy;
    if (dU < maxJump && dD < maxJump)
    {
        float2 uvD = (float2(clamp(pix + int2(0,  stride), int2(0, 0), maxPix)) + 0.5f) * invDims;
        float2 uvU = (float2(clamp(pix + int2(0, -stride), int2(0, 0), maxPix)) + 0.5f) * invDims;
        dPy = ReconstructViewPos(uvD, zD) - ReconstructViewPos(uvU, zU);
    }
    else if (dD <= dU)
    {
        float2 uvD = (float2(clamp(pix + int2(0, stride), int2(0, 0), maxPix)) + 0.5f) * invDims;
        dPy = ReconstructViewPos(uvD, zD) - centerViewPos;
    }
    else
    {
        float2 uvU = (float2(clamp(pix + int2(0, -stride), int2(0, 0), maxPix)) + 0.5f) * invDims;
        dPy = centerViewPos - ReconstructViewPos(uvU, zU);
    }

    float3 geoViewN = cross(dPx, dPy);
    float lenSq = dot(geoViewN, geoViewN);
    if (lenSq < 1e-10f)
    {
        geoWorldN = float3(0.0f, 0.0f, 0.0f);
        planeCont = 0.0f;
        localRelief = 0.0f;
        return;
    }
    geoViewN *= rsqrt(lenSq);
    if (dot(geoViewN, centerViewPos) > 0.0f)
        geoViewN = -geoViewN;

    geoWorldN = normalize(mul(float4(geoViewN, 0.0f), mInvView).xyz);

    // 8-tap wide ring estimates both coplanar ground continuity (rejects crates/barriers/NPCs)
    // and local average ground elevation (so raised stones/ridges stick OUT of puddles and ruts fill FIRST!)
    int wide = clamp(stride * 2, 4, 22);
    float ySum = 0.0f;
    float wSum = 0.0f;
    float yCol = 0.0f;
    const float yTol = max(0.22f, viewZ * 0.016f);
    static const int2 kRingOff[8] = {
        int2(-1,  0), int2( 1,  0), int2( 0, -1), int2( 0,  1),
        int2(-1, -1), int2( 1, -1), int2(-1,  1), int2( 1,  1)
    };
    [unroll]
    for (int k = 0; k < 8; ++k)
    {
        float nz;
        float ny = LoadWorldYAt(pix + kRingOff[k] * wide, maxPix, nz);
        if (ny > -1e5f)
        {
            float dy = abs(ny - centerWorldPos.y);
            float w = 1.0f - smoothstep(yTol * 0.55f, yTol * 1.45f, dy);
            yCol += w;
            if (dy < yTol * 1.35f)
            {
                ySum += ny;
                wSum += 1.0f;
            }
        }
    }
    planeCont = smoothstep(2.5f, 5.5f, yCol);
    float avgPlaneY = (wSum > 0.5f) ? (ySum / wSum) : centerWorldPos.y;
    // Positive = raised rock/clod/ridge above surrounding ground; Negative = recessed rut/track/hollow
    localRelief = clamp(centerWorldPos.y - avgPlaneY, -0.18f, 0.18f);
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
            float env = exp(-band * band * 76.0f) * (1.0f - t) * (1.0f - t) * smoothstep(0.0f, 0.07f, t);
            float wave = sin(band * 44.0f) * env;

            float2 dir = delta * rsqrt(max(dist * dist, 1e-4f));
            accum += dir * wave;
        }
    }
    return accum;
}

// Physical Lekner & Dorf (1988) porous wet-albedo darkening in linear light (rich, grounded, never crushed)
float3 WetPorousAlbedo(float3 srgbAlbedo)
{
    float3 lin = pow(max(srgbAlbedo, 1e-4f), 2.2f);
    const float WATER_RE = 0.0659f;
    const float WATER_RI = 0.4719f;
    float3 wetLin = (1.0f - WATER_RE) * (1.0f - WATER_RI) * lin / max(1.0f - WATER_RI * lin, 0.08f);
    return pow(saturate(wetLin), 1.0f / 2.2f);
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
    float persistentLvl = saturate(vPuddleParams.x);

    if (viewZ <= 0.001f || viewZ >= 240.0f || hudMask > 0.5f ||
        (wetness < 0.003f && (persistentLvl < 0.003f || puddleAmt < 0.005f)) ||
        isnan(viewZ) || isinf(viewZ))
    {
        g_WetNormalOut[id.xy] = gpos.xy;
        g_WetColorOut[id.xy] = gcol;
        g_PuddleMaskOut[id.xy] = float2(0.0f, 0.0f);
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackGBufNormal(gpos.xy);

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float hemi = UnpackGBufHemi(gpos.w);
    float mtl = UnpackGBufMtl(gpos.w);
    bool isFlora = IsFloraMtl(mtl);
    // Terrain sentinel covers vanilla/SSS (1.333333) and Atmospherics PBR terrain (1.29032 / 1.31183)
    bool isTerrain = (abs(mtl - 1.312f) <= 0.055f);
    bool isAtmosPbrTerrain = (abs(mtl * (31.0f / 1.333333f) - 30.0f) < 0.35f);

    float distFade = 1.0f - smoothstep(135.0f, 230.0f, viewZ);
    float skyCover = SampleRainCover(g_RainOcc, g_SmpShadowCmp, worldPos, 0.35f);
    float cover = skyCover * smoothstep(0.020f, 0.13f, hemi) * distFade;

    if (cover < 0.005f)
    {
        g_WetNormalOut[id.xy] = gpos.xy;
        g_WetColorOut[id.xy] = gcol;
        g_PuddleMaskOut[id.xy] = float2(0.0f, 0.0f);
        return;
    }

    float3 albedo = gcol.rgb;
    float origGloss = gcol.a;
    float gloss = origGloss;

    if (isFlora)
    {
        if (wetness > 0.003f)
        {
            float leafWet = saturate(wetness * 1.2f) * cover;
            albedo *= lerp(1.0f, 0.80f, leafWet);
            gloss = max(gloss, 0.20f * leafWet);
        }
        g_WetNormalOut[id.xy] = gpos.xy;
        g_WetColorOut[id.xy] = float4(saturate(albedo), saturate(gloss));
        g_PuddleMaskOut[id.xy] = float2(0.0f, 0.0f);
        return;
    }

    float porosity = saturate(1.0f - origGloss * 1.40f);
    float3 wetDarkAlbedo = WetPorousAlbedo(albedo);

    // ------------------------------------------------------------------------
    // Stage 1: Real Physical Rain Wetness Across Ground, Roofs, Metal, Wood & Walls
    // Rich porous darkening + water-film sheen on exposed surfaces (including
    // wind-driven rain on fences, walls, tanks & roofs) WITHOUT plastic lube!
    // ------------------------------------------------------------------------
    if (wetness > 0.003f)
    {
        // Upward faces soak fully; vertical walls/fences/tanks still get wind-driven rain exposure!
        float sideExposure = lerp(0.50f, 0.80f, saturate(rainDens * 1.25f));
        float rainExposure = lerp(sideExposure, 1.0f, smoothstep(-0.05f, 0.55f, worldN.y))
                           * smoothstep(-0.35f, -0.05f, worldN.y);
        float wetSurf = saturate(wetness * 1.15f) * cover * rainExposure;

        // Visible physical porous darkening (soaked wood fences, brick, stone, mud, concrete)
        float darkWeight = (isTerrain ? 0.82f : 0.78f) * porosity * wetSurf;
        albedo = lerp(albedo, wetDarkAlbedo, darkWeight);

        // Water-film gloss calibrated by surface type:
        //  - Terrain/mud: rich damp sheen (0.24..0.34 in rain) -> grazing wet light without straight-on lube
        //  - Wood/brick/concrete/stone: damp satin-gloss (0.36..0.52) -> unmistakably rain-soaked
        //  - Hard non-porous metal/roofs/asphalt/tanks: crisp wet film (0.56..0.68) -> real wet reflections!
        float wetFilmCap = isTerrain
            ? lerp(0.24f, 0.34f, saturate(wetness * 0.6f + rainDens * 0.4f))
            : lerp(0.66f, 0.40f, porosity);
        float wetGlossTarget = wetFilmCap * lerp(0.70f, 1.08f, saturate(wetness * 0.65f + rainDens * 0.35f));
        gloss = lerp(gloss, max(gloss, wetGlossTarget), wetSurf * (isTerrain ? 0.72f : 0.82f));
    }

    // ------------------------------------------------------------------------
    // Stage 2: Persistent + Dynamic Storm Puddles on Macro-Flat Basins & Ruts
    // Uses wide macro geometric slope + 3D local height relief so raised rocks
    // stick OUT of the water while recessed ruts & flat road basins pool deeply!
    // ------------------------------------------------------------------------
    float puddleMask = 0.0f;
    float puddleDepth = 0.0f;
    float dampRing = 0.0f;

    if (puddleAmt > 0.005f)
    {
        int2 maxPix = int2(dims) - int2(1, 1);
        float3 geoWorldN;
        float planeCont;
        float localRelief;
        ComputeMacroGroundFrame(int2(id.xy), maxPix, viewPos, worldPos, geoWorldN, planeCont, localRelief);

        // Wide macro geometric slope accepts flat roads, dirt tracks, courtyards, and mud flats (~0..19 deg)
        // and rejects hills, walls, rocks, fences, vehicles, and props.
        float flatSlope = smoothstep(0.915f, 0.978f, geoWorldN.y);
        // Protect true vertical walls/curbs while never punching holes into bumpy POM mud ruts
        float notVerticalWall = smoothstep(-0.05f, 0.20f, worldN.y);
        float groundSuitability = flatSlope * planeCont * notVerticalWall * cover;

        if (groundSuitability > 0.005f)
        {
            // Domain-warped world-space basin heightfield produces big 4m-12m organic pools + connecting ruts
            float2 warp = float2(
                PuddleFbm(worldPos.xz * 0.040f + float2(4.7f, 11.3f)),
                PuddleFbm(worldPos.xz * 0.040f + float2(29.1f, 5.9f))
            ) - 0.5f;
            float2 p = worldPos.xz + warp * 4.0f;

            float macroBasin  = ValueNoise2D(p * 0.055f);                          // ~18m wavelength: big road/mud puddles
            float midBasin    = ValueNoise2D(p * 0.140f + float2(17.3f, 9.2f));    // ~7m wavelength: bays & side pools
            float detailShore = ValueNoise2D(worldPos.xz * 0.55f + float2(3.1f, 23.7f));

            float rawBasin = macroBasin * 0.58f + midBasin * 0.30f + detailShore * 0.12f;
            float basinH = smoothstep(0.24f, 0.76f, rawBasin);

            // 3D local relief integration (strongest up close where POM ruts & stones are resolved):
            //  - Raised stones/rocks/mud ridges (localRelief > +0.01m) rise ABOVE the water plane cleanly!
            //  - Recessed mud tracks/hollows (localRelief < 0) pool deeper and fill first!
            float reliefFade = 1.0f - smoothstep(14.0f, 34.0f, viewZ);
            float reliefHeight = clamp(localRelief * 2.4f, -0.14f, 0.24f) * reliefFade;
            float cavityHeight = saturate(basinH + reliefHeight);

            // Persistent dry puddles occupy natural low basins; rain swells them smoothly into big pools
            float dryLevel = persistentLvl * 0.45f;
            float stormLevel = 0.50f;
            float waterLevel = lerp(dryLevel, max(dryLevel, stormLevel), smoothstep(0.05f, 0.90f, wetness)) * puddleAmt;

            float rawDepth = (waterLevel - cavityHeight) * groundSuitability;

            // Natural crisp shoreline + deep optical depth ramp + darkened wet mud shoreline ring
            puddleMask = smoothstep(0.0f, 0.032f, rawDepth);
            puddleDepth = saturate(rawDepth * 4.4f);

            float dampBand = smoothstep(-0.070f, 0.012f, rawDepth) * smoothstep(0.02f, 0.10f, waterLevel) * groundSuitability;
            dampRing = saturate(dampBand - puddleMask);

            // Darkened damp mud shoreline rim around every puddle (even dry persistent puddles)
            if (dampRing > 0.005f)
            {
                albedo = lerp(albedo, wetDarkAlbedo * 0.88f, dampRing * porosity * 0.78f);
                float dampGlossCap = isTerrain ? 0.30f : 0.40f;
                gloss = lerp(gloss, max(gloss, dampGlossCap), dampRing * 0.60f);
            }

            if (puddleMask > 0.005f)
            {
                // Deep Beer-Lambert optical water bed darkening:
                // Shallow rim stays translucent so submerged wet mud/stones show through;
                // Deeper center absorbs light richly so mirror reflections look deep and liquid!
                float3 depthAbsorb = lerp(float3(0.84f, 0.85f, 0.87f), float3(0.42f, 0.47f, 0.52f), sqrt(puddleDepth));
                float3 submergedAlbedo = wetDarkAlbedo * depthAbsorb;
                albedo = lerp(albedo, submergedAlbedo, puddleMask * lerp(0.75f, 0.96f, puddleDepth));

                // Mirror-smooth standing water gloss
                float puddleGloss = lerp(0.88f, 0.98f, puddleDepth);
                gloss = lerp(gloss, max(gloss, puddleGloss), puddleMask);
            }
        }
    }

    // ------------------------------------------------------------------------
    // Stage 3: Dead-Flat Mirror Water Plane + Raindrop Ripples + Wall Streaks
    // ------------------------------------------------------------------------
    float3 finalWorldN = worldN;
    float rippleDistFade = 1.0f - smoothstep(16.0f, 38.0f, viewZ);

    if (puddleMask > 0.005f)
    {
        float2 rippleN = float2(0.0f, 0.0f);
        if (rippleDistFade > 0.01f)
        {
            if (rainDens > 0.02f)
            {
                float rainStr = saturate(rainDens * 1.35f) * rippleDistFade * cover;
                rippleN += RainRippleLayer(worldPos.xz, 1.85f, timeSec * 1.15f, 0.0f) * 0.52f;
                rippleN += RainRippleLayer(worldPos.xz + float2(7.3f, 3.1f), 2.95f, timeSec * 1.45f, 19.3f) * 0.42f;
                if (rainDens > 0.45f)
                    rippleN += RainRippleLayer(worldPos.xz + float2(2.7f, 11.4f), 4.40f, timeSec * 1.75f, 41.7f) * 0.30f;

                float windWave = sin(dot(worldPos.xz, vRainWind.xy * 10.0f) + timeSec * (4.5f + vRainWind.z * 5.0f)) * 0.028f * vRainWind.z;
                rippleN += vRainWind.xy * windWave;
                rippleN *= rainStr * 0.22f;
            }
            else
            {
                // Still/post-rain puddles: delicate subtle wind shimmer keeping mirror reflections razor-sharp
                float2 wDir = (dot(vRainWind.xy, vRainWind.xy) > 1e-4f) ? normalize(vRainWind.xy) : float2(0.707f, 0.707f);
                float breeze = sin(dot(worldPos.xz, wDir * 7.5f) + timeSec * 1.8f) * 0.5f
                             + cos(dot(worldPos.xz, float2(-wDir.y, wDir.x) * 11.0f) - timeSec * 1.3f) * 0.5f;
                rippleN = wDir * (breeze * 0.006f * (0.35f + 0.65f * vRainWind.z) * rippleDistFade);
            }
        }

        float3 waterWorldN = normalize(float3(rippleN.x, 1.0f, rippleN.y));
        float flattenAmt = smoothstep(0.0f, 0.26f, puddleMask);
        finalWorldN = normalize(lerp(finalWorldN, waterWorldN, flattenAmt));
    }
    else if (wetness > 0.05f && rippleDistFade > 0.01f)
    {
        // Visible vertical & angled rain runoff streaks on exposed walls, wooden fences, brick, and metal tanks
        float wallMask = smoothstep(0.76f, 0.30f, abs(worldN.y)) * smoothstep(-0.20f, 0.05f, worldN.y) * cover * rippleDistFade;
        if (wallMask > 0.02f)
        {
            float2 wallCoord = (abs(worldN.x) > abs(worldN.z)) ? worldPos.zy : worldPos.xy;
            float colId = floor(wallCoord.x * 14.0f);
            float colRand = Hash21(float2(colId, 17.3f));
            float speed = (0.55f + rainDens * 1.15f) * (0.9f + colRand * 1.4f);
            float scrollY = wallCoord.y * 1.4f + timeSec * speed;
            float streak = ValueNoise2D(float2(wallCoord.x * 14.0f, scrollY));
            float streakMask = smoothstep(0.58f, 0.88f, streak) * wallMask * saturate(wetness * 0.85f + rainDens * 0.65f);

            gloss = lerp(gloss, max(gloss, 0.64f), streakMask * 0.70f);
            albedo = lerp(albedo, wetDarkAlbedo * 0.92f, streakMask * 0.35f);
            float streakBump = (streak - 0.68f) * streakMask * 0.14f;
            finalWorldN = normalize(finalWorldN + float3(streakBump * worldN.z, -abs(streakBump) * 0.4f, -streakBump * worldN.x));
        }
    }

    float3 finalViewN = normalize(mul(float4(finalWorldN, 0.0f), mView).xyz);
    float2 packedN = PackGBufNormal(finalViewN);
    if (isAtmosPbrTerrain)
        packedN = EncodeAtmosTerrainPuddleBits(packedN, gpos.xy, puddleMask);

    g_WetNormalOut[id.xy] = packedN;
    g_WetColorOut[id.xy] = float4(saturate(albedo), saturate(gloss));
    g_PuddleMaskOut[id.xy] = float2(saturate(puddleMask), saturate(puddleDepth));
}
