#include "stdafx.h"
#include "dx12_state.h"
#include "dx12_device.h"
#include "dx12_pso_cache.h"

#include <cstring>

namespace xrDX12
{
	SPipelineStateDesc SPipelineStateDesc::Default()
	{
		SPipelineStateDesc s{};

		s.rasterizer.FillMode = D3D12_FILL_MODE_SOLID;
		s.rasterizer.CullMode = D3D12_CULL_MODE_BACK;
		s.rasterizer.FrontCounterClockwise = FALSE;
		s.rasterizer.DepthBias = 0;
		s.rasterizer.DepthBiasClamp = 0.0f;
		s.rasterizer.SlopeScaledDepthBias = 0.0f;
		s.rasterizer.DepthClipEnable = TRUE;
		s.rasterizer.MultisampleEnable = FALSE;
		s.rasterizer.AntialiasedLineEnable = FALSE;
		s.rasterizer.ForcedSampleCount = 0;
		s.rasterizer.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

		s.depthStencil.DepthEnable = TRUE;
		s.depthStencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
		s.depthStencil.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
		s.depthStencil.StencilEnable = FALSE;
		s.depthStencil.StencilReadMask = 0xFF;
		s.depthStencil.StencilWriteMask = 0xFF;
		s.depthStencil.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
		s.depthStencil.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
		s.depthStencil.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
		s.depthStencil.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		s.depthStencil.BackFace = s.depthStencil.FrontFace;

		s.blend.AlphaToCoverageEnable = FALSE;
		s.blend.IndependentBlendEnable = FALSE;
		for (int i = 0; i < 8; ++i)
		{
			s.blend.RenderTarget[i].BlendEnable = FALSE;
			s.blend.RenderTarget[i].LogicOpEnable = FALSE;
			s.blend.RenderTarget[i].SrcBlend = D3D12_BLEND_ONE;
			s.blend.RenderTarget[i].DestBlend = D3D12_BLEND_ZERO;
			s.blend.RenderTarget[i].BlendOp = D3D12_BLEND_OP_ADD;
			s.blend.RenderTarget[i].SrcBlendAlpha = D3D12_BLEND_ONE;
			s.blend.RenderTarget[i].DestBlendAlpha = D3D12_BLEND_ZERO;
			s.blend.RenderTarget[i].BlendOpAlpha = D3D12_BLEND_OP_ADD;
			s.blend.RenderTarget[i].LogicOp = D3D12_LOGIC_OP_NOOP;
			s.blend.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		}
		return s;
	}

	uint64_t SPipelineStateDesc::ComputeHash() const
	{
		uint64_t h1 = CDx12PsoCache::HashBytes(&rasterizer, sizeof(rasterizer));
		uint64_t h2 = CDx12PsoCache::HashBytes(&depthStencil, sizeof(depthStencil));
		uint64_t h3 = CDx12PsoCache::HashBytes(&blend, sizeof(blend));
		return h1 ^ (h2 * 0x9E3779B97F4A7C15ull) ^ (h3 * 0xBF58476D1CE4E5B9ull);
	}

	// =========================================================================
	// CDx12SamplerCache
	// =========================================================================

	CDx12SamplerCache& CDx12SamplerCache::Instance()
	{
		static CDx12SamplerCache s_instance;
		return s_instance;
	}

	void CDx12SamplerCache::Init()
	{
		Shutdown();

		// Pre-create hardware PCF shadow comparison sampler (smp_smap)
		D3D12_SAMPLER_DESC pcf{};
		pcf.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
		pcf.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		pcf.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		pcf.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		pcf.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
		pcf.MaxAnisotropy = 1;
		pcf.MinLOD = 0.0f;
		pcf.MaxLOD = D3D12_FLOAT32_MAX;
		m_smapPcfSampler = GetOrCreate(pcf);

		D3D12_SAMPLER_DESC smapPt{};
		smapPt.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
		smapPt.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		smapPt.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		smapPt.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		smapPt.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		smapPt.MaxAnisotropy = 1;
		smapPt.MinLOD = 0.0f;
		smapPt.MaxLOD = D3D12_FLOAT32_MAX;
		m_smapPointSampler = GetOrCreate(smapPt);
	}

	void CDx12SamplerCache::Shutdown()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_cache.clear();
		m_smapPcfSampler = {};
		m_smapPointSampler = {};
	}

	SDescriptorIndex CDx12SamplerCache::GetOrCreate(const D3D12_SAMPLER_DESC& desc)
	{
		const uint64_t hash = CDx12PsoCache::HashBytes(&desc, sizeof(desc));

		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_cache.find(hash);
		if (it != m_cache.end())
			return it->second;

		auto& dev = CDx12Device::Instance();
		if (!dev.IsCreated())
			return {};

		const SDescriptorIndex idx = dev.GetSamplerHeap().Allocate();
		if (!idx.IsValid())
			return {};

		dev.GetSamplerHeap().WriteSampler(dev.GetDevice(), idx.index, &desc);
		m_cache.emplace(hash, idx);
		return idx;
	}

	SDescriptorIndex CDx12SamplerCache::GetNamedSampler(const char* name)
	{
		if (!name || !name[0])
			return { kSamplerAnisoWrap };

		if (strstr(name, "smap"))
			return m_smapPcfSampler.IsValid() ? m_smapPcfSampler : SDescriptorIndex{ kSamplerLinearClamp };
		if (strstr(name, "nofilter") || strstr(name, "jitter") || strstr(name, "point"))
			return { strstr(name, "jitter") ? kSamplerPointWrap : kSamplerPointClamp };
		if (strstr(name, "rtlinear") || strstr(name, "material") || strstr(name, "clamp"))
			return { kSamplerLinearClamp };
		if (strstr(name, "linear"))
			return { kSamplerLinearWrap };

		// Default: 16x Anisotropic wrap (smp_base)
		return { kSamplerAnisoWrap };
	}
}
