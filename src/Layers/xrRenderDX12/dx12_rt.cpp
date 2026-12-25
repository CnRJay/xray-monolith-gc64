#include "stdafx.h"
#include "dx12_rt.h"
#include "dx12_device.h"
#include "dx12_backend.h"
#include "dx12_shader.h"
#include "dx12_pso_cache.h"
#include "dx12_state.h"

#include <algorithm>
#include <cstring>
#include <memory>

namespace xrDX12
{
	CDx12RenderTarget::~CDx12RenderTarget()
	{
		auto& dev = CDx12Device::Instance();
		Destroy(dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0);
	}

	uint32_t CDx12RenderTarget::Release()
	{
		const uint32_t remaining = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (remaining == 0)
		{
			auto& dev = CDx12Device::Instance();
			Destroy(dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0);
			xr_delete(this);
		}
		return remaining;
	}

	void CDx12RenderTarget::Destroy(uint64_t retireFenceValue)
	{
		auto& dev = CDx12Device::Instance();
		if (m_rtvSlot != kInvalidDescriptor)
		{
			dev.GetRtvHeap().FreeDeferred(m_rtvSlot, retireFenceValue);
			m_rtvSlot = kInvalidDescriptor;
		}
		if (m_dsvSlot != kInvalidDescriptor)
		{
			dev.GetDsvHeap().FreeDeferred(m_dsvSlot, retireFenceValue);
			m_dsvSlot = kInvalidDescriptor;
		}
		if (m_srvIndex.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_srvIndex, retireFenceValue);
			m_srvIndex = {};
		}
		if (m_stencilSrvIndex.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_stencilSrvIndex, retireFenceValue);
			m_stencilSrvIndex = {};
		}
		if (m_uavIndex.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_uavIndex, retireFenceValue);
			m_uavIndex = {};
		}
		for (uint32_t slot : m_mipRtvSlots)
		{
			if (slot != kInvalidDescriptor)
				dev.GetRtvHeap().FreeDeferred(slot, retireFenceValue);
		}
		m_mipRtvSlots.clear();
		for (auto& s : m_mipSrvs)
		{
			if (s.IsValid())
				dev.GetSrvUavHeap().FreeDeferred(s, retireFenceValue);
		}
		m_mipSrvs.clear();
		if (m_alloc.IsValid())
		{
			if (retireFenceValue > 0)
				CDx12Allocator::Instance().DeferRelease(m_alloc, retireFenceValue);
			else
				m_alloc.Reset();
		}

		m_width = 0;
		m_height = 0;
		m_mipLevels = 1;
		m_format = DXGI_FORMAT_UNKNOWN;
		m_srvFormat = DXGI_FORMAT_UNKNOWN;
		m_isDepth = false;
		m_state = EResourceState::Undefined;
	}

	bool CDx12RenderTarget::CreateColor(const char* name, uint32_t width, uint32_t height, DXGI_FORMAT format,
		bool allowUav, uint32_t mipLevels, const float clearColor[4])
	{
		if (width == 0 || height == 0 || format == DXGI_FORMAT_UNKNOWN)
			return false;

		auto& dev = CDx12Device::Instance();
		Destroy((m_alloc.IsValid() && dev.IsCreated()) ? dev.GetCurrentFrameFenceTarget() : 0);
		m_name = name ? name : "RT_Color";

		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = static_cast<UINT16>(std::max(mipLevels, 1u));
		desc.Format = format;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		if (allowUav)
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

		D3D12_CLEAR_VALUE cv{};
		cv.Format = format;
		const D3D12_CLEAR_VALUE* pClearVal = &cv;
		if (clearColor)
		{
			memcpy(cv.Color, clearColor, sizeof(cv.Color));
		}
		else if (m_name.find("generic1") != std::string::npos)
		{
			cv.Color[0] = 127.0f / 255.0f; cv.Color[1] = 127.0f / 255.0f; cv.Color[2] = 0.0f; cv.Color[3] = 127.0f / 255.0f;
		}
		else if (m_name.find("ssfx_sss") != std::string::npos || m_name.find("ssfx_ao") != std::string::npos ||
			m_name.find("ssao_temp") != std::string::npos)
		{
			cv.Color[0] = 1.0f; cv.Color[1] = 1.0f; cv.Color[2] = 1.0f; cv.Color[3] = 1.0f;
		}
		else if (m_name.find("LUM_pool") != std::string::npos)
		{
			cv.Color[0] = 1.5f; cv.Color[1] = 1.5f; cv.Color[2] = 1.5f; cv.Color[3] = 1.5f;
		}
		else if (m_name == "$user$ssfx" || m_name == "$user$ssfx_temp" ||
			m_name == "$user$ssfx_temp2" || m_name == "$user$ssfx_water")
		{
			cv.Color[0] = 0.0f; cv.Color[1] = 0.0f; cv.Color[2] = 0.0f; cv.Color[3] = 1.0f;
		}
		else
		{
			cv.Color[0] = 0.0f; cv.Color[1] = 0.0f; cv.Color[2] = 0.0f; cv.Color[3] = 0.0f;
		}

		wchar_t wname[128]{};
		MultiByteToWideChar(CP_UTF8, 0, m_name.c_str(), -1, wname, 128);

		// Create in COMMON so first Enhanced Barrier transition has zero legacy/enhanced interop conflicts (ID=1350)
		if (!CDx12Allocator::Instance().CreateResource(
			desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, pClearVal, m_alloc, wname))
		{
			return false;
		}

		m_rtvSlot = dev.GetRtvHeap().Allocate();
		if (m_rtvSlot == kInvalidDescriptor)
		{
			Msg("! [DX12] CDx12RenderTarget::CreateColor('%s') failed: RTV heap exhausted!", m_name.c_str());
			Destroy(0);
			return false;
		}
		D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtvDesc.Format = format;
		rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
		d3d->CreateRenderTargetView(m_alloc.resource, &rtvDesc, dev.GetRtvHeap().GetCpuHandle(m_rtvSlot));

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = format;
		srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srvDesc.Texture2D.MipLevels = desc.MipLevels;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_alloc.resource, &srvDesc);

		if (allowUav)
		{
			m_uavIndex = dev.GetSrvUavHeap().Allocate();
			D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.Format = format;
			uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
			dev.GetSrvUavHeap().WriteUav(d3d, m_uavIndex.index, m_alloc.resource, nullptr, &uavDesc);
		}

		// Per-mip RTVs & SRVs for hardware-format-agnostic GenerateMips()
		if (desc.MipLevels > 1)
		{
			m_mipRtvSlots.resize(desc.MipLevels, kInvalidDescriptor);
			m_mipSrvs.resize(desc.MipLevels);
			for (uint32_t m = 0; m < desc.MipLevels; ++m)
			{
				m_mipRtvSlots[m] = dev.GetRtvHeap().Allocate();
				if (m_mipRtvSlots[m] != kInvalidDescriptor)
				{
					D3D12_RENDER_TARGET_VIEW_DESC mrd{};
					mrd.Format = format;
					mrd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
					mrd.Texture2D.MipSlice = m;
					d3d->CreateRenderTargetView(m_alloc.resource, &mrd, dev.GetRtvHeap().GetCpuHandle(m_mipRtvSlots[m]));
				}
				m_mipSrvs[m] = dev.GetSrvUavHeap().Allocate();
				if (m_mipSrvs[m].IsValid())
				{
					D3D12_SHADER_RESOURCE_VIEW_DESC msd{};
					msd.Format = format;
					msd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
					msd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
					msd.Texture2D.MostDetailedMip = m;
					msd.Texture2D.MipLevels = 1;
					dev.GetSrvUavHeap().WriteSrv(d3d, m_mipSrvs[m].index, m_alloc.resource, &msd);
				}
			}
		}

		m_width = width;
		m_height = height;
		m_mipLevels = desc.MipLevels;
		m_format = format;
		m_srvFormat = format;
		m_isDepth = false;
		m_state = EResourceState::Undefined;
		return true;
	}

	bool CDx12RenderTarget::CreateColor3D(const char* name, uint32_t width, uint32_t height, uint32_t depth,
		DXGI_FORMAT format, const float clearColor[4])
	{
		if (width == 0 || height == 0 || depth == 0)
			return false;

		auto& dev = CDx12Device::Instance();
		Destroy((m_alloc.IsValid() && dev.IsCreated()) ? dev.GetCurrentFrameFenceTarget() : 0);
		m_name = name ? name : "RT_Color3D";

		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = static_cast<UINT16>(depth);
		desc.MipLevels = 1;
		desc.Format = format;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

		D3D12_CLEAR_VALUE cv{};
		cv.Format = format;
		if (clearColor)
		{
			memcpy(cv.Color, clearColor, sizeof(cv.Color));
		}
		else
		{
			cv.Color[0] = 0.0f; cv.Color[1] = 0.0f; cv.Color[2] = 0.0f; cv.Color[3] = 0.0f;
		}

		wchar_t wname[128]{};
		MultiByteToWideChar(CP_UTF8, 0, m_name.c_str(), -1, wname, 128);

		if (!CDx12Allocator::Instance().CreateResource(
			desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, &cv, m_alloc, wname))
		{
			return false;
		}

		m_rtvSlot = dev.GetRtvHeap().Allocate();
		if (m_rtvSlot == kInvalidDescriptor)
		{
			Msg("! [DX12] CDx12RenderTarget::CreateColor3D('%s') failed: RTV heap exhausted!", m_name.c_str());
			Destroy(0);
			return false;
		}
		D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtvDesc.Format = format;
		rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
		rtvDesc.Texture3D.MipSlice = 0;
		rtvDesc.Texture3D.FirstWSlice = 0;
		rtvDesc.Texture3D.WSize = depth;
		d3d->CreateRenderTargetView(m_alloc.resource, &rtvDesc, dev.GetRtvHeap().GetCpuHandle(m_rtvSlot));

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = format;
		srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
		srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srvDesc.Texture3D.MipLevels = 1;
		srvDesc.Texture3D.MostDetailedMip = 0;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_alloc.resource, &srvDesc);

		m_width = width;
		m_height = height;
		m_mipLevels = 1;
		m_format = format;
		m_srvFormat = format;
		m_isDepth = false;
		m_state = EResourceState::Undefined;
		return true;
	}

	bool CDx12RenderTarget::CreateDepthStencil(const char* name, uint32_t width, uint32_t height, DXGI_FORMAT dsvFormat,
		float clearDepth, uint8_t clearStencil)
	{
		if (width == 0 || height == 0)
			return false;

		auto& dev = CDx12Device::Instance();
		Destroy((m_alloc.IsValid() && dev.IsCreated()) ? dev.GetCurrentFrameFenceTarget() : 0);
		m_name = name ? name : "RT_Depth";

		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		DXGI_FORMAT resFormat = DXGI_FORMAT_R24G8_TYPELESS;
		DXGI_FORMAT depthSrvFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		DXGI_FORMAT stencilSrvFormat = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
		bool hasStencil = true;

		if (dsvFormat == DXGI_FORMAT_D32_FLOAT)
		{
			resFormat = DXGI_FORMAT_R32_TYPELESS;
			depthSrvFormat = DXGI_FORMAT_R32_FLOAT;
			stencilSrvFormat = DXGI_FORMAT_UNKNOWN;
			hasStencil = false;
		}
		else if (dsvFormat == DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
		{
			resFormat = DXGI_FORMAT_R32G8X24_TYPELESS;
			depthSrvFormat = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
			stencilSrvFormat = DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
		}
		else if (dsvFormat == DXGI_FORMAT_D16_UNORM)
		{
			resFormat = DXGI_FORMAT_R16_TYPELESS;
			depthSrvFormat = DXGI_FORMAT_R16_UNORM;
			stencilSrvFormat = DXGI_FORMAT_UNKNOWN;
			hasStencil = false;
		}
		else
		{
			dsvFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
		}

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = resFormat;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

		D3D12_CLEAR_VALUE cv{};
		cv.Format = dsvFormat;
		cv.DepthStencil.Depth = clearDepth;
		cv.DepthStencil.Stencil = clearStencil;

		wchar_t wname[128]{};
		MultiByteToWideChar(CP_UTF8, 0, m_name.c_str(), -1, wname, 128);

		// Create in COMMON so first Enhanced Barrier transition has zero legacy/enhanced interop conflicts (ID=1350)
		if (!CDx12Allocator::Instance().CreateResource(
			desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, &cv, m_alloc, wname))
		{
			return false;
		}

		m_dsvSlot = dev.GetDsvHeap().Allocate();
		if (m_dsvSlot == kInvalidDescriptor)
		{
			Msg("! [DX12] CDx12RenderTarget::CreateDepthStencil('%s') failed: DSV heap exhausted!", m_name.c_str());
			Destroy(0);
			return false;
		}
		D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
		dsvDesc.Format = dsvFormat;
		dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
		d3d->CreateDepthStencilView(m_alloc.resource, &dsvDesc, dev.GetDsvHeap().GetCpuHandle(m_dsvSlot));

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = depthSrvFormat;
		srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srvDesc.Texture2D.MipLevels = 1;
		srvDesc.Texture2D.PlaneSlice = 0;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_alloc.resource, &srvDesc);

		if (hasStencil && stencilSrvFormat != DXGI_FORMAT_UNKNOWN)
		{
			m_stencilSrvIndex = dev.GetSrvUavHeap().Allocate();
			D3D12_SHADER_RESOURCE_VIEW_DESC stSrv{};
			stSrv.Format = stencilSrvFormat;
			stSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			stSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			stSrv.Texture2D.MipLevels = 1;
			stSrv.Texture2D.PlaneSlice = 1;
			dev.GetSrvUavHeap().WriteSrv(d3d, m_stencilSrvIndex.index, m_alloc.resource, &stSrv);
		}

		m_width = width;
		m_height = height;
		m_mipLevels = 1;
		m_format = dsvFormat;
		m_srvFormat = depthSrvFormat;
		m_isDepth = true;
		m_state = EResourceState::Undefined;
		return true;
	}

	void CDx12RenderTarget::TransitionTo(ID3D12GraphicsCommandList* cmdList, EResourceState targetState)
	{
		if (!cmdList || !m_alloc.resource || m_state == targetState)
			return;
		// Already readable by every stage. Narrowing it would be a barrier on a texture async compute may be reading.
		if (m_state == EResourceState::ShaderResourceAll &&
			(targetState == EResourceState::ShaderResourcePS || targetState == EResourceState::ShaderResourceCS))
			return;
		CDx12Device::Instance().QueueTransition(cmdList, m_alloc.resource, m_state, targetState, m_isDepth);
		m_state = targetState;
	}

	void CDx12RenderTarget::AppendTransition(D3D12_RESOURCE_BARRIER* barriers, uint32_t& count, uint32_t maxBarriers, EResourceState targetState)
	{
		if (!barriers || !m_alloc.resource || m_state == targetState || count >= maxBarriers)
			return;
		D3D12_RESOURCE_BARRIER& b = barriers[count++];
		b = {};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
		b.Transition.pResource = m_alloc.resource;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = ToLegacyResourceState(m_state);
		b.Transition.StateAfter = ToLegacyResourceState(targetState);
		m_state = targetState;
	}

	void CDx12RenderTarget::ClearColor(ID3D12GraphicsCommandList* cmdList, const float rgba[4])
	{
		if (!cmdList || m_isDepth || m_rtvSlot == kInvalidDescriptor)
			return;
		TransitionTo(cmdList, EResourceState::RenderTarget);
		CDx12Device::Instance().FlushBarriers(cmdList);
		if (m_mipLevels > 1 && m_mipRtvSlots.size() == m_mipLevels)
		{
			auto& rtvHeap = CDx12Device::Instance().GetRtvHeap();
			for (uint32_t m = 0; m < m_mipLevels; ++m)
			{
				if (m_mipRtvSlots[m] != kInvalidDescriptor)
					cmdList->ClearRenderTargetView(rtvHeap.GetCpuHandle(m_mipRtvSlots[m]), rgba, 0, nullptr);
			}
		}
		else
		{
			cmdList->ClearRenderTargetView(GetRtvHandle(), rgba, 0, nullptr);
		}
	}

	void CDx12RenderTarget::ClearDepthStencil(ID3D12GraphicsCommandList* cmdList, D3D12_CLEAR_FLAGS flags, float depth, uint8_t stencil)
	{
		if (!cmdList || !m_isDepth || m_dsvSlot == kInvalidDescriptor)
			return;
		TransitionTo(cmdList, EResourceState::DepthWrite);
		CDx12Device::Instance().FlushBarriers(cmdList);
		cmdList->ClearDepthStencilView(GetDsvHandle(), flags, depth, stencil, 0, nullptr);
	}

	void CDx12RenderTarget::ClearDepthStencilRect(ID3D12GraphicsCommandList* cmdList, const D3D12_RECT& rect,
		D3D12_CLEAR_FLAGS flags, float depth, uint8_t stencil)
	{
		if (!cmdList || !m_isDepth || m_dsvSlot == kInvalidDescriptor)
			return;
		if (rect.left >= rect.right || rect.top >= rect.bottom)
			return;
		TransitionTo(cmdList, EResourceState::DepthWrite);
		CDx12Device::Instance().FlushBarriers(cmdList);
		cmdList->ClearDepthStencilView(GetDsvHandle(), flags, depth, stencil, 1, &rect);
	}

	void CDx12RenderTarget::CopyFrom(ID3D12GraphicsCommandList* cmdList, CDx12RenderTarget& src)
	{
		if (!cmdList || !m_alloc.resource || !src.m_alloc.resource)
			return;
		src.TransitionTo(cmdList, EResourceState::CopySrc);
		TransitionTo(cmdList, EResourceState::CopyDst);
		CDx12Device::Instance().FlushBarriers(cmdList);
		if (m_mipLevels == src.m_mipLevels && m_width == src.m_width && m_height == src.m_height && m_format == src.m_format)
		{
			cmdList->CopyResource(m_alloc.resource, src.m_alloc.resource);
		}
		else
		{
			// Subresource 0 -> 0 copy when copying a single-mip RT into a mipmapped target (e.g. svp_nearblur)
			D3D12_TEXTURE_COPY_LOCATION dstLoc{};
			dstLoc.pResource = m_alloc.resource;
			dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			dstLoc.SubresourceIndex = 0;

			D3D12_TEXTURE_COPY_LOCATION srcLoc{};
			srcLoc.pResource = src.m_alloc.resource;
			srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			srcLoc.SubresourceIndex = 0;

			cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		}
	}

	void CDx12RenderTarget::GenerateMips(ID3D12GraphicsCommandList* cmdList)
	{
		if (!cmdList || m_isDepth || !m_alloc.resource || m_mipLevels <= 1 ||
			m_mipRtvSlots.size() < m_mipLevels || m_mipSrvs.size() < m_mipLevels)
		{
			return;
		}

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || !dev.IsFrameActive())
			return;

		// Lazily compile minimal fullscreen-triangle bilinear downsample VS + PS once per process
		static std::unique_ptr<CDx12ShaderModule> s_mipVs;
		static std::unique_ptr<CDx12ShaderModule> s_mipPs;
		static bool s_mipInit = false;
		if (!s_mipInit)
		{
			s_mipInit = true;
			static const char kMipVs[] =
				"struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
				"VSOut main(uint id : SV_VertexID) {\n"
				"  VSOut o;\n"
				"  o.uv = float2((id << 1) & 2, id & 2);\n"
				"  o.pos = float4(o.uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);\n"
				"  return o;\n"
				"}\n";
			static const char kMipPs[] =
				"Texture2D s_src : register(t0);\n"
				"SamplerState smp : register(s0);\n"
				"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
				"  return s_src.SampleLevel(smp, uv, 0);\n"
				"}\n";
			auto vs = std::make_unique<CDx12ShaderModule>();
			auto ps = std::make_unique<CDx12ShaderModule>();
			if (vs->CompileFXC("dx12_genmips.vs", kMipVs, sizeof(kMipVs) - 1, "main", EShaderStage::Vertex) &&
				ps->CompileFXC("dx12_genmips.ps", kMipPs, sizeof(kMipPs) - 1, "main", EShaderStage::Pixel))
			{
				s_mipVs = std::move(vs);
				s_mipPs = std::move(ps);
			}
		}
		if (!s_mipVs || !s_mipPs)
			return;

		ID3D12RootSignature* rs = CDx12PsoCache::Instance().GetModCompatRootSig();
		if (!rs)
			return;

		SPipelineStateDesc st = SPipelineStateDesc::Default();
		st.rasterizer.CullMode = D3D12_CULL_MODE_NONE;
		st.rasterizer.DepthClipEnable = FALSE;
		st.depthStencil.DepthEnable = FALSE;
		st.depthStencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
		st.depthStencil.StencilEnable = FALSE;

		SGraphicsPsoKey key{};
		key.vsHash = s_mipVs->GetHash();
		key.psHash = s_mipPs->GetHash();
		key.renderStateHash = st.ComputeHash() ^ (uint64_t(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE) << 56) ^
			(uint64_t(1u) << 48) ^ (uint64_t(m_format) * 0x9E3779B97F4A7C15ull);
		key.rootSigKind = 0;

		D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = rs;
		psoDesc.VS = s_mipVs->GetBytecode();
		psoDesc.PS = s_mipPs->GetBytecode();
		psoDesc.BlendState = st.blend;
		psoDesc.SampleMask = UINT_MAX;
		psoDesc.RasterizerState = st.rasterizer;
		psoDesc.DepthStencilState = st.depthStencil;
		psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		psoDesc.NumRenderTargets = 1;
		psoDesc.RTVFormats[0] = m_format;
		psoDesc.DSVFormat = DXGI_FORMAT_UNKNOWN;
		psoDesc.SampleDesc.Count = 1;

		ID3D12PipelineState* pso = CDx12PsoCache::Instance().GetOrCreateGraphicsPso(key, psoDesc);
		if (!pso)
			return;

		const D3D12_RESOURCE_STATES prevState = ToLegacyResourceState(m_state);
		const D3D12_RESOURCE_STATES psSrvState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

		// Flush any previously queued barriers before per-subresource mip generation
		dev.FlushBarriers(cmdList);

		// Transition mip 0 -> PIXEL_SHADER_RESOURCE, and mips 1..N-1 -> RENDER_TARGET in one batch
		if (prevState != psSrvState)
			dev.QueueTransition(cmdList, m_alloc.resource, prevState, psSrvState, false, false, 0);
		if (prevState != D3D12_RESOURCE_STATE_RENDER_TARGET)
		{
			for (uint32_t m = 1; m < m_mipLevels; ++m)
				dev.QueueTransition(cmdList, m_alloc.resource, prevState, D3D12_RESOURCE_STATE_RENDER_TARGET, false, false, m);
		}
		dev.FlushBarriers(cmdList);

		auto& srvHeap = dev.GetSrvUavHeap();
		auto& smpHeap = dev.GetSamplerHeap();
		const uint32_t frameSlot = dev.GetFrameIndex();

		cmdList->SetGraphicsRootSignature(rs);
		cmdList->SetPipelineState(pso);
		cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		// Bind linear-clamp sampler at s0 via ModCompat PS sampler table (Root Param 13)
		// Allocate a 1-slot sampler handle directly from persistent kSamplerLinearClamp
		cmdList->SetGraphicsRootDescriptorTable(13, smpHeap.GetGpuHandle(kSamplerLinearClamp));

		for (uint32_t m = 1; m < m_mipLevels; ++m)
		{
			const uint32_t mw = std::max(m_width >> m, 1u);
			const uint32_t mh = std::max(m_height >> m, 1u);
			const D3D12_CPU_DESCRIPTOR_HANDLE rtv = dev.GetRtvHeap().GetCpuHandle(m_mipRtvSlots[m]);
			cmdList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

			D3D12_VIEWPORT vp{ 0.0f, 0.0f, float(mw), float(mh), 0.0f, 1.0f };
			D3D12_RECT sc{ 0, 0, static_cast<LONG>(mw), static_cast<LONG>(mh) };
			cmdList->RSSetViewports(1, &vp);
			cmdList->RSSetScissorRects(1, &sc);

			SDescriptorSlice srvSlice = srvHeap.AllocateFrameTable(frameSlot, 1);
			if (srvSlice.IsValid())
			{
				srvHeap.CopyPersistentTo(d3d, srvSlice.cpuStart, m_mipSrvs[m - 1].index);
				cmdList->SetGraphicsRootDescriptorTable(9, srvSlice.gpuStart);
				cmdList->DrawInstanced(3, 1, 0, 0);
			}

			dev.QueueTransition(cmdList, m_alloc.resource, D3D12_RESOURCE_STATE_RENDER_TARGET, psSrvState, false, false, m);
			dev.FlushBarriers(cmdList);
		}

		// All subresources 0..N-1 are now uniformly in PIXEL_SHADER_RESOURCE
		m_state = EResourceState::ShaderResourcePS;
		CDx12Backend::Instance().InvalidateBoundPipeline();
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CDx12RenderTarget::GetRtvHandle() const
	{
		return (m_rtvSlot != kInvalidDescriptor)
			? CDx12Device::Instance().GetRtvHeap().GetCpuHandle(m_rtvSlot)
			: D3D12_CPU_DESCRIPTOR_HANDLE{};
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CDx12RenderTarget::GetDsvHandle() const
	{
		return (m_dsvSlot != kInvalidDescriptor)
			? CDx12Device::Instance().GetDsvHeap().GetCpuHandle(m_dsvSlot)
			: D3D12_CPU_DESCRIPTOR_HANDLE{};
	}

	bool CDx12RenderTarget::ReadbackResourceToRGBA8(ID3D12Resource* srcRes, EResourceState srcCurrentState,
		uint32_t& outW, uint32_t& outH, std::vector<uint8_t>& outRGBA)
	{
		if (!srcRes)
			return false;

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC desc = srcRes->GetDesc();
		outW = static_cast<uint32_t>(desc.Width);
		outH = desc.Height;
		if (outW == 0 || outH == 0)
			return false;

		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSize = 0;
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

		D3D12_RESOURCE_DESC rbDesc{};
		rbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rbDesc.Width = totalBytes;
		rbDesc.Height = 1;
		rbDesc.DepthOrArraySize = 1;
		rbDesc.MipLevels = 1;
		rbDesc.Format = DXGI_FORMAT_UNKNOWN;
		rbDesc.SampleDesc.Count = 1;
		rbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		SGpuAllocation readback;
		if (!CDx12Allocator::Instance().CreateResource(
			rbDesc, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, readback, L"xrDX12_Readback"))
		{
			return false;
		}

		dev.FlushAllQueues();
		ID3D12GraphicsCommandList* cmd = dev.BeginImmediateCommands(EQueueType::Direct);
		dev.TransitionTexture(cmd, srcRes, srcCurrentState, EResourceState::CopySrc);

		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = readback.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		dstLoc.PlacedFootprint = fp;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = srcRes;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		srcLoc.SubresourceIndex = 0;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		dev.TransitionTexture(cmd, srcRes, EResourceState::CopySrc, srcCurrentState);
		dev.EndImmediateCommands(EQueueType::Direct, true);

		D3D12_RANGE range{ 0, static_cast<SIZE_T>(totalBytes) };
		void* mapped = nullptr;
		if (FAILED(readback.resource->Map(0, &range, &mapped)) || !mapped)
		{
			readback.Reset();
			return false;
		}

		outRGBA.resize(size_t(outW) * outH * 4);
		const uint8_t* srcBase = static_cast<const uint8_t*>(mapped) + fp.Offset;
		const bool isBGRA = (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
			desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM);
		const bool isFP16 = (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
		const bool isR10G10B10A2 = (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);

		auto halfToFloat = [](uint16_t h) -> float
		{
			const uint32_t s = (h & 0x8000u) << 16;
			uint32_t e = (h & 0x7C00u) >> 10;
			uint32_t m = (h & 0x03FFu);
			uint32_t f = 0;
			if (e == 0)
			{
				if (m == 0) f = s;
				else { while ((m & 0x0400u) == 0) { m <<= 1; e--; } m &= 0x03FFu; f = s | ((e + 112 + 1) << 23) | (m << 13); }
			}
			else if (e == 31) f = s | 0x7F800000u | (m << 13);
			else f = s | ((e + 112) << 23) | (m << 13);
			float out = 0.0f;
			memcpy(&out, &f, sizeof(out));
			return out;
		};

		for (uint32_t y = 0; y < outH; ++y)
		{
			const uint8_t* sRow = srcBase + size_t(y) * fp.Footprint.RowPitch;
			uint8_t* dRow = outRGBA.data() + size_t(y) * outW * 4;
			if (isFP16)
			{
				const uint16_t* hRow = reinterpret_cast<const uint16_t*>(sRow);
				for (uint32_t x = 0; x < outW; ++x)
				{
					auto toU8 = [&](uint16_t h) -> uint8_t
					{
						float v = halfToFloat(h);
						if (!(v > 0.0f)) v = 0.0f;
						if (v > 1.0f) v = 1.0f;
						return static_cast<uint8_t>(v * 255.0f + 0.5f);
					};
					dRow[x * 4 + 0] = toU8(hRow[x * 4 + 0]);
					dRow[x * 4 + 1] = toU8(hRow[x * 4 + 1]);
					dRow[x * 4 + 2] = toU8(hRow[x * 4 + 2]);
					dRow[x * 4 + 3] = 255;
				}
			}
			else if (isR10G10B10A2)
			{
				const uint32_t* pRow = reinterpret_cast<const uint32_t*>(sRow);
				for (uint32_t x = 0; x < outW; ++x)
				{
					const uint32_t pk = pRow[x];
					dRow[x * 4 + 0] = static_cast<uint8_t>(((pk >>  0u) & 0x3FFu) * 255u / 1023u);
					dRow[x * 4 + 1] = static_cast<uint8_t>(((pk >> 10u) & 0x3FFu) * 255u / 1023u);
					dRow[x * 4 + 2] = static_cast<uint8_t>(((pk >> 20u) & 0x3FFu) * 255u / 1023u);
					dRow[x * 4 + 3] = 255;
				}
			}
			else if (!isBGRA)
			{
				memcpy(dRow, sRow, size_t(outW) * 4);
			}
			else
			{
				for (uint32_t x = 0; x < outW; ++x)
				{
					dRow[x * 4 + 0] = sRow[x * 4 + 2];
					dRow[x * 4 + 1] = sRow[x * 4 + 1];
					dRow[x * 4 + 2] = sRow[x * 4 + 0];
					dRow[x * 4 + 3] = 255;
				}
			}
		}

		D3D12_RANGE emptyWrite{ 0, 0 };
		readback.resource->Unmap(0, &emptyWrite);
		readback.Reset();
		return true;
	}

	bool CDx12RenderTarget::ReadbackResourceToFloatRGBA(ID3D12Resource* srcRes, EResourceState srcCurrentState,
		uint32_t& outW, uint32_t& outH, std::vector<float>& outRGBA)
	{
		if (!srcRes)
			return false;

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC desc = srcRes->GetDesc();
		outW = static_cast<uint32_t>(desc.Width);
		outH = desc.Height;
		if (outW == 0 || outH == 0)
			return false;

		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSize = 0;
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

		D3D12_RESOURCE_DESC rbDesc{};
		rbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rbDesc.Width = totalBytes;
		rbDesc.Height = 1;
		rbDesc.DepthOrArraySize = 1;
		rbDesc.MipLevels = 1;
		rbDesc.Format = DXGI_FORMAT_UNKNOWN;
		rbDesc.SampleDesc.Count = 1;
		rbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		SGpuAllocation readback;
		if (!CDx12Allocator::Instance().CreateResource(
			rbDesc, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, readback, L"xrDX12_ReadbackF32"))
		{
			return false;
		}

		dev.FlushAllQueues();
		ID3D12GraphicsCommandList* cmd = dev.BeginImmediateCommands(EQueueType::Direct);
		dev.TransitionTexture(cmd, srcRes, srcCurrentState, EResourceState::CopySrc);

		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = readback.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		dstLoc.PlacedFootprint = fp;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = srcRes;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		srcLoc.SubresourceIndex = 0;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		dev.TransitionTexture(cmd, srcRes, EResourceState::CopySrc, srcCurrentState);
		dev.EndImmediateCommands(EQueueType::Direct, true);

		D3D12_RANGE range{ 0, static_cast<SIZE_T>(totalBytes) };
		void* mapped = nullptr;
		if (FAILED(readback.resource->Map(0, &range, &mapped)) || !mapped)
		{
			readback.Reset();
			return false;
		}

		outRGBA.resize(size_t(outW) * outH * 4u);
		const uint8_t* srcBase = static_cast<const uint8_t*>(mapped) + fp.Offset;
		const bool isBGRA = (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
			desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM);
		const bool isFP16 = (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
		const bool isR10G10B10A2 = (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
		const bool isR32F = (desc.Format == DXGI_FORMAT_R32_FLOAT || desc.Format == DXGI_FORMAT_R32_TYPELESS);
		const bool isD24S8 = (desc.Format == DXGI_FORMAT_R24G8_TYPELESS || desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT);

		auto halfToFloat = [](uint16_t h) -> float
		{
			const uint32_t s = (h & 0x8000u) << 16;
			uint32_t e = (h & 0x7C00u) >> 10;
			uint32_t m = (h & 0x03FFu);
			uint32_t f = 0;
			if (e == 0)
			{
				if (m == 0) f = s;
				else { while ((m & 0x0400u) == 0) { m <<= 1; e--; } m &= 0x03FFu; f = s | ((e + 112 + 1) << 23) | (m << 13); }
			}
			else if (e == 31) f = s | 0x7F800000u | (m << 13);
			else f = s | ((e + 112) << 23) | (m << 13);
			float out = 0.0f;
			memcpy(&out, &f, sizeof(out));
			return out;
		};

		for (uint32_t y = 0; y < outH; ++y)
		{
			const uint8_t* sRow = srcBase + size_t(y) * fp.Footprint.RowPitch;
			float* dRow = outRGBA.data() + size_t(y) * outW * 4u;
			if (isFP16)
			{
				const uint16_t* hRow = reinterpret_cast<const uint16_t*>(sRow);
				for (uint32_t x = 0; x < outW; ++x)
				{
					dRow[x * 4 + 0] = halfToFloat(hRow[x * 4 + 0]);
					dRow[x * 4 + 1] = halfToFloat(hRow[x * 4 + 1]);
					dRow[x * 4 + 2] = halfToFloat(hRow[x * 4 + 2]);
					dRow[x * 4 + 3] = halfToFloat(hRow[x * 4 + 3]);
				}
			}
			else if (isR32F)
			{
				const float* fRow = reinterpret_cast<const float*>(sRow);
				for (uint32_t x = 0; x < outW; ++x)
				{
					const float v = fRow[x];
					dRow[x * 4 + 0] = v;
					dRow[x * 4 + 1] = v;
					dRow[x * 4 + 2] = v;
					dRow[x * 4 + 3] = 1.0f;
				}
			}
			else if (isD24S8)
			{
				const uint32_t* uRow = reinterpret_cast<const uint32_t*>(sRow);
				for (uint32_t x = 0; x < outW; ++x)
				{
					const float d = float(uRow[x] & 0x00FFFFFFu) * (1.0f / 16777215.0f);
					dRow[x * 4 + 0] = d;
					dRow[x * 4 + 1] = d;
					dRow[x * 4 + 2] = d;
					dRow[x * 4 + 3] = 1.0f;
				}
			}
			else if (isBGRA)
			{
				for (uint32_t x = 0; x < outW; ++x)
				{
					dRow[x * 4 + 0] = sRow[x * 4 + 2] * (1.0f / 255.0f);
					dRow[x * 4 + 1] = sRow[x * 4 + 1] * (1.0f / 255.0f);
					dRow[x * 4 + 2] = sRow[x * 4 + 0] * (1.0f / 255.0f);
					dRow[x * 4 + 3] = sRow[x * 4 + 3] * (1.0f / 255.0f);
				}
			}
			else
			{
				for (uint32_t x = 0; x < outW; ++x)
				{
					dRow[x * 4 + 0] = sRow[x * 4 + 0] * (1.0f / 255.0f);
					dRow[x * 4 + 1] = sRow[x * 4 + 1] * (1.0f / 255.0f);
					dRow[x * 4 + 2] = sRow[x * 4 + 2] * (1.0f / 255.0f);
					dRow[x * 4 + 3] = sRow[x * 4 + 3] * (1.0f / 255.0f);
				}
			}
		}

		D3D12_RANGE emptyWrite{ 0, 0 };
		readback.resource->Unmap(0, &emptyWrite);
		readback.Reset();
		return true;
	}
}
