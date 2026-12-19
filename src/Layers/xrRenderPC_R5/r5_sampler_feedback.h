#pragma once

#if defined(USE_DX12)

#include "../xrRenderDX12/dx12_rhi_types.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_rt.h"
#include "../xrRenderDX12/dx12_texture.h"

#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

class CTexture;

// ============================================================================
// Native DX12 Hardware Sampler Feedback Manager (CSamplerFeedbackManagerDX12)
// ============================================================================
// Creates DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE feedback maps paired with
// active streamed textures (ID3D12Device8::CreateSamplerFeedbackUnorderedAccessView),
// writes hardware min-mip demand via SM 6.6 FeedbackTexture2D, resolves via
// D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK into a compact R8_UINT 3-frame
// readback ring, and feeds GPU min-mip demand into CTextureStreamerDX12.

class CSamplerFeedbackManagerDX12
{
public:
	static CSamplerFeedbackManagerDX12& Instance();

	void UpdateAndDispatch(
		xrDX12::CDx12RenderTarget* posRt,
		u32 screenW,
		u32 screenH,
		float fovRad,
		u32 curFrame,
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	void OnLevelUnload();
	void Destroy();

	bool IsActive() const { return m_ready; }
	void GetTelemetry(bool& outReady, u32& outTrackedPairs, u32& outResolves, u32& outFeedbackUpdates) const;

private:
	CSamplerFeedbackManagerDX12() = default;
	~CSamplerFeedbackManagerDX12() { Destroy(); }

	struct SFeedbackPair
	{
		CTexture*                               tex = nullptr;
		std::shared_ptr<xrDX12::CDx12Texture>   pairedTex;
		ID3D12Resource*                         pairedRes = nullptr;
		Microsoft::WRL::ComPtr<ID3D12Resource>  feedbackMap;
		Microsoft::WRL::ComPtr<ID3D12Resource>  decodedMap;
		xrDX12::SDescriptorIndex                feedbackUav{};
		u32                                     texW = 0;
		u32                                     texH = 0;
		u32                                     mipCount = 1;
		u32                                     regionSize = 64;
		u32                                     decW = 1;
		u32                                     decH = 1;
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT      decodedFootprint{};
		u32                                     decodedCopyBytes = 0;
		D3D12_RESOURCE_STATES                   fbState = D3D12_RESOURCE_STATE_COMMON;
		D3D12_RESOURCE_STATES                   decState = D3D12_RESOURCE_STATE_COMMON;
	};

	struct SReadbackSlot
	{
		CTexture*                               tex = nullptr;
		u32                                     decW = 0;
		u32                                     decH = 0;
		u32                                     rowPitch = 0;
		u32                                     rbOffset = 0;
		u32                                     mipCount = 1;
		bool                                    valid = false;
	};

	static constexpr u32 kMaxPairs = 32;
	static constexpr u32 kBatchPerFrame = 4;
	static constexpr u32 kReadbackBytesPerSlot = 64u * 256u; // up to 64 rows x 256B row pitch = 16 KB
	static constexpr u32 kReadbackBytesPerFrame = kBatchPerFrame * kReadbackBytesPerSlot;

	struct SRetiredResource
	{
		Microsoft::WRL::ComPtr<ID3D12Resource> res;
		uint64_t                               retireFence = 0;
	};

	bool EnsureInit();
	ID3D12Resource* GetOrCreateClearTexture(u32 w, u32 h, ID3D12GraphicsCommandList* targetCmd);
	bool CreateFeedbackPair(CTexture* tex, const std::shared_ptr<xrDX12::CDx12Texture>& gpuTex, SFeedbackPair& outPair);
	void DestroyPair(SFeedbackPair& pair);
	void ReclaimRetiredResources(uint64_t safeFence);
	void HarvestFrameReadback(u32 frameSlot, u32 curFrame);

	bool m_attempted = false;
	bool m_ready = false;
	u32  m_rrCursor = 0;
	u32  m_totalResolves = 0;
	u32  m_totalUpdates = 0;

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csFeedback;
	ID3D12PipelineState*                       m_psoFeedback = nullptr;

	std::vector<SFeedbackPair>                 m_pairs;
	std::vector<SRetiredResource>              m_retiredResources;
	std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D12Resource>> m_clearTextures; // (w<<32)|h -> 0xFF R8_UINT

	Microsoft::WRL::ComPtr<ID3D12Resource>     m_readbackRing;
	const uint8_t*                             m_readbackMapped = nullptr;
	SReadbackSlot                              m_pendingReadbacks[xrDX12::kMaxFramesInFlight][kBatchPerFrame]{};
};

#endif // USE_DX12
