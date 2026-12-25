#pragma once

// ============================================================================
// xrRenderDX12 — Device, Multi-Queue Scheduler & Waitable Swapchain Host
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"
#include "dx12_descriptors.h"
#include "dx12_barriers.h"

#if defined(USE_DX12)
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#endif

#include <atomic>
#include <cstdint>
#include <mutex>

namespace xrDX12
{
	class CDx12Device
	{
	public:
		static CDx12Device& Instance();

		// Static DX12 support probe (called by SupportsDX12Rendering() before device creation).
		static bool ProbeSupport();

		bool Create(void* hwnd, uint32_t width, uint32_t height, bool windowed, bool enableDebugLayer);
		void Destroy();

		bool Resize(uint32_t width, uint32_t height, bool windowed);
		bool SwitchMonitor(void* hTargetMonitor, void* hwnd, uint32_t screenMode, uint32_t& outW, uint32_t& outH);

		// Waitable swapchain low-latency pacing (Milestone 9 contract).
		void WaitForFrameLatencyObject();
		bool BeginFrame();
		void ClearBackBuffer(const float rgba[4], float depth = 1.0f, uint8_t stencil = 0);
		void BindBackBuffer();
		void EndFrameAndPresent(uint32_t syncInterval, uint32_t presentFlags);

		// Multi-queue timeline fence signaling & cross-queue synchronization.
		uint64_t SignalQueue(EQueueType queue);
		uint64_t GetCompletedFence(EQueueType queue) const;
		void     WaitQueueOnFence(EQueueType waitingQueue, EQueueType signaledQueue, uint64_t fenceValue);
		void     WaitForCpu(EQueueType queue, uint64_t fenceValue);
		void     FlushAllQueues();

		// Immediate one-shot command execution on Direct or Copy queue (startup/texture uploads)
		ID3D12GraphicsCommandList* BeginImmediateCommands(EQueueType queue = EQueueType::Direct);
		uint64_t                   EndImmediateCommands(EQueueType queue = EQueueType::Direct, bool waitForCpu = true);

		// Zero-stall upload helper: records directly onto the active frame command list when called
		// on the frame thread during a frame (zero GPU wait!), or batches into an 8-slot async Direct
		// upload pool outside frames (submits every 64 ops / 32 MB with zero per-resource CPU stall).
		static constexpr uint32_t  kUploadBatchSlots = 8;
		ID3D12GraphicsCommandList* BeginUploadCommands(bool& outInlineOnFrame);
		void                       EndUploadCommands(bool inlineOnFrame, SGpuAllocation& stagingAlloc, uint64_t stagingBytes = 0);
		void                       FlushUploadBatch(bool waitForCpu = false);

		// Async Compute Queue overlap helpers (splits Direct list, runs AsyncCompute in parallel, syncs on demand)
		bool                       IsAsyncComputeAvailable() const;
		ID3D12GraphicsCommandList* BeginAsyncComputeFromDirect();
		uint64_t                   EndAsyncCompute();
		void                       SyncDirectAfterAsyncFence(uint64_t targetFence);
		void                       SyncDirectAfterAsyncCompute();
		bool                       HasPendingAsyncCompute() const { return m_pendingAsyncFence != 0; }
		uint64_t                   GetPendingAsyncFence() const { return m_pendingAsyncFence; }
		bool                       HasDirectWaitedFor(uint64_t asyncFence) const { return asyncFence <= m_directWaitedAsyncFence; }
		uint32_t                   GetLastFrameAsyncDispatches() const { return m_lastFrameAsyncDispatches; }
		void                       NoteAsyncComputeDispatch() { m_asyncDispatchesThisFrame.fetch_add(1, std::memory_order_relaxed); }
		ID3D12GraphicsCommandList* GetComputeCmdList() const { return m_computeCmdList.Get(); }

		// Non-blocking Copy Queue batch pool (used by CTextureStreamerDX12 for zero-stall DMA uploads)
		static constexpr uint32_t  kCopyBatchSlots = 4;
		ID3D12GraphicsCommandList* BeginAsyncCopyBatch(uint32_t& outSlot);
		uint64_t                   EndAsyncCopyBatch(uint32_t slot);

		// Multi-Threaded DX12 Worker Command List Pool (parallel CPU command recording -> batched ExecuteCommandLists)
		static constexpr uint32_t  kMaxWorkerCmdLists = 4;
		bool                       IsMtCmdListAvailable() const;
		ID3D12GraphicsCommandList* BeginWorkerCommandList(uint32_t slot);
		void                       EndWorkerCommandList(uint32_t slot);
		void                       SubmitWorkerCommandLists(const uint32_t* slots, uint32_t count);
		uint32_t                   GetLastFrameMtWorkerLists() const { return m_lastFrameMtWorkerLists; }

