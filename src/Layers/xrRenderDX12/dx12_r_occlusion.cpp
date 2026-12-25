#include "stdafx.h"
#include "../xrRender/r__occlusion.h"
#include "dx12_device.h"

#include <algorithm>
#include <mutex>
#include <vector>

// ============================================================================
// xrRenderDX12 — Hardware Occlusion Query Pool (D3D12_QUERY_HEAP_TYPE_OCCLUSION)
// ============================================================================
// Uses a persistently mapped READBACK buffer resolved immediately on occq_end().
// Non-blocking occq_try_get() checks CDx12Device::GetSafeReclaimFence() so it
// never stalls the CPU and safely supports decoupled Main/Render threads.

extern ECORE_API BOOL occq_debug;

namespace
{
	static constexpr u32 kMaxOccqSlots = 4096;
	static constexpr u64 kOrphanFrameThreshold = 16;

	struct SOccqSlot
	{
		u64  fence = 0;
		u64  frame = 0;
		u32  frameSlot = 0;
		u16  gen = 1;
		bool inUse = false;
		bool open = false;
	};

	struct CDx12OccqPool
	{
		std::mutex                             mutex;
		Microsoft::WRL::ComPtr<ID3D12QueryHeap> queryHeap;
		Microsoft::WRL::ComPtr<ID3D12Resource>  readbackBuf;
		const u64*                              mapped = nullptr;
		u32                                     capacity = 0;
		u32                                     orderCounter = 0;
		std::vector<SOccqSlot>                  slots;
		std::vector<u32>                        freeList;

		static u32 MakeHandle(u16 gen, u32 slotIdx)
		{
			return (u32(gen) << 16) | (slotIdx & 0xFFFFu);
		}

		static u32 HandleSlot(u32 id) { return id & 0xFFFFu; }
		static u16 HandleGen(u32 id) { return u16((id >> 16) & 0xFFFFu); }

		static u16 NextGen(u16 g)
		{
			return (g >= 0xFFFEu) ? 1u : u16(g + 1u);
		}

		bool CreateLocked(u32 limit)
		{
			DestroyLocked();

			auto& dev = xrDX12::CDx12Device::Instance();
			ID3D12Device* d3d = dev.GetDevice();
			if (!d3d)
				return false;

			const u32 cap = std::min<u32>(std::max<u32>(limit, 1024u), kMaxOccqSlots);

			D3D12_QUERY_HEAP_DESC qhDesc{};
			qhDesc.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
			qhDesc.Count = cap;
			qhDesc.NodeMask = 0;
			if (FAILED(d3d->CreateQueryHeap(&qhDesc, IID_PPV_ARGS(&queryHeap))))
			{
				Msg("! [DX12 OCCQ] Failed to create occlusion query heap (count=%u)", cap);
				return false;
			}

			D3D12_HEAP_PROPERTIES hp{};
			hp.Type = D3D12_HEAP_TYPE_READBACK;
			D3D12_RESOURCE_DESC rd{};
			rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			rd.Width = UINT64(cap) * sizeof(u64);
			rd.Height = 1;
			rd.DepthOrArraySize = 1;
			rd.MipLevels = 1;
			rd.Format = DXGI_FORMAT_UNKNOWN;
			rd.SampleDesc.Count = 1;
			rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

			if (FAILED(d3d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
				D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readbackBuf))))
			{
				Msg("! [DX12 OCCQ] Failed to create readback buffer (%u slots)", cap);
				queryHeap.Reset();
				return false;
			}

			void* ptr = nullptr;
			D3D12_RANGE readRange{ 0, SIZE_T(cap) * sizeof(u64) };
			if (FAILED(readbackBuf->Map(0, &readRange, &ptr)) || !ptr)
			{
				Msg("! [DX12 OCCQ] Failed to map readback buffer");
				readbackBuf.Reset();
				queryHeap.Reset();
				return false;
			}
			mapped = static_cast<const u64*>(ptr);
			capacity = cap;
			orderCounter = 0;

