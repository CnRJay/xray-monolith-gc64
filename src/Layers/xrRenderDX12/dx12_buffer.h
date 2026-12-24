#pragma once

// ============================================================================
// xrRenderDX12 — GPU Buffers (VB / IB / Structured) & Vertex Decl Converter
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"

#include <atomic>
#include <cstdint>
#include <vector>

struct _D3DVERTEXELEMENT9;
typedef _D3DVERTEXELEMENT9 D3DVERTEXELEMENT9;

namespace xrDX12
{
	class CDx12Buffer
	{
	public:
		CDx12Buffer() = default;
		~CDx12Buffer();

		// COM-compatible ref counting so shared X-Ray visual/mesh code works seamlessly
		uint32_t AddRef() { return m_refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release();

		// Create immutable GPU-local VB or IB (uploaded via staging buffer -> GENERIC_READ)
		bool CreateStatic(const void* initialData, uint64_t sizeBytes, const wchar_t* debugName = nullptr);

		// Create persistently-mapped CPU-writable dynamic buffer (UPLOAD heap)
		bool CreateDynamic(uint64_t sizeBytes, const wchar_t* debugName = nullptr);

		// Grow an existing dynamic buffer in-place while fence-deferring the previous GPU allocation
		bool GrowDynamic(uint64_t newSizeBytes, uint64_t retireFenceValue, const wchar_t* debugName = nullptr);

		// Create GPU-local StructuredBuffer with persistent bindless SRV (and optional UAV)
		bool CreateStructured(uint32_t elemCount, uint32_t elemStride, bool allowUav,
			const void* initialData = nullptr, const wchar_t* debugName = nullptr);

		// Create GPU-local Typed Buffer (e.g. Buffer<float4> / RWBuffer<uint4> + optional scalar R32_UINT UAV)
		bool CreateTyped(uint32_t elemCount, DXGI_FORMAT format, bool allowUav, bool allowScalarUintUav = false,
			const wchar_t* debugName = nullptr);

		void Destroy(uint64_t retireFenceValue = 0);

		ID3D12Resource*           GetResource() const { return m_alloc.resource; }
		D3D12_GPU_VIRTUAL_ADDRESS GetGpuAddress() const { return m_gpuAddr; }
		uint64_t                  GetSizeBytes() const { return m_sizeBytes; }
		uint64_t                  GetSize() const { return m_sizeBytes; }
		uint32_t                  GetStride() const { return m_stride; }
		void*                     GetMappedPtr() const { return m_mappedPtr; }
		SDescriptorIndex          GetSrvIndex() const { return m_srvIndex; }
		SDescriptorIndex          GetUavIndex() const { return m_uavIndex; }
		SDescriptorIndex          GetScalarUavIndex() const { return m_scalarUavIndex; }
		D3D12_RESOURCE_STATES     GetState() const { return m_state; }
		void                      SetState(D3D12_RESOURCE_STATES st) { m_state = st; }
		bool                      IsValid() const { return m_alloc.IsValid(); }

		void UpdateDynamic(const void* data, uint64_t sizeBytes, uint64_t dstOffset = 0)
		{
			if (m_mappedPtr && data && dstOffset + sizeBytes <= m_sizeBytes)
				memcpy(static_cast<uint8_t*>(m_mappedPtr) + dstOffset, data, static_cast<size_t>(sizeBytes));
		}

		void GetDesc(SDx12BufferDesc* desc) const
		{
			if (!desc) return;
			*desc = {};
			desc->ByteWidth = static_cast<uint32_t>(m_sizeBytes);
			desc->StructureByteStride = m_stride;
		}

	private:
		std::atomic<uint32_t>     m_refCount{ 1 };
		SGpuAllocation            m_alloc;
		D3D12_GPU_VIRTUAL_ADDRESS m_gpuAddr = 0;
		uint64_t                  m_sizeBytes = 0;
		uint32_t                  m_stride = 0;
		void*                     m_mappedPtr = nullptr;
		SDescriptorIndex          m_srvIndex;
		SDescriptorIndex          m_uavIndex;
		SDescriptorIndex          m_scalarUavIndex;
		D3D12_RESOURCE_STATES     m_state = D3D12_RESOURCE_STATE_COMMON;
	};

	// Converts legacy X-Ray D3DVERTEXELEMENT9 declarations into DX12 D3D12_INPUT_ELEMENT_DESC
	// and computes the vertex stride & deterministic layout hash.
	uint64_t ConvertVertexDeclaration(
		const D3DVERTEXELEMENT9* declIn,
		std::vector<D3D12_INPUT_ELEMENT_DESC>& declOut,
		uint32_t& outStride);
}
