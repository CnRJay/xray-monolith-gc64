#include "native_lighting_common.hlsli"

#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition : register(t0);
#else
Texture2D<float4> tPosition : register(t0);
#endif
Texture2D<float> tShadowMap : register(t1);
Texture3D<float4> tSTBN : register(t2);

SamplerState smpPointClamp : register(s0);
SamplerComparisonState smpShadowCmp : register(s1);

RWTexture2D<float2> uPcssAccum : register(u0); // r = weighted visibility, g = weight sum

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    if (pix.x >= w || pix.y >= h)
        return;

    uint cascadeIdx = (uint)(vPcssParams.x + 0.5f);
    float2 acc = (cascadeIdx == 0u) ? float2(0.0f, 0.0f) : uPcssAccum[pix];

    if (vSunDirView.w < 0.5f)
    {
        uPcssAccum[pix] = float2(1.0f, 1.0f);
        return;
    }

#ifdef MSAA_SAMPLES
    float4 gpos = tPosition.Load(int2(pix), 0);
#else
    float4 gpos = tPosition.Load(int3(pix, 0));
#endif
    float viewZ = gpos.z;
    if (viewZ <= 0.01f || viewZ > 1500.0f)
    {
        if (cascadeIdx == 0u)
            uPcssAccum[pix] = float2(1.0f, 1.0f);
        return;
    }

    // Already fully covered by nearer cascade
    if (acc.y >= 0.995f)
        return;

    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = NL_ReconstructViewPos(uv, viewZ);
    float3 N = NL_UnpackNormal(gpos.xy);

    // Transform view-space position & normal to world space (matches froxel_sun_shadow.cs 1:1)
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(N, 0.0f), mInvView).xyz);

    // Normal offset bias to prevent shadow acne on grazing slopes
    float NdotL = dot(N, vSunDirView.xyz);
    float slopeBias = saturate(1.0f - max(NdotL, 0.0f));
    float worldTexel = max(vPcssExtra.x, 12.0f) / max(vPcssParams.y, 512.0f);
    float3 biasedWorldPos = worldPos + worldN * (worldTexel * (1.5f + 2.5f * slopeBias));

    float4 sc = mul(float4(biasedWorldPos, 1.0f), mShadow);
    float invW = 1.0f / max(abs(sc.w), 1e-6f);
    float3 shadowUVZ = sc.xyz * invW;

    // Check inside current cascade bounds with smooth 10% border blend
    float2 edgeDist = min(shadowUVZ.xy, 1.0f - shadowUVZ.xy);
    float minEdge = min(edgeDist.x, edgeDist.y);
    if (minEdge <= 0.005f || shadowUVZ.z <= 0.0f || shadowUVZ.z >= 1.0f)
        return;

    float cascadeWeight = smoothstep(0.005f, 0.11f, minEdge);
    // Dither cascade overlap slightly with STBN to hide any remaining seam
    float4 noise = NL_SampleSTBN(tSTBN, pix, (uint)vPcssExtra.y);
    float remainWeight = saturate(1.0f - acc.y);
    float effWeight = saturate(cascadeWeight * remainWeight);
    if (cascadeIdx == 2u)
        effWeight = remainWeight;
    if (effWeight <= 0.001f)
        return;

    // Rotate Poisson disk by STBN blue noise angle
    float angle = noise.x * (2.0f * NL_PI);
    float sA, cA;
    sincos(angle, sA, cA);
    float2x2 rot = float2x2(cA, -sA, sA, cA);

    float invSmap = 1.0f / max(vPcssParams.y, 512.0f);
    // Scale light search radius inversely with cascade world coverage for physically uniform penumbras
    float cascadeScale = clamp(32.0f / max(vPcssExtra.x, 12.0f), 0.18f, 1.8f);
    float lightRadiusUV = max(vPcssParams.z, 0.25f) * cascadeScale * invSmap * 6.5f;
    float receiverZ = shadowUVZ.z - vPcssExtra.w * (1.0f + 1.5f * slopeBias);

    // Stage 1: Blocker Search (12 rotated Poisson taps)
    float blockerSum = 0.0f;
    float blockerCount = 0.0f;
    float searchRadius = lightRadiusUV * 1.35f;
    [unroll]
    for (int i = 0; i < 12; ++i)
    {
        float2 off = mul(kPoisson16[i], rot) * searchRadius;
        float smDepth = tShadowMap.SampleLevel(smpPointClamp, shadowUVZ.xy + off, 0);
        if (smDepth < receiverZ)
        {
            blockerSum += smDepth;
            blockerCount += 1.0f;
        }
    }

    float visibility = 1.0f;
    if (blockerCount > 0.5f)
    {
        // Stage 2: Variable-Penumbra PCF scaled by blocker-to-receiver distance
        float avgBlockerZ = blockerSum / blockerCount;
        float blockerDist = max(receiverZ - avgBlockerZ, 0.0f);
        // Physical penumbra width: razor sharp near contact, softly diffused far from blocker
        float penumbraNorm = saturate(blockerDist * 28.0f);
        float minFilterUV = invSmap * 1.15f;
        float maxFilterUV = lightRadiusUV * 2.2f * max(vPcssParams.w, 0.2f);
        float filterRadius = lerp(minFilterUV, maxFilterUV, penumbraNorm);

        float litSum = 0.0f;
        [unroll]
        for (int j = 0; j < 16; ++j)
        {
            float2 off = mul(kPoisson16[j], rot) * filterRadius;
            litSum += tShadowMap.SampleCmpLevelZero(smpShadowCmp, shadowUVZ.xy + off, receiverZ);
        }
        visibility = litSum * (1.0f / 16.0f);
    }

    acc.x += visibility * effWeight;
    acc.y += effWeight;
    uPcssAccum[pix] = acc;
}