			slots.assign(cap, SOccqSlot{});
			freeList.clear();
			freeList.reserve(cap);
			for (u32 i = cap; i > 0; --i)
				freeList.push_back(i - 1);

			return true;
		}

		void DestroyLocked()
		{
			auto& dev = xrDX12::CDx12Device::Instance();
			const bool deferInFlight = dev.IsCreated() && dev.IsFrameActive();
			if (readbackBuf && mapped)
			{
				if (dev.IsCreated() && !deferInFlight)
					dev.FlushAllQueues();
				D3D12_RANGE writtenRange{ 0, 0 };
				readbackBuf->Unmap(0, &writtenRange);
			}
			mapped = nullptr;
			if (deferInFlight)
			{
				const uint64_t retireFence = dev.GetCurrentFrameFenceTarget();
				if (readbackBuf)
					xrDX12::CDx12Allocator::Instance().DeferReleaseObject(readbackBuf.Detach(), retireFence);
				if (queryHeap)
					xrDX12::CDx12Allocator::Instance().DeferReleaseObject(queryHeap.Detach(), retireFence);
			}
			else
			{
				readbackBuf.Reset();
				queryHeap.Reset();
			}
			capacity = 0;
			slots.clear();
			freeList.clear();
		}

		static bool IsSlotCompleted(const SOccqSlot& s, const xrDX12::CDx12Device& dev, u64 safeFence, u64 curFrame, u64& outWaitFence)
		{
			outWaitFence = s.fence;
			if (dev.IsFrameActive() && s.frame == curFrame)
				return false;
			if (curFrame >= s.frame && (curFrame - s.frame) < xrDX12::kMaxFramesInFlight)
			{
				const u64 slotFence = dev.GetFrameSlotFence(s.frameSlot);
				if (slotFence > outWaitFence)
					outWaitFence = slotFence;
			}
			return safeFence >= s.fence && dev.GetCompletedFence(xrDX12::EQueueType::Direct) >= outWaitFence;
		}

		void ReclaimOrphansLocked(const xrDX12::CDx12Device& dev, u64 safeFence, u64 curFrame, bool forceAllCompleted)
		{
			for (u32 i = 0; i < capacity; ++i)
			{
				SOccqSlot& s = slots[i];
				if (!s.inUse || s.open)
					continue;
				u64 waitFence = 0;
				if (IsSlotCompleted(s, dev, safeFence, curFrame, waitFence) &&
					(forceAllCompleted || (curFrame > s.frame + kOrphanFrameThreshold)))
				{
					s.inUse = false;
					s.gen = NextGen(s.gen);
					freeList.push_back(i);
				}
			}
		}
	};

	CDx12OccqPool& GetOccqPool()
	{
		static CDx12OccqPool s_pool;
		return s_pool;
	}
}

R_occlusion::R_occlusion() : enabled(FALSE) {}
R_occlusion::~R_occlusion() { occq_destroy(); }

void R_occlusion::occq_create(u32 limit)
{
	enabled = !Core.ParamsData.test(ECoreParams::no_occq);
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);
	if (!enabled)
	{
		p.DestroyLocked();
		return;
	}
	if (!p.CreateLocked(limit))
		enabled = FALSE;
}

void R_occlusion::occq_destroy()
{
	++m_epoch;
	for (light* L : RImplementation.v_all_lights)
	{
		if (L)
			L->vis.r4_queries.clear();
	}
	enabled = FALSE;
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);
	p.DestroyLocked();
	pool.clear();
	used.clear();
	fids.clear();
}

