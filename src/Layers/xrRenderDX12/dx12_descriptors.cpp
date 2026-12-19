#include "stdafx.h"
#include "dx12_descriptors.h"

namespace xrDX12
{
	bool CBindlessDescriptorHeap::Init(ID3D12Device* device, uint32_t totalCapacity, uint32_t persistentCapacity, bool isSamplerHeap)
	{
		if (!device || totalCapacity == 0 || persistentCapacity > totalCapacity)
			return false;

		Shutdown();

		m_capacity = totalCapacity;
		m_persistentCapacity = persistentCapacity;
		m_isSamplerHeap = isSamplerHeap;
		const uint32_t ringTotal = totalCapacity - persistentCapacity;
		// Reserve a 160-slot safety tail on SRV/UAV heaps so compact descriptor table slices bound to
		// 128-slot DESCRIPTORS_VOLATILE root ranges never overhang the physical end of the heap.
		// Sampler heaps use [persistentCapacity .. totalCapacity - 1] exclusively for persistent hash-cached
		// tables (AllocatePersistentTable), so disable the per-frame ring to prevent accidental aliasing.
		const uint32_t safeRingTotal = (!isSamplerHeap && ringTotal > 192) ? (ringTotal - 160) : 0u;
		m_ringPerFrame = safeRingTotal / kMaxFramesInFlight;

		D3D12_DESCRIPTOR_HEAP_DESC desc{};
		desc.Type = isSamplerHeap ? D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER : D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		desc.NumDescriptors = totalCapacity;
		desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		desc.NodeMask = 0;

		HRESULT hr = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap));
		if (FAILED(hr))
		{
			Msg("! [DX12] Failed to create %s descriptor heap (%u slots): hr=0x%08X",
				isSamplerHeap ? "Sampler" : "CBV/SRV/UAV", totalCapacity, hr);
			return false;
		}

		m_heap->SetName(isSamplerHeap ? L"xrDX12_SamplerHeap" : L"xrDX12_BindlessSrvUavHeap");

		// Parallel CPU-only non-shader-visible mirror for persistent slots so CopyDescriptorsSimple
		// into per-frame ModCompat descriptor tables is 100% legal under DX12 Debug Layer.
		D3D12_DESCRIPTOR_HEAP_DESC mirrorDesc = desc;
		mirrorDesc.NumDescriptors = persistentCapacity;
		mirrorDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
		hr = device->CreateDescriptorHeap(&mirrorDesc, IID_PPV_ARGS(&m_cpuMirrorHeap));
		if (FAILED(hr))
		{
			m_heap.Reset();
			return false;
		}

		m_descriptorSize = device->GetDescriptorHandleIncrementSize(desc.Type);
		m_cpuStart = m_heap->GetCPUDescriptorHandleForHeapStart();
		m_cpuMirrorStart = m_cpuMirrorHeap->GetCPUDescriptorHandleForHeapStart();
		m_gpuStart = m_heap->GetGPUDescriptorHandleForHeapStart();

		m_freeList.reserve(persistentCapacity);
		// Push in reverse so slot 0 is allocated first (deterministic sampler slot indices 0..5)
		for (uint32_t i = persistentCapacity; i > 0; --i)
			m_freeList.push_back(i - 1);

		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
			m_frameRingCursor[i].store(0, std::memory_order_relaxed);
		m_persistentTableCursor = 0;

		m_allocatedCount.store(0, std::memory_order_relaxed);
		return true;
	}

	void CBindlessDescriptorHeap::Shutdown()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_deferredFrees.clear();
		m_freeList.clear();
		m_cpuMirrorHeap.Reset();
		m_heap.Reset();
		m_cpuStart = {};
		m_cpuMirrorStart = {};
		m_gpuStart = {};
		m_descriptorSize = 0;
		m_capacity = 0;
		m_persistentCapacity = 0;
		m_ringPerFrame = 0;
		m_allocatedCount.store(0, std::memory_order_relaxed);
	}

	SDescriptorIndex CBindlessDescriptorHeap::Allocate()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_freeList.empty())
		{
			Msg("! [DX12] %s persistent descriptor heap exhausted (%u slots)!",
				m_isSamplerHeap ? "Sampler" : "CBV/SRV/UAV", m_persistentCapacity);
			return {};
		}

		const uint32_t idx = m_freeList.back();
		m_freeList.pop_back();
		m_allocatedCount.fetch_add(1, std::memory_order_relaxed);
		return { idx };
	}

	void CBindlessDescriptorHeap::FreeDeferred(SDescriptorIndex idx, uint64_t retireFenceValue)
	{
		if (!idx.IsValid() || idx.index >= m_persistentCapacity)
			return;

		std::lock_guard<std::mutex> lock(m_mutex);
		if (retireFenceValue == 0)
		{
			m_freeList.push_back(idx.index);
			m_allocatedCount.fetch_sub(1, std::memory_order_relaxed);
		}
		else
		{
			m_deferredFrees.push_back({ idx.index, retireFenceValue });
		}
	}

	void CBindlessDescriptorHeap::ReclaimCompleted(uint64_t completedFenceValue)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		size_t writePos = 0;
		for (size_t i = 0; i < m_deferredFrees.size(); ++i)
		{
			if (m_deferredFrees[i].fenceValue <= completedFenceValue)
			{
				m_freeList.push_back(m_deferredFrees[i].index);
				m_allocatedCount.fetch_sub(1, std::memory_order_relaxed);
			}
			else
			{
				if (writePos != i)
					m_deferredFrees[writePos] = m_deferredFrees[i];
				++writePos;
			}
		}
		m_deferredFrees.resize(writePos);
	}

	void CBindlessDescriptorHeap::ResetFrameRing(uint32_t frameSlot)
	{
		if (frameSlot < kMaxFramesInFlight)
			m_frameRingCursor[frameSlot].store(0, std::memory_order_release);
	}

	SDescriptorSlice CBindlessDescriptorHeap::AllocateFrameTable(uint32_t frameSlot, uint32_t count)
	{
		SDescriptorSlice slice{};
		if (m_isSamplerHeap)
		{
			static std::atomic<bool> s_loggedSmpRingErr{ false };
			if (!s_loggedSmpRingErr.exchange(true, std::memory_order_relaxed))
				Msg("! [DX12] Bug: AllocateFrameTable called on Sampler heap (use CDx12Backend::GetOrCreateSamplerTable)!");
			return slice;
		}
		if (frameSlot >= kMaxFramesInFlight || count == 0 || m_ringPerFrame == 0)
			return slice;

		uint32_t cur = m_frameRingCursor[frameSlot].load(std::memory_order_relaxed);
		for (;;)
		{
			if (cur + count > m_ringPerFrame)
			{
				static std::atomic<uint32_t> s_ringWarnCount{ 0 };
				if (s_ringWarnCount.fetch_add(1, std::memory_order_relaxed) < 8)
				{
					Msg("! [DX12] Per-frame descriptor ring overflow (frame=%u, req=%u, used=%u/%u)",
						frameSlot, count, cur, m_ringPerFrame);
				}
				return slice;
			}
			if (m_frameRingCursor[frameSlot].compare_exchange_weak(
				cur, cur + count, std::memory_order_acq_rel, std::memory_order_relaxed))
				break;
		}

		const uint32_t base = m_persistentCapacity + frameSlot * m_ringPerFrame + cur;

		slice.startIndex = base;
		slice.count = count;
		slice.cpuStart = GetCpuHandle(base);
		slice.gpuStart = GetGpuHandle(base);
		return slice;
	}

	SDescriptorSlice CBindlessDescriptorHeap::AllocatePersistentTable(uint32_t count)
	{
		SDescriptorSlice slice{};
		std::lock_guard<std::mutex> lock(m_mutex);
		const uint32_t upperCap = m_capacity - m_persistentCapacity;
		if (count == 0 || m_persistentTableCursor + count > upperCap)
		{
			static uint32_t s_tblWarnCount = 0;
			if (s_tblWarnCount < 8)
			{
				++s_tblWarnCount;
				Msg("! [DX12] Persistent table region exhausted (%s, req=%u, used=%u/%u)",
					m_isSamplerHeap ? "Sampler" : "CBV/SRV/UAV", count, m_persistentTableCursor, upperCap);
			}
			return slice;
		}
		const uint32_t base = m_persistentCapacity + m_persistentTableCursor;
		m_persistentTableCursor += count;
		slice.startIndex = base;
		slice.count = count;
		slice.cpuStart = GetCpuHandle(base);
		slice.gpuStart = GetGpuHandle(base);
		return slice;
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CBindlessDescriptorHeap::GetCpuHandle(uint32_t index) const
	{
		D3D12_CPU_DESCRIPTOR_HANDLE h = m_cpuStart;
		h.ptr += static_cast<SIZE_T>(index) * m_descriptorSize;
		return h;
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CBindlessDescriptorHeap::GetCpuMirrorHandle(uint32_t index) const
	{
		D3D12_CPU_DESCRIPTOR_HANDLE h = m_cpuMirrorStart;
		h.ptr += static_cast<SIZE_T>(index) * m_descriptorSize;
		return h;
	}

	D3D12_GPU_DESCRIPTOR_HANDLE CBindlessDescriptorHeap::GetGpuHandle(uint32_t index) const
	{
		D3D12_GPU_DESCRIPTOR_HANDLE h = m_gpuStart;
		h.ptr += static_cast<UINT64>(index) * m_descriptorSize;
		return h;
	}

	void CBindlessDescriptorHeap::WriteSrv(ID3D12Device* device, uint32_t index, ID3D12Resource* res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc)
	{
		if (!device || index >= m_persistentCapacity)
			return;
		device->CreateShaderResourceView(res, desc, GetCpuHandle(index));
		device->CreateShaderResourceView(res, desc, GetCpuMirrorHandle(index));
	}

	void CBindlessDescriptorHeap::WriteUav(ID3D12Device* device, uint32_t index, ID3D12Resource* res, ID3D12Resource* counter, const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc)
	{
		if (!device || index >= m_persistentCapacity)
			return;
		device->CreateUnorderedAccessView(res, counter, desc, GetCpuHandle(index));
		device->CreateUnorderedAccessView(res, counter, desc, GetCpuMirrorHandle(index));
	}

	void CBindlessDescriptorHeap::WriteSampler(ID3D12Device* device, uint32_t index, const D3D12_SAMPLER_DESC* desc)
	{
		if (!device || index >= m_persistentCapacity)
			return;
		device->CreateSampler(desc, GetCpuHandle(index));
		device->CreateSampler(desc, GetCpuMirrorHandle(index));
	}

	void CBindlessDescriptorHeap::CopyPersistentTo(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE dstShaderVisible, uint32_t srcPersistentIndex) const
	{
		if (!device || srcPersistentIndex >= m_persistentCapacity)
			return;
		const D3D12_DESCRIPTOR_HEAP_TYPE type = m_isSamplerHeap
			? D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER
			: D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		device->CopyDescriptorsSimple(1, dstShaderVisible, GetCpuMirrorHandle(srcPersistentIndex), type);
	}

	uint32_t CBindlessDescriptorHeap::IndexFromCpuHandle(D3D12_CPU_DESCRIPTOR_HANDLE handle) const
	{
		if (m_descriptorSize == 0 || handle.ptr < m_cpuStart.ptr)
			return kInvalidDescriptor;
		const SIZE_T diff = handle.ptr - m_cpuStart.ptr;
		const uint32_t idx = static_cast<uint32_t>(diff / m_descriptorSize);
		return (idx < m_capacity) ? idx : kInvalidDescriptor;
	}

	// =========================================================================
	// CCpuDescriptorHeap
	// =========================================================================

	bool CCpuDescriptorHeap::Init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t capacity)
	{
		if (!device || capacity == 0)
			return false;

		Shutdown();

		m_capacity = capacity;
		D3D12_DESCRIPTOR_HEAP_DESC desc{};
		desc.Type = type;
		desc.NumDescriptors = capacity;
		desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;

		HRESULT hr = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap));
		if (FAILED(hr))
			return false;

		m_descriptorSize = device->GetDescriptorHandleIncrementSize(type);
		m_cpuStart = m_heap->GetCPUDescriptorHandleForHeapStart();

		m_freeList.reserve(capacity);
		for (uint32_t i = capacity; i > 0; --i)
			m_freeList.push_back(i - 1);
		return true;
	}

	void CCpuDescriptorHeap::Shutdown()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_deferredFrees.clear();
		m_freeList.clear();
		m_heap.Reset();
		m_cpuStart = {};
		m_descriptorSize = 0;
		m_capacity = 0;
	}

	uint32_t CCpuDescriptorHeap::Allocate()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_freeList.empty())
			return kInvalidDescriptor;
		const uint32_t idx = m_freeList.back();
		m_freeList.pop_back();
		return idx;
	}

	void CCpuDescriptorHeap::Free(uint32_t index)
	{
		if (index >= m_capacity)
			return;
		std::lock_guard<std::mutex> lock(m_mutex);
		m_freeList.push_back(index);
	}

	void CCpuDescriptorHeap::FreeDeferred(uint32_t index, uint64_t retireFenceValue)
	{
		if (index >= m_capacity)
			return;
		std::lock_guard<std::mutex> lock(m_mutex);
		if (retireFenceValue == 0)
			m_freeList.push_back(index);
		else
			m_deferredFrees.push_back({ index, retireFenceValue });
	}

	void CCpuDescriptorHeap::ReclaimCompleted(uint64_t completedFenceValue)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		size_t writePos = 0;
		for (size_t i = 0; i < m_deferredFrees.size(); ++i)
		{
			if (m_deferredFrees[i].fenceValue <= completedFenceValue)
			{
				m_freeList.push_back(m_deferredFrees[i].index);
			}
			else
			{
				if (writePos != i)
					m_deferredFrees[writePos] = m_deferredFrees[i];
				++writePos;
			}
		}
		m_deferredFrees.resize(writePos);
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CCpuDescriptorHeap::GetCpuHandle(uint32_t index) const
	{
		D3D12_CPU_DESCRIPTOR_HANDLE h = m_cpuStart;
		h.ptr += static_cast<SIZE_T>(index) * m_descriptorSize;
		return h;
	}
}
