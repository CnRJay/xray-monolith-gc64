#pragma once

// ============================================================================
// xrRenderDX12 — Device, Multi-Queue Scheduler & SM 6.6 Bindless Heap Seam
// ============================================================================

#include "dx12_rhi_types.h"

#if defined(USE_DX12)
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#endif

#include <atomic>
#include <mutex>
#include <vector>

namespace xrDX12
{
	// Lock-free / mutex-guarded free-list allocator for shader-visible descriptors.
	// Backs SM 6.6 ResourceDescriptorHeap[] (CBV/SRV/UAV) and SamplerDescriptorHeap[].
	class CBindlessDescriptorHeap
	{
	public:
		bool Init(uint32_t capacity, bool isSamplerHeap);
		void Shutdown();

		SDescriptorIndex Allocate();
		void FreeDeferred(SDescriptorIndex idx, uint64_t retireFenceValue);
		void ReclaimCompleted(uint64_t completedFenceValue);

		uint32_t GetCapacity() const { return m_capacity; }
		uint32_t GetAllocatedCount() const { return m_allocatedCount.load(std::memory_order_relaxed); }

	private:
		struct SPendingFree
		{
			uint32_t index;
			uint64_t fenceValue;
		};

		uint32_t                  m_capacity = 0;
		bool                      m_isSamplerHeap = false;
		std::atomic<uint32_t>     m_allocatedCount{0};
		std::mutex                m_mutex;
		std::vector<uint32_t>     m_freeList;
		std::vector<SPendingFree> m_deferredFrees;
	};

	// Core DX12 Device & Multi-Queue Host (Direct + AsyncCompute + Copy)
	// with DXGI 1.6 waitable swapchain and DXGI VRAM budget queries.
	class CDx12Device
	{
	public:
		static CDx12Device& Instance();

		bool Create(void* hwnd, uint32_t width, uint32_t height, bool windowed, bool enableDebugLayer);
		void Destroy();

		// Waitable swapchain low-latency pacing (matches Milestone 9 contract).
		void WaitForFrameLatencyObject();
		void BeginFrame();
		void Present(uint32_t syncInterval, uint32_t presentFlags);

		// Multi-queue timeline fence signaling & cross-queue synchronization.
		uint64_t SignalQueue(EQueueType queue);
		void     WaitQueueOnFence(EQueueType waitingQueue, EQueueType signaledQueue, uint64_t fenceValue);
		void     WaitForCpu(EQueueType queue, uint64_t fenceValue);
		void     FlushAllQueues();

		uint32_t                   GetFrameIndex() const { return m_frameIndex; }
		const SDeviceCapabilities& GetCaps() const { return m_caps; }
		CBindlessDescriptorHeap&   GetSrvUavHeap() { return m_srvUavHeap; }
		CBindlessDescriptorHeap&   GetSamplerHeap() { return m_samplerHeap; }

	private:
		CDx12Device() = default;

		SDeviceCapabilities     m_caps{};
		uint32_t                m_frameIndex = 0;
		uint64_t                m_frameFenceValues[kMaxFramesInFlight]{};
		CBindlessDescriptorHeap m_srvUavHeap;
		CBindlessDescriptorHeap m_samplerHeap;
	};
}