		// Native HDR10 DX12 Swapchain detection & live toggle
		bool                       IsHdr10Supported() const { return m_hdr10Supported; }
		bool                       IsHdr10Active() const { return m_hdr10Active; }
		void                       SyncHdr10State();

		// Video mode list population for X-Ray's vid_mode_token
		void FillVidModeList();
		void FreeVidModeList();

		// Hardware & state getters
		bool IsCreated() const { return m_device != nullptr; }
		bool IsFrameActive() const { return m_frameActive.load(std::memory_order_acquire); }
		bool IsDeviceRemoved() const { return m_deviceRemoved; }
		void MarkDeviceRemoved(HRESULT reason)
		{
			if (!m_deviceRemoved)
			{
				m_deviceRemoved = true;
				Msg("! [DX12] Device marked REMOVED (reason=0x%08X) — suppressing further PSO retries.", reason);
			}
		}
		bool IsFullscreen() const { return !m_windowed; }

		ID3D12Device*               GetDevice() const { return m_device.Get(); }
		ID3D12Device5*              GetDevice5() const { return m_device5.Get(); }
		ID3D12Device8*              GetDevice8() const { return m_device8.Get(); }
		ID3D12Device10*             GetDevice10() const { return m_device10.Get(); }
		IDXGIAdapter4*              GetAdapter() const { return m_adapter.Get(); }
		IDXGIFactory6*              GetFactory() const { return m_factory.Get(); }
		IDXGISwapChain4*            GetSwapChain() const { return m_swapChain.Get(); }
		ID3D12CommandQueue*         GetQueue(EQueueType q) const;
		ID3D12GraphicsCommandList*  GetCommandList() const { return m_directCmdList.Get(); }
		ID3D12GraphicsCommandList7* GetCommandList7() const { return m_directCmdList7.Get(); }

		ID3D12Resource*             GetCurrentBackBuffer() const;
		ID3D12Resource*             GetLastPresentedBackBuffer() const;
		ID3D12Resource*             GetMainDepthResource() const { return m_depthBuffer.Get(); }
		D3D12_CPU_DESCRIPTOR_HANDLE GetCurrentBackBufferRtv() const;
		D3D12_CPU_DESCRIPTOR_HANDLE GetMainDepthDsv() const;
		D3D12_CPU_DESCRIPTOR_HANDLE GetDepthDsv() const { return GetMainDepthDsv(); }
		DXGI_FORMAT                 GetBackBufferFormat() const { return m_backBufferFormat; }
		DXGI_FORMAT                 GetDepthFormat() const { return m_depthFormat; }

		uint32_t                   GetWidth() const { return m_width; }
		uint32_t                   GetHeight() const { return m_height; }
		uint32_t                   GetFrameIndex() const { return m_frameIndex; }
		uint32_t                   GetBackBufferIndex() const { return m_backBufferIndex; }
		uint64_t                   GetGlobalFrameNumber() const { return m_globalFrameNumber; }
		uint64_t                   GetCurrentFrameFenceTarget() const;
		uint64_t                   GetSafeReclaimFence() const;
		uint64_t                   GetFrameSlotFence(uint32_t slot) const { return (slot < kMaxFramesInFlight) ? m_frameFenceValues[slot].load(std::memory_order_acquire) : 0; }
		uint64_t                   GetFrameSlotTarget(uint32_t slot) const { return (slot < kMaxFramesInFlight) ? m_frameFenceTargets[slot].load(std::memory_order_acquire) : 0; }
		const SDeviceCapabilities& GetCaps() const { return m_caps; }
		const DXGI_ADAPTER_DESC3&  GetAdapterDesc() const { return m_adapterDesc; }

		CBindlessDescriptorHeap&   GetSrvUavHeap() { return m_srvUavHeap; }
		CBindlessDescriptorHeap&   GetSamplerHeap() { return m_samplerHeap; }
		CCpuDescriptorHeap&        GetRtvHeap() { return m_rtvHeap; }
		CCpuDescriptorHeap&        GetDsvHeap() { return m_dsvHeap; }

		// Batched & Enhanced Barrier API (coalesces consecutive barriers per command list)
		bool                 IsEnhancedBarriersActive() const;
		CDx12BarrierBatcher& GetDirectBarrierBatcher() { return m_directBarriers; }
		CDx12BarrierBatcher& GetComputeBarrierBatcher() { return m_computeBarriers; }
		const CDx12BarrierBatcher& GetDirectBarrierBatcher() const { return m_directBarriers; }
		const CDx12BarrierBatcher& GetComputeBarrierBatcher() const { return m_computeBarriers; }

