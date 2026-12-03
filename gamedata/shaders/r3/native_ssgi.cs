#include "native_common.hlsli"

Texture2D<float2>   g_HiZ           : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t1);
Texture2DMS<float4> g_Accumulator   : register(t2);
Texture2DMS<float4> g_Diffuse       : register(t5);
Texture2DMS<float4> g_MotionVectors : register(t6);
#else
Texture2D<float4>   g_Position      : register(t1);
Texture2D<float4>   g_Accumulator   : register(t2);
Texture2D<float4>   g_Diffuse       : register(t5);
Texture2D<float4>   g_MotionVectors : register(t6);
#endif
Texture3D<float4>   g_STBN          : register(t3);
Texture2D<float4>   g_SsgiPrev      : register(t4);

SamplerState g_SmpPoint  : register(s0);
SamplerState g_SmpLinear : register(s1);

RWTexture2D<float4> g_SsgiRaw : register(u0);

// Orthonormal basis around normal N (Duff et al. 2017)
void BuildOrthonormalBasis(float3 n, out float3 b1, out float3 b2)
{
    float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float b = n.x * n.y * a;
    b1 = float3(1.0f + s * n.x * n.x * a, s * b, -s * n.x);
    b2 = float3(b, s + n.y * n.y * a, -n.y);
}

// Cosine-weighted hemisphere direction in tangent space
float3 SampleCosineHemisphere(float2 u)
{
    float r = sqrt(saturate(u.x));
    float phi = 2.0f * NATIVE_PI * u.y;
    float s, c;
    sincos(phi, s, c);
    return float3(r * c, r * s, sqrt(max(1.0f - u.x, 0.0f)));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vSsgiParams.xy);
    if (any(id.xy >= halfDims))
        return;

    uint2 fullDims = uint2(vScreenParams.xy);
    uint frameIdx = uint(vGtaoExtra.w);
    // 2x2 rotating checkerboard sub-pixel selection gives full-res spatial coverage over 4 frames for world geometry;
    // keep HUD weapon pixels on a stable (0,0) tap since HUD skips world-space temporal accumulation.
    uint2 basePix = min(id.xy * 2u, fullDims - 1u);
#ifdef USE_MSAA
    float baseHud = g_MotionVectors.Load(int2(basePix), 0).b;
#else
    float baseHud = g_MotionVectors.Load(int3(basePix, 0)).b;
#endif
    uint2 subOff = (baseHud > 0.5f) ? uint2(0u, 0u) : uint2(frameIdx & 1u, (frameIdx >> 1u) & 1u);
    uint2 fullPix = min(id.xy * 2u + subOff, fullDims - 1u);

#ifdef USE_MSAA
    float4 gpos = g_Position.Load(int2(fullPix), 0);
    float hudMask = g_MotionVectors.Load(int2(fullPix), 0).b;
#else
    float4 gpos = g_Position.Load(int3(fullPix, 0));
    float hudMask = g_MotionVectors.Load(int3(fullPix, 0)).b;
