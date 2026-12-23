#include "native_common.hlsli"

// Native Hybrid Motion Vector, Reactive & Composition Mask Preparation (DX11 Compute)
// Produces clean UV-space motion vectors (cur - prev) and dual anti-ghosting masks for DLSS / FSR 3.1:
// - Preserves per-object/skinned/HUD/water motion vectors from rt_ssfx_motion_vectors when written
// - Computes exact camera-reprojection motion vectors from rt_Position linear depth for static/sky/un-MV'd pixels
// - Outputs u_react_out (R8_UNORM): DLSS kBufferTypeBiasCurrentColorHint & FSR 3.1 reactive mask
// - Outputs u_comp_out  (R8_UNORM): FSR 3.1 transparencyAndComposition mask (breaks temporal locks on particles/water/foliage/HUD edges)

#ifdef USE_MSAA
Texture2DMS<float4> g_Position      : register(t0);
Texture2DMS<float4> g_RawMotionVec  : register(t1);
#else
Texture2D<float4>   g_Position      : register(t0);
Texture2D<float4>   g_RawMotionVec  : register(t1);
#endif
Texture2D<float>    g_EffectDelta   : register(t2); // Optional pre-LUT translucent/particle/rain/water/SSR delta (0 when unbound)

RWTexture2D<float2>      u_mv_out    : register(u0); // R16G16_FLOAT UV motion vectors (cur - prev)
RWTexture2D<unorm float> u_react_out : register(u1); // R8_UNORM reactive / DLSS bias-current-color mask
RWTexture2D<unorm float> u_comp_out  : register(u2); // R8_UNORM FSR 3.1 transparency & composition mask

