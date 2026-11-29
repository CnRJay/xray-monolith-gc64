#include "native_common.hlsli"

struct WaterVSIn
{
    float4 pos   : POSITION;
#ifndef WATER_POS_ONLY
    float4 norm  : NORMAL;
    float4 color : COLOR0;
#endif
};

struct WaterVSOut
{
    float4 clipPos  : SV_Position;
    float3 posWorld : TEXCOORD0;
    float3 posView  : TEXCOORD1;
    float4 vertData : TEXCOORD2; // rgb = baked tint, a = sun occlusion
    float  hemiOcc  : TEXCOORD3;
};

WaterVSOut main(WaterVSIn v)
{
    WaterVSOut o;
    float4 wp = mul(float4(v.pos.xyz, 1.0f), mWaterWorld);
    float4 vp = mul(wp, mView);
    o.clipPos = mul(vp, mProj);
    o.posWorld = wp.xyz;
    o.posView = vp.xyz;
#ifndef WATER_POS_ONLY
    o.vertData = v.color.zyxw; // Unpack D3DCOLOR (BGRA -> RGBA; .a = baked sun occlusion)
    o.hemiOcc = v.norm.w;
#else
    o.vertData = float4(0.5f, 0.5f, 0.5f, 1.0f);
    o.hemiOcc = 0.85f;
#endif
    return o;
}
