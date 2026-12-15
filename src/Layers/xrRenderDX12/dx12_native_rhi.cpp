#include "stdafx.h"
#include "dx12_native_rhi.h"
#include "dx12_device.h"
#include "dx12_backend.h"
#include "dx12_pso_cache.h"
#include "dx12_state.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace xrDX12
{
	namespace
	{
		static DXGI_FORMAT TypelessForDepth(DXGI_FORMAT fmt, DXGI_FORMAT& outDsv, DXGI_FORMAT& outSrv)
		{
			switch (fmt)
			{
			case DXGI_FORMAT_D32_FLOAT:
			case DXGI_FORMAT_R32_TYPELESS:
				outDsv = DXGI_FORMAT_D32_FLOAT;
				outSrv = DXGI_FORMAT_R32_FLOAT;
				return DXGI_FORMAT_R32_TYPELESS;
			case DXGI_FORMAT_D24_UNORM_S8_UINT:
			case DXGI_FORMAT_R24G8_TYPELESS:
			default:
				outDsv = DXGI_FORMAT_D24_UNORM_S8_UINT;
				outSrv = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
				return DXGI_FORMAT_R24G8_TYPELESS;
			}
		}

		static uint64_t HashNativeShader(const char* relPath, EShaderStage stage,
			const void* src, size_t srcLen, const SShaderMacroDef* macros, uint32_t macroCount,
			const char* entryPoint = "main")
		{
			uint64_t h = 14695981039346656037ull;
			auto mixStr = [&](const char* s)
			{
				if (!s) return;
				while (*s) { h ^= static_cast<uint8_t>(*s++); h *= 1099511628211ull; }
				h ^= 0xFFu; h *= 1099511628211ull;
			};
			mixStr("DX12_NATIVE_V2");
			mixStr(relPath);
			if (entryPoint && strcmp(entryPoint, "main") != 0)
				mixStr(entryPoint);
			h ^= static_cast<uint64_t>(stage) * 0x9E3779B97F4A7C15ull;
			if (src && srcLen > 0)
				h ^= HashShaderSourceWithIncludes(src, srcLen, "r3\\") * 0xBF58476D1CE4E5B9ull;
			for (uint32_t i = 0; i < macroCount; ++i)
			{
				if (macros && macros[i].name)
				{
					mixStr(macros[i].name);
					mixStr(macros[i].value ? macros[i].value : "1");
				}
			}
			return h;
		}
	} // namespace

	// ========================================================================
	// CDx12NativeTexture2D
	// ========================================================================
	bool CDx12NativeTexture2D::Create(const char* name, uint32_t width, uint32_t height, DXGI_FORMAT format,
		uint32_t mipLevels, bool allowUav, bool allowRtv, bool isDepth)
	{
		Destroy();

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || width == 0 || height == 0)
			return false;

		m_width = width;
		m_height = height;
		m_mipLevels = std::max(mipLevels, 1u);
		m_isDepth = isDepth;

		DXGI_FORMAT resFmt = format;
		DXGI_FORMAT dsvFmt = DXGI_FORMAT_UNKNOWN;
		m_format = format;
		m_srvFormat = format;
		if (isDepth)
		{
			resFmt = TypelessForDepth(format, dsvFmt, m_srvFormat);
			m_format = dsvFmt;
			allowUav = false;
			allowRtv = false;
		}

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = static_cast<UINT16>(m_mipLevels);
		desc.Format = resFmt;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		desc.Flags = D3D12_RESOURCE_FLAG_NONE;
		if (allowUav) desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		if (allowRtv) desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		if (isDepth)  desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

		D3D12_CLEAR_VALUE clearVal{};
		const D3D12_CLEAR_VALUE* pClear = nullptr;
		if (isDepth)
		{
			clearVal.Format = dsvFmt;
			clearVal.DepthStencil.Depth = 1.0f;
			clearVal.DepthStencil.Stencil = 0;
			pClear = &clearVal;
		}
		else if (allowRtv)
		{
			clearVal.Format = format;
			pClear = &clearVal;
		}

		m_state = isDepth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_COMMON;
		wchar_t wname[128]{};
		if (name)
			MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 127);

		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, m_state, pClear, m_alloc, wname))
			return false;

		auto& srvHeap = dev.GetSrvUavHeap();

		// Full-chain SRV
		m_srv = srvHeap.Allocate();
		if (m_srv.IsValid())
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = m_srvFormat;
			sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			sd.Texture2D.MostDetailedMip = 0;
			sd.Texture2D.MipLevels = m_mipLevels;
			srvHeap.WriteSrv(d3d, m_srv.index, m_alloc.resource, &sd);
		}

		// Per-mip SRVs (only when multi-mip)
		if (m_mipLevels > 1)
		{
			m_mipSrvs.resize(m_mipLevels);
			for (uint32_t m = 0; m < m_mipLevels; ++m)
			{
				m_mipSrvs[m] = srvHeap.Allocate();
				if (m_mipSrvs[m].IsValid())
				{
					D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
					sd.Format = m_srvFormat;
					sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
					sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
					sd.Texture2D.MostDetailedMip = m;
					sd.Texture2D.MipLevels = 1;
					srvHeap.WriteSrv(d3d, m_mipSrvs[m].index, m_alloc.resource, &sd);
				}
			}
		}

		// Per-mip UAVs
		if (allowUav)
		{
			m_mipUavs.resize(m_mipLevels);
			for (uint32_t m = 0; m < m_mipLevels; ++m)
			{
				m_mipUavs[m] = srvHeap.Allocate();
				if (m_mipUavs[m].IsValid())
				{
					D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
					ud.Format = format;
					ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
					ud.Texture2D.MipSlice = m;
					srvHeap.WriteUav(d3d, m_mipUavs[m].index, m_alloc.resource, nullptr, &ud);
				}
			}
		}

		// Per-mip RTVs
		if (allowRtv)
		{
			auto& rtvHeap = dev.GetRtvHeap();
			m_rtvSlots.resize(m_mipLevels, kInvalidDescriptor);
			for (uint32_t m = 0; m < m_mipLevels; ++m)
			{
				m_rtvSlots[m] = rtvHeap.Allocate();
				if (m_rtvSlots[m] != kInvalidDescriptor)
				{
					D3D12_RENDER_TARGET_VIEW_DESC rd{};
					rd.Format = format;
					rd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
					rd.Texture2D.MipSlice = m;
					d3d->CreateRenderTargetView(m_alloc.resource, &rd, rtvHeap.GetCpuHandle(m_rtvSlots[m]));
				}
			}
		}

		// DSV
		if (isDepth)
		{
			auto& dsvHeap = dev.GetDsvHeap();
			m_dsvSlot = dsvHeap.Allocate();
			if (m_dsvSlot != kInvalidDescriptor)
			{
				D3D12_DEPTH_STENCIL_VIEW_DESC dd{};
				dd.Format = dsvFmt;
				dd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
				d3d->CreateDepthStencilView(m_alloc.resource, &dd, dsvHeap.GetCpuHandle(m_dsvSlot));
			}
		}

		return true;
	}

	void CDx12NativeTexture2D::Destroy()
	{
		auto& dev = CDx12Device::Instance();
		const uint64_t retireFence = dev.GetCurrentFrameFenceTarget();
		auto& srvHeap = dev.GetSrvUavHeap();

		if (m_srv.IsValid()) { srvHeap.FreeDeferred(m_srv, retireFence); m_srv = {}; }
		for (auto& s : m_mipSrvs)
			if (s.IsValid()) srvHeap.FreeDeferred(s, retireFence);
		m_mipSrvs.clear();
		for (auto& u : m_mipUavs)
			if (u.IsValid()) srvHeap.FreeDeferred(u, retireFence);
		m_mipUavs.clear();
		for (uint32_t slot : m_rtvSlots)
			if (slot != kInvalidDescriptor) dev.GetRtvHeap().FreeDeferred(slot, retireFence);
		m_rtvSlots.clear();
		if (m_dsvSlot != kInvalidDescriptor)
		{
			dev.GetDsvHeap().FreeDeferred(m_dsvSlot, retireFence);
			m_dsvSlot = kInvalidDescriptor;
		}
		if (m_alloc.IsValid())
			CDx12Allocator::Instance().DeferRelease(m_alloc, retireFence);

		m_width = m_height = 0;
		m_mipLevels = 1;
		m_state = D3D12_RESOURCE_STATE_COMMON;
	}

	void CDx12NativeTexture2D::TransitionTo(ID3D12GraphicsCommandList* cmd, D3D12_RESOURCE_STATES target)
	{
		if (!cmd || !m_alloc.resource || m_state == target)
			return;
		D3D12_RESOURCE_BARRIER b{};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = m_alloc.resource;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = m_state;
		b.Transition.StateAfter = target;
		cmd->ResourceBarrier(1, &b);
		m_state = target;
	}

	void CDx12NativeTexture2D::TransitionSubresource(ID3D12GraphicsCommandList* cmd, uint32_t subresource,
		D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
	{
		if (!cmd || !m_alloc.resource || before == after)
			return;
		D3D12_RESOURCE_BARRIER b{};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = m_alloc.resource;
		b.Transition.Subresource = subresource;
		b.Transition.StateBefore = before;
		b.Transition.StateAfter = after;
		cmd->ResourceBarrier(1, &b);
	}

	void CDx12NativeTexture2D::ClearUavFloat(ID3D12GraphicsCommandList* cmd, float r, float g, float b, float a, uint32_t mip)
	{
		if (!cmd || !m_alloc.resource || mip >= m_mipUavs.size() || !m_mipUavs[mip].IsValid())
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		auto& srvHeap = CDx12Device::Instance().GetSrvUavHeap();
		const float vals[4] = { r, g, b, a };
		cmd->ClearUnorderedAccessViewFloat(
			srvHeap.GetGpuHandle(m_mipUavs[mip].index),
			srvHeap.GetCpuMirrorHandle(m_mipUavs[mip].index),
			m_alloc.resource, vals, 0, nullptr);
	}

	void CDx12NativeTexture2D::ClearColor(ID3D12GraphicsCommandList* cmd, const float rgba[4], uint32_t mip)
	{
		if (!cmd || !m_alloc.resource || mip >= m_rtvSlots.size() || m_rtvSlots[mip] == kInvalidDescriptor)
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_RENDER_TARGET);
		cmd->ClearRenderTargetView(GetRtvHandle(mip), rgba, 0, nullptr);
	}

	void CDx12NativeTexture2D::ClearDepth(ID3D12GraphicsCommandList* cmd, float depth)
	{
		if (!cmd || !m_alloc.resource || m_dsvSlot == kInvalidDescriptor)
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		cmd->ClearDepthStencilView(GetDsvHandle(), D3D12_CLEAR_FLAG_DEPTH, depth, 0, 0, nullptr);
	}

	void CDx12NativeTexture2D::CopyFrom(ID3D12GraphicsCommandList* cmd, ID3D12Resource* srcRes, D3D12_RESOURCE_STATES srcCurState)
	{
		if (!cmd || !m_alloc.resource || !srcRes)
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		if (srcCurState != D3D12_RESOURCE_STATE_COPY_SOURCE)
		{
			D3D12_RESOURCE_BARRIER b{};
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = srcRes;
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = srcCurState;
			b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
			cmd->ResourceBarrier(1, &b);
		}
		cmd->CopyResource(m_alloc.resource, srcRes);
		if (srcCurState != D3D12_RESOURCE_STATE_COPY_SOURCE)
		{
			D3D12_RESOURCE_BARRIER b{};
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = srcRes;
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
			b.Transition.StateAfter = srcCurState;
			cmd->ResourceBarrier(1, &b);
		}
	}

	void CDx12NativeTexture2D::CopyFromRT(ID3D12GraphicsCommandList* cmd, CDx12RenderTarget* srcRt)
	{
		if (!cmd || !m_alloc.resource || !srcRt || !srcRt->IsValid())
			return;
		srcRt->TransitionTo(cmd, EResourceState::CopySrc);
		TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		cmd->CopyResource(m_alloc.resource, srcRt->GetResource());
	}

	void CDx12NativeTexture2D::CopyToRT(ID3D12GraphicsCommandList* cmd, CDx12RenderTarget* dstRt)
	{
		if (!cmd || !m_alloc.resource || !dstRt || !dstRt->IsValid())
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_SOURCE);
		dstRt->TransitionTo(cmd, EResourceState::CopyDst);
		cmd->CopyResource(dstRt->GetResource(), m_alloc.resource);
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CDx12NativeTexture2D::GetRtvHandle(uint32_t mip) const
	{
		if (mip >= m_rtvSlots.size() || m_rtvSlots[mip] == kInvalidDescriptor)
			return {};
		return CDx12Device::Instance().GetRtvHeap().GetCpuHandle(m_rtvSlots[mip]);
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CDx12NativeTexture2D::GetDsvHandle() const
	{
		if (m_dsvSlot == kInvalidDescriptor)
			return {};
		return CDx12Device::Instance().GetDsvHeap().GetCpuHandle(m_dsvSlot);
	}

	// ========================================================================
	// CDx12NativeTexture3D
	// ========================================================================
	bool CDx12NativeTexture3D::Create(const char* name, uint32_t width, uint32_t height, uint32_t depth,
		DXGI_FORMAT format, bool allowUav)
	{
		Destroy();

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || width == 0 || height == 0 || depth == 0)
			return false;

		m_width = width;
		m_height = height;
		m_depth = depth;
		m_format = format;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
		desc.Width = width;
		desc.Height = height;
		desc.DepthOrArraySize = static_cast<UINT16>(depth);
		desc.MipLevels = 1;
		desc.Format = format;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		desc.Flags = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

		m_state = D3D12_RESOURCE_STATE_COMMON;
		wchar_t wname[128]{};
		if (name)
			MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 127);

		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, m_state, nullptr, m_alloc, wname))
			return false;

		auto& srvHeap = dev.GetSrvUavHeap();
		m_srv = srvHeap.Allocate();
		if (m_srv.IsValid())
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = format;
			sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
			sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			sd.Texture3D.MostDetailedMip = 0;
			sd.Texture3D.MipLevels = 1;
			srvHeap.WriteSrv(d3d, m_srv.index, m_alloc.resource, &sd);
		}

		if (allowUav)
		{
			m_uav = srvHeap.Allocate();
			if (m_uav.IsValid())
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
				ud.Format = format;
				ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
				ud.Texture3D.MipSlice = 0;
				ud.Texture3D.FirstWSlice = 0;
				ud.Texture3D.WSize = depth;
				srvHeap.WriteUav(d3d, m_uav.index, m_alloc.resource, nullptr, &ud);
			}
		}

		return true;
	}

	void CDx12NativeTexture3D::Destroy()
	{
		auto& dev = CDx12Device::Instance();
		const uint64_t retireFence = dev.GetCurrentFrameFenceTarget();
		auto& srvHeap = dev.GetSrvUavHeap();

		if (m_srv.IsValid()) { srvHeap.FreeDeferred(m_srv, retireFence); m_srv = {}; }
		if (m_uav.IsValid()) { srvHeap.FreeDeferred(m_uav, retireFence); m_uav = {}; }
		if (m_alloc.IsValid())
			CDx12Allocator::Instance().DeferRelease(m_alloc, retireFence);

		m_width = m_height = m_depth = 0;
		m_state = D3D12_RESOURCE_STATE_COMMON;
	}

	void CDx12NativeTexture3D::TransitionTo(ID3D12GraphicsCommandList* cmd, D3D12_RESOURCE_STATES target)
	{
		if (!cmd || !m_alloc.resource || m_state == target)
			return;
		D3D12_RESOURCE_BARRIER b{};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = m_alloc.resource;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = m_state;
		b.Transition.StateAfter = target;
		cmd->ResourceBarrier(1, &b);
		m_state = target;
	}

	void CDx12NativeTexture3D::ClearUavFloat(ID3D12GraphicsCommandList* cmd, float r, float g, float b, float a)
	{
		if (!cmd || !m_alloc.resource || !m_uav.IsValid())
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		auto& srvHeap = CDx12Device::Instance().GetSrvUavHeap();
		const float vals[4] = { r, g, b, a };
		cmd->ClearUnorderedAccessViewFloat(
			srvHeap.GetGpuHandle(m_uav.index),
			srvHeap.GetCpuMirrorHandle(m_uav.index),
			m_alloc.resource, vals, 0, nullptr);
	}

	bool CDx12NativeTexture3D::UploadData(ID3D12GraphicsCommandList* cmd, uint32_t frameSlot,
		const void* data, uint32_t rowPitch, uint32_t slicePitch)
	{
		if (!cmd || !m_alloc.resource || !data)
			return false;

		ID3D12Device* d3d = CDx12Device::Instance().GetDevice();
		D3D12_RESOURCE_DESC desc = m_alloc.resource->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSizeBytes = 0;
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &numRows, &rowSizeBytes, &totalBytes);

		const auto slice = CDx12Allocator::Instance().AllocateUpload(frameSlot, totalBytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
		if (!slice.IsValid())
			return false;

		const uint8_t* srcBytes = static_cast<const uint8_t*>(data);
		uint8_t* dstBytes = static_cast<uint8_t*>(slice.cpuPtr);
		const uint64_t copyRow = std::min<uint64_t>(rowPitch, rowSizeBytes);
		const uint64_t dstSlicePitch = uint64_t(fp.Footprint.RowPitch) * numRows;
		for (uint32_t z = 0; z < m_depth; ++z)
		{
			for (uint32_t y = 0; y < numRows; ++y)
			{
				memcpy(
					dstBytes + z * dstSlicePitch + uint64_t(y) * fp.Footprint.RowPitch,
					srcBytes + uint64_t(z) * slicePitch + uint64_t(y) * rowPitch,
					static_cast<size_t>(copyRow));
			}
		}

		TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);

		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = m_alloc.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = 0;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = slice.resource;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		srcLoc.PlacedFootprint = fp;
		srcLoc.PlacedFootprint.Offset = slice.offset;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		return true;
	}

	// ========================================================================
	// CDx12NativeBuffer
	// ========================================================================
	bool CDx12NativeBuffer::CreateStructured(const char* name, uint32_t elementCount, uint32_t strideBytes, bool allowUav)
	{
		Destroy();

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || elementCount == 0 || strideBytes == 0)
			return false;

		m_elementCount = elementCount;
		m_strideBytes = strideBytes;
		m_sizeBytes = uint64_t(elementCount) * strideBytes;
		m_isRaw = false;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = m_sizeBytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

		m_state = D3D12_RESOURCE_STATE_COMMON;
		wchar_t wname[128]{};
		if (name)
			MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 127);

		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, m_state, nullptr, m_alloc, wname))
			return false;

		auto& srvHeap = dev.GetSrvUavHeap();
		m_srv = srvHeap.Allocate();
		if (m_srv.IsValid())
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = DXGI_FORMAT_UNKNOWN;
			sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			sd.Buffer.FirstElement = 0;
			sd.Buffer.NumElements = elementCount;
			sd.Buffer.StructureByteStride = strideBytes;
			srvHeap.WriteSrv(d3d, m_srv.index, m_alloc.resource, &sd);
		}

		if (allowUav)
		{
			m_uav = srvHeap.Allocate();
			if (m_uav.IsValid())
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
				ud.Format = DXGI_FORMAT_UNKNOWN;
				ud.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
				ud.Buffer.FirstElement = 0;
				ud.Buffer.NumElements = elementCount;
				ud.Buffer.StructureByteStride = strideBytes;
				srvHeap.WriteUav(d3d, m_uav.index, m_alloc.resource, nullptr, &ud);
			}
		}

		return true;
	}

	bool CDx12NativeBuffer::CreateRaw(const char* name, uint32_t sizeBytes, bool allowUav)
	{
		Destroy();

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || sizeBytes == 0)
			return false;

		const uint32_t aligned = (sizeBytes + 3u) & ~3u;
		m_sizeBytes = aligned;
		m_elementCount = aligned / 4u;
		m_strideBytes = 4u;
		m_isRaw = true;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = m_sizeBytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

		m_state = D3D12_RESOURCE_STATE_COMMON;
		wchar_t wname[128]{};
		if (name)
			MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 127);

		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, m_state, nullptr, m_alloc, wname))
			return false;

		auto& srvHeap = dev.GetSrvUavHeap();
		m_srv = srvHeap.Allocate();
		if (m_srv.IsValid())
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
			sd.Format = DXGI_FORMAT_R32_TYPELESS;
			sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			sd.Buffer.FirstElement = 0;
			sd.Buffer.NumElements = m_elementCount;
			sd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
			srvHeap.WriteSrv(d3d, m_srv.index, m_alloc.resource, &sd);
		}

		if (allowUav)
		{
			m_uav = srvHeap.Allocate();
			if (m_uav.IsValid())
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
				ud.Format = DXGI_FORMAT_R32_TYPELESS;
				ud.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
				ud.Buffer.FirstElement = 0;
				ud.Buffer.NumElements = m_elementCount;
				ud.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
				srvHeap.WriteUav(d3d, m_uav.index, m_alloc.resource, nullptr, &ud);
			}
		}

		return true;
	}

	void CDx12NativeBuffer::Destroy()
	{
		auto& dev = CDx12Device::Instance();
		const uint64_t retireFence = dev.GetCurrentFrameFenceTarget();
		auto& srvHeap = dev.GetSrvUavHeap();

		if (m_srv.IsValid()) { srvHeap.FreeDeferred(m_srv, retireFence); m_srv = {}; }
		if (m_uav.IsValid()) { srvHeap.FreeDeferred(m_uav, retireFence); m_uav = {}; }
		if (m_alloc.IsValid())
			CDx12Allocator::Instance().DeferRelease(m_alloc, retireFence);

		m_sizeBytes = 0;
		m_elementCount = 0;
		m_strideBytes = 0;
		m_state = D3D12_RESOURCE_STATE_COMMON;
	}

	void CDx12NativeBuffer::TransitionTo(ID3D12GraphicsCommandList* cmd, D3D12_RESOURCE_STATES target)
	{
		if (!cmd || !m_alloc.resource || m_state == target)
			return;
		D3D12_RESOURCE_BARRIER b{};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = m_alloc.resource;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = m_state;
		b.Transition.StateAfter = target;
		cmd->ResourceBarrier(1, &b);
		m_state = target;
	}

	bool CDx12NativeBuffer::UploadData(ID3D12GraphicsCommandList* cmd, uint32_t frameSlot, const void* data, uint64_t sizeBytes)
	{
		if (!cmd || !m_alloc.resource || !data || sizeBytes == 0)
			return false;
		const uint64_t copyLen = std::min(sizeBytes, m_sizeBytes);
		const auto slice = CDx12Allocator::Instance().AllocateUpload(frameSlot, copyLen, 16);
		if (!slice.IsValid())
			return false;
		memcpy(slice.cpuPtr, data, static_cast<size_t>(copyLen));
		TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		cmd->CopyBufferRegion(m_alloc.resource, 0, slice.resource, slice.offset, copyLen);
		return true;
	}

	void CDx12NativeBuffer::ClearUavUint(ID3D12GraphicsCommandList* cmd, uint32_t value)
	{
		if (!cmd || !m_alloc.resource || !m_uav.IsValid())
			return;
		TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		auto& srvHeap = CDx12Device::Instance().GetSrvUavHeap();
		const UINT vals[4] = { value, value, value, value };
		cmd->ClearUnorderedAccessViewUint(
			srvHeap.GetGpuHandle(m_uav.index),
			srvHeap.GetCpuMirrorHandle(m_uav.index),
			m_alloc.resource, vals, 0, nullptr);
	}

	// ========================================================================
	// NativePass Dispatch & Shader Compilation Helpers
	// ========================================================================
	namespace NativePass
	{
		std::unique_ptr<CDx12ShaderModule> CompileShader(
			const char* relPath, EShaderStage stage,
			const SShaderMacroDef* macros, uint32_t macroCount,
			const char* entryPoint)
		{
			if (!relPath || !relPath[0])
				return nullptr;
			const char* ep = (entryPoint && entryPoint[0]) ? entryPoint : "main";

			string_path pname{};
			strconcat(sizeof(pname), pname, "r3\\", relPath);
			string_path fn{};
			FS.update_path(fn, "$game_shaders$", pname);
			IReader* r = FS.r_open(fn);
			if (!r)
			{
				Msg("! [DX12 Native] Shader file not found: %s", fn);
				return nullptr;
			}

			const uint64_t keyHash = HashNativeShader(relPath, stage, r->pointer(), r->length(), macros, macroCount, ep);

			// Try disk cache first
			string_path cachePath{};
			char fname[64];
			xr_sprintf(fname, "shaders_cache_dx12\\native_%016llx.bin", static_cast<unsigned long long>(keyHash));
			FS.update_path(cachePath, "$app_data_root$", fname);
			{
				FILE* f = nullptr;
				if (fopen_s(&f, cachePath, "rb") == 0 && f)
				{
					fseek(f, 0, SEEK_END);
					const long sz = ftell(f);
					fseek(f, 0, SEEK_SET);
					if (sz > 0 && sz <= 8 * 1024 * 1024)
					{
						std::vector<uint8_t> bytes(static_cast<size_t>(sz));
						if (fread(bytes.data(), 1, bytes.size(), f) == bytes.size())
						{
							fclose(f);
							FS.r_close(r);
							auto mod = std::make_unique<CDx12ShaderModule>();
							if (mod->InitFromBytecode(bytes.data(), bytes.size(), stage, EShaderFormat::FXC_DXBC_SM50, relPath))
								return mod;
							return nullptr;
						}
					}
					fclose(f);
				}
			}

			auto mod = std::make_unique<CDx12ShaderModule>();
			const bool ok = mod->CompileFXC(relPath, static_cast<const char*>(r->pointer()), r->length(),
				ep, stage, macros, macroCount);
			FS.r_close(r);
			if (!ok)
				return nullptr;

			// Save to disk cache
			{
				string_path cacheDir{};
				FS.update_path(cacheDir, "$app_data_root$", "shaders_cache_dx12\\");
				CreateDirectoryA(cacheDir, nullptr);
				const auto bc = mod->GetBytecode();
				if (bc.pShaderBytecode && bc.BytecodeLength > 0)
				{
					FILE* f = nullptr;
					if (fopen_s(&f, cachePath, "wb") == 0 && f)
					{
						fwrite(bc.pShaderBytecode, 1, bc.BytecodeLength, f);
						fclose(f);
					}
				}
			}

			return mod;
		}

		std::unique_ptr<CDx12ShaderModule> CompileShaderFromSource(
			const char* debugName, const char* src, size_t srcLen, EShaderStage stage)
		{
			if (!src || srcLen == 0)
				return nullptr;
			auto mod = std::make_unique<CDx12ShaderModule>();
			if (!mod->CompileFXC(debugName ? debugName : "native_inline", src, srcLen, "main", stage, nullptr, 0))
				return nullptr;
			return mod;
		}

		SCbvSlice UploadCB(const void* data, size_t sizeBytes)
		{
			SCbvSlice out;
			if (!data || sizeBytes == 0)
				return out;
			auto& dev = CDx12Device::Instance();
			const uint32_t aligned = static_cast<uint32_t>((sizeBytes + 255u) & ~255u);
			const auto slice = CDx12Allocator::Instance().AllocateUpload(dev.GetFrameIndex(), aligned, 256u);
			if (!slice.IsValid())
				return out;
			memcpy(slice.cpuPtr, data, sizeBytes);
			out.gpuAddr = slice.gpuAddr;
			out.sizeBytes = aligned;
			return out;
		}

		SDescriptorIndex SmpLinearClamp() { return CDx12SamplerCache::Instance().GetNamedSampler("smp_rtlinear"); }
		SDescriptorIndex SmpPointClamp()  { return CDx12SamplerCache::Instance().GetNamedSampler("smp_nofilter"); }
		SDescriptorIndex SmpLinearWrap()  { return CDx12SamplerCache::Instance().GetNamedSampler("smp_linear"); }
		SDescriptorIndex SmpShadowCmp()   { return CDx12SamplerCache::Instance().GetNamedSampler("smp_smap"); }

		static void AppendTransitionRaw(D3D12_RESOURCE_BARRIER* barriers, uint32_t& count, uint32_t maxBarriers,
			ID3D12Resource* res, D3D12_RESOURCE_STATES* statePtr, D3D12_RESOURCE_STATES target)
		{
			if (!barriers || !res || !statePtr || *statePtr == target || count >= maxBarriers)
				return;
			D3D12_RESOURCE_BARRIER& b = barriers[count++];
			b = {};
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = res;
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = *statePtr;
			b.Transition.StateAfter = target;
			*statePtr = target;
		}

		void DispatchCS(
			const CDx12ShaderModule* cs,
			SCbvSlice cb0, SCbvSlice cb1,
			const SSrvBind* srvs, uint32_t srvCount,
			const SUavBind* uavs, uint32_t uavCount,
			const SDescriptorIndex* samplers, uint32_t samplerCount,
			uint32_t groupX, uint32_t groupY, uint32_t groupZ)
		{
			auto& dev = CDx12Device::Instance();
			if (!dev.IsFrameActive() || !cs || !cs->IsValid() || groupX == 0 || groupY == 0 || groupZ == 0)
				return;

			ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
			auto& be = CDx12Backend::Instance();

			// Unbind RTVs so no active RTV is read as CS SRV
			be.SetRenderTargets(0, nullptr, nullptr);

			if (cb0.IsValid())
				be.SetStageCBV(EShaderStage::Compute, 0, cb0.gpuAddr, cb0.sizeBytes);
			if (cb1.IsValid())
				be.SetStageCBV(EShaderStage::Compute, 1, cb1.gpuAddr, cb1.sizeBytes);

			D3D12_RESOURCE_BARRIER rawBarriers[40]{};
			uint32_t rawBarrierCount = 0;

			for (uint32_t i = 0; i < srvCount; ++i)
			{
				const auto& s = srvs[i];
				if (s.rt)
				{
					be.SetCsSRV(i, s.srv, s.rt);
				}
				else
				{
					if (s.res && s.statePtr)
						AppendTransitionRaw(rawBarriers, rawBarrierCount, 40, s.res, s.statePtr,
							D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
					be.SetCsSRV(i, s.srv, nullptr);
				}
			}

			for (uint32_t i = 0; i < uavCount; ++i)
			{
				const auto& u = uavs[i];
				if (u.rt)
				{
					be.SetUAV(i, u.uav, u.rt);
				}
				else
				{
					if (u.res && u.statePtr)
						AppendTransitionRaw(rawBarriers, rawBarrierCount, 40, u.res, u.statePtr, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
					be.SetUAV(i, u.uav, nullptr);
				}
			}

			if (rawBarrierCount > 0)
				cmd->ResourceBarrier(rawBarrierCount, rawBarriers);

			for (uint32_t i = 0; i < samplerCount; ++i)
				be.SetStageSampler(EShaderStage::Compute, i, samplers[i]);

			be.DispatchModCompat(cs, groupX, groupY, groupZ);

			// Emit batched UAV barrier so subsequent reads/writes see compute output
			D3D12_RESOURCE_BARRIER uavBarriers[8]{};
			uint32_t ubCount = 0;
			for (uint32_t i = 0; i < uavCount && ubCount < 8; ++i)
			{
				ID3D12Resource* r = uavs[i].rt ? uavs[i].rt->GetResource() : uavs[i].res;
				if (r)
				{
					uavBarriers[ubCount].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
					uavBarriers[ubCount].UAV.pResource = r;
					++ubCount;
				}
			}
			if (ubCount > 0)
				cmd->ResourceBarrier(ubCount, uavBarriers);

			// Cleanly unbind CS slots
			for (uint32_t i = 0; i < srvCount; ++i)
				be.SetCsSRV(i, {});
			for (uint32_t i = 0; i < uavCount; ++i)
				be.SetUAV(i, {});
		}

		void DrawFullscreenPS(
			const CDx12ShaderModule* vs,
			const CDx12ShaderModule* ps,
			SCbvSlice cb0, SCbvSlice cb1,
			CDx12RenderTarget* const* rtvs, uint32_t rtvCount,
			CDx12RenderTarget* dsvRt,
			uint32_t vpW, uint32_t vpH,
			const SSrvBind* srvs, uint32_t srvCount,
			const SDescriptorIndex* samplers, uint32_t samplerCount,
			EBlendMode blendMode,
			bool depthTest,
			D3D12_COMPARISON_FUNC depthFunc,
			float vpMinZ, float vpMaxZ)
		{
			auto& dev = CDx12Device::Instance();
			if (!dev.IsFrameActive() || !vs || !vs->IsValid() || !ps || !ps->IsValid() || vpW == 0 || vpH == 0)
				return;

			ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
			auto& be = CDx12Backend::Instance();

			be.SetRenderTargets(rtvCount, rtvs, dsvRt);
			be.SetViewport(0.0f, 0.0f, float(vpW), float(vpH), vpMinZ, vpMaxZ);
			be.ResetScissor();

			be.SetVS(vs);
			be.SetPS(ps);
			be.SetGS(nullptr);
			be.SetHS(nullptr);
			be.SetDS(nullptr);
			be.SetInputLayout(nullptr, 0, 0);
			be.SetCullMode(D3D12_CULL_MODE_NONE);
			be.SetDepthState(depthTest, false, depthFunc);
			be.SetStencilState(false);

			auto& rs = be.MutableState().rasterizer;
			rs.DepthClipEnable = depthTest ? TRUE : FALSE;

			auto& bd = be.MutableState().blend;
			bd.AlphaToCoverageEnable = FALSE;
			bd.IndependentBlendEnable = (blendMode == EBlendMode::WetnessMrt) ? TRUE : FALSE;
			const uint8_t rgbMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
			for (int i = 0; i < 8; ++i)
			{
				auto& rt = bd.RenderTarget[i];
				rt.LogicOpEnable = FALSE;
				rt.BlendOp = D3D12_BLEND_OP_ADD;
				rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
				rt.SrcBlendAlpha = D3D12_BLEND_ZERO;
				rt.DestBlendAlpha = D3D12_BLEND_ONE;
				rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
				switch (blendMode)
				{
				case EBlendMode::Replace:
					rt.BlendEnable = FALSE;
					rt.SrcBlend = D3D12_BLEND_ONE;
					rt.DestBlend = D3D12_BLEND_ZERO;
					rt.SrcBlendAlpha = D3D12_BLEND_ONE;
					rt.DestBlendAlpha = D3D12_BLEND_ZERO;
					break;
				case EBlendMode::Additive:
					rt.BlendEnable = TRUE;
					rt.SrcBlend = D3D12_BLEND_ONE;
					rt.DestBlend = D3D12_BLEND_ONE;
					rt.RenderTargetWriteMask = rgbMask;
					break;
				case EBlendMode::Multiply:
					rt.BlendEnable = TRUE;
					rt.SrcBlend = D3D12_BLEND_ZERO;
					rt.DestBlend = D3D12_BLEND_SRC_COLOR;
					rt.RenderTargetWriteMask = rgbMask;
					break;
				case EBlendMode::AlphaBlend:
					rt.BlendEnable = TRUE;
					rt.SrcBlend = D3D12_BLEND_SRC_ALPHA;
					rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
					rt.RenderTargetWriteMask = rgbMask;
					break;
				case EBlendMode::PreMulAlpha:
					rt.BlendEnable = TRUE;
					rt.SrcBlend = D3D12_BLEND_ONE;
					rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
					rt.RenderTargetWriteMask = rgbMask;
					break;
				case EBlendMode::BeerLambert:
					rt.BlendEnable = TRUE;
					rt.SrcBlend = D3D12_BLEND_ONE;
					rt.DestBlend = D3D12_BLEND_SRC_ALPHA;
					rt.RenderTargetWriteMask = rgbMask;
					break;
				case EBlendMode::WriteBlueOnly:
					rt.BlendEnable = FALSE;
					rt.SrcBlend = D3D12_BLEND_ONE;
					rt.DestBlend = D3D12_BLEND_ZERO;
					rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_BLUE;
					break;
				case EBlendMode::WetnessMrt:
					rt.BlendEnable = FALSE;
					rt.SrcBlend = D3D12_BLEND_ONE;
					rt.DestBlend = D3D12_BLEND_ZERO;
					rt.SrcBlendAlpha = D3D12_BLEND_ONE;
					rt.DestBlendAlpha = D3D12_BLEND_ZERO;
					rt.RenderTargetWriteMask = (i == 0)
						? (D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN)
						: D3D12_COLOR_WRITE_ENABLE_ALL;
					break;
				}
			}

			if (cb0.IsValid())
			{
				be.SetStageCBV(EShaderStage::Vertex, 0, cb0.gpuAddr, cb0.sizeBytes);
				be.SetStageCBV(EShaderStage::Pixel, 0, cb0.gpuAddr, cb0.sizeBytes);
			}
			if (cb1.IsValid())
				be.SetStageCBV(EShaderStage::Pixel, 1, cb1.gpuAddr, cb1.sizeBytes);

			D3D12_RESOURCE_BARRIER rawBarriers[32]{};
			uint32_t rawBarrierCount = 0;
			for (uint32_t i = 0; i < srvCount; ++i)
			{
				const auto& s = srvs[i];
				if (s.rt)
				{
					be.SetPsSRV(i, s.srv, s.rt);
				}
				else
				{
					if (s.res && s.statePtr)
						AppendTransitionRaw(rawBarriers, rawBarrierCount, 32, s.res, s.statePtr,
							D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
					be.SetPsSRV(i, s.srv, nullptr);
				}
			}
			if (rawBarrierCount > 0)
				cmd->ResourceBarrier(rawBarrierCount, rawBarriers);

			for (uint32_t i = 0; i < samplerCount; ++i)
				be.SetStageSampler(EShaderStage::Pixel, i, samplers[i]);

			be.Draw(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, 3, 0);

			for (uint32_t i = 0; i < srvCount; ++i)
				be.SetPsSRV(i, {});

			ResetRCacheAfterNativePass();
		}

		void ResetRCacheAfterNativePass()
		{
			RCache.set_VS(static_cast<SVS*>(nullptr));
			RCache.set_PS(static_cast<ID3DPixelShader*>(nullptr));
			RCache.set_Format(nullptr);
			RCache.InvalidatePSResources(16);
			RCache.InvalidateCSResources(16);
			RCache.MarkRTDirty();
		}
	} // namespace NativePass
}