u32 R_occlusion::occq_begin(u32& ID)
{
	ID = iInvalidHandle;
	if (!enabled)
		return 0;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated() || !dev.IsFrameActive())
		return 0;
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd)
		return 0;

	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);

	if (!p.queryHeap && !p.CreateLocked(kMaxOccqSlots))
	{
		enabled = FALSE;
		return 0;
	}

	const u64 safeFence = dev.GetSafeReclaimFence();
	const u64 curFrame = dev.GetGlobalFrameNumber();

	if (p.freeList.empty())
		p.ReclaimOrphansLocked(dev, safeFence, curFrame, false);
	if (p.freeList.empty())
		p.ReclaimOrphansLocked(dev, safeFence, curFrame, true);
	if (p.freeList.empty())
	{
		if (occq_debug && (Device.dwFrame % 40 == 0))
			Msg("~ [DX12 OCCQ] Query pool exhausted (%u slots in flight)", p.capacity);
		return 0;
	}

	const u32 slotIdx = p.freeList.back();
	p.freeList.pop_back();

	SOccqSlot& s = p.slots[slotIdx];
	s.inUse = true;
	s.open = true;
	s.frame = curFrame;
	s.frameSlot = dev.GetFrameIndex();
	s.fence = 0;

	ID = CDx12OccqPool::MakeHandle(s.gen, slotIdx);
	const u32 order = ++p.orderCounter;

	cmd->BeginQuery(p.queryHeap.Get(), D3D12_QUERY_TYPE_OCCLUSION, slotIdx);
	RImplementation.stats.o_queries++;
	return order;
}

void R_occlusion::occq_end(u32& ID)
{
	if (!enabled || ID == iInvalidHandle)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);

	const u32 slotIdx = CDx12OccqPool::HandleSlot(ID);
	const u16 gen = CDx12OccqPool::HandleGen(ID);
	if (slotIdx >= p.capacity || !p.queryHeap || !p.readbackBuf)
	{
		ID = iInvalidHandle;
		return;
	}

	SOccqSlot& s = p.slots[slotIdx];
	if (!s.inUse || !s.open || s.gen != gen)
		return;

	ID3D12GraphicsCommandList* cmd = dev.IsFrameActive() ? dev.GetCommandList() : nullptr;
	if (cmd)
	{
		cmd->EndQuery(p.queryHeap.Get(), D3D12_QUERY_TYPE_OCCLUSION, slotIdx);
		cmd->ResolveQueryData(p.queryHeap.Get(), D3D12_QUERY_TYPE_OCCLUSION, slotIdx, 1,
			p.readbackBuf.Get(), UINT64(slotIdx) * sizeof(u64));
		s.open = false;
		s.frame = dev.GetGlobalFrameNumber();
		s.frameSlot = dev.GetFrameIndex();
		s.fence = dev.GetCurrentFrameFenceTarget();
	}
	else
	{
		s.open = false;
		s.inUse = false;
		s.gen = CDx12OccqPool::NextGen(s.gen);
		p.freeList.push_back(slotIdx);
		ID = iInvalidHandle;
	}
}

R_occlusion::occq_try_result R_occlusion::occq_try_get(u32 ID)
{
	if (!enabled || ID == iInvalidHandle)
		return { true, 1000 };

	auto& dev = xrDX12::CDx12Device::Instance();
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);

	const u32 slotIdx = CDx12OccqPool::HandleSlot(ID);
	const u16 gen = CDx12OccqPool::HandleGen(ID);
	if (slotIdx >= p.capacity || !p.mapped)
		return { true, 1000 };

	SOccqSlot& s = p.slots[slotIdx];
	if (!s.inUse || s.gen != gen || s.open)
		return { true, 1000 };

	const u64 safeFence = dev.GetSafeReclaimFence();
	const u64 curFrame = dev.GetGlobalFrameNumber();
	u64 waitFence = 0;
	if (!CDx12OccqPool::IsSlotCompleted(s, dev, safeFence, curFrame, waitFence))
		return { false, 0 };

	const u64 fragments = p.mapped[slotIdx];
	s.inUse = false;
	s.gen = CDx12OccqPool::NextGen(s.gen);
	p.freeList.push_back(slotIdx);

	if (fragments == 0)
		RImplementation.stats.o_culled++;

	return { true, fragments };
}

