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

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);

    // Checkerboard mode dispatches half as many columns and spreads them over alternating pixels.
    // The pattern never moves, so thin geometry cannot strobe. The denoiser fills in the rest.
    uint2 pix = (vMisc.z > 0.5f) ? uint2(id.x * 2u + (id.y & 1u), id.y) : id.xy;
    if (any(pix >= dims))
        return;

    if (vSunDirView.w < 0.5f)
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

#ifdef USE_MSAA
    float4 gpos = g_Position.Load(int2(pix), 0);
    float hudMask = g_MotionVectors.Load(int2(pix), 0).b;
#else
    float4 gpos = g_Position.Load(int3(pix, 0));
    float hudMask = g_MotionVectors.Load(int3(pix, 0)).b;
#endif

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ > 180.0f || isnan(viewZ) || isinf(viewZ))
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

    bool isHud = IsAtmosHudTag(hudMask);
    float mtl = UnpackGBufMtl(gpos.w);
    bool isFlora = !isHud && (IsFloraMtl(mtl) || IsAtmosFloraTag(hudMask));

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);

    float3 viewN = UnpackGBufNormal(gpos.xy);
    // vSunDirView.w == 1: directional sun (toSun = -vSunDirView.xyz)
    // vSunDirView.w >= 1.5: dominant nearby dynamic light at view-space position vSunDirView.xyz (night / underground!)
    bool isDynLight = (vSunDirView.w > 1.5f);
    float3 toSun;
    float maxDynDist = 100.0f;
    if (isDynLight)
    {
        float3 deltaL = vSunDirView.xyz - viewPos;
        float distSq = dot(deltaL, deltaL);
        if (distSq < 0.04f || distSq > 676.0f) // < 20cm or > 26m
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
    if (!isFlora && nDotL <= 0.01f)
    {
        g_ContactOut[pix] = 1.0f;
        return;
    }

    // Distance-scaled ray length: tight & precise on HUD weapons/hands, shorter on translucent flora/grass, proportional in the world
    float rayLen = isHud
        ? vContactParams.w
        : (clamp(viewZ * 0.040f, 0.32f, isDynLight ? 0.80f : 2.2f) * vContactParams.x * (isFlora ? 0.55f : 1.0f));
    if (isDynLight)
        rayLen = min(rayLen, min(maxDynDist * 0.65f, 0.80f));

    // Prevent ray from crossing behind the near camera plane
    if (toSun.z < -1e-4f)
    {
        float maxToNear = max((viewPos.z - 0.12f) / (-toSun.z), 0.02f);
        rayLen = min(rayLen, maxToNear * 0.85f);
    }

    // Normal offset bias prevents sloped-surface self-intersection (use sun-facing normal for two-sided flora)
    float3 biasN = (isFlora && nDotL < 0.0f) ? -viewN : viewN;
    float normalBias = isHud ? 0.0045f : (0.014f + viewZ * 0.0018f);
    float3 rayOrigin = viewPos + biasN * normalBias;
    float3 rayEnd = rayOrigin + toSun * rayLen;

    float3 startScr = ProjectViewPosToUV(rayOrigin);
    float3 endScr = ProjectViewPosToUV(rayEnd);
    float3 rayDelta = endScr - startScr;

    // Cap maximum screen-space travel to avoid overly coarse steps when looking near the sun
    float maxScreenTravel = isHud ? 0.14f : 0.18f;
    float screenLen = length(rayDelta.xy);
    if (screenLen > maxScreenTravel)
        rayDelta *= (maxScreenTravel / screenLen);

    uint numSteps = uint(clamp(vContactParams.y, 4.0f, 24.0f));
    float invSteps = 1.0f / float(numSteps);

    // Deterministic spatial STBN (frame 0) avoids binary hit/miss strobing on 1-2 px thin geometry
    float4 noise = SampleSTBN(g_STBN, pix, 0u);
    float jitter = noise.z;

    float baseThickness = isHud ? 0.028f : (isFlora ? (0.032f + viewZ * 0.012f) : (vContactParams.z + viewZ * 0.020f));
    float depthBias = isHud ? 0.003f : (isFlora ? (0.018f + viewZ * 0.0020f) : (0.010f + viewZ * 0.0015f));

    float occlusion = 0.0f;

    [loop]
    for (uint s = 0; s < numSteps; ++s)
    {
        // Front-loaded step spacing starts ~1.2px from pixel center so border pixels still march in-bounds
        // and tight grass-root / crevice contacts are resolved accurately.
        float u = (float(s) + 0.12f + jitter * 0.36f) * invSteps;
        float t = lerp(u, u * u, 0.45f);
        float3 cur = startScr + rayDelta * t;

        if (any(cur.xy < 0.0005f) || any(cur.xy > 0.9995f) || cur.z <= 0.05f)
            break;

        if (isHud)
        {
            int2 sp = clamp(int2(cur.xy * float2(dims)), int2(0, 0), int2(dims) - 1);
#ifdef USE_MSAA
            float sHud = g_MotionVectors.Load(sp, 0).b;
            float sampleZ = g_Position.Load(sp, 0).z;
#else
            float sHud = g_MotionVectors.Load(int3(sp, 0)).b;
            float sampleZ = g_Position.Load(int3(sp, 0)).z;
#endif
            if (IsAtmosHudTag(sHud) && sampleZ > 0.001f && !isnan(sampleZ) && !isinf(sampleZ))
            {
                float delta = cur.z - sampleZ;
                if (delta > depthBias && delta < baseThickness)
                {
                    float rayFade = 1.0f - smoothstep(0.60f, 1.0f, t);
                    occlusion = max(occlusion, rayFade);
                    if (occlusion > 0.98f)
                        break;
                }
            }
        }
        else
        {
            // Use Mip 0 on flora so Hi-Z min-depth downsampling does not inflate thin grass blades into solid walls
            float hizMip = (isFlora || s <= 3u) ? 0.0f : 1.0f;
            float coarseZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, hizMip).x;
            if (coarseZ < cur.z - depthBias)
            {
                float sampleZ = (hizMip > 0.5f) ? g_HiZ.SampleLevel(g_SmpPoint, cur.xy, 0.0f).x : coarseZ;
                float delta = cur.z - sampleZ;
                if (delta > depthBias && delta < baseThickness)
                {
                    float rayFade = 1.0f - smoothstep(0.66f, 1.0f, t);
                    // Grass/foliage casting onto terrain/world surfaces produces soft translucent dappled shadow,
                    // not a solid opaque wall cutout.
                    if (!isFlora)
                    {
                        int2 sp = clamp(int2(cur.xy * float2(dims)), int2(0, 0), int2(dims) - 1);
#ifdef USE_MSAA
                        float hitMtl = UnpackGBufMtl(g_Position.Load(sp, 0).w);
                        float hitMvB = g_MotionVectors.Load(sp, 0).b;
#else
                        float hitMtl = UnpackGBufMtl(g_Position.Load(int3(sp, 0)).w);
                        float hitMvB = g_MotionVectors.Load(int3(sp, 0)).b;
#endif
                        if (IsFloraMtl(hitMtl) || IsAtmosFloraTag(hitMvB))
                            rayFade *= 0.55f;
                    }
                    occlusion = max(occlusion, rayFade);
                    if (occlusion > 0.98f)
                        break;
                }
            }
        }
    }

    // Soft grazing & distance fade; attenuate flora self-occlusion so translucent grass stays sunlit instead of crushing dark
    float grazingFade = isFlora ? 0.52f : smoothstep(0.01f, 0.14f, nDotL);
    float distFade = isHud ? 1.0f : (1.0f - smoothstep(130.0f, 180.0f, viewZ));
    float shadow = 1.0f - saturate(occlusion * vMisc.w * grazingFade * distFade);
    g_ContactOut[pix] = shadow;
}
