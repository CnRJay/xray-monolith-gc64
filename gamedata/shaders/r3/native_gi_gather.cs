#include "native_gi_common.hlsli"

// Pass 3: Half-Res World-Space Diffuse GI Raymarch across Cascade 0 -> Cascade 1.
// Delivers view-independent, infinite-bounce daylight doorway flood, campfire ceiling bounce,
// and forest canopy fill with zero screen-edge popping.

#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition      : register(t0);
Texture2DMS<float4> tMotionVectors : register(t1);
#else
Texture2D<float4>   tPosition      : register(t0);
Texture2D<float4>   tMotionVectors : register(t1);
#endif
Texture3D<float4>   tClip0Rad      : register(t2);
Texture3D<float4>   tClip1Rad      : register(t3);
Texture3D<float4>   tSTBN          : register(t4);
Texture2D<float4>   tHistory       : register(t5); // last frame's output

SamplerState smpLinearWrap : register(s0);

RWTexture2D<float4> uGiHalfOut : register(u0); // rgb = world-space diffuse irradiance, a = signed viewZ (< 0 for HUD, 0 for sky)

// Reproject last frame's gather and blend it in where the surface is really the same one.
float3 ApplyHistory(float3 current, float2 uv, float3 worldPos, float2 mv)
{
    float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
    if (vTemporal.x < 0.001f || prevClip.w <= 0.05f)
        return current;

    float2 prevUv = (dot(mv, mv) > 1e-10f)
        ? (uv - mv)
        : float2(prevClip.x / prevClip.w * 0.5f + 0.5f, 0.5f - prevClip.y / prevClip.w * 0.5f);
    if (any(prevUv < 0.0f) || any(prevUv > 1.0f))
        return current;

    // Each half-res texel holds the full-res pixel at texel * 2
    float2 histPix = (prevUv * vScreenParams.xy - 0.5f) * 0.5f;
    int2 base = int2(floor(histPix));
    float2 f = histPix - float2(base);
    float invSigma = 1.0f / max(prevClip.w * 0.03f, 0.05f);

    float3 sum = float3(0.0f, 0.0f, 0.0f);
    float weight = 0.0f;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        int2 o = int2(i & 1, i >> 1);
        float4 h = tHistory.Load(int3(clamp(base + o, int2(0, 0), int2(vHalfParams.xy) - 1), 0));
        float w = ((o.x == 0) ? (1.0f - f.x) : f.x) * ((o.y == 0) ? (1.0f - f.y) : f.y);
        w *= (h.a > 0.001f) ? saturate(2.0f - abs(h.a - prevClip.w) * invSigma) * 0.5f : 0.0f;
        sum += h.rgb * w;
        weight += w;
    }
    if (weight < 0.05f)
        return current;

    float3 hist = sum / weight;
    if (any(isnan(hist)) || any(isinf(hist)))
        return current;

    // Let real lighting changes (a lamp switched on, a door opened) through quickly
    float lumC = dot(current, float3(0.2126f, 0.7152f, 0.0722f));
    float lumH = dot(hist, float3(0.2126f, 0.7152f, 0.0722f));
    float change = abs(lumC - lumH) / max(max(lumC, lumH), 0.05f);
    float w = vTemporal.x * saturate(weight * 2.5f) * (1.0f - 0.5f * smoothstep(0.45f, 0.90f, change));
    return lerp(current, hist, w);
}

void BuildTangentBasis(float3 n, out float3 t, out float3 b)
{
    float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float k = n.x * n.y * a;
    t = float3(1.0f + s * n.x * n.x * a, s * k, -s * n.x);
    b = float3(k, s + n.y * n.y * a, -n.y);
}

// Sample cascaded toroidal 3D radiance volume (Cascade 0 near -> seamless blend into Cascade 1 far)
float4 SampleClipmap(float3 worldPos)
{
    float3 uvw0;
    float w0 = WGI_WorldToWrapUVW(worldPos, 0u, uvw0);
    float4 c0 = (w0 > 0.01f) ? tClip0Rad.SampleLevel(smpLinearWrap, uvw0, 0.0f) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (w0 >= 0.99f)
        return c0;

    float3 uvw1;
    float w1 = WGI_WorldToWrapUVW(worldPos, 1u, uvw1);
    float4 c1 = (w1 > 0.01f) ? tClip1Rad.SampleLevel(smpLinearWrap, uvw1, 0.0f) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    // Attenuate coarse 2.0m outer cascade slightly so far voxels never bleed light across thin indoor walls
    c1.rgb *= 0.55f;
    return lerp(c1 * w1, c0, w0);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfParams.xy);
    if (any(id.xy >= halfDims))
        return;

    uint2 fullDims = uint2(vScreenParams.xy);
    uint2 fullPix = min(id.xy * 2u, fullDims - 1u);

#ifdef MSAA_SAMPLES
    float4 gpos = tPosition.Load(int2(fullPix), 0);
    float3 mvec = tMotionVectors.Load(int2(fullPix), 0).xyz;
