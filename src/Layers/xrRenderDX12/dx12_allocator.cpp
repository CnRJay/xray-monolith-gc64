#include "stdafx.h"
#include "dx12_allocator.h"
#include "dx12_device.h"

#include <atomic>

namespace xrDX12
{
	namespace
	{
		std::atomic<int64_t> g_transientPhysicalBytes{ 0 };
		std::atomic<int64_t> g_transientLogicalBytes{ 0 };
	}
	CDx12Allocator& CDx12Allocator::Instance()
	{
		static CDx12Allocator s_instance;
		return s_instance;
	}

	bool CDx12Allocator::Init(ID3D12Device* device, IDXGIAdapter* adapter, uint64_t uploadRingBytesPerFrame)
	{
		if (!device || !adapter)
			return false;

		Shutdown();

		D3D12MA::ALLOCATOR_DESC desc{};
		desc.Flags = D3D12MA::ALLOCATOR_FLAG_DEFAULT_POOLS_NOT_ZEROED;
		desc.pDevice = device;
		desc.pAdapter = adapter;

		HRESULT hr = D3D12MA::CreateAllocator(&desc, &m_allocator);
		if (FAILED(hr) || !m_allocator)
		{
			Msg("! [DX12] D3D12MA::CreateAllocator failed: hr=0x%08X", hr);
			return false;
		}

		// Create persistently mapped per-frame linear upload rings
		D3D12_RESOURCE_DESC ringDesc{};
		ringDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		ringDesc.Width = uploadRingBytesPerFrame;
		ringDesc.Height = 1;
		ringDesc.DepthOrArraySize = 1;
		ringDesc.MipLevels = 1;
		ringDesc.Format = DXGI_FORMAT_UNKNOWN;
		ringDesc.SampleDesc.Count = 1;
		ringDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			wchar_t name[64];
			swprintf_s(name, L"xrDX12_UploadRing_%u", i);

			if (!CreateResource(ringDesc, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, m_rings[i].buffer, name))
			{
				Shutdown();
				return false;
			}

			D3D12_RANGE readRange{ 0, 0 };
			void* mapped = nullptr;
			hr = m_rings[i].buffer.resource->Map(0, &readRange, &mapped);
			if (FAILED(hr))
			{
				Shutdown();
				return false;
			}

			m_rings[i].mappedBase = static_cast<uint8_t*>(mapped);
			m_rings[i].gpuBase = m_rings[i].buffer.resource->GetGPUVirtualAddress();
			m_rings[i].capacity = uploadRingBytesPerFrame;
			m_rings[i].cursor = 0;
		}

