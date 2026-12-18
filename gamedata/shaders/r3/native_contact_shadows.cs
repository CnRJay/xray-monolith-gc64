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
    if (any(id.xy >= dims))
        return;

    if (vSunDirView.w < 0.5f)
    {
        g_ContactOut[id.xy] = 1.0f;
        return;
    }

#ifdef USE_MSAA
    float4 gpos = g_Position.Load(int2(id.xy), 0);
    float hudMask = g_MotionVectors.Load(int2(id.xy), 0).b;
#else
    float4 gpos = g_Position.Load(int3(id.xy, 0));
    float hudMask = g_MotionVectors.Load(int3(id.xy, 0)).b;
#endif

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ > 180.0f || isnan(viewZ) || isinf(viewZ))
    {
        g_ContactOut[id.xy] = 1.0f;
        return;
    }

    bool isHud = IsAtmosHudTag(hudMask);
    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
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
            g_ContactOut[id.xy] = 1.0f;
            return;
        }
        maxDynDist = sqrt(distSq);
        toSun = deltaL / maxDynDist;
    }
    else
    {
        toSun = normalize(-vSunDirView.xyz);
    }

    float nDotL = dot(viewN, toSun);
    if (nDotL <= 0.01f)
    {
        g_ContactOut[id.xy] = 1.0f;
        return;
    }

    // Distance-scaled ray length: tight & precise on HUD weapons/hands, proportional in the world
    float rayLen = isHud
        ? vContactParams.w
        : (clamp(viewZ * 0.042f, 0.35f, isDynLight ? 0.85f : 3.0f) * vContactParams.x);
    if (isDynLight)
        rayLen = min(rayLen, min(maxDynDist * 0.65f, 0.85f));

    // Prevent ray from crossing behind the near camera plane
    if (toSun.z < -1e-4f)
    {
        float maxToNear = max((viewPos.z - 0.12f) / (-toSun.z), 0.02f);
        rayLen = min(rayLen, maxToNear * 0.85f);
    }

    // Normal offset bias prevents sloped-surface self-intersection
    float normalBias = isHud ? 0.0045f : (0.014f + viewZ * 0.0018f);
    float3 rayOrigin = viewPos + viewN * normalBias;
    float3 rayEnd = rayOrigin + toSun * rayLen;

    float3 startScr = ProjectViewPosToUV(rayOrigin);
    float3 endScr = ProjectViewPosToUV(rayEnd);
    float3 rayDelta = endScr - startScr;

    // Cap maximum screen-space travel to avoid overly coarse steps when looking near the sun
    float maxScreenTravel = isHud ? 0.14f : 0.22f;
    float screenLen = length(rayDelta.xy);
    if (screenLen > maxScreenTravel)
        rayDelta *= (maxScreenTravel / screenLen);

    uint numSteps = uint(clamp(vContactParams.y, 4.0f, 24.0f));
    float invSteps = 1.0f / float(numSteps);

    // Use deterministic spatial STBN (frame 0) for both sun and dynamic-light contact shadows:
    // the spatial bilateral denoiser has no temporal accumulation, so per-frame STBN rotation caused
    // visible binary hit/miss strobing on 1-2 px thin geometry (ladders, roof caps, wooden signs).
    float4 noise = SampleSTBN(g_STBN, id.xy, 0u);
    float jitter = noise.z;

    float baseThickness = isHud ? 0.028f : (vContactParams.z + viewZ * 0.022f);
    float depthBias = isHud ? 0.003f : (0.010f + viewZ * 0.0015f);

    float occlusion = 0.0f;

    [loop]
    for (uint s = 0; s < numSteps; ++s)
    {
        float t = (float(s) + 0.25f + jitter * 0.50f) * invSteps;
        float3 cur = startScr + rayDelta * t;

        if (any(cur.xy < 0.001f) || any(cur.xy > 0.999f) || cur.z <= 0.05f)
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
                    float rayFade = 1.0f - smoothstep(0.68f, 1.0f, t);
                    float2 edge = min(cur.xy, 1.0f - cur.xy);
                    float edgeFade = saturate(min(edge.x, edge.y) * 32.0f);
                    occlusion = max(occlusion, rayFade * edgeFade);
                    if (occlusion > 0.98f)
                        break;
                }
            }
        }
        else
        {
            // Use Hi-Z mip 1 for fast coarse rejection on mid-to-far steps, mip 0 for exact contact (HUD-excluded)
            float coarseZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, (s > 4u) ? 1.0f : 0.0f).x;
            if (coarseZ < cur.z - depthBias)
            {
                float sampleZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, 0.0f).x;
                float delta = cur.z - sampleZ;
                if (delta > depthBias && delta < baseThickness)
                {
                    // Softly fade hits near ray end and screen borders for seamless cascade transition
                    float rayFade = 1.0f - smoothstep(0.68f, 1.0f, t);
                    float2 edge = min(cur.xy, 1.0f - cur.xy);
                    float edgeFade = saturate(min(edge.x, edge.y) * 32.0f);
                    float hitWeight = rayFade * edgeFade;
                    occlusion = max(occlusion, hitWeight);
                    if (occlusion > 0.98f)
                        break;
                }
            }
        }
    }

    // Soft grazing & distance fade
    float grazingFade = smoothstep(0.01f, 0.14f, nDotL);
    float distFade = isHud ? 1.0f : (1.0f - smoothstep(130.0f, 180.0f, viewZ));
    float shadow = 1.0f - saturate(occlusion * vMisc.w * grazingFade * distFade);
    g_ContactOut[id.xy] = shadow;
}
