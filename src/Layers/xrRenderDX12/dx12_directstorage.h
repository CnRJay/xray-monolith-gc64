#pragma once

// ============================================================================
// xrRenderDX12 — Microsoft DirectStorage Runtime Bridge (CDx12DirectStorage)
// ============================================================================
// Dynamically loads dstorage.dll (no hard import dependency) and exposes
// GPU-direct NVMe File + Memory queues for zero-CPU-copy DDS texture streaming.

#if defined(USE_DX12)

#include "../../3rd party/directstorage/include/dstorage.h"
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace xrDX12
{
	class CDx12DirectStorage
	{
	public:
		static CDx12DirectStorage& Instance();

		bool Init(ID3D12Device* device);
		void Shutdown();

		bool IsAvailable() const { return m_available.load(std::memory_order_acquire); }

		// Opens a loose file for DirectStorage BypassIO reads (safe from background worker threads)
		bool OpenFile(const char* ansiPath, Microsoft::WRL::ComPtr<IDStorageFile>& outFile);

		// Enqueues a direct NVMe file -> GPU texture subresource upload (256-byte row-aligned mip)
		void EnqueueFileTextureRegion(
			IDStorageFile* file,
			uint64_t fileOffset,
			uint32_t byteSize,
			ID3D12Resource* dstTex,
			uint32_t subresourceIndex,
			uint32_t width,
			uint32_t height);

		// Enqueues a memory buffer -> GPU texture subresource upload (256-byte row-aligned footprint)
		void EnqueueMemoryTextureRegion(
			const void* srcData,
			uint32_t byteSize,
			ID3D12Resource* dstTex,
			uint32_t subresourceIndex,
			uint32_t width,
			uint32_t height);

		// Submits queued file/memory requests and returns the monotonic fence value to poll
		uint64_t SubmitFileQueue(uint32_t* outStatusSlot = nullptr);
		uint64_t SubmitMemoryQueue(uint32_t* outStatusSlot = nullptr);

		bool DidFileBatchSucceed(uint32_t statusSlot) const;
		bool DidMemoryBatchSucceed(uint32_t statusSlot) const;

		uint64_t GetCompletedFileFence() const;
		uint64_t GetCompletedMemoryFence() const;

		// Blocks CPU until all in-flight DirectStorage requests complete (device shutdown/reset)
		void FlushAll();

		// Checks and logs any DirectStorage queue error records (non-blocking); returns total failure count observed
		uint32_t PollErrors();

		void GetTelemetry(
			bool& outAvailable,
			uint32_t& outFileRequests,
			uint32_t& outMemRequests,
			uint64_t& outFileBytes,
			uint64_t& outMemBytes) const;

	private:
		CDx12DirectStorage() = default;
		~CDx12DirectStorage() { Shutdown(); }

		static constexpr uint32_t                    kStatusSlots = 64;

		HMODULE                                      m_dll = nullptr;
		Microsoft::WRL::ComPtr<IDStorageFactory>     m_factory;
		Microsoft::WRL::ComPtr<IDStorageQueue>       m_fileQueue;
		Microsoft::WRL::ComPtr<IDStorageQueue>       m_memQueue;
		Microsoft::WRL::ComPtr<IDStorageStatusArray> m_fileStatusArray;
		Microsoft::WRL::ComPtr<IDStorageStatusArray> m_memStatusArray;
		Microsoft::WRL::ComPtr<ID3D12Fence>          m_fileFence;
		Microsoft::WRL::ComPtr<ID3D12Fence>          m_memFence;
		HANDLE                                       m_fenceEvent = nullptr;
		HANDLE                                       m_fileErrorEvent = nullptr;
		HANDLE                                       m_memErrorEvent = nullptr;

		mutable std::mutex                           m_submitMutex;
		std::atomic<bool>                            m_available{ false };
		std::atomic<uint64_t>                        m_nextFileFence{ 0 };
		std::atomic<uint64_t>                        m_nextMemFence{ 0 };
		std::atomic<uint32_t>                        m_totalFileRequests{ 0 };
		std::atomic<uint32_t>                        m_totalMemRequests{ 0 };
		std::atomic<uint64_t>                        m_totalFileBytes{ 0 };
		std::atomic<uint64_t>                        m_totalMemBytes{ 0 };
	};
}

#endif // USE_DX12
