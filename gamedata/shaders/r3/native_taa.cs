#include "native_common.hlsli"

Texture2D<float4> g_Current : register(t0);
Texture2D<float4> g_History : register(t1);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t2);
Texture2DMS<float4> g_MotionVectors : register(t3);
#else
Texture2D<float4>   g_Position      : register(t2);
Texture2D<float4>   g_MotionVectors : register(t3);
#endif

SamplerState g_SmpLinear : register(s0);

RWTexture2D<float4> g_TaaOut : register(u0);

float3 RGBToYCoCg(float3 c)
{
    float y  = dot(c, float3( 0.25f, 0.50f,  0.25f));
    float co = dot(c, float3( 0.50f, 0.00f, -0.50f));
    float cg = dot(c, float3(-0.25f, 0.50f, -0.25f));
    return float3(y, co, cg);
}

float3 YCoCgToRGB(float3 ycc)
{
    float r = ycc.x + ycc.y - ycc.z;
    float g = ycc.x + ycc.z;
    float b = ycc.x - ycc.y - ycc.z;
    return max(float3(r, g, b), 0.0f);
}

// Karis tone-weight compresses specular highlights during temporal blending to kill flicker
float3 KarisForward(float3 c)
{
    float l = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    return c / (1.0f + max(l, 0.0f));
}

float3 KarisInverse(float3 c)
{
    float l = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    return c / max(1.0f - l, 0.05f);
}

// 5-tap optimized Catmull-Rom bicubic filter (eliminates bilinear TAA history smearing)
float3 SampleHistoryCatmullRom5(float2 uv, float2 texSize, float2 invTexSize)
{
    float2 samplePos = uv * texSize;
    float2 tc1 = floor(samplePos - 0.5f) + 0.5f;
    float2 f = samplePos - tc1;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = f2 - 0.5f * (f3 + f);
    float2 w1 = 1.5f * f3 - 2.5f * f2 + 1.0f;
    float2 w3 = 0.5f * (f3 - f2);
    float2 w2 = 1.0f - w0 - w1 - w3;

    float2 w12 = w1 + w2;
    float2 tc0 = (tc1 - 1.0f) * invTexSize;
    float2 tc3 = (tc1 + 2.0f) * invTexSize;
    float2 tc12 = (tc1 + w2 / max(w12, 1e-5f)) * invTexSize;

    float2 uv0 = saturate(float2(tc12.x, tc0.y));
    float2 uv1 = saturate(float2(tc0.x,  tc12.y));
    float2 uv2 = saturate(float2(tc12.x, tc12.y));
    float2 uv3 = saturate(float2(tc3.x,  tc12.y));
    float2 uv4 = saturate(float2(tc12.x, tc3.y));

    float3 s0 = g_History.SampleLevel(g_SmpLinear, uv0, 0.0f).rgb;
    float3 s1 = g_History.SampleLevel(g_SmpLinear, uv1, 0.0f).rgb;
    float3 s2 = g_History.SampleLevel(g_SmpLinear, uv2, 0.0f).rgb;
    float3 s3 = g_History.SampleLevel(g_SmpLinear, uv3, 0.0f).rgb;
    float3 s4 = g_History.SampleLevel(g_SmpLinear, uv4, 0.0f).rgb;

    float cw0 = w12.x * w0.y;
    float cw1 = w0.x  * w12.y;
    float cw2 = w12.x * w12.y;
    float cw3 = w3.x  * w12.y;
    float cw4 = w12.x * w3.y;

    float3 res = s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4;
    float wSum = cw0 + cw1 + cw2 + cw3 + cw4;
    return max(res / max(wSum, 1e-4f), 0.0f);
}

// Smooth ray-to-AABB clip in YCoCg space (fast, clean, zero k-DOP overhead)
float3 ClipAABB(float3 aabbMin, float3 aabbMax, float3 cur, float3 hist)
{
    float3 center = 0.5f * (aabbMax + aabbMin);
    float3 extents = max(0.5f * (aabbMax - aabbMin), 1e-5f);
    float3 offset = hist - center;
    float3 vUnit = offset / extents;
    float maxUnit = max(abs(vUnit.x), max(abs(vUnit.y), abs(vUnit.z)));
    if (maxUnit > 1.0f)
        return center + offset / maxUnit;
    return hist;
}

