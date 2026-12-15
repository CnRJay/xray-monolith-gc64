#include "stdafx.h"
#include "dx12_buffer.h"
#include "dx12_device.h"
#include "dx12_pso_cache.h"

#include <d3d9types.h>
#include <algorithm>
#include <cstring>

namespace xrDX12
{
	CDx12Buffer::~CDx12Buffer()
	{
		Destroy(0);
	}

	uint32_t CDx12Buffer::Release()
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

	void CDx12Buffer::Destroy(uint64_t retireFenceValue)
	{
		if (m_mappedPtr && m_alloc.resource)
		{
			m_alloc.resource->Unmap(0, nullptr);
			m_mappedPtr = nullptr;
		}

		auto& dev = CDx12Device::Instance();
		if (m_srvIndex.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_srvIndex, retireFenceValue);
			m_srvIndex = {};
		}
		if (m_uavIndex.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_uavIndex, retireFenceValue);
			m_uavIndex = {};
		}
		if (m_scalarUavIndex.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_scalarUavIndex, retireFenceValue);
			m_scalarUavIndex = {};
		}
		m_state = D3D12_RESOURCE_STATE_COMMON;

		if (m_alloc.IsValid())
		{
			if (retireFenceValue > 0)
				CDx12Allocator::Instance().DeferRelease(m_alloc, retireFenceValue);
			else
				m_alloc.Reset();
		}

		m_gpuAddr = 0;
		m_sizeBytes = 0;
		m_stride = 0;
	}

	bool CDx12Buffer::CreateStatic(const void* initialData, uint64_t sizeBytes, const wchar_t* debugName)
	{
		if (sizeBytes == 0)
			return false;

		Destroy(0);

		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		if (!dev.IsCreated())
			return false;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = sizeBytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		const D3D12_RESOURCE_STATES initState = D3D12_RESOURCE_STATE_COMMON;
		if (!alloc.CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, initState, nullptr, m_alloc, debugName))
			return false;

		if (initialData)
		{
			SGpuAllocation staging;
			void* mapped = nullptr;
			if (!alloc.CreateStagingBuffer(sizeBytes, staging, &mapped))
			{
				m_alloc.Reset();
				return false;
			}
			memcpy(mapped, initialData, static_cast<size_t>(sizeBytes));
			staging.resource->Unmap(0, nullptr);

			bool inlineOnFrame = false;
			ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
			cmd->CopyBufferRegion(m_alloc.resource, 0, staging.resource, 0, sizeBytes);

			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition.pResource = m_alloc.resource;
			barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
			barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_GENERIC_READ;
			cmd->ResourceBarrier(1, &barrier);

			const uint64_t retireFence = dev.EndUploadCommands(inlineOnFrame);
			alloc.DeferRelease(staging, retireFence);
			if (!inlineOnFrame)
				alloc.ReclaimCompleted(dev.GetSafeReclaimFence());
		}

		m_gpuAddr = m_alloc.resource->GetGPUVirtualAddress();
		m_sizeBytes = sizeBytes;
		return true;
	}

	bool CDx12Buffer::CreateDynamic(uint64_t sizeBytes, const wchar_t* debugName)
	{
		if (sizeBytes == 0)
			return false;

		Destroy(0);

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = (sizeBytes + 255ull) & ~255ull;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, m_alloc, debugName))
			return false;

		D3D12_RANGE readRange{ 0, 0 };
		if (FAILED(m_alloc.resource->Map(0, &readRange, &m_mappedPtr)))
		{
			m_alloc.Reset();
			return false;
		}

		m_gpuAddr = m_alloc.resource->GetGPUVirtualAddress();
		m_sizeBytes = desc.Width;
		return true;
	}

	bool CDx12Buffer::GrowDynamic(uint64_t newSizeBytes, uint64_t retireFenceValue, const wchar_t* debugName)
	{
		if (newSizeBytes == 0)
			return false;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = (newSizeBytes + 255ull) & ~255ull;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		SGpuAllocation newAlloc;
		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, newAlloc, debugName))
			return false;

		D3D12_RANGE readRange{ 0, 0 };
		void* newMapped = nullptr;
		if (FAILED(newAlloc.resource->Map(0, &readRange, &newMapped)) || !newMapped)
		{
			newAlloc.Reset();
			return false;
		}

		// Retire old backing allocation safely after the active GPU frame completes
		if (m_mappedPtr && m_alloc.resource)
		{
			m_alloc.resource->Unmap(0, nullptr);
			m_mappedPtr = nullptr;
		}
		if (m_alloc.IsValid())
		{
			if (retireFenceValue > 0)
				CDx12Allocator::Instance().DeferRelease(m_alloc, retireFenceValue);
			else
				m_alloc.Reset();
		}

		m_alloc = newAlloc;
		m_mappedPtr = newMapped;
		m_gpuAddr = m_alloc.resource->GetGPUVirtualAddress();
		m_sizeBytes = desc.Width;
		return true;
	}

	bool CDx12Buffer::CreateStructured(uint32_t elemCount, uint32_t elemStride, bool allowUav,
		const void* initialData, const wchar_t* debugName)
	{
		if (elemCount == 0 || elemStride == 0)
			return false;

		Destroy(0);

		const uint64_t totalBytes = uint64_t(elemCount) * elemStride;
		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = totalBytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

		const D3D12_RESOURCE_STATES initState = initialData ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
		if (!alloc.CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, initState, nullptr, m_alloc, debugName))
			return false;

		if (initialData)
		{
			SGpuAllocation staging;
			void* mapped = nullptr;
			if (!alloc.CreateStagingBuffer(totalBytes, staging, &mapped))
			{
				m_alloc.Reset();
				return false;
			}
			memcpy(mapped, initialData, static_cast<size_t>(totalBytes));
			staging.resource->Unmap(0, nullptr);

			bool inlineOnFrame = false;
			ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
			cmd->CopyBufferRegion(m_alloc.resource, 0, staging.resource, 0, totalBytes);

			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Transition.pResource = m_alloc.resource;
			barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
			barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_GENERIC_READ;
			cmd->ResourceBarrier(1, &barrier);

			const uint64_t retireFence = dev.EndUploadCommands(inlineOnFrame);
			alloc.DeferRelease(staging, retireFence);
			if (!inlineOnFrame)
				alloc.ReclaimCompleted(dev.GetSafeReclaimFence());
		}

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (m_srvIndex.IsValid())
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_UNKNOWN;
			srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			srv.Buffer.FirstElement = 0;
			srv.Buffer.NumElements = elemCount;
			srv.Buffer.StructureByteStride = elemStride;
			dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_alloc.resource, &srv);
		}

		if (allowUav)
		{
			m_uavIndex = dev.GetSrvUavHeap().Allocate();
			if (m_uavIndex.IsValid())
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
				uav.Format = DXGI_FORMAT_UNKNOWN;
				uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
				uav.Buffer.FirstElement = 0;
				uav.Buffer.NumElements = elemCount;
				uav.Buffer.StructureByteStride = elemStride;
				dev.GetSrvUavHeap().WriteUav(d3d, m_uavIndex.index, m_alloc.resource, nullptr, &uav);
			}
		}

		m_gpuAddr = m_alloc.resource->GetGPUVirtualAddress();
		m_sizeBytes = totalBytes;
		m_stride = elemStride;
		return true;
	}

	bool CDx12Buffer::CreateTyped(uint32_t elemCount, DXGI_FORMAT format, bool allowUav, bool allowScalarUintUav,
		const wchar_t* debugName)
	{
		if (elemCount == 0 || format == DXGI_FORMAT_UNKNOWN)
			return false;

		auto& dev = CDx12Device::Instance();
		Destroy((m_alloc.IsValid() && dev.IsCreated() && dev.IsFrameActive()) ? dev.GetCurrentFrameFenceTarget() : 0);

		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		const uint32_t elemStride = (format == DXGI_FORMAT_R32G32B32A32_FLOAT || format == DXGI_FORMAT_R32G32B32A32_UINT) ? 16u : 4u;
		const uint64_t totalBytes = uint64_t(elemCount) * elemStride;

		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = totalBytes;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		desc.Flags = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

		m_state = D3D12_RESOURCE_STATE_COMMON;
		if (!CDx12Allocator::Instance().CreateResource(desc, D3D12_HEAP_TYPE_DEFAULT, m_state, nullptr, m_alloc, debugName))
			return false;

		auto& srvHeap = dev.GetSrvUavHeap();
		m_srvIndex = srvHeap.Allocate();
		if (!m_srvIndex.IsValid())
		{
			Destroy(0);
			return false;
		}
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = format;
		srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Buffer.FirstElement = 0;
		srv.Buffer.NumElements = elemCount;
		srv.Buffer.StructureByteStride = 0;
		srvHeap.WriteSrv(d3d, m_srvIndex.index, m_alloc.resource, &srv);

		if (allowUav)
		{
			m_uavIndex = srvHeap.Allocate();
			if (!m_uavIndex.IsValid())
			{
				Destroy(0);
				return false;
			}
			D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = format;
			uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
			uav.Buffer.FirstElement = 0;
			uav.Buffer.NumElements = elemCount;
			uav.Buffer.StructureByteStride = 0;
			srvHeap.WriteUav(d3d, m_uavIndex.index, m_alloc.resource, nullptr, &uav);

			if (allowScalarUintUav && elemStride == 16u)
			{
				m_scalarUavIndex = srvHeap.Allocate();
				if (!m_scalarUavIndex.IsValid())
				{
					Destroy(0);
					return false;
				}
				D3D12_UNORDERED_ACCESS_VIEW_DESC suav{};
				suav.Format = DXGI_FORMAT_R32_UINT;
				suav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
				suav.Buffer.FirstElement = 0;
				suav.Buffer.NumElements = elemCount * 4u;
				suav.Buffer.StructureByteStride = 0;
				srvHeap.WriteUav(d3d, m_scalarUavIndex.index, m_alloc.resource, nullptr, &suav);
			}
		}

		m_gpuAddr = m_alloc.resource->GetGPUVirtualAddress();
		m_sizeBytes = totalBytes;
		m_stride = elemStride;
		return true;
	}

	namespace
	{
		struct SDeclFormatInfo
		{
			DXGI_FORMAT format;
			uint32_t    bytes;
		};

		SDeclFormatInfo MapDeclType(BYTE type)
		{
			switch (type)
			{
			case D3DDECLTYPE_FLOAT1:    return { DXGI_FORMAT_R32_FLOAT, 4 };
			case D3DDECLTYPE_FLOAT2:    return { DXGI_FORMAT_R32G32_FLOAT, 8 };
			case D3DDECLTYPE_FLOAT3:    return { DXGI_FORMAT_R32G32B32_FLOAT, 12 };
			case D3DDECLTYPE_FLOAT4:    return { DXGI_FORMAT_R32G32B32A32_FLOAT, 16 };
			case D3DDECLTYPE_D3DCOLOR:  return { DXGI_FORMAT_R8G8B8A8_UNORM, 4 };
			case D3DDECLTYPE_UBYTE4:    return { DXGI_FORMAT_R8G8B8A8_UINT, 4 };
			case D3DDECLTYPE_SHORT2:    return { DXGI_FORMAT_R16G16_SINT, 4 };
			case D3DDECLTYPE_SHORT4:    return { DXGI_FORMAT_R16G16B16A16_SINT, 8 };
			case D3DDECLTYPE_UBYTE4N:   return { DXGI_FORMAT_R8G8B8A8_UNORM, 4 };
			case D3DDECLTYPE_SHORT2N:   return { DXGI_FORMAT_R16G16_SNORM, 4 };
			case D3DDECLTYPE_SHORT4N:   return { DXGI_FORMAT_R16G16B16A16_SNORM, 8 };
			case D3DDECLTYPE_USHORT2N:  return { DXGI_FORMAT_R16G16_UNORM, 4 };
			case D3DDECLTYPE_USHORT4N:  return { DXGI_FORMAT_R16G16B16A16_UNORM, 8 };
			case D3DDECLTYPE_UDEC3:     return { DXGI_FORMAT_R10G10B10A2_UINT, 4 };
			case D3DDECLTYPE_DEC3N:     return { DXGI_FORMAT_R10G10B10A2_UNORM, 4 };
			case D3DDECLTYPE_FLOAT16_2: return { DXGI_FORMAT_R16G16_FLOAT, 4 };
			case D3DDECLTYPE_FLOAT16_4: return { DXGI_FORMAT_R16G16B16A16_FLOAT, 8 };
			default:                    return { DXGI_FORMAT_UNKNOWN, 0 };
			}
		}

		const char* MapDeclUsage(BYTE usage)
		{
			switch (usage)
			{
			case D3DDECLUSAGE_POSITION:     return "POSITION";
			case D3DDECLUSAGE_BLENDWEIGHT:  return "BLENDWEIGHT";
			case D3DDECLUSAGE_BLENDINDICES: return "BLENDINDICES";
			case D3DDECLUSAGE_NORMAL:       return "NORMAL";
			case D3DDECLUSAGE_PSIZE:        return "PSIZE";
			case D3DDECLUSAGE_TEXCOORD:     return "TEXCOORD";
			case D3DDECLUSAGE_TANGENT:      return "TANGENT";
			case D3DDECLUSAGE_BINORMAL:     return "BINORMAL";
			case D3DDECLUSAGE_TESSFACTOR:   return "TESSFACTOR";
			case D3DDECLUSAGE_POSITIONT:    return "POSITIONT";
			case D3DDECLUSAGE_COLOR:        return "COLOR";
			case D3DDECLUSAGE_FOG:          return "FOG";
			case D3DDECLUSAGE_DEPTH:        return "DEPTH";
			default:                        return "TEXCOORD";
			}
		}
	}

	uint64_t ConvertVertexDeclaration(
		const D3DVERTEXELEMENT9* declIn,
		std::vector<D3D12_INPUT_ELEMENT_DESC>& declOut,
		uint32_t& outStride)
	{
		declOut.clear();
		outStride = 0;
		if (!declIn)
			return 0;

		uint64_t hash = 14695981039346656037ull;
		for (int i = 0; i < 64; ++i)
		{
			const D3DVERTEXELEMENT9& e = declIn[i];
			if (e.Stream == 0xFF || e.Type == D3DDECLTYPE_UNUSED)
				break;

			const SDeclFormatInfo fi = MapDeclType(e.Type);
			if (fi.format == DXGI_FORMAT_UNKNOWN)
				continue;

			D3D12_INPUT_ELEMENT_DESC d{};
			d.SemanticName = MapDeclUsage(e.Usage);
			d.SemanticIndex = e.UsageIndex;
			// Match X-Ray DX10/DX11 convention (dx10BufferUtils.cpp): D3DCOLOR maps to R8G8B8A8_UNORM
			// because X-Ray SM 5.0 shaders swizzle .bgra explicitly in HLSL.
			d.Format = fi.format;
			d.InputSlot = e.Stream;
			d.AlignedByteOffset = e.Offset;
			d.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
			d.InstanceDataStepRate = 0;

			declOut.push_back(d);

			if (e.Stream == 0)
				outStride = std::max(outStride, uint32_t(e.Offset) + fi.bytes);

			hash ^= (uint64_t(e.Usage) | (uint64_t(e.UsageIndex) << 8) |
				(uint64_t(d.Format) << 16) | (uint64_t(e.Offset) << 32) | (uint64_t(e.Stream) << 48));
			hash *= 1099511628211ull;
		}
		return hash;
	}
}
