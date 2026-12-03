#include "native_common.hlsli"

Texture2D<float2>   g_HiZ           : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t1);
Texture2DMS<float4> g_Diffuse       : register(t2);
Texture2DMS<float4> g_SceneColor    : register(t3);
Texture2DMS<float4> g_MotionVectors : register(t5);
#else
Texture2D<float4>   g_Position      : register(t1);
Texture2D<float4>   g_Diffuse       : register(t2);
Texture2D<float4>   g_SceneColor    : register(t3);
Texture2D<float4>   g_MotionVectors : register(t5);
#endif
Texture3D<float4>   g_STBN          : register(t4);
TextureCube<float4> g_Env0          : register(t6);
TextureCube<float4> g_Env1          : register(t7);
Texture2D<float4>   g_Tonemap       : register(t8);
Texture3D<float4>   g_WorldGiClip0  : register(t9);
Texture3D<float4>   g_WorldGiClip1  : register(t10);

cbuffer NativeWorldGISpecCB : register(b1)
{
    float4 vWgiClip0Origin; // xyz = origin, w = voxelXZ (0.5)
    float4 vWgiClip0Extra;  // x = voxelY (0.5), y = enabled (0/1), z = intensity, w = pad
    float4 vWgiClip1Origin; // xyz = origin, w = voxelXZ (2.0)
    float4 vWgiClip1Extra;  // x = voxelY (1.5), y = pad, z = pad, w = pad
};

SamplerState g_SmpPoint      : register(s0);
SamplerState g_SmpLinear     : register(s1);
SamplerState g_SmpLinearWrap : register(s2);

RWTexture2D<float4> g_SsrRaw  : register(u0); // rgb = reflection color, a = hit viewZ (0 for sky/miss)
RWTexture2D<float4> g_SsrMeta : register(u1); // r = reflectWeight, g = roughness, b = hitConfidence, a = hitDist

void BuildBasis(float3 n, out float3 t, out float3 b)
{
    float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float k = n.x * n.y * a;
    t = float3(1.0f + s * n.x * n.x * a, s * k, -s * n.x);
    b = float3(k, s + n.y * n.y * a, -n.y);
}

// Heitz 2018 Visible Normal Distribution Function (GGX VNDF) importance sampling
float3 SampleGGXVNDF(float3 Ve, float alpha, float2 u)
{
    float3 Vh = normalize(float3(alpha * Ve.x, alpha * Ve.y, Ve.z));
    float lensq = Vh.x * Vh.x + Vh.y * Vh.y;
    float3 T1 = (lensq > 1e-6f) ? (float3(-Vh.y, Vh.x, 0.0f) * rsqrt(lensq)) : float3(1.0f, 0.0f, 0.0f);
    float3 T2 = cross(Vh, T1);

    float r = sqrt(saturate(u.x));
    float phi = 2.0f * NATIVE_PI * u.y;
    float sPhi, cPhi;
    sincos(phi, sPhi, cPhi);
    float t1 = r * cPhi;
    float t2 = r * sPhi;
    float s = 0.5f * (1.0f + Vh.z);
    t2 = (1.0f - s) * sqrt(max(1.0f - t1 * t1, 0.0f)) + s * t2;

    float3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0f, 1.0f - t1 * t1 - t2 * t2)) * Vh;
    return normalize(float3(alpha * Nh.x, alpha * Nh.y, max(0.0f, Nh.z)));
}

float UnpackMtl(float mtlHemi)
{
    uint packed = asuint(mtlHemi);
    uint packedMtl = ((packed >> 21u) & 15u) + (((packed & 0x80000000u) == 0u) ? 0u : 16u);
    return float(packedMtl) * (1.0f / 31.0f) * 1.333333333f;
}

