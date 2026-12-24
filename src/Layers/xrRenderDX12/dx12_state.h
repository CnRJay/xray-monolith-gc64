#pragma once

// ============================================================================
// xrRenderDX12 — Pipeline State Descriptions & Deduplicated Sampler Cache
// ============================================================================

#include "dx12_rhi_types.h"

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace xrDX12
{
	struct SPipelineStateDesc
	{
		D3D12_RASTERIZER_DESC    rasterizer{};
		D3D12_DEPTH_STENCIL_DESC depthStencil{};
		D3D12_BLEND_DESC         blend{};
		uint32_t                 stencilRef = 0;

		static SPipelineStateDesc Default();
		uint64_t ComputeHash() const;
	};

	class CDx12SamplerCache
	{
	public:
		static CDx12SamplerCache& Instance();

		void Init();
		void Shutdown();

		// Returns a persistent descriptor index in CDx12Device::GetSamplerHeap()
		SDescriptorIndex GetOrCreate(const D3D12_SAMPLER_DESC& desc);

		// Standard X-Ray named sampler lookup (smp_base, smp_rtlinear, smp_nofilter, smp_smap, smp_jitter, etc.)
		SDescriptorIndex GetNamedSampler(const char* name);

		// Dynamic negative mip-LOD bias for DLSS/FSR upscaling (rewrites cached wrap/aniso samplers)
		void SetMipLODBias(float bias);
		float GetMipLODBias() const { return m_mipLodBias; }

		// Dynamic anisotropic filtering level (r__tf_aniso 1..16; rewrites cached & default aniso samplers)
		void SetMaxAnisotropy(uint32_t maxAniso);
		uint32_t GetMaxAnisotropy() const { return m_maxAnisotropy; }

	private:
		CDx12SamplerCache() = default;
		void RewriteAllSamplersLocked(bool flushQueues);

		struct SCachedSampler
		{
			SDescriptorIndex   index;
			D3D12_SAMPLER_DESC baseDesc{};
		};

		std::mutex                                    m_mutex;
		std::unordered_map<uint64_t, SCachedSampler>  m_cache;
		SDescriptorIndex                              m_smapPcfSampler;
		SDescriptorIndex                              m_smapPointSampler;
		float                                         m_mipLodBias = 0.0f;
		uint32_t                                      m_maxAnisotropy = 16;
	};
}
