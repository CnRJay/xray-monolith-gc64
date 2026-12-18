#include "native_gi_common.hlsli"

// Pass 3: Half-Res 5-Cone World-Space Diffuse GI Raymarch across Cascade 0 -> Cascade 1.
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

SamplerState smpLinearWrap : register(s0);

RWTexture2D<float4> uGiHalfOut : register(u0); // rgb = world-space diffuse irradiance, a = sky occlusion factor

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
    float  hudM = tMotionVectors.Load(int2(fullPix), 0).b;
#else
    float4 gpos = tPosition.Load(int3(fullPix, 0));
    float  hudM = tMotionVectors.Load(int3(fullPix, 0)).b;
#endif

    float viewZ = gpos.z;
    if (viewZ <= 0.001f || viewZ > 115.0f || isnan(viewZ) || isinf(viewZ))
    {
        uGiHalfOut[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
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
        uGiHalfOut[id.xy] = float4(clamp(hudGi, 0.0f, 0.95f), 1.0f);
        return;
    }

    float3 T, B;
    BuildTangentBasis(worldN, T, B);

    // Subtle spatial blue noise rotates the 4 side cones per pixel (deterministic in time -> zero temporal shimmer!)
    float4 stbn = tSTBN.Load(int4(int2(id.xy & 31u), 0, 0));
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
    float skyVisAccum = 0.0f;

    [unroll]
    for (int c = 0; c < 5; ++c)
    {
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

        giAccum += coneLight * kConeWeights[c];
        skyVisAccum += trans * kConeWeights[c];
    }

    // Distance fade near outer cascade range
    float distFade = 1.0f - smoothstep(75.0f, 112.0f, viewZ);
    giAccum *= distFade;

    if (any(isnan(giAccum)) || any(isinf(giAccum)))
        giAccum = float3(0.0f, 0.0f, 0.0f);

    uGiHalfOut[id.xy] = float4(clamp(giAccum, 0.0f, 3.5f), saturate(skyVisAccum));
}
