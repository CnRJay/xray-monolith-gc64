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

RWTexture2D<float4> g_GtaoOut : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfScreenParams.xy);
    if (any(id.xy >= halfDims))
        return;

    uint2 fullDims = uint2(vScreenParams.xy);
    uint2 fullPix = min(id.xy * 2u, fullDims - 1u);

#ifdef USE_MSAA
    float4 gpos = g_Position.Load(int2(fullPix), 0);
    float hudMask = g_MotionVectors.Load(int2(fullPix), 0).b;
#else
    float4 gpos = g_Position.Load(int3(fullPix, 0));
    float hudMask = g_MotionVectors.Load(int3(fullPix, 0)).b;
#endif

    float viewZ = gpos.z;
    float maxDist = vGtaoExtra.x;
    if (viewZ <= 0.001f || viewZ >= maxDist || isnan(viewZ) || isinf(viewZ))
    {
        g_GtaoOut[id.xy] = float4(0.5f, 0.5f, 1.0f, 1.0f);
        return;
    }

    float2 uv = (float2(fullPix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewNormal = UnpackGBufNormal(gpos.xy);
    float3 viewVec = normalize(-viewPos);

    // Ensure normal faces camera slightly to prevent self-occlusion on grazing/two-sided foliage
    float nDotV = dot(viewNormal, viewVec);
    if (nDotV < 0.0f)
        viewNormal = normalize(viewNormal - viewVec * (nDotV - 0.05f));

    bool isHud = IsAtmosHudTag(hudMask);
    float mtl = UnpackGBufMtl(gpos.w);
    bool isFlora = !isHud && (IsFloraMtl(mtl) || IsAtmosFloraTag(hudMask));

    // World-space radius adapts tightly on HUD weapons/hands and keeps grounded self-occlusion on grass/bushes
    float worldRadius = isHud ? min(vGtaoParams.x * 0.14f, 0.16f) : (isFlora ? vGtaoParams.x * 0.78f : vGtaoParams.x);
    float projScale = 0.5f * abs(vProjParams.y) * vScreenParams.y;
    float screenRadiusPx = (worldRadius * projScale) / max(viewZ, 0.15f);

    // Clamp screen radius so distant geometry remains crisp and close surfaces stay cache-friendly
    screenRadiusPx = clamp(screenRadiusPx, 3.0f, isHud ? 42.0f : 96.0f);
    float effWorldRadius = (screenRadiusPx * max(viewZ, 0.15f)) / max(projScale, 1.0f);
    float invFalloffRange = 1.0f / max(effWorldRadius * 0.72f, 1e-4f);

    float4 noise = SampleSTBN(g_STBN, id.xy, uint(vGtaoExtra.w));

    uint sliceCount = uint(clamp(vGtaoParams.z, 1.0f, 4.0f));
    uint stepsPerSlice = uint(clamp(vGtaoParams.w, 1.0f, 5.0f));
    float maxMip = max(vMisc.x - 1.0f, 0.0f);

    float visibilitySum = 0.0f;
    float3 bentNormalAccum = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (uint slice = 0; slice < sliceCount; ++slice)
    {
        float phi = (float(slice) + noise.x) * (NATIVE_PI / float(sliceCount));
        float cosPhi, sinPhi;
        sincos(phi, sinPhi, cosPhi);

        // Screen-space direction (Y inverted from view space)
        float2 omega = float2(cosPhi, -sinPhi);
        float3 dirVec = float3(cosPhi, sinPhi, 0.0f);

        // Project normal onto the slice plane spanned by (dirVec, viewVec)
        float3 orthoDir = dirVec - dot(dirVec, viewVec) * viewVec;
        float3 axisVec = normalize(cross(orthoDir, viewVec));
        float3 projNormal = viewNormal - axisVec * dot(viewNormal, axisVec);
        float projNormalLen = length(projNormal);
        if (projNormalLen < 1e-4f)
        {
            visibilitySum += 1.0f;
            continue;
        }

        float cosNorm = clamp(dot(projNormal, viewVec) / projNormalLen, -1.0f, 1.0f);
        float signNorm = sign(dot(projNormal, orthoDir));
        float n = signNorm * FastAcos(cosNorm);

        float lowHorizonCos0 = cos(n + NATIVE_HALF_PI);
        float lowHorizonCos1 = cos(n - NATIVE_HALF_PI);

        float horizonCos0 = lowHorizonCos0;
        float horizonCos1 = lowHorizonCos1;
        uint valid0 = 0u;
        uint valid1 = 0u;

        [loop]
        for (uint step = 0; step < stepsPerSlice; ++step)
        {
            float s = (float(step) + noise.y) / float(stepsPerSlice);
            // Quadratic distribution gives extra precision right in tight contact crevices
            float stepPx = max(s * s * screenRadiusPx, 1.5f);
            float mip = clamp(floor(log2(max(stepPx, 1.0f))) - 1.0f, 0.0f, min(maxMip, 4.0f));

            float2 uvOffset = omega * (stepPx * vScreenParams.zw);

            // Positive side
            float2 uv0 = uv + uvOffset;
            if (all(uv0 > 0.001f) && all(uv0 < 0.999f))
            {
                valid0++;
                float sampleZ0 = HIZ_SKY_DEPTH;
                if (isHud)
                {
                    int2 sp0 = clamp(int2(uv0 * float2(fullDims)), int2(0, 0), int2(fullDims) - 1);
#ifdef USE_MSAA
                    float sHud0 = g_MotionVectors.Load(sp0, 0).b;
                    float sRaw0 = g_Position.Load(sp0, 0).z;
#else
                    float sHud0 = g_MotionVectors.Load(int3(sp0, 0)).b;
                    float sRaw0 = g_Position.Load(int3(sp0, 0)).z;
#endif
                    if (IsAtmosHudTag(sHud0) && sRaw0 > 0.001f && !isnan(sRaw0) && !isinf(sRaw0))
                        sampleZ0 = sRaw0;
                }
                else
                {
                    sampleZ0 = g_HiZ.SampleLevel(g_SmpPoint, uv0, mip).x;
                }

                if (sampleZ0 < HIZ_SKY_DEPTH - 1.0f)
                {
                    float3 samplePos0 = ReconstructViewPos(uv0, sampleZ0);
                    float3 delta0 = samplePos0 - viewPos;
                    float dist0 = length(delta0);
                    if (dist0 > 1e-4f)
                    {
                        float hCos0 = dot(delta0, viewVec) / dist0;
                        // Smooth radius falloff + thin-occluder thickness heuristic eliminates dark halos behind weapons & trees
                        float weight0 = saturate((effWorldRadius - dist0) * invFalloffRange);
                        horizonCos0 = max(horizonCos0, lerp(lowHorizonCos0, hCos0, weight0));
                    }
                }
            }

            // Negative side
            float2 uv1 = uv - uvOffset;
            if (all(uv1 > 0.001f) && all(uv1 < 0.999f))
            {
                valid1++;
                float sampleZ1 = HIZ_SKY_DEPTH;
                if (isHud)
                {
                    int2 sp1 = clamp(int2(uv1 * float2(fullDims)), int2(0, 0), int2(fullDims) - 1);
#ifdef USE_MSAA
                    float sHud1 = g_MotionVectors.Load(sp1, 0).b;
                    float sRaw1 = g_Position.Load(sp1, 0).z;
#else
                    float sHud1 = g_MotionVectors.Load(int3(sp1, 0)).b;
                    float sRaw1 = g_Position.Load(int3(sp1, 0)).z;
#endif
                    if (IsAtmosHudTag(sHud1) && sRaw1 > 0.001f && !isnan(sRaw1) && !isinf(sRaw1))
                        sampleZ1 = sRaw1;
                }
                else
                {
                    sampleZ1 = g_HiZ.SampleLevel(g_SmpPoint, uv1, mip).x;
                }

                if (sampleZ1 < HIZ_SKY_DEPTH - 1.0f)
                {
                    float3 samplePos1 = ReconstructViewPos(uv1, sampleZ1);
                    float3 delta1 = samplePos1 - viewPos;
                    float dist1 = length(delta1);
                    if (dist1 > 1e-4f)
                    {
                        float hCos1 = dot(delta1, viewVec) / dist1;
                        float weight1 = saturate((effWorldRadius - dist1) * invFalloffRange);
                        horizonCos1 = max(horizonCos1, lerp(lowHorizonCos1, hCos1, weight1));
                    }
                }
            }
        }

        float h0 = -FastAcos(clamp(horizonCos1, -1.0f, 1.0f));
        float h1 =  FastAcos(clamp(horizonCos0, -1.0f, 1.0f));
        h0 = n + max(h0 - n, -NATIVE_HALF_PI);
        h1 = n + min(h1 - n,  NATIVE_HALF_PI);

        // When one half of the horizon slice exits off-screen at a screen border, mirror the tangent-relative
        // occlusion angle from the in-bounds opposite side (exact for tilted normals; prevents bright border rims).
        if (valid0 < valid1)
        {
            float clipFrac = float(valid1 - valid0) / float(stepsPerSlice);
            float occ1 = saturate((h0 - (n - NATIVE_HALF_PI)) / NATIVE_HALF_PI);
            float mirroredH1 = (n + NATIVE_HALF_PI) - occ1 * NATIVE_HALF_PI;
            h1 = min(h1, lerp(n + NATIVE_HALF_PI, mirroredH1, clipFrac * 0.95f));
        }
        else if (valid1 < valid0)
        {
            float clipFrac = float(valid0 - valid1) / float(stepsPerSlice);
            float occ0 = saturate(((n + NATIVE_HALF_PI) - h1) / NATIVE_HALF_PI);
            float mirroredH0 = (n - NATIVE_HALF_PI) + occ0 * NATIVE_HALF_PI;
            h0 = max(h0, lerp(n - NATIVE_HALF_PI, mirroredH0, clipFrac * 0.95f));
        }

        float iarc0 = (cosNorm + 2.0f * h0 * sin(n) - cos(2.0f * h0 - n)) * 0.25f;
        float iarc1 = (cosNorm + 2.0f * h1 * sin(n) - cos(2.0f * h1 - n)) * 0.25f;
        visibilitySum += projNormalLen * (iarc0 + iarc1);

        // Analytical bent-normal direction within the unoccluded horizon wedge
        float bentAngle = 0.5f * (h0 + h1);
        float3 bentDir = viewVec * cos(bentAngle) + normalize(orthoDir) * sin(bentAngle);
        bentNormalAccum += bentDir * projNormalLen;
    }

    float visibility = saturate(visibilitySum / float(sliceCount));

    // Smooth distance fadeout near maxDist so AO never pops out
    float distFade = 1.0f - smoothstep(maxDist * 0.72f, maxDist, viewZ);
    // Physically grounded AO depth matching SSS/Atmospherics contrast without crushing shaded walls or foliage to black.
    float intensity = vGtaoParams.y * (isHud ? (vGtaoExtra.y * 0.85f) : (isFlora ? 0.85f : 1.00f));
    visibility = lerp(1.0f, pow(max(visibility, 1e-4f), max(intensity, 0.01f)), distFade);
    float minOcc = clamp(vMisc.w, 0.14f, 0.45f);
    float occFloor = isHud ? max(minOcc, 0.30f) : (isFlora ? max(minOcc, 0.26f) : minOcc);
    visibility = max(visibility, occFloor);

    float3 bentNormal = (dot(bentNormalAccum, bentNormalAccum) > 1e-5f)
        ? normalize(bentNormalAccum)
        : viewNormal;

    g_GtaoOut[id.xy] = float4(bentNormal * 0.5f + 0.5f, saturate(visibility));
}
