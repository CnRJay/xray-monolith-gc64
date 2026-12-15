#include "native_common.hlsli"

// Native Hybrid Motion Vector & Reactive Mask Preparation (DX11 Compute)
// Produces clean UV-space motion vectors (cur - prev) for DLSS 4.5 / FSR 3.1 / Native TAA:
// - Preserves per-object/skinned/HUD motion vectors from rt_ssfx_motion_vectors when written
// - Computes exact camera-reprojection motion vectors from rt_Position linear depth for static/sky pixels
// - Outputs R8_UNORM reactive mask (True PIP scope lens + disocclusion hints)

#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t0);
Texture2DMS<float4> g_RawMotionVec  : register(t1);
#else
Texture2D<float4>   g_Position      : register(t0);
Texture2D<float4>   g_RawMotionVec  : register(t1);
#endif

RWTexture2D<float2>      u_mv_out    : register(u0); // R16G16_FLOAT UV motion vectors (cur - prev)
RWTexture2D<unorm float> u_react_out : register(u1); // R8_UNORM reactive / bias-current-color mask

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (tid.x >= dims.x || tid.y >= dims.y)
        return;

    float2 uv = (float2(tid.xy) + 0.5f) * vScreenParams.zw;

#ifdef USE_MSAA
    float4 gpos  = g_Position.Load(int2(tid.xy), 0);
    float4 rawMv = g_RawMotionVec.Load(int2(tid.xy), 0);
#else
    float4 gpos  = g_Position.Load(int3(tid.xy, 0));
    float4 rawMv = g_RawMotionVec.Load(int3(tid.xy, 0));
#endif

    // Reactive / bias-current-color mask: True PIP scope lens stamp sits in rawMv.w > 0.5
    float reactive = saturate(rawMv.w);

    // Inside True PIP scope lenses, the composited image is magnified from TargetSVP and does not match
    // unmagnified main-view depth or motion vectors; zero velocity so DLSS/FSR never smear background motion across the lens.
    if (reactive >= 0.25f)
    {
        u_mv_out[tid.xy] = float2(0.0f, 0.0f);
        u_react_out[tid.xy] = reactive;
        return;
    }

    // If a G-Buffer MV shader already wrote a per-object/HUD velocity (or hardware-depth HUD mask), preserve it.
    // Never fall through to world-camera reprojection on HUD weapons/scopes (rawMv.z > 0.5),
    // because HUD geometry is rendered with mProject_hud and world reprojection produces bogus smearing across the sky.
    bool isHud = IsAtmosHudTag(rawMv.z);
    bool isSkinned = (abs(rawMv.z + 0.7f) < 0.05f);
    bool hasObjMv = ((abs(rawMv.x) + abs(rawMv.y)) > 1e-6f) || isHud || isSkinned;
    float2 mv = rawMv.xy;

    // When the 3D PDA is held up (vMisc.w > 0.5), its screen displays dynamic crisp UI text,
    // map scrolling, and cursor on a swaying HUD plane; mark HUD pixels reactive so DLSS / FSR
    // bias toward crisp current-frame pixels without temporal smearing.
    if (isHud && vMisc.w > 0.5f)
        reactive = 1.0f;

    if (!hasObjMv)
    {
        float4 prevClip;
        if (gpos.z > 0.01f && gpos.z < HIZ_SKY_DEPTH)
        {
            float3 posV = ReconstructViewPos(uv, gpos.z);
            float4 posW = mul(float4(posV, 1.0f), mInvView);
            prevClip = mul(posW, mPrevViewProj);
        }
        else
        {
            // Sky at infinity: pure rotational reprojection with zero translation parallax
            float3 viewRay = normalize(ReconstructViewPos(uv, 1.0f));
            float3 worldDir = mul(viewRay, (float3x3)mInvView);
            prevClip = mul(float4(worldDir, 0.0f), mPrevViewProj);
        }

        if (prevClip.w > 1e-4f)
        {
            float2 prevNdc = prevClip.xy / prevClip.w;
            float2 prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            // Match ssfx_mv_calc convention: curUV - prevUV
            mv = uv - prevUv;
        }
        else
        {
            mv = float2(0.0f, 0.0f);
        }
    }

    mv = clamp(mv, float2(-1.0f, -1.0f), float2(1.0f, 1.0f));
    u_mv_out[tid.xy] = mv;
    u_react_out[tid.xy] = reactive;
}
