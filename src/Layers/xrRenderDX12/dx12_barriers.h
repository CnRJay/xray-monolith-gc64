#pragma once

// ============================================================================
// xrRenderDX12 — Batched & Enhanced Barrier Scheduler (CDx12BarrierBatcher)
// ============================================================================
// Coalesces consecutive resource state transitions, UAV barriers, and placed-
// heap aliasing barriers per command list into a single batched API call:
//  - Enhanced Barriers (ID3D12GraphicsCommandList7::Barrier) when supported & enabled
//  - Batched Legacy ResourceBarrier fallback otherwise

#include "dx12_rhi_types.h"

#if defined(USE_DX12)
#include <d3d12.h>
#endif

#include <cstdint>
#include <vector>

namespace xrDX12
{
	struct SBarrierFrameStats
	{
		uint32_t barriersQueued   = 0;
		uint32_t barriersCoalesced = 0;
		uint32_t flushCalls       = 0;
		uint32_t enhancedFlushes  = 0;
		uint32_t legacyFlushes    = 0;
	};

	class CDx12BarrierBatcher
	{
	public:
		CDx12BarrierBatcher()
		{
			m_pending.reserve(64);
		}

		void ResetFrameStats()
		{
			m_lastFrameStats = m_curFrameStats;
			m_curFrameStats = {};
			m_pending.clear();
		}

		const SBarrierFrameStats& GetLastFrameStats() const { return m_lastFrameStats; }
		const SBarrierFrameStats& GetCurrentFrameStats() const { return m_curFrameStats; }

		void QueueTransition(
			ID3D12Resource* res,
			D3D12_RESOURCE_STATES before,
			D3D12_RESOURCE_STATES after,
			bool isBuffer = false,
			bool isDepth = false,
			uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);

		void QueueTransition(
			ID3D12Resource* res,
			EResourceState before,
			EResourceState after,
			bool isDepth = false,
			uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);

		void QueueUav(ID3D12Resource* res = nullptr);
		void QueueAliasing(ID3D12Resource* beforeRes, ID3D12Resource* afterRes);

		bool HasPending() const { return !m_pending.empty(); }

		void Flush(
			ID3D12GraphicsCommandList* cmd,
			ID3D12GraphicsCommandList7* cmd7 = nullptr,
			bool allowEnhanced = false,
			bool isComputeQueue = false,
			bool allowRaytracingSync = false);

		void DiscardPending() { m_pending.clear(); }

	private:
		enum class EKind : uint8_t
		{
			Transition = 0,
			Uav,
			Aliasing
		};

		struct SPendingBarrier
		{
			EKind                 kind        = EKind::Transition;
			ID3D12Resource*       res         = nullptr;
			ID3D12Resource*       resAfter    = nullptr; // Aliasing only
			D3D12_RESOURCE_STATES before      = D3D12_RESOURCE_STATE_COMMON;
			D3D12_RESOURCE_STATES after       = D3D12_RESOURCE_STATE_COMMON;
			uint32_t              subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			bool                  isBuffer    = false;
			bool                  isDepth     = false;
		};

		std::vector<SPendingBarrier> m_pending;
		SBarrierFrameStats           m_curFrameStats{};
		SBarrierFrameStats           m_lastFrameStats{};
	};
}
