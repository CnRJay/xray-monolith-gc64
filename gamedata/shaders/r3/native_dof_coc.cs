#include "native_post_common.hlsli"

#ifdef MSAA_SAMPLES
Texture2DMS<float4> tPosition : register(t0);
#else
Texture2D<float4> tPosition : register(t0);
#endif
Texture2D<float4> tMotionVec : register(t1);
SamplerState smpLinearClamp  : register(s0);

RWTexture2D<float2> uCocOut : register(u0); // r = signed CoC (-1..+1, <0 near, >0 far), g = linear viewZ

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint2 pix = dtid.xy;
    uint w = (uint)vScreenParams.x;
    uint h = (uint)vScreenParams.y;
    if (pix.x >= w || pix.y >= h)
        return;

#ifdef MSAA_SAMPLES
    float4 gpos = tPosition.Load(int2(pix), 0);
#else
    float4 gpos = tPosition.Load(int3(pix, 0));
#endif
    float viewZ = gpos.z;

    // Exclude True PIP & 3DSS scope lens glass disc: scope_depth_write.ps stamps
    // g_position = float4(0, 0, 100.0, 0) on the lens disc (never occurs on real world/sky pixels).
    // Force CoC = 0 and depth = 1.0m so the scope sight picture stays 100% razor sharp
    // and peripheral bokeh outside the optic rim never bleeds across the lens boundary.
    bool isScopeLensStamp = (abs(viewZ - 100.0f) < 0.05f && abs(gpos.x) < 1e-4f && abs(gpos.y) < 1e-4f && abs(gpos.w) < 1e-4f);
    if (isScopeLensStamp)
    {
        uCocOut[pix] = float2(0.0f, 1.0f);
        return;
    }

    if (viewZ <= 0.005f)
        viewZ = 1000.0f;

    // Also exclude pixels flagged in motion-vector reactive mask (UV-sampled for DLSS/FSR res independence)
    float2 uv = (float2(pix) + 0.5f) * vScreenParams.zw;
    float mvReact = tMotionVec.SampleLevel(smpLinearClamp, uv, 0).w;
    if (mvReact > 0.95f && vVisorEnv.w > 0.5f)
    {
        uCocOut[pix] = float2(0.0f, 1.0f);
        return;
    }

    float nearStart = max(vDofParams1.x, 0.05f);
    float farEnd = max(vDofParams1.y, nearStart + 0.25f);
    float activeW = saturate(vDofParams1.w) * vDofParams2.w;

    float coc = 0.0f;
    if (viewZ < nearStart)
    {
        // Near-field foreground weapon / iron-sight soft blur
        float t = saturate((nearStart - viewZ) / max(nearStart, 0.2f));
        coc = -t * vDofParams2.z;
    }
    else if (viewZ > farEnd)
    {
        // Far-field background bokeh blur
        float t = saturate((viewZ - farEnd) / max(farEnd * 1.5f + 2.0f, 1.0f));
        coc = t;
    }

    coc = clamp(coc * activeW, -1.0f, 1.0f);
    uCocOut[pix] = float2(coc, viewZ);
}
