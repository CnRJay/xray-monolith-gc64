#include "native_common.hlsli"

Texture2D<float2>   g_HiZ           : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t1);
Texture2DMS<float4> g_MotionVectors : register(t3);
#else
Texture2D<float4>   g_Position      : register(t1);
Texture2D<float4>   g_MotionVectors : register(t3);
#endif
Texture3D<float4>   g_STBN          : register(t2);

SamplerState g_SmpPoint : register(s0);

RWTexture2D<float> g_ContactOut : register(u0);

float4 LoadPos(int2 p)
{
#ifdef USE_MSAA
    return g_Position.Load(p, 0);
#else
    return g_Position.Load(int3(p, 0));
#endif
}

float LoadMvB(int2 p)
{
#ifdef USE_MSAA
    return g_MotionVectors.Load(p, 0).b;
#else
    return g_MotionVectors.Load(int3(p, 0)).b;
#endif
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);

    // Low quality uses a fixed checkerboard and lets the denoiser fill gaps; Medium/High trace full-res.
    uint2 pix = (vMisc.z > 0.5f) ? uint2(id.x * 2u + (id.y & 1u), id.y) : id.xy;
    if (any(pix >= dims))
        return;

    if (vSunDirView.w < 0.5f)
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

    int2 ipix = int2(pix);
    int2 maxPix = int2(dims) - 1;
    float4 gpos = LoadPos(ipix);
    float mvB = LoadMvB(ipix);

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ > 240.0f || isnan(viewZ) || isinf(viewZ))
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

    bool isHud = IsAtmosHudTag(mvB);
    bool isIce = !isHud && (abs(mvB + 0.1f) <= 0.05f);
    if (isIce)
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

    bool isTerrain = !isHud && IsSsfxTerrainTag(mvB);
    float mtl = UnpackGBufMtl(gpos.w);
    bool isPbrGrass = !isHud && (abs(mvB + 0.54f) < 0.015f);
    bool isFlora = !isHud && !isTerrain && (IsFloraMtl(mtl) || IsAtmosFloraTag(mvB));

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackGBufNormal(gpos.xy);

    // HUD weapons are rendered with mProjectHud; convert XY to true metric HUD view space
    // via hudViewScale = tan(hud_fov/2) / tan(world_fov/2) passed in vSsrExtra.w.
    float hs = isHud ? max(vSsrExtra.w, 0.15f) : 1.0f;
    float3 viewPosTrue = float3(viewPos.xy * hs, viewPos.z);

    // vSunDirView.w == 1: directional sun (toSun = -vSunDirView.xyz)
    // vSunDirView.w >= 1.5: dominant nearby dynamic light at view-space position vSunDirView.xyz (night / underground)
    bool isDynLight = (vSunDirView.w > 1.5f);
    float3 toSun;
    float maxDynDist = 100.0f;
    if (isDynLight)
    {
        float3 deltaL = vSunDirView.xyz - viewPosTrue;
        float distSq = dot(deltaL, deltaL);
        if (distSq < 0.01f || distSq > 676.0f)
        {
            g_ContactOut[pix] = 1.0f;
            return;
        }
        maxDynDist = sqrt(distSq);
        toSun = deltaL / maxDynDist;
    }
    else
    {
        toSun = normalize(-vSunDirView.xyz);
    }

    // Two-sided flora (grass/ferns/foliage) is lit on both sides by accum_sun_near/far,
    // so never skip backlit flora pixels when tracing contact shadows.
    float nDotL = dot(viewN, toSun);
    if (!isFlora && nDotL <= 0.005f)
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

    // Per-pixel depth slope (matches pixel-shader ddx/ddy depth tolerance so flat ground & grass roots stay acne-free)
    float dzPx = 0.0f;
    if (!isHud)
    {
        float zR = LoadPos(min(ipix + int2(1, 0), maxPix)).z;
        float zD = LoadPos(min(ipix + int2(0, 1), maxPix)).z;
        float dzX = (zR > 0.001f) ? abs(zR - viewZ) : 0.0f;
        float dzY = (zD > 0.001f) ? abs(zD - viewZ) : 0.0f;
        dzPx = min(length(float2(dzX, dzY)), viewZ * 0.02f);
    }

    // Distance-scaled ray parameters by material class (matched to SSS24 / Atmospherics physical reach):
    // - HUD:     tight 10 cm weapon self-shadowing in true HUD projection space
    // - Terrain: 1.0 m near reach + 0.20 m thickness so grass clumps, stumps, and rocks ground crisply onto dirt
    // - Flora:   1.0 m near reach + 0.20 m thickness for rich grass clump self-shadowing
    // - Scene:   0.14 m near contact (zero blob halos on nearby props/walls) scaling smoothly out for distant hills/trees
    float farFactor = isHud ? 0.0f : saturate((length(viewPos) - 80.0f) * 0.01f);
    float lenMul = vContactParams.x;

    float nearLen, nearThick, farScale, slopeTol;
    if (isHud)
    {
        nearLen = vContactParams.w;
        nearThick = 0.10f;
        farScale = 1.0f;
        slopeTol = 0.0f;
    }
    else if (isFlora)
    {
        nearLen = isDynLight ? 0.75f : 1.00f;
        nearThick = 0.20f;
        farScale = isDynLight ? 1.0f : 14.0f;
        slopeTol = 0.10f;
    }
    else if (isTerrain)
    {
        nearLen = isDynLight ? 0.75f : 1.00f;
        nearThick = 0.20f;
        farScale = isDynLight ? 1.0f : 14.0f;
        slopeTol = 0.50f;
    }
    else
    {
        nearLen = 0.14f;
        nearThick = vContactParams.z;
        farScale = isDynLight ? 1.0f : 12.0f;
        slopeTol = 0.50f;
    }

    float rayLen = isHud ? nearLen : (lerp(nearLen, farScale, farFactor) * lenMul);
    if (isDynLight)
        rayLen = min(rayLen, min(maxDynDist * 0.85f, isHud ? 0.09f : 0.85f));

    // Prevent ray from crossing behind the camera near plane
    if (toSun.z < -1e-4f)
    {
        float minNearZ = isHud ? 0.03f : 0.08f;
        float maxToNear = max((viewPosTrue.z - minNearZ) / (-toSun.z), 0.005f);
        rayLen = min(rayLen, maxToNear * 0.90f);
    }

    // Minimal surface nudge (never a large push that leaves a blind gap at grass roots or Picatinny rail teeth)
    float normalPush = isHud ? 0.0005f : (isFlora ? 0.0f : 0.002f);
    float3 rayOriginTrue = viewPosTrue + viewN * normalPush;
    float3 rayEndTrue = rayOriginTrue + toSun * rayLen;

    float3 startScr = ProjectViewPosToUV(float3(rayOriginTrue.xy / hs, rayOriginTrue.z));
    float3 endScr = ProjectViewPosToUV(float3(rayEndTrue.xy / hs, rayEndTrue.z));
    float2 rayDeltaUV = endScr.xy - startScr.xy;

    // Cap extreme screen-space travel when looking directly toward/away from the sun
    float maxScreenTravel = isHud ? 0.18f : 0.28f;
    float screenLen = length(rayDeltaUV);
    float travelScale = (screenLen > maxScreenTravel) ? (maxScreenTravel / screenLen) : 1.0f;
    if (travelScale < 1.0f)
    {
        rayEndTrue = lerp(rayOriginTrue, rayEndTrue, travelScale);
        endScr = ProjectViewPosToUV(float3(rayEndTrue.xy / hs, rayEndTrue.z));
        rayDeltaUV = endScr.xy - startScr.xy;
    }

    uint numSteps = uint(clamp(vContactParams.y, 6.0f, 24.0f));
    float invSteps = 1.0f / float(numSteps);

    // Deterministic spatial STBN (frame 0) avoids binary hit/miss strobing on 1-2 px grass blades and HUD rails
    float4 noise = SampleSTBN(g_STBN, pix, 0u);
    float jitter = noise.z;

    float zStart = max(startScr.z, 1e-4f);
    float zEnd = max(endScr.z, 1e-4f);
    float zProd = zStart * zEnd;
    float2 stepDxyScale = hs * (rayDeltaUV * invSteps) * float2(2.0f / max(abs(vProjParams.x), 1e-5f),
                                                               2.0f / max(abs(vProjParams.y), 1e-5f));

    // Atmos PBR grass canopy self-shadow protection: keeps sunlit grass tips glowing while bases & dirt shadow fully
    float canopyScale = 0.0f;
    float canopyH = 0.0f;
    if (isPbrGrass)
    {
        float3 upView = normalize(mul(float3(0.0f, 1.0f, 0.0f), (float3x3)mView));
        float canopyRise = dot(toSun, upView);
        float grassAo = saturate((mvB + 0.54f) * 100.0f + 0.5f);
        canopyH = 0.275f * pow(saturate(log(max(grassAo, 0.47f)) / log(0.47f)), 1.0f / 2.75f);
        canopyScale = rayLen * canopyRise / max(zEnd, 1e-4f);
    }

    float baseDetail = isHud ? 0.0018f : (0.003f + dzPx * slopeTol);
    float maxThickBand = isHud ? 0.20f : lerp(max(nearThick, 0.24f), farScale * 0.55f, farFactor);

    float prevRayZ = zStart;
    float occlusion = 0.0f;

    [loop]
    for (uint s = 0; s < numSteps; ++s)
    {
        float t = (float(s) + 0.20f + jitter * 0.70f) * invSteps;
        float2 curUV = startScr.xy + rayDeltaUV * t;

        if (any(curUV < 0.0005f) || any(curUV > 0.9995f))
            break;

        // Perspective-correct view-space depth along the 3D ray
        float curZ = zProd / lerp(zEnd, zStart, t);
        if (curZ <= 0.02f)
            break;

        if (isHud)
        {
            int2 sp = clamp(int2(curUV * float2(dims)), int2(0, 0), maxPix);
            float sMvB = LoadMvB(sp);
            if (IsAtmosHudTag(sMvB))
            {
                float4 sPos = LoadPos(sp);
                float sampleZ = sPos.z;
                if (sampleZ > 0.001f && !isnan(sampleZ) && !isinf(sampleZ))
                {
                    float delta = curZ - sampleZ;
                    if (delta > baseDetail && delta < maxThickBand)
                    {
                        float3 sN = UnpackGBufNormal(sPos.xy);
                        float stepDz = abs(curZ - prevRayZ);
                        float2 dxy = sampleZ * stepDxyScale;
                        float slopeTerm = abs(dot(sN.xy, dxy)) / max(abs(sN.z), 0.25f);
                        float hudThick = min(0.18f, 0.10f + stepDz + slopeTerm);
                        if (delta < hudThick)
                        {
                            float rayFade = 1.0f - smoothstep(0.55f, 1.0f, t);
                            float edgeW = saturate((delta - baseDetail) / 0.004f);
                            occlusion = max(occlusion, rayFade * edgeW);
                            if (occlusion > 0.98f)
                                break;
                        }
                    }
                }
            }
        }
        else
        {
            // Keep Mip 0 for near/flora/terrain steps so thin grass blades stay razor-sharp; use Mip 1 only on far tail steps
            float hizMip = (isFlora || isTerrain || s < 4u) ? 0.0f : 1.0f;
            float coarseZ = g_HiZ.SampleLevel(g_SmpPoint, curUV, hizMip).x;
            if (coarseZ < curZ - baseDetail)
            {
                float sampleZ = (hizMip > 0.5f) ? g_HiZ.SampleLevel(g_SmpPoint, curUV, 0.0f).x : coarseZ;
                if (sampleZ >= HIZ_SKY_DEPTH * 0.5f)
                {
                    prevRayZ = curZ;
                    continue;
                }

                float delta = curZ - sampleZ;
                if (delta > baseDetail && delta < maxThickBand)
                {
                    int2 sp = clamp(int2(curUV * float2(dims)), int2(0, 0), maxPix);
                    float4 sPos = LoadPos(sp);
                    float sMvB = LoadMvB(sp);
                    float sMtl = UnpackGBufMtl(sPos.w);
                    if (abs(sMvB + 0.1f) <= 0.05f) // ignore ice occluders
                    {
                        prevRayZ = curZ;
                        continue;
                    }

                    float3 sN = UnpackGBufNormal(sPos.xy);
                    float stepDz = abs(curZ - prevRayZ);
                    float2 dxy = sampleZ * stepDxyScale;
                    float slopeTerm = abs(dot(sN.xy, dxy)) / max(abs(sN.z), 0.25f);
                    float win = 0.18f + stepDz + slopeTerm;
                    float tNear = min(nearThick, win);
                    float tFar = min(farScale * 0.5f, win + 0.015f * sampleZ);
                    float thick = lerp(tNear, tFar, farFactor);

                    float mz = max(max(viewZ, sampleZ), 1e-4f);
                    float detail = baseDetail + mz * 0.00095f;

                    bool hitFlora = IsFloraMtl(sMtl) || IsAtmosFloraTag(sMvB);
                    bool floraThin = !isFlora && hitFlora;
                    if (floraThin)
                        thick = lerp(min(tNear, detail + max(0.06f, stepDz * 1.10f)), tFar, farFactor);

                    bool canopyOwn = isPbrGrass && (abs(sMvB + 0.54f) < 0.015f) && (t * curZ * canopyScale < canopyH);
                    if (delta > detail && delta < thick && !canopyOwn)
                    {
                        float rayFade = 1.0f - smoothstep(0.55f, 1.0f, t);
                        float edgeW = saturate((delta - detail) / 0.015f);
                        if (floraThin)
                            edgeW *= saturate((thick - delta) / max(0.015f, (thick - detail) * 0.35f));
                        occlusion = max(occlusion, rayFade * edgeW);
                        if (occlusion > 0.98f)
                            break;
                    }
                }
            }
        }

        prevRayZ = curZ;
    }

    float grazingFade = (isFlora || isHud) ? 1.0f : smoothstep(0.005f, 0.10f, nDotL);
    float distFade = isHud ? 1.0f : (1.0f - smoothstep(180.0f, 240.0f, viewZ));
    float shadow = 1.0f - saturate(occlusion * vMisc.w * grazingFade * distFade);
    g_ContactOut[pix] = shadow;
}
