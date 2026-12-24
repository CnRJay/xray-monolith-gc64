#include "stdafx.h"
#include "dx12_state.h"
#include "dx12_backend.h"
#include "dx12_device.h"
#include "dx12_pso_cache.h"
#include "../xrRender/xrRender_console.h"

#include <algorithm>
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
		// Runs on every material change, so it hashes 32-bit words, not bytes
		auto hashWords = [](const void* data, size_t size)
		{
			const uint32_t* p = static_cast<const uint32_t*>(data);
			uint64_t h = 14695981039346656037ull;
			for (size_t i = 0; i < size / sizeof(uint32_t); ++i)
				h = (h ^ p[i]) * 1099511628211ull;
			return h;
		};
		// Without independent blend, D3D12 only reads render target 0
		const size_t blendSize = offsetof(D3D12_BLEND_DESC, RenderTarget) +
			(blend.IndependentBlendEnable ? 8 : 1) * sizeof(D3D12_RENDER_TARGET_BLEND_DESC);
		uint64_t h1 = hashWords(&rasterizer, sizeof(rasterizer));
		uint64_t h2 = hashWords(&depthStencil, sizeof(depthStencil));
		uint64_t h3 = hashWords(&blend, blendSize);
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

		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_maxAnisotropy = std::clamp<uint32_t>(static_cast<uint32_t>(ps_r__tf_Anisotropic), 1u, 16u);
			m_mipLodBias = ps_r__tf_Mipbias;
			RewriteAllSamplersLocked(false);
		}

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
		m_mipLodBias = 0.0f;
		m_maxAnisotropy = 16;
	}

	namespace
	{
		static bool IsSamplerAnisotropic(const D3D12_SAMPLER_DESC& d)
		{
			return (d.Filter == D3D12_FILTER_ANISOTROPIC || d.Filter == D3D12_FILTER_COMPARISON_ANISOTROPIC);
		}

		static bool IsSamplerEligibleForMipBias(const D3D12_SAMPLER_DESC& d)
		{
			if (d.MaxLOD <= 0.0f)
				return false;
			if (d.AddressU != D3D12_TEXTURE_ADDRESS_MODE_WRAP || d.AddressV != D3D12_TEXTURE_ADDRESS_MODE_WRAP)
				return false;
			return (d.Filter == D3D12_FILTER_ANISOTROPIC || d.Filter == D3D12_FILTER_MIN_MAG_MIP_LINEAR);
		}
	}

	SDescriptorIndex CDx12SamplerCache::GetOrCreate(const D3D12_SAMPLER_DESC& desc)
	{
		const uint64_t hash = CDx12PsoCache::HashBytes(&desc, sizeof(desc));

		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_cache.find(hash);
		if (it != m_cache.end())
			return it->second.index;

		auto& dev = CDx12Device::Instance();
		if (!dev.IsCreated())
			return {};

		const SDescriptorIndex idx = dev.GetSamplerHeap().Allocate();
		if (!idx.IsValid())
			return {};

		D3D12_SAMPLER_DESC effective = desc;
		if (IsSamplerAnisotropic(effective))
			effective.MaxAnisotropy = m_maxAnisotropy;
		if (IsSamplerEligibleForMipBias(effective))
			effective.MipLODBias += m_mipLodBias;

		dev.GetSamplerHeap().WriteSampler(dev.GetDevice(), idx.index, &effective);
		m_cache.emplace(hash, SCachedSampler{ idx, desc });
		return idx;
	}

	void CDx12SamplerCache::RewriteAllSamplersLocked(bool flushQueues)
	{
		auto& dev = CDx12Device::Instance();
		if (!dev.IsCreated() || !dev.GetDevice())
			return;

		if (flushQueues)
			dev.FlushAllQueues();

		ID3D12Device* d3d = dev.GetDevice();
		auto& heap = dev.GetSamplerHeap();

		for (auto& kv : m_cache)
		{
			D3D12_SAMPLER_DESC d = kv.second.baseDesc;
			const bool aniso = IsSamplerAnisotropic(d);
			const bool mipBias = IsSamplerEligibleForMipBias(d);
			if (aniso || mipBias)
			{
				if (aniso)
					d.MaxAnisotropy = m_maxAnisotropy;
				if (mipBias)
					d.MipLODBias += m_mipLodBias;
				heap.WriteSampler(d3d, kv.second.index.index, &d);
			}
		}

		// Update default persistent linear/aniso samplers (kSamplerLinearWrap / kSamplerAnisoWrap / kSamplerAnisoClamp)
		D3D12_SAMPLER_DESC linWrap{};
		linWrap.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		linWrap.AddressU = linWrap.AddressV = linWrap.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		linWrap.MipLODBias = m_mipLodBias;
		linWrap.MaxAnisotropy = 1;
		linWrap.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		linWrap.MaxLOD = D3D12_FLOAT32_MAX;
		heap.WriteSampler(d3d, kSamplerLinearWrap, &linWrap);

		D3D12_SAMPLER_DESC anisoWrap = linWrap;
		anisoWrap.Filter = D3D12_FILTER_ANISOTROPIC;
		anisoWrap.MaxAnisotropy = m_maxAnisotropy;
		heap.WriteSampler(d3d, kSamplerAnisoWrap, &anisoWrap);

		D3D12_SAMPLER_DESC anisoClamp{};
		anisoClamp.Filter = D3D12_FILTER_ANISOTROPIC;
		anisoClamp.AddressU = anisoClamp.AddressV = anisoClamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		anisoClamp.MipLODBias = 0.0f;
		anisoClamp.MaxAnisotropy = m_maxAnisotropy;
		anisoClamp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		anisoClamp.MaxLOD = D3D12_FLOAT32_MAX;
		heap.WriteSampler(d3d, kSamplerAnisoClamp, &anisoClamp);

		// Propagate updated descriptors into all cached persistent 16-slot sampler tables
		CDx12Backend::Instance().RefreshSamplerTables();
	}

	void CDx12SamplerCache::SetMipLODBias(float bias)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (fabsf(bias - m_mipLodBias) < 1e-4f)
			return;
		m_mipLodBias = bias;
		RewriteAllSamplersLocked(true);
	}

	void CDx12SamplerCache::SetMaxAnisotropy(uint32_t maxAniso)
	{
		const uint32_t clamped = std::clamp<uint32_t>(maxAniso, 1u, 16u);
		std::lock_guard<std::mutex> lock(m_mutex);
		if (clamped == m_maxAnisotropy)
			return;
		m_maxAnisotropy = clamped;
		RewriteAllSamplersLocked(true);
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