		void QueueTransition(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res,
			D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
			bool isBuffer = false, bool isDepth = false,
			uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
		void QueueTransition(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res,
			EResourceState beforeState, EResourceState afterState,
			bool isDepth = false, uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
		void QueueUavBarrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res = nullptr);
		void QueueAliasingBarrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* beforeRes, ID3D12Resource* afterRes);
		void FlushBarriers(ID3D12GraphicsCommandList* cmdList);

		// Transition helper (routes through per-command-list barrier batcher)
		void TransitionTexture(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res,
			EResourceState beforeState, EResourceState afterState, bool isDepth = false);
		void EnsureMainDepthWrite();

		// DXGI 1.4 live VRAM query
		void QueryVramBudget(uint64_t& outUsageBytes, uint64_t& outBudgetBytes) const;
		// Same, minus the free space inside heaps we already hold. Freed textures land there and new ones reuse it,
		// so counting it as used makes the streamer throw textures out without getting anything back.
		void QueryVramPressure(uint64_t& outUsageBytes, uint64_t& outBudgetBytes) const;

		// Zero-stall GPU pass timestamp profiler (3-frame ring readback)
		static constexpr uint32_t kMaxGpuTimestamps = 64;
		// Safe from worker threads when they pass the direct queue command list they are recording
		void WriteGpuTimestamp(uint32_t slot, ID3D12GraphicsCommandList* cmdList = nullptr);
		bool GetLastGpuTimestampMs(uint32_t startSlot, uint32_t endSlot, double& outMs) const;
		bool IsDebugLayerEnabled() const { return m_debugLayerEnabled; }

	private:
		CDx12Device() = default;

		struct SQueueContext
		{
			Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
			Microsoft::WRL::ComPtr<ID3D12Fence>        fence;
			HANDLE                                     fenceEvent = nullptr;
			std::mutex                                 waitMutex;
			std::mutex                                 submitMutex;
			std::atomic<uint64_t>                      nextFenceValue{1};
		};

		bool SelectAdapterAndOutput(void* hTargetMonitor);
		void DetectCapabilities();
		void DetectHdr10OutputSupport();
		void ApplySwapChainColorSpace();
		bool CreateQueues();
		bool CreateDescriptorHeaps();
		void PopulateDefaultSamplers();
		bool CreateSwapChainResources();
		void ReleaseSwapChainResources();
		bool CreateCommandContexts();
		void CreateTimestampProfiler();
		void DrainDebugInfoQueue();
		void FlushUploadBatchLocked(bool waitForCpu);
		uint64_t ExecuteAndSignalQueue(EQueueType queue, ID3D12CommandList* const* lists, uint32_t count);

		Microsoft::WRL::ComPtr<IDXGIFactory6>               m_factory;
		Microsoft::WRL::ComPtr<IDXGIAdapter4>               m_adapter;
		Microsoft::WRL::ComPtr<IDXGIOutput>                 m_output;
		Microsoft::WRL::ComPtr<ID3D12Device>                m_device;
		Microsoft::WRL::ComPtr<ID3D12Device5>               m_device5;
		Microsoft::WRL::ComPtr<ID3D12Device8>               m_device8;
		Microsoft::WRL::ComPtr<ID3D12Device10>              m_device10;
		Microsoft::WRL::ComPtr<IDXGISwapChain4>             m_swapChain;

		SQueueContext                                       m_queues[3];
		Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_directAllocators[kMaxFramesInFlight];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>   m_directCmdList;
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>  m_directCmdList7;

		// Dedicated Async Compute Queue command contexts (per-frame allocators + cmd list)
		Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_computeAllocators[kMaxFramesInFlight];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>   m_computeCmdList;
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>  m_computeCmdList7;
		std::atomic<uint64_t>                               m_computeFrameFenceValues[kMaxFramesInFlight]{};
		uint64_t                                            m_pendingAsyncFence = 0;
		uint64_t                                            m_directWaitedAsyncFence = 0; // newest async fence Direct already waits on
		bool                                                m_asyncComputeOpen = false;
		std::atomic<uint32_t>                               m_asyncDispatchesThisFrame{ 0 };
		uint32_t                                            m_lastFrameAsyncDispatches = 0;

		// Non-blocking Copy Queue DMA batch ring
		Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_copyBatchAllocators[kCopyBatchSlots];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>   m_copyBatchCmdLists[kCopyBatchSlots];
		uint64_t                                            m_copyBatchFences[kCopyBatchSlots]{};
		uint32_t                                            m_copyBatchCursor = 0;

		// Per-queue barrier batchers
		CDx12BarrierBatcher                                 m_directBarriers;
		CDx12BarrierBatcher                                 m_computeBarriers;