float4 LoadRawMV(int2 p)
{
#ifdef USE_MSAA
    return g_RawMotionVec.Load(p, 0);
#else
    return g_RawMotionVec.Load(int3(p, 0));
#endif
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (tid.x >= dims.x || tid.y >= dims.y)
        return;

    int2 pix = int2(tid.xy);
    int2 maxPix = int2(dims) - 1;
    float2 uv = (float2(tid.xy) + 0.5f) * vScreenParams.zw;

#ifdef USE_MSAA
    float4 gpos  = g_Position.Load(pix, 0);
#else
    float4 gpos  = g_Position.Load(int3(pix, 0));
#endif
    float4 rawMv = LoadRawMV(pix);

    // True PIP scope lens hard-skip mask sits in rawMv.w >= 0.25.
    // Inside True PIP scope lenses, the composited image is magnified from TargetSVP and does not match
    // unmagnified main-view depth or motion vectors; zero velocity so DLSS/FSR never smear background motion across the lens.
    float lensMask = saturate(rawMv.w);
    if (lensMask >= 0.25f)
    {
        u_mv_out[tid.xy] = float2(0.0f, 0.0f);
        u_react_out[tid.xy] = lensMask;
        u_comp_out[tid.xy] = lensMask;
        return;
    }

    bool isHud = IsAtmosHudTag(rawMv.z);
    bool isSkinned = (!isHud) && (abs(rawMv.z + 0.7f) < 0.05f);
    bool isTreeBranch = (rawMv.w < -0.5f); // SSS24 / Atmos deffer_tree_branch_aref_*.ps tags TAAMask = -1 (zero-wind MV + alpha cutout)
    bool isWater = (abs(rawMv.z + 0.2f) < 0.05f); // SSFX_MAT_WATER = -0.2
    bool isFlora = (!isHud) && (IsAtmosFloraTag(rawMv.z) || IsFloraMtl(UnpackGBufMtl(gpos.w)));
    bool isWorldGeom = (!isHud) && (gpos.z > 0.01f && gpos.z < HIZ_SKY_DEPTH);

    // Exact camera-only static world reprojection motion vector.
    // Used both as fallback when no per-object MV was written AND to measure true object-space
    // screen motion (mv - camMv) for moving NPCs/stalkers independent of camera pan or shader tags.
    float2 camMv = float2(0.0f, 0.0f);
    if (!isHud)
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
            camMv = uv - prevUv;
        }
    }

    // Preserve per-object/HUD/water motion vectors when actually written and finite.
    // Never fall through to world-camera reprojection on HUD weapons/scopes (mProject_hud != mProject).
    // For non-HUD skinned meshes whose shader did not emit valid finite velocity, fall back to camera reprojection
    // so camera panning never freezes an NPC's velocity to zero and leaves trails behind them.
    bool finiteRawMv = all(isfinite(rawMv.xy));
    bool hasWrittenMv = finiteRawMv && ((abs(rawMv.x) + abs(rawMv.y)) > 1e-6f);
    bool hasObjMv = hasWrittenMv || (isHud && finiteRawMv);
    float2 mv = hasObjMv ? rawMv.xy : (isHud ? float2(0.0f, 0.0f) : camMv);

    mv = clamp(mv, float2(-1.0f, -1.0f), float2(1.0f, 1.0f));
    float2 camMvClamped = clamp(camMv, float2(-1.0f, -1.0f), float2(1.0f, 1.0f));
    float mvPx = length(mv * vScreenParams.xy);
    float objDeltaPx = isWorldGeom ? length((mv - camMvClamped) * vScreenParams.xy) : 0.0f;

    // 1. Pre-LUT translucent / particle / fire / smoke / rain / water / SSR color delta
    float effectDelta = (vMisc.z > 0.5f) ? saturate(g_EffectDelta.Load(int3(pix, 0))) : 0.0f;
    float reactive = max(lensMask, effectDelta);
    float comp = max(lensMask, saturate(effectDelta * 0.90f));

    // 2. Alpha-tested swaying tree branches & leaves (SSS/Atmos write TAAMask = -1 and omit wind delta in vel_prev):
    //    Only apply gentle motion-gated reactivity when actually moving so stationary branches keep full FSR 3.1
    //    thin-feature pixel locks without shimmering. Never put grass (isFlora) in reactive or comp masks:
    //    grass writes real depth and per-vertex wind/bender motion vectors, and non-zero reactive/comp masks
    //    destroy FSR 3.1's pixel lock and make sub-pixel grass blades dance across Halton jitter phases.
    if (isTreeBranch)
    {
        float branchR = 0.25f * smoothstep(0.35f, 2.5f, mvPx);
        reactive = max(reactive, branchR);
    }

    // 3. Water surfaces (animated ripples/refraction/reflections)
    if (isWater)
    {
        reactive = max(reactive, 0.25f);
        comp = max(comp, 0.20f);
    }

    // 4. Moving dynamic world objects & skinned NPCs/mutants:
    //    Use object-space motion (mv - camMv) so moving mid-range stalkers (~0.5-2.5 px/frame) break stale
    //    background history under DLSS Transformer / FSR 3.1 even without Atmospherics' -0.7 skinned tag,
    //    while static walls and stationary NPCs stay at 0. Flora/grass/trees are excluded above.
    if (isWorldGeom && !isFlora && !isTreeBranch && !isWater)
    {
        float objMotion = smoothstep(0.25f, 1.60f, objDeltaPx);
        float dynR = (isSkinned ? 0.55f : 0.45f) * objMotion;
        if (isSkinned)
            dynR = max(dynR, saturate(mvPx * 0.045f) * 0.35f);
        reactive = max(reactive, dynR);
        comp = max(comp, dynR * 0.75f);
    }

    // 5. HUD weapons & 3D PDA:
    // - When 3D PDA is open (vMisc.w > 0.5), bias HUD pixels fully reactive so scrolling UI text stays crisp.
    // - Otherwise, detect the exact 1-pixel HUD/world silhouette boundary (where rmNear [0..0.02] depth meets
    //   world depth under a different projection matrix) so weapon outlines never smear against sky/grass while
    //   the weapon body itself keeps full temporal stability.
    if (isHud && vMisc.w > 0.5f)
    {
        reactive = 1.0f;
        comp = 1.0f;
    }
    else if (isHud)
    {
        bool edge =
            !IsAtmosHudTag(LoadRawMV(clamp(pix + int2( 1,  0), int2(0, 0), maxPix)).z) ||
            !IsAtmosHudTag(LoadRawMV(clamp(pix + int2(-1,  0), int2(0, 0), maxPix)).z) ||
            !IsAtmosHudTag(LoadRawMV(clamp(pix + int2( 0,  1), int2(0, 0), maxPix)).z) ||
            !IsAtmosHudTag(LoadRawMV(clamp(pix + int2( 0, -1), int2(0, 0), maxPix)).z);
        if (edge)
        {
            reactive = max(reactive, 0.65f);
            comp = max(comp, 0.50f);
        }
        else if (!hasWrittenMv)
        {
            // Modded HUD weapon without ssfx_mv_calc: moderate bias during sway/reload
            reactive = max(reactive, 0.35f);
            comp = max(comp, 0.25f);
        }
    }

    u_mv_out[tid.xy] = mv;
    u_react_out[tid.xy] = saturate(reactive);
    u_comp_out[tid.xy] = saturate(comp);
}