#else
    float4 gpos = tPosition.Load(int3(fullPix, 0));
    float3 mvec = tMotionVectors.Load(int3(fullPix, 0)).xyz;
#endif
    float hudM = mvec.z;

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ > 115.0f || isnan(viewZ) || isinf(viewZ))
    {
        uGiHalfOut[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    bool isHud = WGI_IsHudTag(hudM);
    float2 uv = (float2(fullPix) + 0.5f) * vScreenParams.zw;
    float3 viewPos = WGI_ReconstructViewPos(uv, viewZ);
    float3 viewN = WGI_UnpackNormal(gpos.xy);

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    // For HUD weapons/hands, blend omnidirectional ambient around the player's camera with gentle
    // normal-directed bounce so rifles pick up nearby campfires/doorways smoothly without a harsh
    // neon-orange vs cold-blue color split between adjacent parts (e.g. foregrip vs receiver).
    if (isHud)
    {
        float3 camWorld = float3(mInvView._41, mInvView._42, mInvView._43);
        float4 hudCenter = SampleClipmap(camWorld + float3(0.0f, 0.25f, 0.0f));
        float4 hudNear   = SampleClipmap(camWorld + worldN * 0.85f);
        float4 hudMid    = SampleClipmap(camWorld + worldN * 2.10f);
        float3 hudDir    = hudNear.rgb * 0.55f + hudMid.rgb * 0.45f;
        float3 hudGi     = (hudCenter.rgb * 0.58f + hudDir * 0.42f) * 0.55f;
        float hudLuma    = dot(hudGi, float3(0.2126f, 0.7152f, 0.0722f));
        if (hudLuma > 0.45f)
            hudGi *= (0.45f + (hudLuma - 0.45f) / (1.0f + (hudLuma - 0.45f) * 2.0f)) / hudLuma;
        uGiHalfOut[id.xy] = float4(clamp(hudGi, 0.0f, 0.95f), -viewZ);
        return;
    }

    float3 T, B;
    BuildTangentBasis(worldN, T, B);

    // Blue noise rotates the side cones per pixel. With history it also changes per frame and two
    // side cones are enough. Without history the pattern stays fixed and all four are traced.
    bool hasHistory = (vTemporal.x > 0.001f);
    float4 stbn = tSTBN.Load(int4(int2(id.xy & 31u), int(vTemporal.y), 0));
    float angle0 = stbn.x * (2.0f * WGI_PI);
    float s0, c0;
    sincos(angle0, s0, c0);

    // 5 hemisphere cones: 1 straight along worldN + 4 angled 56 degrees around worldN
    static const float kSinTilt = 0.83f;
    static const float kCosTilt = 0.557f;
    float3 coneDirs[5];
    coneDirs[0] = worldN;
    coneDirs[1] = normalize(worldN * kCosTilt + (T * c0 + B * s0) * kSinTilt);
    coneDirs[2] = normalize(worldN * kCosTilt + (T * (-s0) + B * c0) * kSinTilt);
    coneDirs[3] = normalize(worldN * kCosTilt + (T * (-c0) + B * (-s0)) * kSinTilt);
    coneDirs[4] = normalize(worldN * kCosTilt + (T * s0 + B * (-c0)) * kSinTilt);

    static const float kConeWeights[5] = { 0.30f, 0.175f, 0.175f, 0.175f, 0.175f };
    static const float kStepDists[5]   = { 0.55f, 1.30f, 2.75f, 5.50f, 10.0f };

    // Bias ray origin cleanly on our side of thin walls (matches normal-offset injection)
    float3 origin = worldPos + worldN * 0.38f;

    float3 giAccum = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (int c = 0; c < 5; ++c)
    {
        if (hasHistory && (c == 2 || c == 4))
            continue;
        float coneWeight = (hasHistory && c > 0) ? (kConeWeights[c] * 2.0f) : kConeWeights[c];
        float3 dir = coneDirs[c];
        float3 coneLight = float3(0.0f, 0.0f, 0.0f);
        float trans = 1.0f;

        [unroll]
        for (int s = 0; s < 5; ++s)
        {
            float dist = kStepDists[s] * (0.90f + 0.20f * stbn.y);
            float4 vox = SampleClipmap(origin + dir * dist);
            float occ = saturate(vox.a * 0.72f);
            coneLight += trans * vox.rgb * (0.38f + 0.62f * occ);
            trans *= (1.0f - occ * 0.82f);
            if (trans < 0.06f)
                break;
        }

        giAccum += coneLight * coneWeight;
    }

    // Distance fade near outer cascade range
    float distFade = 1.0f - smoothstep(75.0f, 112.0f, viewZ);
    giAccum *= distFade;

    if (any(isnan(giAccum)) || any(isinf(giAccum)))
        giAccum = float3(0.0f, 0.0f, 0.0f);

    giAccum = ApplyHistory(clamp(giAccum, 0.0f, 3.5f), uv, worldPos, mvec.xy);
    uGiHalfOut[id.xy] = float4(giAccum, viewZ);
}
