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

// Karis tone-weight compresses bright specular highlights during temporal blending to prevent flicker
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

// CoD-style 1-tap unsharp bicubic history filter (Jimenez, Dynamic TAA & Upsampling):
// Reuses the already-loaded 5-tap current cross to cancel sub-pixel bilinear reprojection blur
// during camera panning (zero extra history texture fetches, zero effect when pixel-aligned).
float3 FilterHistoryCoD(
    float3 cTop, float3 cBot, float3 cLeft, float3 cRight, float3 cCenter,
    float3 prevCenter, float2 prevUV, float2 texSize, float sharpnessScale)
{
    float2 f = frac(texSize * prevUV - 0.5f);
    float c = 0.8f * sharpnessScale * 0.01f;
    float2 w = c * (f * f - f);
    float4 col =
        float4(lerp(cLeft, cRight, f.x), 1.0f) * w.x +
        float4(lerp(cTop,  cBot,   f.y), 1.0f) * w.y;
    col += float4((1.0f + col.w) * prevCenter - col.w * cCenter, 1.0f);
    return max(col.xyz / max(col.w, 0.25f), 0.0f);
}

// Exact ray-to-AABB intersection from cur (guaranteed inside box) toward hist in YCoCg space.
// Never pulls sharp 1px details (poppies, grass tips, fence bars) toward the 3x3 box-blur mean.
float3 ClipTowardCurrent(float3 aabbMin, float3 aabbMax, float3 cur, float3 hist)
{
    float3 bMin = min(aabbMin, cur) - 1e-5f;
    float3 bMax = max(aabbMax, cur) + 1e-5f;
    float3 dir = hist - cur;
    float3 t = float3(1.0f, 1.0f, 1.0f);
    if (dir.x >  1e-6f)      t.x = (bMax.x - cur.x) / dir.x;
    else if (dir.x < -1e-6f) t.x = (bMin.x - cur.x) / dir.x;
    if (dir.y >  1e-6f)      t.y = (bMax.y - cur.y) / dir.y;
    else if (dir.y < -1e-6f) t.y = (bMin.y - cur.y) / dir.y;
    if (dir.z >  1e-6f)      t.z = (bMax.z - cur.z) / dir.z;
    else if (dir.z < -1e-6f) t.z = (bMin.z - cur.z) / dir.z;
    float tHit = saturate(min(min(t.x, t.y), t.z));
    return cur + dir * tHit;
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

// Pack HUD/World sign + temporally smoothed velocity [0..1] into FP16 history alpha:
// World = +(1.0 + 0.20 * velAcc) in [+1.00, +1.20]
// HUD   = -(1.0 + 0.20 * velAcc) in [-1.20, -1.00]
float PackHistoryMeta(bool isHud, float velAcc)
{
    float mag = 1.0f + 0.20f * saturate(velAcc);
    return isHud ? -mag : mag;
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
    bool centerIsHud = IsAtmosHudTag(mvCenter.z);
    bool pdaHudBypass = (vMisc.w > 0.5f) && centerIsHud;
    if (vTaaParams.x < 0.5f || mvCenter.w >= 0.25f || pdaHudBypass)
    {
        float3 unjitterRGB = g_Current.SampleLevel(g_SmpLinear, saturate(uv + vTaaParams.zw), 0.0f).rgb;
        g_TaaOut[id.xy] = float4(unjitterRGB, PackHistoryMeta(centerIsHud, 0.0f));
        return;
    }

    // 3x3 Closest-Depth Velocity Dilation (isolated across HUD/world boundaries so HUD weapon motion
    // never overwrites adjacent world pixels; avoids LoadMV inside loop for distant world pixels).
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
                // HUD viewmodels live well under 2.5m view-space depth; skip MV fetch when safely world-world.
                bool sameLayer = (!centerIsHud && nz >= 2.5f) ? true : (IsAtmosHudTag(LoadMV(np).z) == centerIsHud);
                if (sameLayer)
                {
                    bestDepth = nz;
                    bestPix = np;
                }
            }
        }
    }

    float4 mvDilated = (bestPix.x == pix.x && bestPix.y == pix.y) ? mvCenter : LoadMV(bestPix);
    float2 vel = mvDilated.xy;
    bool isHud = centerIsHud;
    bool isSkinned = (!isHud) && ((abs(mvCenter.z + 0.7f) < 0.05f) || (abs(mvDilated.z + 0.7f) < 0.05f));
    bool isPureSky = (!isHud) && (centerDepth >= HIZ_SKY_DEPTH - 1.0f) && (skyCount == 9);
    bool skyBorder = (!isHud) && (skyCount > 0 && skyCount < 9);

    // Camera-reprojection fallback ONLY when motion vector is empty (e.g. sky / un-MV'd geometry).
    if (!isHud && !isSkinned && dot(vel, vel) < 1e-10f)
    {
        float reprojectZ = (centerDepth < HIZ_SKY_DEPTH - 1.0f) ? centerDepth : 2000.0f;
        float3 viewPos = ReconstructViewPos(uv, reprojectZ);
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
    float velNorm = saturate(length(vel) * 60.0f);
    if (any(prevUV <= 0.0005f) || any(prevUV >= 0.9995f))
    {
        g_TaaOut[id.xy] = float4(curRGB, PackHistoryMeta(isHud, velNorm));
        return;
    }

    // 1-tap bilinear history fetch: carries both previous RGB and packed HUD/World sign + velAcc in .a.
    float4 histTap = g_History.SampleLevel(g_SmpLinear, prevUV, 0.0f);
    bool hudWorldMismatch = isHud ? (histTap.a > -0.95f) : (histTap.a < 0.95f);
    if (hudWorldMismatch)
    {
        g_TaaOut[id.xy] = float4(curRGB, PackHistoryMeta(isHud, velNorm));
        return;
    }

    float prevVelAcc = saturate((abs(histTap.a) - 1.0f) * 5.0f);
    float velAcc = lerp(velNorm, prevVelAcc, 0.5f);

    // Gather 3x3 current neighborhood (8 additional loads; center already loaded)
    float3 cTL = g_Current.Load(int3(clamp(pix + int2(-1, -1), int2(0, 0), dims - 1), 0)).rgb;
    float3 cT  = g_Current.Load(int3(clamp(pix + int2( 0, -1), int2(0, 0), dims - 1), 0)).rgb;
    float3 cTR = g_Current.Load(int3(clamp(pix + int2( 1, -1), int2(0, 0), dims - 1), 0)).rgb;
    float3 cL  = g_Current.Load(int3(clamp(pix + int2(-1,  0), int2(0, 0), dims - 1), 0)).rgb;
    float3 cR  = g_Current.Load(int3(clamp(pix + int2( 1,  0), int2(0, 0), dims - 1), 0)).rgb;
    float3 cBL = g_Current.Load(int3(clamp(pix + int2(-1,  1), int2(0, 0), dims - 1), 0)).rgb;
    float3 cB  = g_Current.Load(int3(clamp(pix + int2( 0,  1), int2(0, 0), dims - 1), 0)).rgb;
    float3 cBR = g_Current.Load(int3(clamp(pix + int2( 1,  1), int2(0, 0), dims - 1), 0)).rgb;

    // 1-tap CoD unsharp bicubic history reprojection (kills bilinear motion smear at 1/5th the texture cost)
    float3 histRGB = FilterHistoryCoD(cT, cB, cL, cR, curRGB, histTap.rgb, prevUV, vScreenParams.xy, 65.0f);

    // Convert 3x3 neighborhood to Karis-weighted YCoCg for flicker-free clipping & blending
    float3 yC  = RGBToYCoCg(KarisForward(curRGB));
    float3 yTL = RGBToYCoCg(KarisForward(cTL));
    float3 yT  = RGBToYCoCg(KarisForward(cT));
    float3 yTR = RGBToYCoCg(KarisForward(cTR));
    float3 yL  = RGBToYCoCg(KarisForward(cL));
    float3 yR  = RGBToYCoCg(KarisForward(cR));
    float3 yBL = RGBToYCoCg(KarisForward(cBL));
    float3 yB  = RGBToYCoCg(KarisForward(cB));
    float3 yBR = RGBToYCoCg(KarisForward(cBR));

    float3 min5 = min(min(min(min(yC, yT), yB), yL), yR);
    float3 max5 = max(max(max(max(yC, yT), yB), yL), yR);
    float3 min3 = min(min(min(min(min5, yTL), yTR), yBL), yBR);
    float3 max3 = max(max(max(max(max5, yTL), yTR), yBL), yBR);

    // Playdead rounded min-max box: preserves crisp high-frequency corners without box-blurring
    float3 minRound = 0.5f * (min3 + min5);
    float3 maxRound = 0.5f * (max3 + max5);

    const float inv9 = 1.0f / 9.0f;
    float3 m1 = (yC + yTL + yT + yTR + yL + yR + yBL + yB + yBR) * inv9;
    float3 m2 = (yC*yC + yTL*yTL + yT*yT + yTR*yTR + yL*yL + yR*yR + yBL*yBL + yB*yB + yBR*yBR) * inv9;
    float3 sigma = sqrt(max(m2 - m1 * m1, 0.0f));

    float3 histYcc = RGBToYCoCg(KarisForward(histRGB));

    // Clipping strategy:
    // - Sky-border edges (thin power cables, radio towers, fences, treetops against sky):
    //   clip strictly inside the 3x3 neighborhood (min3..max3 when still, tightening toward minRound..maxRound
    //   under motion). Never leave history unclamped, otherwise swaying tree canopies against bright sky
    //   accumulate dark smeary trails whenever foliage wind displacement outruns pixel motion vectors.
    // - World, HUD & skinned geometry: variance-refined rounded box always containing curYcc,
    //   clipped along the ray toward curYcc (never pulling crisp petals/foliage toward the 3x3 mean).
    float3 clippedYcc;
    if (skyBorder)
    {
        float tighten = saturate(velAcc * 2.0f);
        float3 sbMin = lerp(min3, minRound, tighten);
        float3 sbMax = lerp(max3, maxRound, tighten);
        clippedYcc = ClipTowardCurrent(sbMin, sbMax, yC, histYcc);
    }
    else
    {
        float gamma = (isHud || isSkinned)
            ? lerp(1.20f, 0.75f, velAcc)
            : lerp(1.65f, 1.05f, velAcc);
        float3 aabbMin = max(minRound, min(yC, m1 - gamma * sigma));
        float3 aabbMax = min(maxRound, max(yC, m1 + gamma * sigma));
        clippedYcc = ClipTowardCurrent(aabbMin, aabbMax, yC, histYcc);
    }

    // Smooth velocity-adaptive temporal blend:
    // - Static sky-border thin geometry: ~88% history (reconstructs thin wires without tree canopy smear)
    // - Static world surfaces/foliage:   ~87% history, decaying smoothly with camera speed
    // - Pure open sky:                   ~50% cap to prevent bird/rain/smoke trails
    // - HUD weapons & skinned NPCs:      ~82% still, shedding briskly under motion
    float velDrop = min(velAcc * 0.60f, 0.60f);
    float baseWeight = (isHud || isSkinned)
        ? (0.82f - min(velAcc * 0.62f, 0.60f))
        : (isPureSky
            ? (0.50f - min(velAcc * 0.35f, 0.30f))
            : (skyBorder
                ? (0.88f - velDrop)
                : (0.87f - velDrop)));

    float histWeight = saturate(baseWeight - saturate(mvCenter.w * 4.0f));

    float3 blendedYcc = lerp(yC, clippedYcc, histWeight);
    float3 outRGB = KarisInverse(YCoCgToRGB(blendedYcc));
    if (any(isnan(outRGB)) || any(isinf(outRGB)))
        outRGB = curRGB;

    g_TaaOut[id.xy] = float4(saturate(outRGB), PackHistoryMeta(isHud, velAcc));
}