float3 SampleSkyFallback(float3 worldReflDir, float roughness, float hemiVis)
{
    if (vSsrFog.w > 0.5f)
        return float3(0.0f, 0.0f, 0.0f);

    // Only rays angling upward into open sky should reflect the skybox; horizontal rays near walls/ground stay grounded
    float upMask = smoothstep(-0.02f, 0.42f, worldReflDir.y);
    float skyVis = smoothstep(0.06f, 0.55f, hemiVis) * upMask;
    if (skyVis <= 0.002f)
        return float3(0.0f, 0.0f, 0.0f);

    float mip = clamp(roughness * 5.0f, 0.0f, 5.0f);
    float3 e0 = g_Env0.SampleLevel(g_SmpLinear, worldReflDir, mip).rgb;
    float3 e1 = g_Env1.SampleLevel(g_SmpLinear, worldReflDir, mip).rgb;
    float3 env = lerp(e0, e1, saturate(vSsrConfig.w));

    float rawTm = g_Tonemap.Load(int3(0, 0, 0)).x;
    float tmScale = (isnan(rawTm) || isinf(rawTm)) ? 1.0f : clamp(rawTm, 0.25f, 1.15f);

    float3 sky = env * vSsrEnv.rgb * (vSsrParams.y * tmScale * skyVis);
    return saturate(sky);
}

// World-Space Local Specular IBL: trace 4 fast trilinear taps through the 2-cascade
// 3D Radiance Clipmap along worldRefl so off-screen walls, ceilings, campfires & corridors
// reflect physically and occlude outdoor skybox leakage indoors!
float4 SampleWgiClipmap(float3 worldPos)
{
    float3 vSize0 = float3(vWgiClip0Origin.w, vWgiClip0Extra.x, vWgiClip0Origin.w);
    float3 half0  = float3(32.0f, 16.0f, 32.0f) * vSize0;
    float3 rel0   = abs(worldPos - vWgiClip0Origin.xyz) / half0;
    float  maxR0  = max(rel0.x, max(rel0.y, rel0.z));
    float  w0     = (maxR0 < 0.96f) ? (1.0f - smoothstep(0.78f, 0.96f, maxR0)) : 0.0f;
    float4 c0     = (w0 > 0.01f)
        ? g_WorldGiClip0.SampleLevel(g_SmpLinearWrap, frac(worldPos / (vSize0 * float3(64.0f, 32.0f, 64.0f))), 0.0f)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (w0 >= 0.99f)
        return c0;

    float3 vSize1 = float3(vWgiClip1Origin.w, vWgiClip1Extra.x, vWgiClip1Origin.w);
    float3 half1  = float3(32.0f, 16.0f, 32.0f) * vSize1;
    float3 rel1   = abs(worldPos - vWgiClip1Origin.xyz) / half1;
    float  maxR1  = max(rel1.x, max(rel1.y, rel1.z));
    float  w1     = (maxR1 < 0.96f) ? (1.0f - smoothstep(0.78f, 0.96f, maxR1)) : 0.0f;
    float4 c1     = (w1 > 0.01f)
        ? g_WorldGiClip1.SampleLevel(g_SmpLinearWrap, frac(worldPos / (vSize1 * float3(64.0f, 32.0f, 64.0f))), 0.0f)
        : float4(0.0f, 0.0f, 0.0f, 0.0f);
    return lerp(c1 * w1, c0, w0);
}