float LoadDepth(int2 p)
{
#ifdef USE_MSAA
    float z = g_Position.Load(p, 0).z;
#else
    float z = g_Position.Load(int3(p, 0)).z;
#endif
    return (z <= 0.001f || isnan(z) || isinf(z)) ? HIZ_SKY_DEPTH : z;
}

float4 LoadMV(int2 p)
{
#ifdef USE_MSAA
    return g_MotionVectors.Load(p, 0);
#else
    return g_MotionVectors.Load(int3(p, 0));
#endif
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    int2 dims = int2(vScreenParams.xy);
    if (any(int2(id.xy) >= dims))
        return;

    int2 pix = int2(id.xy);
    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 curRGB = g_Current.Load(int3(pix, 0)).rgb;

    // Respect True PIP scope lens hard skip mask (rt_ssfx_motion_vectors.w >= 0.25),
    // 3D PDA active HUD screen (vMisc.w > 0.5), and history reset.
    // Sample g_Current at the exact unjittered UV (uv + vTaaParams.zw) so jittered scope lens
    // geometry (scope_vertex.vs) and 3D PDA screens stay rock-solid with zero sub-pixel vibration.
    float4 mvCenter = LoadMV(pix);
    float centerDepth = LoadDepth(pix);
#ifdef USE_MSAA
    float centerMtl = UnpackGBufMtl(g_Position.Load(pix, 0).w);
#else
    float centerMtl = UnpackGBufMtl(g_Position.Load(int3(pix, 0)).w);
#endif
    bool centerIsHud = IsAtmosHudTag(mvCenter.z);
    float signedCenterDepth = centerIsHud ? -centerDepth : centerDepth;
    bool pdaHudBypass = (vMisc.w > 0.5f) && centerIsHud;
    if (vTaaParams.x < 0.5f || mvCenter.w >= 0.25f || pdaHudBypass)
    {
        float3 unjitterRGB = g_Current.SampleLevel(g_SmpLinear, saturate(uv + vTaaParams.zw), 0.0f).rgb;
        g_TaaOut[id.xy] = float4(unjitterRGB, signedCenterDepth);
        return;
    }

    // 3x3 Closest-Depth Velocity Dilation (isolated across HUD/world boundaries so HUD weapon motion
    // never overwrites adjacent world pixels and smears gun silhouettes onto background walls/ground).
    float bestDepth = centerDepth;
    int2 bestPix = pix;
    int skyCount = (bestDepth >= HIZ_SKY_DEPTH - 1.0f) ? 1 : 0;

    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            if (ox == 0 && oy == 0)
                continue;
            int2 np = clamp(pix + int2(ox, oy), int2(0, 0), dims - 1);
            float nz = LoadDepth(np);
            if (nz >= HIZ_SKY_DEPTH - 1.0f)
                skyCount++;
            if (nz < bestDepth)
            {
                bool nIsHud = IsAtmosHudTag(LoadMV(np).z);
                if (nIsHud == centerIsHud)
                {
                    bestDepth = nz;
                    bestPix = np;
                }
            }
        }
    }

    float4 mvDilated = LoadMV(bestPix);
    float2 vel = mvDilated.xy;
    bool isHud = centerIsHud;
    bool isSkinned = (!isHud) && ((abs(mvCenter.z + 0.7f) < 0.05f) || (abs(mvDilated.z + 0.7f) < 0.05f));
    bool isFlora = (!isHud) && (IsFloraMtl(centerMtl) || IsAtmosFloraTag(mvCenter.z) || IsAtmosFloraTag(mvDilated.z));
    bool isPureSky = (!isHud) && (centerDepth >= HIZ_SKY_DEPTH - 1.0f) && (skyCount == 9);

    // Compute previous-frame camera reprojection for both empty-MV fallback and exact depth-disocclusion rejection.
    float expectedPrevZ = centerDepth;
    if (!isHud && centerDepth < HIZ_SKY_DEPTH - 1.0f)
    {
        float3 viewPos = ReconstructViewPos(uv, centerDepth);
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
        if (prevClip.w > 1e-4f)
        {
            expectedPrevZ = prevClip.w;
            if (!isSkinned && dot(vel, vel) < 1e-10f)
            {
                float2 prevNdc = prevClip.xy / prevClip.w;
                float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
                vel = uv - prevUv;
            }
        }
    }
    else if (!isHud && !isSkinned && dot(vel, vel) < 1e-10f)
    {
        float3 viewPos = ReconstructViewPos(uv, 2000.0f);
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
        if (prevClip.w > 1e-4f)
        {
            float2 prevNdc = prevClip.xy / prevClip.w;
            float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            vel = uv - prevUv;
        }
    }

    float2 prevUV = uv - vel;
    if (any(prevUV <= 0.0005f) || any(prevUV >= 0.9995f))
    {
        g_TaaOut[id.xy] = float4(curRGB, signedCenterDepth);
        return;
    }

    // Exact signed-depth disocclusion check against previous frame's 2x2 history footprint.
    // Kills dark-on-dark ghost trails immediately when a moving HUD weapon or walking character uncovers background geometry.
    float2 histF = prevUV * float2(dims) - 0.5f;
    int2 hp0 = clamp(int2(floor(histF)), int2(0, 0), dims - 1);
    int2 hp1 = min(hp0 + int2(1, 1), dims - 1);
    float hd00 = g_History.Load(int3(hp0.x, hp0.y, 0)).a;
    float hd10 = g_History.Load(int3(hp1.x, hp0.y, 0)).a;
    float hd01 = g_History.Load(int3(hp0.x, hp1.y, 0)).a;
    float hd11 = g_History.Load(int3(hp1.x, hp1.y, 0)).a;

    bool anyPrevHud = (hd00 < 0.0f) || (hd10 < 0.0f) || (hd01 < 0.0f) || (hd11 < 0.0f);
    bool allPrevWorld = (hd00 > 0.0f) && (hd10 > 0.0f) && (hd01 > 0.0f) && (hd11 > 0.0f);
    float hardDisocc = 0.0f;
    if (!isHud && anyPrevHud)
        hardDisocc = 1.0f;
    else if (isHud && allPrevWorld)
        hardDisocc = 1.0f;

    float depthDisocc = 0.0f;
    if (!isHud && !isPureSky && hardDisocc < 0.5f && expectedPrevZ < HIZ_SKY_DEPTH - 1.0f)
    {
        float minPrevZ = min(min(hd00, hd10), min(hd01, hd11));
        float maxPrevZ = max(max(hd00, hd10), max(hd01, hd11));
        if (minPrevZ > 0.001f)
        {
            // Moving character walking away uncovers farther wall (expectedPrevZ > maxPrevZ);
            // character stepping in front occludes wall (expectedPrevZ < minPrevZ).
            float relUnder = (minPrevZ - expectedPrevZ) / max(expectedPrevZ, 0.35f);
            float relOver  = (expectedPrevZ - maxPrevZ) / max(maxPrevZ, 0.35f);
            float depthErr = max(max(relUnder, relOver), 0.0f);
            depthDisocc = smoothstep(0.10f, 0.24f, depthErr);
        }
    }

    if (hardDisocc > 0.5f)
    {
        g_TaaOut[id.xy] = float4(curRGB, signedCenterDepth);
        return;
    }

    // Gather 3x3 neighborhood statistics in Karis-weighted YCoCg space
    float3 m1 = float3(0.0f, 0.0f, 0.0f);
    float3 m2 = float3(0.0f, 0.0f, 0.0f);
    float3 minYcc = float3(1e5f, 1e5f, 1e5f);
    float3 maxYcc = float3(-1e5f, -1e5f, -1e5f);
    float3 curYcc = RGBToYCoCg(KarisForward(curRGB));

    [unroll]
    for (int ny = -1; ny <= 1; ++ny)
    {
        [unroll]
        for (int nx = -1; nx <= 1; ++nx)
        {
            int2 np = clamp(pix + int2(nx, ny), int2(0, 0), dims - 1);
            float3 s = g_Current.Load(int3(np, 0)).rgb;
            float3 ycc = RGBToYCoCg(KarisForward(s));
            m1 += ycc;
            m2 += ycc * ycc;
            minYcc = min(minYcc, ycc);
            maxYcc = max(maxYcc, ycc);
        }
    }

    const float inv9 = 1.0f / 9.0f;
    m1 *= inv9;
    float3 sigma = sqrt(max(m2 * inv9 - m1 * m1, 0.0f));

    // Speed-adaptive variance gamma: generous when still so 16-phase Halton jitter converges rock-solid
    // on gravel/grass/trees, tightening briskly under camera/object motion for crisp motion clarity.
    float pixelSpeed = length(vel * vScreenParams.xy);
    float motionFactor = smoothstep(0.05f, 1.20f, pixelSpeed);
    float speedFactor = saturate(pixelSpeed * 0.28f);
    bool skyBorder = (skyCount > 0 && skyCount < 9);

    // 5-tap Catmull-Rom bicubic history lookup
    float3 histRGB = SampleHistoryCatmullRom5(prevUV, vScreenParams.xy, vScreenParams.zw);
    float3 histYcc = RGBToYCoCg(KarisForward(histRGB));

    // Stationary anti-flicker vs. disocclusion:
    // Measure how far history sits OUTSIDE the raw 3x3 neighborhood [minYcc, maxYcc], using BOTH absolute
    // and luminance-relative contrast so dark moving silhouettes (flying crows, swaying branches, weapons)
    // against dark night/storm skies reject stale history immediately instead of leaving ghost trails.
    float3 rawClamped = clamp(histYcc, minYcc, maxYcc);
    float outOfBox = length(histYcc - rawClamped);
    float absDisocc = smoothstep(0.020f, 0.095f, outOfBox);
    float relOut = outOfBox / max(max(curYcc.x, m1.x), 0.030f);
    float relDisocc = smoothstep(0.16f, 0.52f, relOut) * smoothstep(0.004f, 0.015f, outOfBox);
    float staticDisocc = max(max(absDisocc, relDisocc), depthDisocc);

    float lumaContrast = abs(curYcc.x - histYcc.x) / max(max(curYcc.x, histYcc.x), 0.15f);
    float stillAntiFlicker = (1.0f - motionFactor) * (1.0f - staticDisocc)
                           * ((isHud || isSkinned || isPureSky || skyBorder || isFlora) ? 0.0f : 1.0f)
                           * saturate(lumaContrast * 1.6f);

    float gamma = isHud
        ? lerp(1.00f, 0.62f, speedFactor)
        : (isPureSky
            ? lerp(1.00f, 0.68f, max(motionFactor, staticDisocc))
            : (isSkinned
                ? lerp(1.05f, 0.65f, speedFactor)
                : (skyBorder
                    ? lerp(1.55f, 0.72f, max(motionFactor, staticDisocc))
                    : (isFlora
                        ? lerp(1.20f, 0.68f, max(motionFactor, staticDisocc))
                        : lerp(1.45f, 0.72f, speedFactor)))));
    gamma += stillAntiFlicker * 0.35f;
    gamma = lerp(gamma, 0.60f, staticDisocc);

    float3 aabbMin = max(minYcc, m1 - gamma * sigma);
    float3 aabbMax = min(maxYcc, m1 + gamma * sigma);
    float3 clippedYcc = ClipAABB(aabbMin, aabbMax, curYcc, histYcc);

    // Adaptive temporal blend:
    // - Static textured geometry uses ~90% history (preserves crisp distant concrete/brick/metal detail)
    // - Static sky-border edges (fences, wires, roof trusses against sky) use ~93% for smooth anti-aliasing
    // - Pure sky caps low (~50%) to kill flying bird/rain/smoke trails
    // - HUD weapons & skinned characters shed history quickly under motion to avoid trailing silhouettes
    float clipDist = length(histYcc - clippedYcc);
    float disocc = max(saturate(clipDist * 10.0f) * motionFactor, staticDisocc);
    float baseWeight = isHud
        ? lerp(0.75f, 0.22f, speedFactor)
        : (isPureSky
            ? lerp(0.50f, 0.22f, speedFactor)
            : (isSkinned
                ? lerp(0.78f, 0.25f, speedFactor)
                : (skyBorder
                    ? lerp(0.92f, 0.38f, max(speedFactor, staticDisocc))
                    : (isFlora
                        ? lerp(0.84f, 0.36f, speedFactor)
                        : lerp(0.89f, 0.38f, speedFactor)))));
    float histWeight = baseWeight * (1.0f - disocc * 0.96f) * (1.0f - saturate(mvCenter.w * 4.0f));
    float maxHist = isHud ? 0.78f : (isPureSky ? 0.50f : (isSkinned ? 0.80f : (skyBorder ? 0.94f : (isFlora ? 0.86f : 0.92f))));
    histWeight = min(maxHist, histWeight + stillAntiFlicker * 0.015f);

    float3 blendedYcc = lerp(curYcc, clippedYcc, saturate(histWeight));
    float3 outRGB = KarisInverse(YCoCgToRGB(blendedYcc));
    if (any(isnan(outRGB)) || any(isinf(outRGB)))
        outRGB = curRGB;

    g_TaaOut[id.xy] = float4(saturate(outRGB), signedCenterDepth);
}
