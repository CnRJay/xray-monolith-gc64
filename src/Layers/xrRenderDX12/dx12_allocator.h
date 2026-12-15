#pragma once

// ============================================================================
// xrRenderDX12 — AMD D3D12MA v3.3.0 Allocator & Per-Frame GPU Upload Ring
// ============================================================================

#include "dx12_rhi_types.h"

#if defined(USE_DX12)
#include <d3d12.h>
#include <wrl/client.h>
#define D3D12MA_D3D12_HEADERS_ALREADY_INCLUDED
#include "../../3rd party/D3D12MA/D3D12MemAlloc.h"
#endif

#include <cstdint>
#include <mutex>
#include <vector>

namespace xrDX12
{
	struct SGpuAllocation
	{
		D3D12MA::Allocation* allocation = nullptr;
		ID3D12Resource*      resource = nullptr;
		uint64_t             sizeBytes = 0;

		bool IsValid() const { return resource != nullptr; }
		void Reset()
		{
			if (allocation)
			{
				allocation->Release();
				allocation = nullptr;
			}
			resource = nullptr;
			sizeBytes = 0;
		}
	};

	struct SUploadSlice
	{
		void*                     cpuPtr = nullptr;
		D3D12_GPU_VIRTUAL_ADDRESS gpuAddr = 0;
		ID3D12Resource*           resource = nullptr;
		uint64_t                  offset = 0;
		uint64_t                  size = 0;

		bool IsValid() const { return cpuPtr != nullptr && resource != nullptr; }
	};

	class CDx12Allocator
	{
	public:
		static CDx12Allocator& Instance();

		bool Init(ID3D12Device* device, IDXGIAdapter* adapter, uint64_t uploadRingBytesPerFrame = 64ull * 1024ull * 1024ull);
		void Shutdown();

		// Allocate GPU-local (DEFAULT) or CPU-visible (UPLOAD / READBACK) resources via D3D12MA
		bool CreateResource(
			const D3D12_RESOURCE_DESC& resDesc,
			D3D12_HEAP_TYPE heapType,
			D3D12_RESOURCE_STATES initialState,
			const D3D12_CLEAR_VALUE* clearValue,
			SGpuAllocation& outAlloc,
			const wchar_t* debugName = nullptr);

		// Defer release of a D3D12MA allocation until the GPU completes retireFenceValue
		void DeferRelease(SGpuAllocation& alloc, uint64_t retireFenceValue);
		void ReclaimCompleted(uint64_t completedFenceValue);

		// Per-frame linear upload ring for constant buffers (256B aligned), UI vertices, and indices
		void         ResetFrameUploadRing(uint32_t frameSlot);
		SUploadSlice AllocateUpload(uint32_t frameSlot, uint64_t sizeBytes, uint64_t alignment = 256);

		// One-shot temporary upload buffer (e.g. for texture staging via Copy Queue)
		bool CreateStagingBuffer(uint64_t sizeBytes, SGpuAllocation& outAlloc, void** outMappedPtr);

		D3D12MA::Allocator* GetMaAllocator() const { return m_allocator; }
		void GetStats(uint64_t& outAllocatedBytes, uint64_t& outBudgetBytes) const;
		void GetFrameUploadUsage(uint32_t frameSlot, uint64_t& outBytes, uint32_t& outOverflowSlabs) const;

	private:
		CDx12Allocator() = default;

		struct SDeferredRelease
		{
			D3D12MA::Allocation* allocation = nullptr;
			uint64_t             fenceValue = 0;
		};

		struct SFrameRing
		{
			SGpuAllocation            buffer;
			uint8_t*                  mappedBase = nullptr;
			D3D12_GPU_VIRTUAL_ADDRESS gpuBase = 0;
			uint64_t                  capacity = 0;
			uint64_t                  cursor = 0;
			std::vector<SFrameRing>   overflowSlabs;
		};

		D3D12MA::Allocator*           m_allocator = nullptr;
		SFrameRing                    m_rings[kMaxFramesInFlight]{};
		mutable std::mutex            m_uploadMutex;
		std::mutex                    m_mutex;
		std::vector<SDeferredRelease> m_deferredReleases;
	};
}
