// ============================================================================
// Native DX12 Hardware Sampler Feedback Min-Mip Demand Shader (SM 6.6 DXIL)
// ============================================================================
// Uses Root Signature B (Bindless): 16 inline 32-bit root constants at b0 +
// ResourceDescriptorHeap[] / SamplerDescriptorHeap[].
// Samples live G-Buffer view-space depth and writes hardware min-mip demand
// into FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> for CTextureStreamerDX12.

cbuffer SamplerFeedbackRoot : register(b0)
{
    uint gPosSrvIdx;      // rt_Position SRV (view-space xyz, z = linear depth)
    uint gPairedSrvIdx;   // Streamed texture SRV
    uint gFeedbackUavIdx; // FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> UAV
    uint gSamplerIdx;     // Linear wrap sampler index
    uint gScreenW;
    uint gScreenH;
    uint gTexW;
    uint gTexH;
    uint gMipCount;
    uint gFrameIndex;
    uint gBatchOffset;
    uint gPad0;
    float gProjScale;     // tan(fov/2) proxy for texel-per-pixel mip estimation
    float gPad1;
    float gPad2;
    float gPad3;
};

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    // 16x16 coarse screen probe grid (256 samples per feedback texture per frame)
    if (dtid.x >= 16u || dtid.y >= 16u)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[gPosSrvIdx];
    Texture2D<float4> pairedTex = ResourceDescriptorHeap[gPairedSrvIdx];
    FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> fbMap = ResourceDescriptorHeap[gFeedbackUavIdx];
    SamplerState linSmp = SamplerDescriptorHeap[gSamplerIdx];

    // Jittered screen sample coordinate across the viewport
    uint jitterX = (gFrameIndex * 7u + gBatchOffset * 3u + dtid.y * 5u) & 15u;
    uint jitterY = (gFrameIndex * 11u + gBatchOffset * 5u + dtid.x * 7u) & 15u;
    uint2 px = uint2(
        ((dtid.x * 16u + jitterX) * gScreenW) / 256u,
        ((dtid.y * 16u + jitterY) * gScreenH) / 256u
    );
    px = min(px, uint2(gScreenW - 1u, gScreenH - 1u));

    float4 pos = posTex.Load(int3(px, 0));
    float z = pos.z;

    // Sky / empty G-Buffer pixels -> no high-res mip demand
    if (z <= 0.01f || z > 350.0f)
        return;

    // Estimate required mip level from distance, projection scale, and texture resolution
    float worldTexelFootprint = (z * max(gProjScale, 0.25f)) / max(float(gScreenH), 1.0f);
    float texDim = float(max(gTexW, gTexH));
    float desiredMip = log2(max(worldTexelFootprint * texDim * 0.35f, 1.0f));
    desiredMip = clamp(desiredMip, 0.0f, float(max(gMipCount, 1u) - 1u));

    float2 uv = (float2(dtid.xy) + 0.5f) / 16.0f;
    fbMap.WriteSamplerFeedbackLevel(pairedTex, linSmp, uv, desiredMip);
}
