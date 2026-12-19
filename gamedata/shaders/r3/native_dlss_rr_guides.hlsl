// ============================================================================
// Native DX12 NVIDIA DLSS Ray Reconstruction Guide Buffer Packer (SM 6.6 DXIL)
// ============================================================================
// Unpacks X-Ray / SSS 24 / Atmos 2.69 G-Buffer into the exact physical guide
// textures required by NVIDIA Streamline DLSS-D (kFeatureDLSS_RR):
//   - Diffuse Albedo  (R16G16B16A16_FLOAT, sRGB-matched to post-tonemap rt_Generic_0)
//   - Specular Albedo (R16G16B16A16_FLOAT, sRGB-matched F0 reflectance)
//   - Normal + Roughness (R16G16B16A16_FLOAT, world-space unit normal .xyz + linear roughness .w)

#include "native_dxr_common.hlsli"

cbuffer DlssRRRootIndices : register(b0)
{
    uint g_posSrvIdx;
    uint g_colSrvIdx;
    uint g_mvSrvIdx;
    uint g_outDiffUavIdx;
    uint g_outSpecUavIdx;
    uint g_outNormRoughUavIdx;
    uint g_width;
    uint g_height;
    uint g_flags;       // bit0=stereoNormals
    uint g_pad[7];
};

cbuffer DlssRRPassCB : register(b1)
{
    row_major float4x4 mInvView;
};

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> colTex = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> mvTex  = ResourceDescriptorHeap[g_mvSrvIdx];

    RWTexture2D<float4> outDiff = ResourceDescriptorHeap[g_outDiffUavIdx];
    RWTexture2D<float4> outSpec = ResourceDescriptorHeap[g_outSpecUavIdx];
    RWTexture2D<float4> outNR   = ResourceDescriptorHeap[g_outNormRoughUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.001f || isnan(viewZ) || isinf(viewZ))
    {
        outDiff[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outSpec[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outNR[id.xy]   = float4(0.0f, 1.0f, 0.0f, 1.0f);
        return;
    }

    const uint isStereo = g_flags & 1u;
    float4 gcol = colTex.Load(int3(id.xy, 0));
    float mvz = mvTex.Load(int3(id.xy, 0)).b;

    float3 viewN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    bool isHud = DxrIsHudTag(mvz);
    float mtl = DxrUnpackMtl(gpos.w);
    bool isTerrain = (abs(mtl - 1.311828f) <= 0.030f) || (mvz <= -0.25f && mvz >= -0.35f);
    bool isFlora = DxrIsFloraMtl(mtl) || DxrIsFloraTag(mvz);
    bool isAtmosPbr = (!isTerrain && !isFlora && DxrIsAtmosPbrWorldOrHud(mtl, isHud));

    // rt_Generic_0 arrives post-tonemap_sRGB from combine_1.ps, so keep albedo in matching sRGB
    // reflectance space (stored in FP16 to preserve full dark-mud / terrain micro-detail contrast).
    float3 albedoCol = saturate(gcol.rgb);
    float gloss = saturate(gcol.a);
    float roughness = clamp(1.0f - saturate(gloss * 1.05f), 0.02f, 0.98f);
    float metal = isAtmosPbr ? DxrAtmosPbrMetal(gcol) : 0.0f;

    // Detect terrain puddles so DLSS-RR preserves razor-sharp water reflections instead of smoothing them
    if (isTerrain && !isHud)
    {
        bool isAtmosPbrTerrain = (abs(mtl * (31.0f / 1.333333f) - 30.0f) < 0.25f);
        float extPuddle = 0.0f;
        if (isAtmosPbrTerrain)
        {
            uint a = f32tof16(gpos.x) & 0x7FFFu;
            uint span = (uint)clamp(13 - (int)(a >> 10), 1, 4);
            uint mBits = (1u << span) - 1u;
            extPuddle = (float)(a & mBits) / (float)mBits;
        }
        else
        {
            extPuddle = smoothstep(0.52f, 0.78f, gloss) * smoothstep(0.90f, 0.98f, worldN.y);
        }
        if (extPuddle > 0.04f)
            roughness = lerp(roughness, 0.02f, smoothstep(0.04f, 0.35f, extPuddle));
    }

    float3 diffAlbedo = albedoCol * (1.0f - metal);
    float3 specAlbedo = lerp(float3(0.04f, 0.04f, 0.04f), albedoCol, metal);

    outDiff[id.xy] = float4(saturate(diffAlbedo), 1.0f);
    outSpec[id.xy] = float4(saturate(specAlbedo), 1.0f);
    outNR[id.xy]   = float4(worldN, roughness);
}