		// Multi-threaded Direct worker command list pool
		Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_workerAllocators[kMaxFramesInFlight][kMaxWorkerCmdLists];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>   m_workerCmdLists[kMaxWorkerCmdLists];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>  m_workerCmdLists7[kMaxWorkerCmdLists];
		CDx12BarrierBatcher                                 m_workerBarriers[kMaxWorkerCmdLists];
		bool                                                m_workerCmdOpen[kMaxWorkerCmdLists]{};
		uint32_t                                            m_mtWorkerListsThisFrame = 0;
		uint32_t                                            m_lastFrameMtWorkerLists = 0;

		// One-shot immediate command contexts (Direct & Copy)
		Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_immAllocators[3];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>   m_immCmdLists[3];
		uint64_t                                            m_immFenceValues[3]{};
		std::mutex                                          m_immMutex;
		uint32_t                                            m_frameThreadId = 0;

		// Rotating async upload batch pool (eliminates per-texture / per-buffer GPU fence stalls on load)
		Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_uploadBatchAllocators[kUploadBatchSlots];
		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>   m_uploadBatchCmdLists[kUploadBatchSlots];
		uint64_t                                            m_uploadBatchFences[kUploadBatchSlots]{};
		uint32_t                                            m_uploadBatchCursor = 0;
		uint32_t                                            m_uploadBatchSlot = 0;
		bool                                                m_uploadBatchOpen = false;
		uint32_t                                            m_uploadBatchOps = 0;
		uint64_t                                            m_uploadBatchBytes = 0;
		std::vector<SGpuAllocation>                         m_uploadBatchStaging;
		std::mutex                                          m_uploadBatchMutex;

		// Swapchain backbuffers & main DSV
		Microsoft::WRL::ComPtr<ID3D12Resource>              m_backBuffers[kMaxFramesInFlight];
		uint32_t                                            m_backBufferRtvSlots[kMaxFramesInFlight] = { kInvalidDescriptor, kInvalidDescriptor, kInvalidDescriptor };
		Microsoft::WRL::ComPtr<ID3D12Resource>              m_depthBuffer;
		uint32_t                                            m_depthDsvSlot = kInvalidDescriptor;
		bool                                                m_depthNeedsInitialTransition = false;

		HANDLE                                              m_frameLatencyWaitable = nullptr;
		std::atomic<bool>                                   m_waitableTokenHeld{ false };
		void*                                               m_hwnd = nullptr;
		uint32_t                                            m_width = 0;
		uint32_t                                            m_height = 0;
		bool                                                m_windowed = true;
		bool                                                m_debugLayerEnabled = false;
		std::atomic<bool>                                   m_frameActive{ false };
		bool                                                m_deviceRemoved = false;
		DXGI_FORMAT                                         m_backBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
		DXGI_FORMAT                                         m_depthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
		bool                                                m_hdr10Supported = false;
		bool                                                m_hdr10Active = false;

		SDeviceCapabilities                                 m_caps{};
		DXGI_ADAPTER_DESC3                                  m_adapterDesc{};
		uint32_t                                            m_frameIndex = 0;
		uint32_t                                            m_backBufferIndex = 0;
		uint32_t                                            m_lastPresentedBackBufferIndex = 0;
		uint64_t                                            m_globalFrameNumber = 0;
		std::atomic<uint64_t>                               m_frameFenceValues[kMaxFramesInFlight]{};
		std::atomic<uint64_t>                               m_frameFenceTargets[kMaxFramesInFlight]{};
		std::atomic<uint64_t>                               m_currentFrameFenceTarget{ 0 };
		std::atomic<uint64_t>                               m_lastDirectFenceSignaled{ 0 };

		CBindlessDescriptorHeap                             m_srvUavHeap;
		CBindlessDescriptorHeap                             m_samplerHeap;
		CCpuDescriptorHeap                                  m_rtvHeap;
		CCpuDescriptorHeap                                  m_dsvHeap;

		// Zero-stall GPU timestamp query ring
		Microsoft::WRL::ComPtr<ID3D12QueryHeap>             m_tsQueryHeap;
		Microsoft::WRL::ComPtr<ID3D12Resource>              m_tsReadback;
		const uint64_t*                                     m_tsMapped = nullptr;
		uint64_t                                            m_gpuTimestampFreq = 0;
		std::atomic<uint64_t>                               m_frameTimestampMask[kMaxFramesInFlight]{}; // one bit per slot written
		uint64_t                                            m_lastCompletedTimestamps[kMaxGpuTimestamps]{};
		uint64_t                                            m_lastCompletedTimestampMask = 0;
	};
}