		Msg("* [DX12] D3D12MA v3.3.0 initialized (upload ring: %llu MB x %u frames)",
			uploadRingBytesPerFrame / (1024ull * 1024ull), kMaxFramesInFlight);
		return true;
	}

	void CDx12Allocator::Shutdown()
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			for (auto& d : m_deferredReleases)
			{
				if (d.allocation)
					d.allocation->Release();
				if (d.comObject)
					d.comObject->Release();
			}
			m_deferredReleases.clear();
		}

		{
			std::lock_guard<std::mutex> uploadLock(m_uploadMutex);
			for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
			{
				for (auto& slab : m_rings[i].overflowSlabs)
				{
					if (slab.buffer.resource && slab.mappedBase)
						slab.buffer.resource->Unmap(0, nullptr);
					slab.buffer.Reset();
				}
				m_rings[i].overflowSlabs.clear();
				if (m_rings[i].buffer.resource && m_rings[i].mappedBase)
					m_rings[i].buffer.resource->Unmap(0, nullptr);
				m_rings[i].mappedBase = nullptr;
				m_rings[i].gpuBase = 0;
				m_rings[i].capacity = 0;
				m_rings[i].cursor = 0;
				m_rings[i].buffer.Reset();
			}
		}

		if (m_allocator)
		{
			m_allocator->Release();
			m_allocator = nullptr;
		}
	}

	bool CDx12Allocator::CreateResource(
		const D3D12_RESOURCE_DESC& resDesc,
		D3D12_HEAP_TYPE heapType,
		D3D12_RESOURCE_STATES initialState,
		const D3D12_CLEAR_VALUE* clearValue,
		SGpuAllocation& outAlloc,
		const wchar_t* debugName)
	{
		outAlloc.Reset();
		if (!m_allocator)
			return false;

		D3D12MA::ALLOCATION_DESC allocDesc{};
		allocDesc.HeapType = heapType;

		D3D12MA::Allocation* alloc = nullptr;
		ID3D12Resource* res = nullptr;
		HRESULT hr = m_allocator->CreateResource(
			&allocDesc, &resDesc, initialState, clearValue, &alloc, IID_PPV_ARGS(&res));
		if (FAILED(hr) || !alloc || !res)
		{
			if (alloc) alloc->Release();
			if (res) res->Release();
			return false;
		}

		// D3D12MA::Allocation already holds a reference to res; release our extra ref
		res->Release();

		outAlloc.allocation = alloc;
		outAlloc.resource = alloc->GetResource();
		outAlloc.sizeBytes = alloc->GetSize();

		if (debugName && outAlloc.resource)
		{
			outAlloc.resource->SetName(debugName);
			alloc->SetName(debugName);
		}

		return true;
	}

	void CDx12Allocator::DeferRelease(SGpuAllocation& alloc, uint64_t retireFenceValue)
	{
		if (!alloc.allocation)
		{
			alloc.Reset();
			return;
		}

		if (retireFenceValue == 0)
		{
			alloc.Reset();
			return;
		}

		std::lock_guard<std::mutex> lock(m_mutex);
		m_deferredReleases.push_back({ alloc.allocation, nullptr, retireFenceValue });
		alloc.allocation = nullptr;
		alloc.resource = nullptr;
		alloc.sizeBytes = 0;
	}

	void CDx12Allocator::DeferReleaseObject(IUnknown* obj, uint64_t retireFenceValue)
	{
		if (!obj)
			return;
		if (retireFenceValue == 0)
		{
			obj->Release();
			return;
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		m_deferredReleases.push_back({ nullptr, obj, retireFenceValue });
	}

	void CDx12Allocator::ReclaimCompleted(uint64_t completedFenceValue)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		size_t writePos = 0;
		for (size_t i = 0; i < m_deferredReleases.size(); ++i)
		{
			if (m_deferredReleases[i].fenceValue <= completedFenceValue)
			{
				if (m_deferredReleases[i].allocation)
					m_deferredReleases[i].allocation->Release();
				if (m_deferredReleases[i].comObject)
					m_deferredReleases[i].comObject->Release();
			}
			else
			{
				if (writePos != i)
					m_deferredReleases[writePos] = m_deferredReleases[i];
				++writePos;
			}
		}
		m_deferredReleases.resize(writePos);
	}

	void CDx12Allocator::ResetFrameUploadRing(uint32_t frameSlot)
	{
		if (frameSlot < kMaxFramesInFlight)
		{
			std::lock_guard<std::mutex> uploadLock(m_uploadMutex);
			auto& ring = m_rings[frameSlot];
			ring.cursor = 0;
			for (auto& slab : ring.overflowSlabs)
			{
				if (slab.buffer.resource && slab.mappedBase)
					slab.buffer.resource->Unmap(0, nullptr);
				slab.buffer.Reset();
			}
			ring.overflowSlabs.clear();
		}
	}

	SUploadSlice CDx12Allocator::AllocateUpload(uint32_t frameSlot, uint64_t sizeBytes, uint64_t alignment)
	{
		SUploadSlice slice{};
		if (frameSlot >= kMaxFramesInFlight || sizeBytes == 0)
			return slice;

		std::lock_guard<std::mutex> uploadLock(m_uploadMutex);
		auto& ring = m_rings[frameSlot];
		if (!ring.mappedBase || !ring.buffer.resource)
			return slice;

		const uint64_t alignMask = (alignment > 1) ? (alignment - 1) : 0;
		const uint64_t alignedOffset = (ring.cursor + alignMask) & ~alignMask;
		if (alignedOffset + sizeBytes <= ring.capacity)
		{
			ring.cursor = alignedOffset + sizeBytes;
			slice.cpuPtr = ring.mappedBase + alignedOffset;
			slice.gpuAddr = ring.gpuBase + alignedOffset;
			slice.resource = ring.buffer.resource;
			slice.offset = alignedOffset;
			slice.size = sizeBytes;
			return slice;
		}

		// Overflow path: try the most recent overflow slab, or allocate a new 16 MB+ slab
		if (!ring.overflowSlabs.empty())
		{
			auto& slab = ring.overflowSlabs.back();
			const uint64_t slabOff = (slab.cursor + alignMask) & ~alignMask;
			if (slabOff + sizeBytes <= slab.capacity)
			{
				slab.cursor = slabOff + sizeBytes;
				slice.cpuPtr = slab.mappedBase + slabOff;
				slice.gpuAddr = slab.gpuBase + slabOff;
				slice.resource = slab.buffer.resource;
				slice.offset = slabOff;
				slice.size = sizeBytes;
				return slice;
			}
		}

		const uint64_t slabCap = std::max<uint64_t>(16ull * 1024ull * 1024ull, (sizeBytes + alignMask + 255ull) & ~255ull);
		SFrameRing newSlab{};
		D3D12_RESOURCE_DESC slabDesc{};
		slabDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		slabDesc.Width = slabCap;
		slabDesc.Height = 1;
		slabDesc.DepthOrArraySize = 1;
		slabDesc.MipLevels = 1;
		slabDesc.Format = DXGI_FORMAT_UNKNOWN;
		slabDesc.SampleDesc.Count = 1;
		slabDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		if (!CreateResource(slabDesc, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, newSlab.buffer, L"xrDX12_UploadOverflowSlab"))
			return slice;

		D3D12_RANGE readRange{ 0, 0 };
		void* mapped = nullptr;
		if (FAILED(newSlab.buffer.resource->Map(0, &readRange, &mapped)) || !mapped)
		{
			newSlab.buffer.Reset();
			return slice;
		}

		newSlab.mappedBase = static_cast<uint8_t*>(mapped);
		newSlab.gpuBase = newSlab.buffer.resource->GetGPUVirtualAddress();
		newSlab.capacity = slabCap;
		newSlab.cursor = sizeBytes;

		slice.cpuPtr = newSlab.mappedBase;
		slice.gpuAddr = newSlab.gpuBase;
		slice.resource = newSlab.buffer.resource;
		slice.offset = 0;
		slice.size = sizeBytes;
		ring.overflowSlabs.push_back(std::move(newSlab));
		return slice;
	}

	bool CDx12Allocator::CreateStagingBuffer(uint64_t sizeBytes, SGpuAllocation& outAlloc, void** outMappedPtr)
	{
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = (sizeBytes + 255ull) & ~255ull;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_UNKNOWN;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		if (!CreateResource(desc, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, outAlloc, L"xrDX12_StagingUpload"))
			return false;

		if (outMappedPtr)
		{
			D3D12_RANGE readRange{ 0, 0 };
			if (FAILED(outAlloc.resource->Map(0, &readRange, outMappedPtr)))
			{
				outAlloc.Reset();
				return false;
			}
		}
		return true;
	}

	void CDx12Allocator::GetStats(uint64_t& outAllocatedBytes, uint64_t& outBudgetBytes) const
	{
		outAllocatedBytes = 0;
		outBudgetBytes = 0;
		if (!m_allocator)
			return;
		D3D12MA::Budget localBudget{};
		m_allocator->GetBudget(&localBudget, nullptr);
		outAllocatedBytes = localBudget.UsageBytes;
		outBudgetBytes = localBudget.BudgetBytes;
	}

	void CDx12Allocator::GetOwnUsage(uint64_t& outLiveBytes, uint64_t& outReservedBytes) const
	{
		outLiveBytes = 0;
		outReservedBytes = 0;
		if (!m_allocator)
			return;
		D3D12MA::Budget localBudget{};
		m_allocator->GetBudget(&localBudget, nullptr);
		outLiveBytes = localBudget.Stats.AllocationBytes;
		outReservedBytes = localBudget.Stats.BlockBytes;
	}

	bool CDx12Allocator::DumpAllocations(const char* path) const
	{
		if (!m_allocator || !path)
			return false;
		WCHAR* json = nullptr;
		m_allocator->BuildStatsString(&json, TRUE);
		if (!json)
			return false;

		bool ok = false;
		const int bytes = WideCharToMultiByte(CP_UTF8, 0, json, -1, nullptr, 0, nullptr, nullptr);
		if (bytes > 1)
		{
			std::vector<char> utf8(static_cast<size_t>(bytes));
			WideCharToMultiByte(CP_UTF8, 0, json, -1, utf8.data(), bytes, nullptr, nullptr);
			FILE* f = nullptr;
			if (0 == fopen_s(&f, path, "wb") && f)
			{
				const size_t len = utf8.size() - 1;
				ok = (fwrite(utf8.data(), 1, len, f) == len);
				ok = (0 == fclose(f)) && ok;
			}
		}
		m_allocator->FreeStatsString(json);
		return ok;
	}

	void CDx12Allocator::GetFrameUploadUsage(uint32_t frameSlot, uint64_t& outBytes, uint32_t& outOverflowSlabs) const
	{
		outBytes = 0;
		outOverflowSlabs = 0;
		if (frameSlot >= kMaxFramesInFlight)
			return;
		std::lock_guard<std::mutex> uploadLock(m_uploadMutex);
		const auto& ring = m_rings[frameSlot];
		outBytes = ring.cursor;
		outOverflowSlabs = static_cast<uint32_t>(ring.overflowSlabs.size());
		for (const auto& slab : ring.overflowSlabs)
			outBytes += slab.cursor;
	}

	// ========================================================================
	// CDx12TransientHeap
	// ========================================================================
	CDx12TransientHeap::~CDx12TransientHeap()
	{
		auto& dev = CDx12Device::Instance();
		Destroy(dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0);
	}

	bool CDx12TransientHeap::Create(const char* name, uint64_t sizeBytes, D3D12_HEAP_FLAGS flags)
	{
		auto& dev = CDx12Device::Instance();
		Destroy(dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0);

		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || sizeBytes == 0)
			return false;

		const uint64_t alignedSize = (sizeBytes + D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT - 1ull) &
			~(uint64_t(D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT) - 1ull);

		D3D12_HEAP_DESC hd{};
		hd.SizeInBytes = alignedSize;
		hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
		hd.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
		hd.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
		hd.Properties.CreationNodeMask = 1;
		hd.Properties.VisibleNodeMask = 1;
		hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
		hd.Flags = flags | D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;

		HRESULT hr = d3d->CreateHeap(&hd, IID_PPV_ARGS(&m_heap));
		if (FAILED(hr) || !m_heap)
		{
			// Retry without CREATE_NOT_ZEROED on older Windows 10 builds
			hd.Flags = flags;
			hr = d3d->CreateHeap(&hd, IID_PPV_ARGS(&m_heap));
			if (FAILED(hr) || !m_heap)
			{
				Msg("! [DX12] CDx12TransientHeap::Create(%s, %llu bytes) failed: hr=0x%08X",
					name ? name : "Transient", static_cast<unsigned long long>(alignedSize), hr);
				return false;
			}
		}

		if (name)
		{
			wchar_t wname[128]{};
			MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 127);
			m_heap->SetName(wname);
		}

		m_heapSizeBytes = alignedSize;
		m_logicalBytes = 0;
		g_transientPhysicalBytes.fetch_add(static_cast<int64_t>(m_heapSizeBytes), std::memory_order_relaxed);
		return true;
	}

	void CDx12TransientHeap::Destroy(uint64_t retireFenceValue)
	{
		if (m_heapSizeBytes > 0)
		{
			g_transientPhysicalBytes.fetch_sub(static_cast<int64_t>(m_heapSizeBytes), std::memory_order_relaxed);
			m_heapSizeBytes = 0;
		}
		if (m_logicalBytes > 0)
		{
			g_transientLogicalBytes.fetch_sub(static_cast<int64_t>(m_logicalBytes), std::memory_order_relaxed);
			m_logicalBytes = 0;
		}
		if (m_heap)
		{
			ID3D12Heap* raw = m_heap.Detach();
			CDx12Allocator::Instance().DeferReleaseObject(raw, retireFenceValue);
		}
	}

	bool CDx12TransientHeap::CreatePlacedResource(
		uint64_t heapOffset,
		const D3D12_RESOURCE_DESC& desc,
		D3D12_RESOURCE_STATES initialState,
		const D3D12_CLEAR_VALUE* clearVal,
		Microsoft::WRL::ComPtr<ID3D12Resource>& outRes,
		const wchar_t* debugName)
	{
		outRes.Reset();
		ID3D12Device* d3d = CDx12Device::Instance().GetDevice();
		if (!d3d || !m_heap)
			return false;

		const HRESULT hr = d3d->CreatePlacedResource(
			m_heap.Get(), heapOffset, &desc, initialState, clearVal, IID_PPV_ARGS(&outRes));
		if (FAILED(hr) || !outRes)
			return false;

		if (debugName)
			outRes->SetName(debugName);
		return true;
	}

	void CDx12TransientHeap::ReportLogicalBytes(uint64_t totalUnaliasedBytes)
	{
		if (m_logicalBytes > 0)
			g_transientLogicalBytes.fetch_sub(static_cast<int64_t>(m_logicalBytes), std::memory_order_relaxed);
		m_logicalBytes = totalUnaliasedBytes;
		if (m_logicalBytes > 0)
			g_transientLogicalBytes.fetch_add(static_cast<int64_t>(m_logicalBytes), std::memory_order_relaxed);
	}

	void CDx12TransientHeap::GetGlobalStats(uint64_t& outPhysicalBytes, uint64_t& outLogicalBytes, uint64_t& outSavedBytes)
	{
		const int64_t phys = std::max<int64_t>(0, g_transientPhysicalBytes.load(std::memory_order_relaxed));
		const int64_t logi = std::max<int64_t>(0, g_transientLogicalBytes.load(std::memory_order_relaxed));
		outPhysicalBytes = static_cast<uint64_t>(phys);
		outLogicalBytes = static_cast<uint64_t>(logi);
		outSavedBytes = (outLogicalBytes > outPhysicalBytes) ? (outLogicalBytes - outPhysicalBytes) : 0;
	}
}
