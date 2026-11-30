#include "native_post_common.hlsli"

Texture2D<float4> tSceneColor : register(t0);
Texture2D<float4> tMotionVec  : register(t1);
SamplerState smpLinearClamp   : register(s0);

RWTexture2D<float4> uSceneOut : register(u0);

// Procedural refractive sliding droplet layer on helmet/visor glass
float3 EvalDropLayer(float2 uv, float aspect, float t, float densityScale)
{
    float2 grid = float2(14.0f * aspect, 7.5f) * densityScale;
    float2 st = uv * grid;
    float colId = floor(st.x);
    float colRand = NP_Hash21(float2(colId, densityScale * 17.3f));

    // Gravity slide speed varies per column with intermittent stick-slip pauses
    float slideT = t * (0.35f + colRand * 0.45f) + colRand * 19.7f;
    float yShift = slideT + 0.18f * sin(slideT * 2.0f + sin(slideT * 2.0f));
    st.y -= yShift;

    float2 cellId = floor(st);
    float2 gv = frac(st) - 0.5f;
    float cellRand = NP_Hash21(cellId + float2(densityScale * 31.1f, 7.7f));
    if (cellRand < 0.35f)
        return float3(0.0f, 0.0f, 0.0f);

    // Slight sinusoidal horizontal meander as droplet runs down curved glass
    float xWiggle = sin(uv.y * 18.0f + cellRand * 25.0f) * 0.18f;
    float dropX = (cellRand - 0.5f) * 0.45f + xWiggle;
    float dropY = -sin(slideT + sin(slideT + sin(slideT) * 0.5f)) * 0.32f;
    float2 dPos = gv - float2(dropX, dropY);
    dPos.y *= 1.45f; // teardrop vertical stretch

    float r = length(dPos);
    float dropMask = smoothstep(0.24f, 0.04f, r);

    // Subtle trail beads left behind sliding droplet
    float2 trailPos = gv - float2(dropX, 0.0f);
    trailPos.y = (frac(trailPos.y * 5.0f) - 0.5f) * 0.2f;
    float trailR = length(trailPos);
    float behindDrop = smoothstep(dropY - 0.02f, dropY + 0.08f, gv.y) * smoothstep(0.48f, 0.15f, gv.y);
    float trailMask = smoothstep(0.09f, 0.02f, trailR) * behindDrop * 0.55f;

    float mask = max(dropMask, trailMask);
    float2 normalXY = (dropMask > trailMask) ? (dPos * dropMask) : (trailPos * trailMask * 0.6f);
    return float3(normalXY, mask);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    if (pix.x >= w || pix.y >= h)
        return;

    float4 baseCol = tSceneColor.Load(int3(pix, 0));
    float wet = saturate(vVisorParams.x) * vVisorParams.w;
    if (wet <= 0.005f)
    {
        uSceneOut[pix] = baseCol;
        return;
    }

    // Never place visor drops over True PIP scope lens glass
    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float mvReact = tMotionVec.SampleLevel(smpLinearClamp, uv, 0).w;
    if (mvReact > 0.95f && vVisorEnv.w > 0.5f)
    {
        uSceneOut[pix] = baseCol;
        return;
    }

    float aspect = vScreenParams.x * vScreenParams.w;
    float t = vVisorParams.z;

    // Emphasize periphery/edges slightly so center reticle stays comfortable to aim through
    float2 centered = (uv - 0.5f) * 2.0f;
    float radial = saturate(dot(centered, centered));
    float edgeBias = lerp(0.55f, 1.15f, radial);

    float3 d1 = EvalDropLayer(uv, aspect, t, 1.0f);
    float3 d2 = EvalDropLayer(uv + float2(0.37f, 0.19f), aspect, t * 0.72f, 1.65f);

    float2 refrOff = (d1.xy * 0.032f + d2.xy * 0.018f) * wet * edgeBias;
    float dropMask = saturate(max(d1.z, d2.z * 0.75f) * wet * edgeBias);

    if (dropMask <= 0.002f)
    {
        uSceneOut[pix] = baseCol;
        return;
    }

    float2 refrUV = saturate(uv - refrOff);
    float3 refrCol = tSceneColor.SampleLevel(smpLinearClamp, refrUV, 0).rgb;

    // Subtle specular rim catchlight on droplet meniscus
    float rim = saturate(length(d1.xy + d2.xy) * 2.8f) * dropMask;
    float3 specHighlight = float3(0.85f, 0.92f, 1.0f) * (rim * (0.04f + vVisorEnv.y * 0.08f));

    float3 finalCol = lerp(baseCol.rgb, refrCol + specHighlight, saturate(dropMask * 0.92f));
    uSceneOut[pix] = float4(finalCol, baseCol.a);
}