#endif

    float viewZ = gpos.z;
    float maxDist = vSsgiExtra.x;
    if (viewZ <= 0.001f || viewZ >= maxDist || isnan(viewZ) || isinf(viewZ))
    {
        g_SsgiRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float2 uv = (float2(fullPix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackGBufNormal(gpos.xy);
    float3 viewVec = normalize(-viewPos);

    // Flip normal slightly toward camera for thin/two-sided foliage
    float nDotV = dot(viewN, viewVec);
    if (nDotV < 0.0f)
        viewN = normalize(viewN - viewVec * (nDotV - 0.08f));

    bool isHud = (hudMask > 0.5f);

    float3 T, B;
    BuildOrthonormalBasis(viewN, T, B);

    // HUD weapons do not use world-space temporal reprojection in native_ssgi_temporal.cs, so keep
    // HUD sampling deterministic in time (spatial-only STBN) to prevent per-frame flickering speckles.
    float4 noise = isHud ? SampleSTBN(g_STBN, id.xy, 0u) : SampleSTBN(g_STBN, id.xy, frameIdx);
    uint rayCount = uint(clamp(vSsgiConfig.z, 1.0f, 6.0f));
    uint stepCount = uint(clamp(vSsgiConfig.w, 4.0f, 16.0f));
    float maxWorldLen = isHud ? min(vSsgiConfig.y * 0.35f, 3.0f) : vSsgiConfig.y;
    float maxMip = clamp(vMisc.x - 1.0f, 0.0f, 4.0f);

    float3 accumIrradiance = float3(0.0f, 0.0f, 0.0f);
    float hitCount = 0.0f;

    // R2 quasi-random offsets decorrelate multiple rays per pixel
    static const float2 kR2 = float2(0.75487766625f, 0.56984029099f);

    [loop]
    for (uint r = 0; r < rayCount; ++r)
    {
        float2 u = frac(noise.xy + kR2 * float(r));
        float3 localDir = SampleCosineHemisphere(u);
        float3 rayDir = normalize(T * localDir.x + B * localDir.y + viewN * localDir.z);

        // Clamp ray length so rays pointing toward the camera never cross the near plane
        float rayLen = maxWorldLen;
        if (rayDir.z < -1e-4f)
        {
            float maxToNear = max((viewPos.z - 0.15f) / (-rayDir.z), 0.1f);
            rayLen = min(rayLen, maxToNear * 0.85f);
        }

        float normalBias = isHud ? 0.015f : (0.045f + viewZ * 0.004f);
        float3 rayOrigin = viewPos + viewN * normalBias;
        float3 rayEnd = rayOrigin + rayDir * rayLen;

        float3 startScr = ProjectViewPosToUV(rayOrigin);
        float3 endScr = ProjectViewPosToUV(rayEnd);
        float3 rayDelta = endScr - startScr;

        // Cap screen-space ray travel to keep texture fetches cache-coherent
        float screenLen = length(rayDelta.xy);
        float maxScr = isHud ? 0.28f : 0.42f;
        if (screenLen > maxScr)
            rayDelta *= (maxScr / screenLen);

        if (length(rayDelta.xy) >= vScreenParams.z * 2.0f)
        {
            float stepJitter = frac(noise.z + float(r) * 0.61803398875f);
            float invSteps = 1.0f / float(stepCount);

            bool hitFound = false;
            float2 hitUv = float2(0.0f, 0.0f);
            float hitSampleZ = 0.0f;

            [loop]
            for (uint s = 0; s < stepCount; ++s)
            {
                // Quadratic step progression: fine detail near contact, wide reach into rooms/terrain
                float tLin = (float(s) + 0.25f + stepJitter * 0.75f) * invSteps;
                float t = tLin * tLin;
                float3 cur = startScr + rayDelta * t;

                if (any(cur.xy < 0.002f) || any(cur.xy > 0.998f) || cur.z <= 0.1f)
                    break;

                float stepPx = length(rayDelta.xy * vScreenParams.xy) * (2.0f * tLin * invSteps);
                float mip = clamp(floor(log2(max(stepPx, 1.0f))) - 1.0f, 0.0f, min(maxMip, 3.0f));

                float coarseZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, mip).x;
                if (coarseZ < cur.z)
                {
                    float sampleZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, 0.0f).x;
                    if (sampleZ < HIZ_SKY_DEPTH - 1.0f)
                    {
                        float thickness = 0.25f + sampleZ * 0.085f;
                        float delta = cur.z - sampleZ;
                        if (delta > 0.015f && delta < thickness)
                        {
                            bool skipHudSelf = false;
                            if (isHud)
                            {
                                uint2 testPix = min(uint2(cur.xy * vScreenParams.xy), fullDims - 1u);
#ifdef USE_MSAA
                                skipHudSelf = (g_MotionVectors.Load(int2(testPix), 0).b > 0.5f);
#else
                                skipHudSelf = (g_MotionVectors.Load(int3(testPix, 0)).b > 0.5f);
#endif
                            }
                            if (!skipHudSelf)
                            {
                                hitFound = true;
                                hitUv = cur.xy;
                                hitSampleZ = sampleZ;
                                break;
                            }
                        }
                    }
                }
            }

            if (hitFound)
            {
                uint2 hitPix = min(uint2(hitUv * vScreenParams.xy), fullDims - 1u);
#ifdef USE_MSAA
                float4 hitPosG = g_Position.Load(int2(hitPix), 0);
                float3 hitAccum = g_Accumulator.Load(int2(hitPix), 0).rgb;
                float3 hitDiff = g_Diffuse.Load(int2(hitPix), 0).rgb;
#else
                float4 hitPosG = g_Position.Load(int3(hitPix, 0));
                float3 hitAccum = g_Accumulator.Load(int3(hitPix, 0)).rgb;
                float3 hitDiff = g_Diffuse.Load(int3(hitPix, 0)).rgb;
#endif
                // Reject hits on backfaces of thin walls so bright exteriors never leak indoors
                float3 hitN = UnpackGBufNormal(hitPosG.xy);
                float facing = smoothstep(-0.25f, 0.15f, dot(hitN, -rayDir));
                if (facing > 0.01f)
                {
                    float3 hitViewPos = ReconstructViewPos(hitUv, hitSampleZ);
                    float hitDist = length(hitViewPos - viewPos);
                    float distAtten = (1.0f - smoothstep(maxWorldLen * 0.65f, maxWorldLen, hitDist))
                                    / (1.0f + hitDist * 0.28f);

                    float2 edge = min(hitUv, 1.0f - hitUv);
                    float edgeFade = saturate(min(edge.x, edge.y) * 16.0f);

                    // Physically attenuate bounced light by the hit surface's linear diffuse reflectance
                    // so dark grimy bunker walls absorb light instead of bouncing 100% white radiance.
                    float3 hitAlbedoLin = pow(saturate(hitDiff), 2.2f);
                    float3 hitReflectance = lerp(hitAlbedoLin, saturate(hitDiff), 0.22f);
                    float3 rad = max(hitAccum, 0.0f) * hitReflectance;

                    // Strictly energy-conserving 2nd-bounce feedback (loop gain < 0.18 prevents bunker runaway)
                    if (vSsgiExtra.w > 0.001f)
                    {
                        float3 hitWorld = mul(float4(hitViewPos, 1.0f), mInvView).xyz;
                        float4 prevClip = mul(float4(hitWorld, 1.0f), mPrevViewProj);
                        if (prevClip.w > 0.05f)
                        {
                            float2 prevNdc = prevClip.xy / prevClip.w;
                            float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
                            if (all(prevUv > 0.01f) && all(prevUv < 0.99f))
                            {
                                float3 prevBounce = max(g_SsgiPrev.SampleLevel(g_SmpLinear, prevUv, 0.0f).rgb, 0.0f);
                                rad += prevBounce * (hitReflectance * 0.18f);
                            }
                        }
                    }

                    // Energy-conserving soft highlight knee prevents fireflies & interior over-brightening
                    float lum = dot(rad, float3(0.3f, 0.59f, 0.11f));
                    rad *= 1.15f / (1.0f + lum * 0.65f);

                    accumIrradiance += rad * (facing * distAtten * edgeFade);
                    hitCount += 1.0f;
                }
            }
        }
    }

    float3 avgIrradiance = accumIrradiance / float(rayCount);
    float fadeDist = 1.0f - smoothstep(maxDist * 0.72f, maxDist, viewZ);
    avgIrradiance *= fadeDist * (isHud ? vSsgiExtra.y : 1.0f);

    if (any(isnan(avgIrradiance)) || any(isinf(avgIrradiance)))
        avgIrradiance = float3(0.0f, 0.0f, 0.0f);

    g_SsgiRaw[id.xy] = float4(clamp(avgIrradiance, 0.0f, 16.0f), hitCount / float(rayCount));
}
