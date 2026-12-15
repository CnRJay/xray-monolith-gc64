#pragma once

// ============================================================================
// xrRenderDX12 — Descriptor Heap Management (Bindless + Per-Frame Ring + RTV/DSV)
// ============================================================================

#include "dx12_rhi_types.h"

#if defined(USE_DX12)
#include <d3d12.h>
#include <wrl/client.h>
#endif

#include <atomic>
#include <mutex>
#include <vector>

namespace xrDX12
{
	struct SDescriptorSlice
	{
		uint32_t                    startIndex = kInvalidDescriptor;
		uint32_t                    count = 0;
#if defined(USE_DX12)
		D3D12_CPU_DESCRIPTOR_HANDLE cpuStart{};
		D3D12_GPU_DESCRIPTOR_HANDLE gpuStart{};
#endif
		bool IsValid() const { return startIndex != kInvalidDescriptor && count > 0; }
	};

	// Shader-visible descriptor heap supporting:
	//   - Persistent bindless region [0 .. persistentCapacity - 1] (free-list + deferred fence retire)
	//   - Per-frame linear ring region [persistentCapacity .. totalCapacity - 1] for legacy SM 5.0 tables
	class CBindlessDescriptorHeap
	{
	public:
		bool Init(ID3D12Device* device, uint32_t totalCapacity, uint32_t persistentCapacity, bool isSamplerHeap);
		void Shutdown();

		// Persistent bindless slot allocation (CTexture, RT SRV/UAV, StructuredBuffer, ImGui fonts)
		SDescriptorIndex Allocate();
		void FreeDeferred(SDescriptorIndex idx, uint64_t retireFenceValue);
		void ReclaimCompleted(uint64_t completedFenceValue);

		// Per-frame transient descriptor table allocation (legacy FXC SM 5.0 draws)
		void ResetFrameRing(uint32_t frameSlot);
		SDescriptorSlice AllocateFrameTable(uint32_t frameSlot, uint32_t count);

		// Persistent contiguous block from the upper region [persistentCapacity .. capacity - 1]
		// Used by the sampler heap for hash-cached 16-slot ModCompat sampler tables (never overflows 2048 cap).
		SDescriptorSlice AllocatePersistentTable(uint32_t count);

		// Handle lookup
		D3D12_CPU_DESCRIPTOR_HANDLE GetCpuHandle(uint32_t index) const;
		D3D12_CPU_DESCRIPTOR_HANDLE GetCpuMirrorHandle(uint32_t index) const;
		D3D12_GPU_DESCRIPTOR_HANDLE GetGpuHandle(uint32_t index) const;
		uint32_t IndexFromCpuHandle(D3D12_CPU_DESCRIPTOR_HANDLE handle) const;

		// Write descriptor to BOTH shader-visible bindless heap AND non-shader-visible CPU mirror
		void WriteSrv(ID3D12Device* device, uint32_t index, ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc);
		void WriteUav(ID3D12Device* device, uint32_t index, ID3D12Resource* res, ID3D12Resource* counter, const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc);
		void WriteSampler(ID3D12Device* device, uint32_t index, const D3D12_SAMPLER_DESC* desc);

		// Legal DX12 CopyDescriptorsSimple from CPU mirror -> shader-visible frame-ring table slot
		void CopyPersistentTo(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE dstShaderVisible, uint32_t srcPersistentIndex) const;

		ID3D12DescriptorHeap* GetHeap() const { return m_heap.Get(); }
		uint32_t GetDescriptorSize() const { return m_descriptorSize; }
		uint32_t GetCapacity() const { return m_capacity; }
		uint32_t GetPersistentCapacity() const { return m_persistentCapacity; }
		uint32_t GetAllocatedCount() const { return m_allocatedCount.load(std::memory_order_relaxed); }

	private:
		struct SPendingFree
		{
			uint32_t index;
			uint64_t fenceValue;
		};

		Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_heap;
		Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_cpuMirrorHeap;
		D3D12_CPU_DESCRIPTOR_HANDLE                  m_cpuStart{};
		D3D12_CPU_DESCRIPTOR_HANDLE                  m_cpuMirrorStart{};
		D3D12_GPU_DESCRIPTOR_HANDLE                  m_gpuStart{};
		uint32_t                                     m_descriptorSize = 0;
		uint32_t                                     m_capacity = 0;
		uint32_t                                     m_persistentCapacity = 0;
		uint32_t                                     m_ringPerFrame = 0;
		bool                                         m_isSamplerHeap = false;
		std::atomic<uint32_t>                        m_allocatedCount{0};
		uint32_t                                     m_frameRingCursor[kMaxFramesInFlight]{};
		uint32_t                                     m_persistentTableCursor = 0;
		std::mutex                                   m_mutex;
		std::vector<uint32_t>                        m_freeList;
		std::vector<SPendingFree>                    m_deferredFrees;
	};

	// CPU-only descriptor heap for RTVs or DSVs (non-shader-visible)
	class CCpuDescriptorHeap
	{
	public:
		bool Init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t capacity);
		void Shutdown();

		uint32_t Allocate();
		void Free(uint32_t index);
		void FreeDeferred(uint32_t index, uint64_t retireFenceValue);
		void ReclaimCompleted(uint64_t completedFenceValue);

		D3D12_CPU_DESCRIPTOR_HANDLE GetCpuHandle(uint32_t index) const;
		uint32_t GetCapacity() const { return m_capacity; }

	private:
		struct SPendingFree
		{
			uint32_t index;
			uint64_t fenceValue;
		};

		Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_heap;
		D3D12_CPU_DESCRIPTOR_HANDLE                  m_cpuStart{};
		uint32_t                                     m_descriptorSize = 0;
		uint32_t                                     m_capacity = 0;
		std::mutex                                   m_mutex;
		std::vector<uint32_t>                        m_freeList;
		std::vector<SPendingFree>                    m_deferredFrees;
	};
}
