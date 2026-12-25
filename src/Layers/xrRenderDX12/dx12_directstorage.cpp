#include "stdafx.h"

#if defined(USE_DX12)

#include "dx12_directstorage.h"
#include "../xrRenderPC_R5/r5_console.h"

#include <string>

using Microsoft::WRL::ComPtr;

namespace xrDX12
{
	CDx12DirectStorage& CDx12DirectStorage::Instance()
	{
		static CDx12DirectStorage s_instance;
		return s_instance;
	}

	bool CDx12DirectStorage::Init(ID3D12Device* device)
	{
		if (m_available.load(std::memory_order_acquire))
			return true;
		if (!device)
			return false;

		if (!m_dll)
		{
			m_dll = LoadLibraryW(L"dstorage.dll");
			if (!m_dll)
			{
				Msg("~ [DX12 DirectStorage] dstorage.dll not found — using DX12 Copy Queue fallback.");
				return false;
			}
		}

		using PFN_DStorageSetConfiguration1 = HRESULT(WINAPI*)(DSTORAGE_CONFIGURATION1 const*);
		using PFN_DStorageGetFactory = HRESULT(WINAPI*)(REFIID, void**);

		auto pSetConfig1 = reinterpret_cast<PFN_DStorageSetConfiguration1>(GetProcAddress(m_dll, "DStorageSetConfiguration1"));
		auto pGetFactory = reinterpret_cast<PFN_DStorageGetFactory>(GetProcAddress(m_dll, "DStorageGetFactory"));
		if (!pGetFactory)
		{
			Msg("! [DX12 DirectStorage] dstorage.dll missing DStorageGetFactory export.");
			return false;
		}

		if (pSetConfig1)
		{
			DSTORAGE_CONFIGURATION1 cfg{};
			cfg.NumSubmitThreads = 0; // Let runtime pick optimal IO threads
			cfg.NumBuiltInCpuDecompressionThreads = 0;
			cfg.ForceMappingLayer = FALSE;
			cfg.DisableBypassIO = FALSE;
			cfg.DisableTelemetry = TRUE;
			cfg.DisableGpuDecompressionMetacommand = FALSE;
			cfg.DisableGpuDecompression = FALSE;
			cfg.ForceFileBuffering = FALSE;
			pSetConfig1(&cfg);
		}

		HRESULT hr = pGetFactory(__uuidof(IDStorageFactory), reinterpret_cast<void**>(m_factory.ReleaseAndGetAddressOf()));
		if (FAILED(hr) || !m_factory)
		{
			Msg("! [DX12 DirectStorage] DStorageGetFactory failed: hr=0x%08X", hr);
			return false;
		}

		// 64 MB staging buffer accommodates large 4K BC7 textures in single DirectStorage requests
		m_factory->SetStagingBufferSize(64u * 1024u * 1024u);

		DSTORAGE_QUEUE_DESC fileDesc{};
		fileDesc.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
		fileDesc.Capacity = 1024;
		fileDesc.Priority = DSTORAGE_PRIORITY_NORMAL;
		fileDesc.Name = "xrDX12_DirectStorage_File";
		fileDesc.Device = device;

		hr = m_factory->CreateQueue(&fileDesc, __uuidof(IDStorageQueue), reinterpret_cast<void**>(m_fileQueue.ReleaseAndGetAddressOf()));
		if (FAILED(hr) || !m_fileQueue)
		{
			Msg("! [DX12 DirectStorage] CreateQueue(FILE) failed: hr=0x%08X", hr);
			Shutdown();
			return false;
		}

		DSTORAGE_QUEUE_DESC memDesc{};
		memDesc.SourceType = DSTORAGE_REQUEST_SOURCE_MEMORY;
		memDesc.Capacity = 1024;
		// DirectStorage contract requires DSTORAGE_PRIORITY_REALTIME for DSTORAGE_REQUEST_SOURCE_MEMORY queues
		memDesc.Priority = DSTORAGE_PRIORITY_REALTIME;
		memDesc.Name = "xrDX12_DirectStorage_Memory";
		memDesc.Device = device;

		hr = m_factory->CreateQueue(&memDesc, __uuidof(IDStorageQueue), reinterpret_cast<void**>(m_memQueue.ReleaseAndGetAddressOf()));
		if (FAILED(hr) || !m_memQueue)
		{
			Msg("! [DX12 DirectStorage] CreateQueue(MEMORY) failed: hr=0x%08X", hr);
			Shutdown();
			return false;
		}

		// Cache queue error events once (closed in Shutdown) and allocate per-batch status arrays
		m_fileErrorEvent = m_fileQueue->GetErrorEvent();
		m_memErrorEvent = m_memQueue->GetErrorEvent();
		m_factory->CreateStatusArray(kStatusSlots, "xrDX12_DS_FileStatus",
			__uuidof(IDStorageStatusArray), reinterpret_cast<void**>(m_fileStatusArray.ReleaseAndGetAddressOf()));
		m_factory->CreateStatusArray(kStatusSlots, "xrDX12_DS_MemStatus",
			__uuidof(IDStorageStatusArray), reinterpret_cast<void**>(m_memStatusArray.ReleaseAndGetAddressOf()));

		if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fileFence))) ||
			FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_memFence))))
		{
			Msg("! [DX12 DirectStorage] CreateFence failed.");
			Shutdown();
			return false;
		}

		m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		m_nextFileFence.store(0, std::memory_order_relaxed);
		m_nextMemFence.store(0, std::memory_order_relaxed);
		m_totalFileRequests.store(0, std::memory_order_relaxed);
		m_totalMemRequests.store(0, std::memory_order_relaxed);
		m_totalFileBytes.store(0, std::memory_order_relaxed);
		m_totalMemBytes.store(0, std::memory_order_relaxed);

		m_available.store(true, std::memory_order_release);
		Msg("* [DX12 DirectStorage] Initialized (NVMe BypassIO File Queue + Memory Queue, 64 MB staging).");
		return true;
	}

	void CDx12DirectStorage::Shutdown()
	{
		if (m_available.load(std::memory_order_acquire))
			FlushAll();

		m_available.store(false, std::memory_order_release);

		{
			std::lock_guard<std::mutex> lock(m_submitMutex);
			if (m_fileQueue) m_fileQueue->Close();
			if (m_memQueue) m_memQueue->Close();
			m_fileQueue.Reset();
			m_memQueue.Reset();
			m_fileStatusArray.Reset();
			m_memStatusArray.Reset();
			m_fileFence.Reset();
			m_memFence.Reset();
			m_factory.Reset();
			if (m_fileErrorEvent)
			{
				CloseHandle(m_fileErrorEvent);
				m_fileErrorEvent = nullptr;
			}
			if (m_memErrorEvent)
			{
				CloseHandle(m_memErrorEvent);
				m_memErrorEvent = nullptr;
			}
			if (m_fenceEvent)
			{
				CloseHandle(m_fenceEvent);
				m_fenceEvent = nullptr;
			}
		}
	}

	bool CDx12DirectStorage::OpenFile(const char* ansiPath, ComPtr<IDStorageFile>& outFile)
	{
		outFile.Reset();
		if (!m_available.load(std::memory_order_acquire) || !m_factory || !ansiPath || !ansiPath[0])
			return false;

		const int wlen = MultiByteToWideChar(CP_ACP, 0, ansiPath, -1, nullptr, 0);
		if (wlen <= 1)
			return false;

		std::wstring wpath(static_cast<size_t>(wlen), L'\0');
		MultiByteToWideChar(CP_ACP, 0, ansiPath, -1, wpath.data(), wlen);

		HRESULT hr = m_factory->OpenFile(wpath.c_str(), __uuidof(IDStorageFile), reinterpret_cast<void**>(outFile.ReleaseAndGetAddressOf()));
		return SUCCEEDED(hr) && outFile != nullptr;
	}

	void CDx12DirectStorage::EnqueueFileTextureRegion(
		IDStorageFile* file,
		uint64_t fileOffset,
		uint32_t byteSize,
		ID3D12Resource* dstTex,
		uint32_t subresourceIndex,
		uint32_t width,
		uint32_t height)
	{
		if (!m_available.load(std::memory_order_acquire) || !file || !dstTex || byteSize == 0)
			return;

		DSTORAGE_REQUEST req{};
		req.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
		req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
		req.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_TEXTURE_REGION;
		req.Source.File.Source = file;
		req.Source.File.Offset = fileOffset;
		req.Source.File.Size = byteSize;
		req.Destination.Texture.Resource = dstTex;
		req.Destination.Texture.SubresourceIndex = subresourceIndex;
		req.Destination.Texture.Region = { 0, 0, 0, width, height, 1 };
		req.UncompressedSize = byteSize;

		std::lock_guard<std::mutex> lock(m_submitMutex);
		if (m_fileQueue)
		{
			m_fileQueue->EnqueueRequest(&req);
			m_totalFileRequests.fetch_add(1, std::memory_order_relaxed);
			m_totalFileBytes.fetch_add(byteSize, std::memory_order_relaxed);
		}
	}

	void CDx12DirectStorage::EnqueueMemoryTextureRegion(
		const void* srcData,
		uint32_t byteSize,
		ID3D12Resource* dstTex,
		uint32_t subresourceIndex,
		uint32_t width,
		uint32_t height)
	{
		if (!m_available.load(std::memory_order_acquire) || !srcData || !dstTex || byteSize == 0)
			return;

		DSTORAGE_REQUEST req{};
		req.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
		req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_MEMORY;
		req.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_TEXTURE_REGION;
		req.Source.Memory.Source = srcData;
		req.Source.Memory.Size = byteSize;
		req.Destination.Texture.Resource = dstTex;
		req.Destination.Texture.SubresourceIndex = subresourceIndex;
		req.Destination.Texture.Region = { 0, 0, 0, width, height, 1 };
		req.UncompressedSize = byteSize;

		std::lock_guard<std::mutex> lock(m_submitMutex);
		if (m_memQueue)
		{
			m_memQueue->EnqueueRequest(&req);
			m_totalMemRequests.fetch_add(1, std::memory_order_relaxed);
			m_totalMemBytes.fetch_add(byteSize, std::memory_order_relaxed);
		}
	}

	uint64_t CDx12DirectStorage::SubmitFileQueue(uint32_t* outStatusSlot)
	{
		std::lock_guard<std::mutex> lock(m_submitMutex);
		if (!m_fileQueue || !m_fileFence)
			return 0;
		const uint64_t val = m_nextFileFence.fetch_add(1, std::memory_order_acq_rel) + 1;
		const uint32_t slot = static_cast<uint32_t>((val - 1u) % kStatusSlots);
		if (m_fileStatusArray)
			m_fileQueue->EnqueueStatus(m_fileStatusArray.Get(), slot);
		if (outStatusSlot)
			*outStatusSlot = slot;
		m_fileQueue->EnqueueSignal(m_fileFence.Get(), val);
		m_fileQueue->Submit();
		return val;
	}

	uint64_t CDx12DirectStorage::SubmitMemoryQueue(uint32_t* outStatusSlot)
	{
		std::lock_guard<std::mutex> lock(m_submitMutex);
		if (!m_memQueue || !m_memFence)
			return 0;
		const uint64_t val = m_nextMemFence.fetch_add(1, std::memory_order_acq_rel) + 1;
		const uint32_t slot = static_cast<uint32_t>((val - 1u) % kStatusSlots);
		if (m_memStatusArray)
			m_memQueue->EnqueueStatus(m_memStatusArray.Get(), slot);
		if (outStatusSlot)
			*outStatusSlot = slot;
		m_memQueue->EnqueueSignal(m_memFence.Get(), val);
		m_memQueue->Submit();
		return val;
	}

	bool CDx12DirectStorage::DidFileBatchSucceed(uint32_t statusSlot) const
	{
		if (!m_fileStatusArray || statusSlot >= kStatusSlots)
			return true;
		return SUCCEEDED(m_fileStatusArray->GetHResult(statusSlot));
	}

	bool CDx12DirectStorage::DidMemoryBatchSucceed(uint32_t statusSlot) const
	{
		if (!m_memStatusArray || statusSlot >= kStatusSlots)
			return true;
		return SUCCEEDED(m_memStatusArray->GetHResult(statusSlot));
	}

	uint64_t CDx12DirectStorage::GetCompletedFileFence() const
	{
		return m_fileFence ? m_fileFence->GetCompletedValue() : UINT64_MAX;
	}

	uint64_t CDx12DirectStorage::GetCompletedMemoryFence() const
	{
		return m_memFence ? m_memFence->GetCompletedValue() : UINT64_MAX;
	}

	void CDx12DirectStorage::FlushAll()
	{
		uint64_t targetFile = 0;
		uint64_t targetMem = 0;
		{
			std::lock_guard<std::mutex> lock(m_submitMutex);
			if (m_fileQueue && m_fileFence)
			{
				targetFile = m_nextFileFence.fetch_add(1, std::memory_order_acq_rel) + 1;
				m_fileQueue->EnqueueSignal(m_fileFence.Get(), targetFile);
				m_fileQueue->Submit();
			}
			if (m_memQueue && m_memFence)
			{
				targetMem = m_nextMemFence.fetch_add(1, std::memory_order_acq_rel) + 1;
				m_memQueue->EnqueueSignal(m_memFence.Get(), targetMem);
				m_memQueue->Submit();
			}
		}

		if (targetFile > 0 && m_fileFence && m_fileFence->GetCompletedValue() < targetFile)
		{
			if (m_fenceEvent)
			{
				m_fileFence->SetEventOnCompletion(targetFile, m_fenceEvent);
				WaitForSingleObject(m_fenceEvent, 5000);
			}
		}
		if (targetMem > 0 && m_memFence && m_memFence->GetCompletedValue() < targetMem)
		{
			if (m_fenceEvent)
			{
				m_memFence->SetEventOnCompletion(targetMem, m_fenceEvent);
				WaitForSingleObject(m_fenceEvent, 5000);
			}
		}
	}

	uint32_t CDx12DirectStorage::PollErrors()
	{
		if (!m_available.load(std::memory_order_acquire))
			return 0;

		uint32_t failures = 0;
		std::lock_guard<std::mutex> lock(m_submitMutex);
		if (m_fileQueue && m_fileErrorEvent && WaitForSingleObject(m_fileErrorEvent, 0) == WAIT_OBJECT_0)
		{
			DSTORAGE_ERROR_RECORD rec{};
			m_fileQueue->RetrieveErrorRecord(&rec);
			if (rec.FailureCount > 0)
			{
				failures += rec.FailureCount;
				Msg("! [DX12 DirectStorage] FileQueue errors=%u firstHr=0x%08X cmd=%d",
					rec.FailureCount, rec.FirstFailure.HResult, int(rec.FirstFailure.CommandType));
			}
		}
		if (m_memQueue && m_memErrorEvent && WaitForSingleObject(m_memErrorEvent, 0) == WAIT_OBJECT_0)
		{
			DSTORAGE_ERROR_RECORD rec{};
			m_memQueue->RetrieveErrorRecord(&rec);
			if (rec.FailureCount > 0)
			{
				failures += rec.FailureCount;
				Msg("! [DX12 DirectStorage] MemQueue errors=%u firstHr=0x%08X cmd=%d",
					rec.FailureCount, rec.FirstFailure.HResult, int(rec.FirstFailure.CommandType));
			}
		}
		return failures;
	}

	void CDx12DirectStorage::GetTelemetry(
		bool& outAvailable,
		uint32_t& outFileRequests,
		uint32_t& outMemRequests,
		uint64_t& outFileBytes,
		uint64_t& outMemBytes) const
	{
		outAvailable = m_available.load(std::memory_order_acquire);
		outFileRequests = m_totalFileRequests.load(std::memory_order_relaxed);
		outMemRequests = m_totalMemRequests.load(std::memory_order_relaxed);
		outFileBytes = m_totalFileBytes.load(std::memory_order_relaxed);
		outMemBytes = m_totalMemBytes.load(std::memory_order_relaxed);
	}
}

#endif // USE_DX12
