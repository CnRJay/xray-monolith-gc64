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

		// Defer release of a D3D12MA allocation or raw COM object (placed resource / heap) until GPU completes retireFenceValue
		void DeferRelease(SGpuAllocation& alloc, uint64_t retireFenceValue);
		void DeferReleaseObject(IUnknown* obj, uint64_t retireFenceValue);
		void ReclaimCompleted(uint64_t completedFenceValue);

		// Per-frame linear upload ring for constant buffers (256B aligned), UI vertices, and indices
		void         ResetFrameUploadRing(uint32_t frameSlot);
		SUploadSlice AllocateUpload(uint32_t frameSlot, uint64_t sizeBytes, uint64_t alignment = 256);

		// One-shot temporary upload buffer (e.g. for texture staging via Copy Queue)
		bool CreateStagingBuffer(uint64_t sizeBytes, SGpuAllocation& outAlloc, void** outMappedPtr);

		D3D12MA::Allocator* GetMaAllocator() const { return m_allocator; }
		void GetStats(uint64_t& outAllocatedBytes, uint64_t& outBudgetBytes) const;
		// Video memory held by this allocator: bytes in live resources, and bytes reserved from the driver
		void GetOwnUsage(uint64_t& outLiveBytes, uint64_t& outReservedBytes) const;
		// Writes every live allocation with its name and size as JSON
		bool DumpAllocations(const char* path) const;
		void GetFrameUploadUsage(uint32_t frameSlot, uint64_t& outBytes, uint32_t& outOverflowSlabs) const;

	private:
		CDx12Allocator() = default;

		struct SDeferredRelease
		{
			D3D12MA::Allocation* allocation = nullptr;
			IUnknown*            comObject  = nullptr;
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

	// ========================================================================
	// Transient Placed-Heap Aliasing (CDx12TransientHeap)
	// ========================================================================
	// Places non-overlapping intermediate UAV/SRV scratch textures on a single
	// DEFAULT ID3D12Heap so passes like XeGTAO, Contact Shadows, GGX SSR, and
	// Karis Bloom share physical VRAM with zero visual difference.
	class CDx12TransientHeap
	{
	public:
		CDx12TransientHeap() = default;
		~CDx12TransientHeap() { Destroy(0); }

		CDx12TransientHeap(const CDx12TransientHeap&) = delete;
		CDx12TransientHeap& operator=(const CDx12TransientHeap&) = delete;

		bool Create(const char* name, uint64_t sizeBytes,
			D3D12_HEAP_FLAGS flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES);
		void Destroy(uint64_t retireFenceValue = 0);

		bool CreatePlacedResource(
			uint64_t heapOffset,
			const D3D12_RESOURCE_DESC& desc,
			D3D12_RESOURCE_STATES initialState,
			const D3D12_CLEAR_VALUE* clearVal,
			Microsoft::WRL::ComPtr<ID3D12Resource>& outRes,
			const wchar_t* debugName = nullptr);

		void ReportLogicalBytes(uint64_t totalUnaliasedBytes);

		bool         IsValid() const { return m_heap != nullptr; }
		ID3D12Heap*  GetHeap() const { return m_heap.Get(); }
		uint64_t     GetHeapSizeBytes() const { return m_heapSizeBytes; }
		uint64_t     GetLogicalBytes() const { return m_logicalBytes; }
		uint64_t     GetSavedBytes() const { return (m_logicalBytes > m_heapSizeBytes) ? (m_logicalBytes - m_heapSizeBytes) : 0; }

		static void GetGlobalStats(uint64_t& outPhysicalBytes, uint64_t& outLogicalBytes, uint64_t& outSavedBytes);

	private:
		Microsoft::WRL::ComPtr<ID3D12Heap> m_heap;
		uint64_t                           m_heapSizeBytes = 0;
		uint64_t                           m_logicalBytes = 0;
	};
}
