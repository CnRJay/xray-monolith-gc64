#include "native_common.hlsli"

// Native Upscaler Reactive Delta Pass (DX11 Compute)
// Compares pre-effect opaque scene color (rt_Generic_temp) against post-effect scene color
// (rt_Generic_0) BEFORE volumetric fog and LUT color grading to detect un-MV'd translucent
// particles, fire, smoke, gunsmoke, sparks, rain streaks, glass, water ripples, and SSR
// reflections without any false positives from global color grading.

Texture2D<float4>        g_PreColor  : register(t0);
Texture2D<float4>        g_PostColor : register(t1);
RWTexture2D<unorm float> u_delta_out : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (tid.x >= dims.x || tid.y >= dims.y)
        return;

    float3 pre  = g_PreColor.Load(int3(tid.xy, 0)).rgb;
    float3 post = g_PostColor.Load(int3(tid.xy, 0)).rgb;

    float3 absDiff = abs(post - pre);
    float maxCh = max(absDiff.r, max(absDiff.g, absDiff.b));
    float lumaDiff = abs(dot(post - pre, float3(0.2126f, 0.7152f, 0.0722f)));
    float diff = max(maxCh, lumaDiff * 1.15f);

    // vMisc.x = noise floor threshold, vMisc.y = reactivity scale, vMisc.z = max cap, vMisc.w = accumulate (0=overwrite, 1=max)
    float threshold = vMisc.x;
    float scale     = vMisc.y;
    float maxCap    = vMisc.z;
    float val = min(saturate((diff - threshold) * scale), maxCap);

    if (vMisc.w > 0.5f)
        val = max(u_delta_out[tid.xy], val);

    u_delta_out[tid.xy] = val;
}