R_occlusion::occq_result R_occlusion::occq_get(u32& ID)
{
	if (!enabled || ID == iInvalidHandle)
	{
		ID = iInvalidHandle;
		return 1000;
	}

	auto& dev = xrDX12::CDx12Device::Instance();
	auto& p = GetOccqPool();

	u32 slotIdx = 0;
	u16 gen = 0;
	u64 targetFence = 0;
	{
		std::lock_guard<std::mutex> lock(p.mutex);
		slotIdx = CDx12OccqPool::HandleSlot(ID);
		gen = CDx12OccqPool::HandleGen(ID);
		if (slotIdx >= p.capacity || !p.mapped)
		{
			ID = iInvalidHandle;
			return 1000;
		}
		SOccqSlot& s = p.slots[slotIdx];
		if (!s.inUse || s.gen != gen || s.open)
		{
			ID = iInvalidHandle;
			return 1000;
		}
		// Never deadlock waiting for the currently open (unsubmitted) frame's fence!
		const u64 curFrame = dev.GetGlobalFrameNumber();
		const u64 safeFence = dev.GetSafeReclaimFence();
		u64 waitFence = s.fence;
		if (CDx12OccqPool::IsSlotCompleted(s, dev, safeFence, curFrame, waitFence))
		{
			const u64 fragments = p.mapped[slotIdx];
			s.inUse = false;
			s.gen = CDx12OccqPool::NextGen(s.gen);
			p.freeList.push_back(slotIdx);
			if (fragments == 0)
				RImplementation.stats.o_culled++;
			ID = iInvalidHandle;
			return fragments;
		}
		if (dev.IsFrameActive() && s.frame == curFrame)
		{
			ID = iInvalidHandle;
			return 1000;
		}
		targetFence = waitFence;
	}

	dev.WaitForCpu(xrDX12::EQueueType::Direct, targetFence);

	std::lock_guard<std::mutex> lock(p.mutex);
	ID = iInvalidHandle;
	if (slotIdx >= p.capacity || !p.mapped)
		return 1000;
	SOccqSlot& s = p.slots[slotIdx];
	if (!s.inUse || s.gen != gen || s.open)
		return 1000;

	const u64 fragments = p.mapped[slotIdx];
	s.inUse = false;
	s.gen = CDx12OccqPool::NextGen(s.gen);
	p.freeList.push_back(slotIdx);
	if (fragments == 0)
		RImplementation.stats.o_culled++;
	return fragments;
}

void R_occlusion::occq_close(u32& ID)
{
	if (ID == iInvalidHandle)
		return;
	auto& dev = xrDX12::CDx12Device::Instance();
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);
	const u32 slotIdx = CDx12OccqPool::HandleSlot(ID);
	const u16 gen = CDx12OccqPool::HandleGen(ID);
	if (slotIdx < p.capacity)
	{
		SOccqSlot& s = p.slots[slotIdx];
		u64 waitFence = 0;
		if (s.inUse && !s.open && s.gen == gen &&
			CDx12OccqPool::IsSlotCompleted(s, dev, dev.GetSafeReclaimFence(), dev.GetGlobalFrameNumber(), waitFence))
		{
			s.inUse = false;
			s.gen = CDx12OccqPool::NextGen(s.gen);
			p.freeList.push_back(slotIdx);
		}
	}
	ID = iInvalidHandle;
}

void R_occlusion::occq_refresh()
{
	if (!enabled)
		return;
	auto& dev = xrDX12::CDx12Device::Instance();
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);
	p.ReclaimOrphansLocked(dev, dev.GetSafeReclaimFence(), dev.GetGlobalFrameNumber(), true);
}

void R_occlusion::occq_stats()
{
	if (!occq_debug)
		return;
	auto& p = GetOccqPool();
	std::lock_guard<std::mutex> lock(p.mutex);
	Msg("R_occlusion[DX12]::occq_stats: cap=%u free=%zu in_flight=%zu",
		p.capacity, p.freeList.size(), p.capacity - p.freeList.size());
}