float4 TraceWorldGiSpecular(float3 originWorld, float3 worldRefl)
{
    static const float kSpecDists[4] = { 1.15f, 2.85f, 6.50f, 14.0f };
    float3 accumRad = float3(0.0f, 0.0f, 0.0f);
    float trans = 1.0f;
    [unroll]
    for (int s = 0; s < 4; ++s)
    {
        float4 vox = SampleWgiClipmap(originWorld + worldRefl * kSpecDists[s]);
        float occ = saturate(vox.a * 0.78f);
        accumRad += trans * vox.rgb * (0.35f + 0.65f * occ);
        trans *= (1.0f - occ * 0.85f);
        if (trans < 0.05f)
            break;
    }
    return float4(clamp(accumRad * 0.42f, 0.0f, 2.5f), saturate(trans));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

#ifdef USE_MSAA
    float4 gpos = g_Position.Load(int2(id.xy), 0);
    float gloss = g_Diffuse.Load(int2(id.xy), 0).a;
    float hudMask = g_MotionVectors.Load(int2(id.xy), 0).b;
#else
    float4 gpos = g_Position.Load(int3(id.xy, 0));
    float gloss = g_Diffuse.Load(int3(id.xy, 0)).a;
    float hudMask = g_MotionVectors.Load(int3(id.xy, 0)).b;
#endif

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ >= vSsrFog.z || isnan(viewZ) || isinf(viewZ))
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, 1.0f, 0.0f, 0.0f);
        return;
    }

    float roughness = clamp(1.0f - saturate(gloss * 1.05f), 0.03f, 0.98f);
    if (roughness > vSsrConfig.y || gloss < 0.04f)
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
        return;
    }

    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackGBufNormal(gpos.xy);
    float3 viewDir = normalize(viewPos);
    float3 toCam = -viewDir;

    float nDotV = saturate(dot(viewN, toCam));
    float fresnel = lerp(0.025f, 1.0f, pow(1.0f - nDotV, 5.0f));

    bool isHud = (hudMask > 0.5f);
    float mtl = UnpackMtl(gpos.w);
    bool isFlora = abs(mtl - 0.5f) <= 0.05f;

    // Suppress mirror-like sky SSR on rough/porous wet dirt & soil while keeping puddles, wet asphalt, and metal crisp
    float worldSmoothGate = smoothstep(0.18f, 0.54f, gloss);
    float reflGloss = gloss * fresnel * (isFlora ? 0.20f : 1.0f);
    float worldMask = clamp(reflGloss * worldSmoothGate * vSsrParams.x, 0.0f, 0.90f);
    float wpnCap = vSsrParams.w + vSsrEnv.w * 0.12f;
    // Smoothly attenuate HUD weapon reflections on rough/knurled surfaces (scope tubes, textured polymer)
    // so only smooth metal/glass picks up reflections without noisy speckles.
    float wpnSmoothMask = smoothstep(0.58f, 0.22f, roughness);
    float wpnMask = clamp(reflGloss * vSsrParams.z * wpnSmoothMask, 0.0f, wpnCap);

    // Distance fog fade so distant wet terrain blends seamlessly into fog
    float fogT = saturate((length(viewPos) - vSsrFog.x) * vSsrFog.y);
    float fogFade = (1.0f - fogT) * (1.0f - fogT);
    float distFade = 1.0f - smoothstep(vSsrFog.z * 0.7f, vSsrFog.z, viewZ);

    float reflectWeight = (isHud ? wpnMask : worldMask) * fogFade * distFade;
    // Smoothly roll off near roughness cutoff so there is no hard roughness contour
    reflectWeight *= smoothstep(vSsrConfig.y, max(vSsrConfig.y - 0.14f, 0.05f), roughness);

    if (reflectWeight < 0.015f)
    {
        g_SsrRaw[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        g_SsrMeta[id.xy] = float4(0.0f, roughness, 0.0f, 0.0f);
        return;
    }

    // Stochastic GGX VNDF microfacet normal perturbed by STBN blue noise.
    // HUD weapons do not use world-space temporal SSR accumulation, so keep their reflection ray
    // deterministic (no 1-spp per-frame blue-noise jitter) to eliminate golden sky/sun fireflies on scopes/guns.
    float4 noise = isHud ? SampleSTBN(g_STBN, id.xy, 0u) : SampleSTBN(g_STBN, id.xy, uint(vGtaoExtra.w));
    float3 reflDir;
    if (isHud)
    {
        reflDir = reflect(viewDir, viewN);
    }
    else
    {
        float3 T, B;
        BuildBasis(viewN, T, B);
        float3 Ve = float3(dot(toCam, T), dot(toCam, B), max(dot(toCam, viewN), 0.02f));
        float ggxAlpha = clamp(roughness * roughness * 0.65f, 0.001f, 0.45f);
        float3 Hlocal = SampleGGXVNDF(Ve, ggxAlpha, noise.xy);
        float3 Hview = normalize(T * Hlocal.x + B * Hlocal.y + viewN * Hlocal.z);
        reflDir = reflect(viewDir, Hview);

        // Prevent grazing stochastic rays from dipping under the geometric surface
        if (dot(reflDir, viewN) < 0.02f)
            reflDir = reflect(viewDir, viewN);
    }

    float hemiVis = UnpackGBufHemi(gpos.w);
    float3 worldRefl = normalize(mul(float4(reflDir, 0.0f), mInvView).xyz);
    float3 fallbackSky = SampleSkyFallback(worldRefl, roughness, hemiVis);
    float skyFallbackWeight = smoothstep(0.06f, 0.55f, hemiVis) * smoothstep(-0.02f, 0.42f, worldRefl.y);

    // Upgrade SSR off-screen fallback with true World-Space Local Specular IBL from our 3D Radiance Clipmap
    if (vWgiClip0Extra.y > 0.5f && gloss > 0.14f)
    {
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);
        // Keep origin on our side of thin walls (0.22m normal + reflection step) so dark indoor props
        // never reflect bright exteriors across thin brick walls!
        float3 wgiStart = isHud
            ? (float3(mInvView._41, mInvView._42, mInvView._43) + worldN * 0.30f)
            : (worldPos + worldN * 0.22f + worldRefl * 0.25f);
        float4 localIbl = TraceWorldGiSpecular(wgiStart, worldRefl);
        float localOcc = saturate(1.0f - localIbl.a);
        float glossGate = smoothstep(0.14f, 0.45f, gloss);
        fallbackSky = localIbl.rgb * glossGate + fallbackSky * localIbl.a;
        skyFallbackWeight = max(skyFallbackWeight * localIbl.a, localOcc * 0.55f * glossGate);
    }

    // Rays pointing strongly toward the camera cannot reliably hit on-screen surfaces
    float cameraFade = smoothstep(-0.65f, -0.15f, reflDir.z);
    if (cameraFade <= 0.01f)
    {
        g_SsrRaw[id.xy] = float4(fallbackSky, 0.0f);
        g_SsrMeta[id.xy] = float4(reflectWeight * skyFallbackWeight, roughness, 0.0f, 0.0f);
        return;
    }

    // Initialize screen-space ray with normal bias and near-plane clip
    float maxRayDist = isHud ? 12.0f : 90.0f;
    if (reflDir.z < -1e-4f)
    {
        float maxToNear = max((viewPos.z - 0.15f) / (-reflDir.z), 0.1f);
        maxRayDist = min(maxRayDist, maxToNear * 0.92f);
    }

    float normalBias = isHud ? 0.012f : (0.03f + viewZ * 0.0025f);
    float3 rayOrigin = viewPos + viewN * normalBias;
    float3 rayEnd = rayOrigin + reflDir * maxRayDist;

    float3 startScr = ProjectViewPosToUV(rayOrigin);
    float3 endScr = ProjectViewPosToUV(rayEnd);
    float3 rayDelta = endScr - startScr;

    // Clip screen ray to [0, 1] UV box so all steps cover visible screen pixels
    float tMax = 1.0f;
    if (rayDelta.x > 1e-5f)       tMax = min(tMax, (1.0f - startScr.x) / rayDelta.x);
    else if (rayDelta.x < -1e-5f) tMax = min(tMax, (0.0f - startScr.x) / rayDelta.x);
    if (rayDelta.y > 1e-5f)       tMax = min(tMax, (1.0f - startScr.y) / rayDelta.y);
    else if (rayDelta.y < -1e-5f) tMax = min(tMax, (0.0f - startScr.y) / rayDelta.y);
    tMax = saturate(tMax);
    rayDelta *= tMax;

    uint numSteps = uint(clamp(vSsrConfig.x, 8.0f, 40.0f));
    float invSteps = 1.0f / float(numSteps);
    float maxMip = clamp(vMisc.x - 1.0f, 0.0f, 3.0f);

    bool hitFound = false;
    float2 hitUV = float2(0.0f, 0.0f);
    float hitZ = 0.0f;
    float hitT = 1.0f;
    float prevT = 0.0f;

    [loop]
    for (uint s = 0; s < numSteps; ++s)
    {
        float tLin = (float(s) + 0.25f + noise.z * 0.75f) * invSteps;
        // Mildly quadratic stepping gives crisp contact reflections near feet/walls + long horizon reach
        float t = lerp(tLin, tLin * tLin, 0.55f);
        float3 cur = startScr + rayDelta * t;

        if (any(cur.xy < 0.001f) || any(cur.xy > 0.999f) || cur.z <= 0.1f)
            break;

        float stepPx = length(rayDelta.xy * vScreenParams.xy) * max(t - prevT, invSteps * 0.5f);
        float mip = (s > 3u) ? clamp(floor(log2(max(stepPx, 1.0f))) - 1.0f, 0.0f, maxMip) : 0.0f;

        float coarseZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, mip).x;
        if (coarseZ < cur.z)
        {
            float sampleZ = g_HiZ.SampleLevel(g_SmpPoint, cur.xy, 0.0f).x;
            uint2 samplePix = min(uint2(cur.xy * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
            float sampleHud = g_MotionVectors.Load(int2(samplePix), 0).b;
#else
            float sampleHud = g_MotionVectors.Load(int3(samplePix, 0)).b;
#endif
            // Reject sky and reject HUD weapon foreground from reflections (HUD depth space is compressed and causes rail/mount self-hit blotches)
            bool validOccluder = (sampleZ < HIZ_SKY_DEPTH - 1.0f) && (sampleHud <= 0.5f);
            float thickness = 0.14f + sampleZ * 0.055f + stepPx * 0.003f;
            float delta = cur.z - sampleZ;

            if (validOccluder && delta > 0.005f && delta < thickness)
            {
                // 4-step binary search refinement eliminates stepping & banding cleanly
                float lo = prevT;
                float hi = t;
                [unroll]
                for (int b = 0; b < 4; ++b)
                {
                    float mid = 0.5f * (lo + hi);
                    float3 midScr = startScr + rayDelta * mid;
                    float midZ = g_HiZ.SampleLevel(g_SmpPoint, midScr.xy, 0.0f).x;
                    uint2 midPix = min(uint2(midScr.xy * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
                    float midHud = g_MotionVectors.Load(int2(midPix), 0).b;
#else
                    float midHud = g_MotionVectors.Load(int3(midPix, 0)).b;
#endif
                    if (midZ < midScr.z && midHud <= 0.5f)
                        hi = mid;
                    else
                        lo = mid;
                }

                float3 refined = startScr + rayDelta * hi;
                float refZ = g_HiZ.SampleLevel(g_SmpPoint, refined.xy, 0.0f).x;
                uint2 refPix = min(uint2(refined.xy * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
                float refHud = g_MotionVectors.Load(int2(refPix), 0).b;
#else
                float refHud = g_MotionVectors.Load(int3(refPix, 0)).b;
#endif
                if (refZ < HIZ_SKY_DEPTH - 1.0f && refHud <= 0.5f && abs(refined.z - refZ) < thickness * 1.25f)
                {
                    hitFound = true;
                    hitUV = refined.xy;
                    hitZ = refZ;
                    hitT = hi;
                    break;
                }
            }
        }
        prevT = t;
    }

    float3 outColor = fallbackSky;
    float hitConfidence = 0.0f;
    float hitDist = 0.0f;

    if (hitFound)
    {
        uint2 hitPix = min(uint2(hitUV * vScreenParams.xy), dims - 1u);
#ifdef USE_MSAA
        float3 hitScene = g_SceneColor.Load(int2(hitPix), 0).rgb;
#else
        float3 hitScene = g_SceneColor.Load(int3(hitPix, 0)).rgb;
#endif
        // Smooth screen-border & ray-end vignette into skybox fallback
        float2 edge = min(hitUV, 1.0f - hitUV);
        float edgeFade = saturate(min(edge.x, edge.y) * 14.0f);
        float rayFade = 1.0f - smoothstep(0.82f, 1.0f, hitT);
        hitConfidence = saturate(edgeFade * rayFade * cameraFade);

        outColor = lerp(fallbackSky, hitScene, hitConfidence);

        float3 hitViewPos = ReconstructViewPos(hitUV, hitZ);
        hitDist = length(hitViewPos - viewPos);
    }

    if (any(isnan(outColor)) || any(isinf(outColor)))
        outColor = fallbackSky;

    // Soft-compress extreme HDR sun hits on HUD weapons so reflections never sparkle into bright golden fireflies
    if (isHud)
    {
        float peak = max(outColor.r, max(outColor.g, outColor.b));
        outColor *= 1.0f / (1.0f + peak * 0.45f);
        outColor = min(outColor, float3(1.5f, 1.5f, 1.5f));
    }

    float finalReflectWeight = reflectWeight * lerp(skyFallbackWeight, 1.0f, hitConfidence);
    g_SsrRaw[id.xy] = float4(clamp(outColor, 0.0f, 16.0f), hitZ);
    g_SsrMeta[id.xy] = float4(finalReflectWeight, roughness, hitConfidence, saturate(hitDist * 0.02f));
}
