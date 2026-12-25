#include "stdafx.h"
#include "dx12_barriers.h"

#include <algorithm>

namespace xrDX12
{
	namespace
	{
		struct SEnhancedMapping
		{
			D3D12_BARRIER_SYNC   sync;
			D3D12_BARRIER_ACCESS access;
			D3D12_BARRIER_LAYOUT layout;
		};

		static SEnhancedMapping MapLegacyStateToEnhanced(
			D3D12_RESOURCE_STATES state, bool isBuffer, bool isDepth, bool isComputeQueue, bool /*isBefore*/, bool allowRaytracingSync)
		{
			// Exact D3D12 Enhanced Barrier mapping for legacy-created & placed resources.
			// Key validation invariants:
			//  - Compute queues must never reference PIXEL_SHADING / RENDER_TARGET / DEPTH_STENCIL / ALL_SHADING.
			//  - COMMON/PRESENT uses SYNC_ALL + ACCESS_COMMON so legacy-barrier SDK interop has zero hazards.
			//  - Buffers ignore layout completely (mapped to D3D12_BUFFER_BARRIER).
			if (state == D3D12_RESOURCE_STATE_COMMON) // == D3D12_RESOURCE_STATE_PRESENT
			{
				// Use SYNC_ALL + ACCESS_COMMON for both before and after so transitioning a resource
				// to COMMON prior to legacy-barrier SDK interop (Streamline DLSS / AMD FSR) on the
				// same command list never triggers D3D12 ID=1417 (access after SYNC_NONE).
				return { isComputeQueue ? D3D12_BARRIER_SYNC_COMPUTE_SHADING : D3D12_BARRIER_SYNC_ALL,
						 D3D12_BARRIER_ACCESS_COMMON,
						 D3D12_BARRIER_LAYOUT_COMMON };
			}

			// Must precede SRV bitmask check because D3D12_RESOURCE_STATE_GENERIC_READ includes
			// PIXEL_SHADER_RESOURCE and NON_PIXEL_SHADER_RESOURCE bits.
			if (state == D3D12_RESOURCE_STATE_GENERIC_READ)
			{
				if (isBuffer)
				{
					D3D12_BARRIER_SYNC sync = isComputeQueue
						? (D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_COPY)
						: (D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_INDEX_INPUT | D3D12_BARRIER_SYNC_EXECUTE_INDIRECT | D3D12_BARRIER_SYNC_COPY);
					if (allowRaytracingSync && !isComputeQueue)
						sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
					const D3D12_BARRIER_ACCESS acc = isComputeQueue
						? (D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT | D3D12_BARRIER_ACCESS_COPY_SOURCE)
						: (D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_INDEX_BUFFER | D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT | D3D12_BARRIER_ACCESS_COPY_SOURCE);
					return { sync, acc, D3D12_BARRIER_LAYOUT_COMMON };
				}
				return { isComputeQueue ? (D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_COPY)
										: (D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_COPY),
						 D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE,
						 (isDepth && !isComputeQueue) ? D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ : D3D12_BARRIER_LAYOUT_GENERIC_READ };
			}

			if (state == D3D12_RESOURCE_STATE_INDEX_BUFFER)
			{
				return { D3D12_BARRIER_SYNC_INDEX_INPUT,
						 D3D12_BARRIER_ACCESS_INDEX_BUFFER,
						 D3D12_BARRIER_LAYOUT_COMMON };
			}

			if (state == D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER)
			{
				return { isComputeQueue ? D3D12_BARRIER_SYNC_COMPUTE_SHADING : D3D12_BARRIER_SYNC_ALL_SHADING,
						 isComputeQueue ? D3D12_BARRIER_ACCESS_CONSTANT_BUFFER
										: (D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER),
						 D3D12_BARRIER_LAYOUT_COMMON };
			}

			if (state == D3D12_RESOURCE_STATE_RENDER_TARGET)
			{
				return { D3D12_BARRIER_SYNC_RENDER_TARGET,
						 D3D12_BARRIER_ACCESS_RENDER_TARGET,
						 D3D12_BARRIER_LAYOUT_RENDER_TARGET };
			}

			if (state == D3D12_RESOURCE_STATE_DEPTH_WRITE)
			{
				return { D3D12_BARRIER_SYNC_DEPTH_STENCIL,
						 D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
						 D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE };
			}

			if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
			{
				return { isComputeQueue ? D3D12_BARRIER_SYNC_COMPUTE_SHADING
										: (D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING),
						 D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
						 D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS };
			}

			if (state == D3D12_RESOURCE_STATE_COPY_SOURCE)
			{
				return { D3D12_BARRIER_SYNC_COPY,
						 D3D12_BARRIER_ACCESS_COPY_SOURCE,
						 D3D12_BARRIER_LAYOUT_COPY_SOURCE };
			}

			if (state == D3D12_RESOURCE_STATE_COPY_DEST)
			{
				return { D3D12_BARRIER_SYNC_COPY,
						 D3D12_BARRIER_ACCESS_COPY_DEST,
						 D3D12_BARRIER_LAYOUT_COPY_DEST };
			}

			if (state == D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)
			{
				return { D3D12_BARRIER_SYNC_EXECUTE_INDIRECT,
						 D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT,
						 D3D12_BARRIER_LAYOUT_COMMON };
			}

			if (state == D3D12_RESOURCE_STATE_RESOLVE_SOURCE)
			{
				return { D3D12_BARRIER_SYNC_RESOLVE,
						 D3D12_BARRIER_ACCESS_RESOLVE_SOURCE,
						 D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE };
			}

			if (state == D3D12_RESOURCE_STATE_RESOLVE_DEST)
			{
				return { D3D12_BARRIER_SYNC_RESOLVE,
						 D3D12_BARRIER_ACCESS_RESOLVE_DEST,
						 D3D12_BARRIER_LAYOUT_RESOLVE_DEST };
			}

			if (state == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE)
			{
				return { D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COMPUTE_SHADING,
						 D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE,
						 D3D12_BARRIER_LAYOUT_COMMON };
			}

			if ((state & D3D12_RESOURCE_STATE_DEPTH_READ) != 0)
			{
				D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_DEPTH_STENCIL;
				D3D12_BARRIER_ACCESS acc = D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
				D3D12_BARRIER_LAYOUT lay = D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
				if ((state & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) != 0)
				{
					sync |= D3D12_BARRIER_SYNC_ALL_SHADING;
					acc |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
					// D3D12 Enhanced Barriers spec: DEPTH_STENCIL_READ + SHADER_RESOURCE requires DIRECT_QUEUE_GENERIC_READ
					// (plain GENERIC_READ does not permit DEPTH_STENCIL_READ access).
					lay = D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ;
				}
				return { sync, acc, lay };
			}

			if ((state & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) != 0)
			{
				D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_NONE;
				if (isComputeQueue)
				{
					sync = D3D12_BARRIER_SYNC_COMPUTE_SHADING;
				}
				else
				{
					if (state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
						sync |= D3D12_BARRIER_SYNC_PIXEL_SHADING;
					if (state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
						sync |= D3D12_BARRIER_SYNC_NON_PIXEL_SHADING;
					// Include BLAS build sync for buffers in NON_PIXEL_SHADER_RESOURCE on DXR-capable devices
					if (isBuffer && allowRaytracingSync && (state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
						sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
				}
				// D3D12 Enhanced Barriers spec: SHADER_RESOURCE access requires LAYOUT_SHADER_RESOURCE
				// (even for depth/stencil textures; LAYOUT_DEPTH_STENCIL_READ is incompatible with ACCESS_SHADER_RESOURCE).
				const D3D12_BARRIER_LAYOUT lay = isBuffer
					? D3D12_BARRIER_LAYOUT_COMMON
					: D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
				return { sync, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, lay };
			}

			return { isComputeQueue ? D3D12_BARRIER_SYNC_COMPUTE_SHADING : D3D12_BARRIER_SYNC_ALL,
					 D3D12_BARRIER_ACCESS_COMMON,
					 D3D12_BARRIER_LAYOUT_COMMON };
		}
	} // namespace

	void CDx12BarrierBatcher::QueueTransition(
		ID3D12Resource* res,
		D3D12_RESOURCE_STATES before,
		D3D12_RESOURCE_STATES after,
		bool isBuffer,
		bool isDepth,
		uint32_t subresource)
	{
		if (!res || before == after)
			return;

		// Coalesce consecutive transitions on the exact same (resource, subresource)
		for (int i = static_cast<int>(m_pending.size()) - 1; i >= 0; --i)
		{
			auto& prev = m_pending[i];
			if (prev.kind == EKind::Aliasing)
				break; // Never reorder across an aliasing barrier
			if (prev.kind == EKind::Transition && prev.res == res)
			{
				if (prev.subresource == subresource && prev.after == before)
				{
					++m_curFrameStats.barriersCoalesced;
					if (prev.before == after)
					{
						m_pending.erase(m_pending.begin() + i);
					}
					else
					{
						prev.after = after;
					}
					return;
				}
				break;
			}
		}

		SPendingBarrier b{};
		b.kind = EKind::Transition;
		b.res = res;
		b.before = before;
		b.after = after;
		b.subresource = subresource;
		b.isBuffer = isBuffer;
		b.isDepth = isDepth;
		m_pending.push_back(b);
		++m_curFrameStats.barriersQueued;
	}

	void CDx12BarrierBatcher::QueueTransition(
		ID3D12Resource* res,
		EResourceState before,
		EResourceState after,
		bool isDepth,
		uint32_t subresource)
	{
		if (!res || before == after)
			return;
		QueueTransition(res, ToLegacyResourceState(before), ToLegacyResourceState(after), false, isDepth, subresource);
	}

	void CDx12BarrierBatcher::QueueUav(ID3D12Resource* res)
	{
		// Deduplicate consecutive UAV barriers for the same resource
		for (int i = static_cast<int>(m_pending.size()) - 1; i >= 0; --i)
		{
			if (m_pending[i].kind != EKind::Uav)
				break;
			if (m_pending[i].res == res || m_pending[i].res == nullptr)
			{
				++m_curFrameStats.barriersCoalesced;
				return;
			}
		}
		SPendingBarrier b{};
		b.kind = EKind::Uav;
		b.res = res;
		m_pending.push_back(b);
		++m_curFrameStats.barriersQueued;
	}

	void CDx12BarrierBatcher::QueueAliasing(ID3D12Resource* beforeRes, ID3D12Resource* afterRes)
	{
		if (!afterRes && !beforeRes)
			return;
		SPendingBarrier b{};
		b.kind = EKind::Aliasing;
		b.res = beforeRes;
		b.resAfter = afterRes;
		m_pending.push_back(b);
		++m_curFrameStats.barriersQueued;
	}

	void CDx12BarrierBatcher::Flush(
		ID3D12GraphicsCommandList* cmd,
		ID3D12GraphicsCommandList7* cmd7,
		bool allowEnhanced,
		bool isComputeQueue,
		bool allowRaytracingSync)
	{
		if (!cmd || m_pending.empty())
		{
			m_pending.clear();
			return;
		}

		++m_curFrameStats.flushCalls;

		if (allowEnhanced && cmd7 != nullptr)
		{
			D3D12_TEXTURE_BARRIER texBarriers[64]{};
			D3D12_BUFFER_BARRIER  bufBarriers[32]{};
			D3D12_GLOBAL_BARRIER  globalBarrier{};
			uint32_t texCount = 0;
			uint32_t bufCount = 0;
			bool hasUavGlobal = false;
			bool hasAliasingGlobal = false;

			auto flushEnhancedChunk = [&]()
			{
				D3D12_BARRIER_GROUP groups[3]{};
				uint32_t numGroups = 0;
				if (texCount > 0)
				{
					groups[numGroups].Type = D3D12_BARRIER_TYPE_TEXTURE;
					groups[numGroups].NumBarriers = texCount;
					groups[numGroups].pTextureBarriers = texBarriers;
					++numGroups;
				}
				if (bufCount > 0)
				{
					groups[numGroups].Type = D3D12_BARRIER_TYPE_BUFFER;
					groups[numGroups].NumBarriers = bufCount;
					groups[numGroups].pBufferBarriers = bufBarriers;
					++numGroups;
				}
				if (hasAliasingGlobal)
				{
					globalBarrier.SyncBefore = isComputeQueue
						? (D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_COPY)
						: D3D12_BARRIER_SYNC_ALL;
					globalBarrier.SyncAfter = globalBarrier.SyncBefore;
					globalBarrier.AccessBefore = D3D12_BARRIER_ACCESS_COMMON;
					globalBarrier.AccessAfter = D3D12_BARRIER_ACCESS_COMMON;
					groups[numGroups].Type = D3D12_BARRIER_TYPE_GLOBAL;
					groups[numGroups].NumBarriers = 1;
					groups[numGroups].pGlobalBarriers = &globalBarrier;
					++numGroups;
				}
				else if (hasUavGlobal)
				{
					globalBarrier.SyncBefore = isComputeQueue
						? D3D12_BARRIER_SYNC_COMPUTE_SHADING
						: (D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING);
					globalBarrier.SyncAfter = globalBarrier.SyncBefore;
					globalBarrier.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
					globalBarrier.AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
					groups[numGroups].Type = D3D12_BARRIER_TYPE_GLOBAL;
					groups[numGroups].NumBarriers = 1;
					groups[numGroups].pGlobalBarriers = &globalBarrier;
					++numGroups;
				}
				if (numGroups > 0)
				{
					cmd7->Barrier(numGroups, groups);
					++m_curFrameStats.enhancedFlushes;
				}
				texCount = 0;
				bufCount = 0;
				hasUavGlobal = false;
				hasAliasingGlobal = false;
			};

			bool aliasingGlobalEmittedForRun = false;
			for (const auto& p : m_pending)
			{
				if (p.kind == EKind::Aliasing)
				{
					// Flush any prior barriers once per contiguous aliasing run, emit global execution+cache flush
					// for aliased placed resources, then re-initialize each newly activated texture layout via
					// UNDEFINED -> COMMON with D3D12_TEXTURE_BARRIER_FLAG_DISCARD (per D3D12 Enhanced Barriers spec).
					if (!aliasingGlobalEmittedForRun)
					{
						if (texCount > 0 || bufCount > 0 || hasUavGlobal)
							flushEnhancedChunk();
						hasAliasingGlobal = true;
						flushEnhancedChunk();
						aliasingGlobalEmittedForRun = true;
					}
					if (p.resAfter != nullptr)
					{
						if (texCount >= 64)
							flushEnhancedChunk();
						D3D12_TEXTURE_BARRIER& tb = texBarriers[texCount++];
						tb.SyncBefore = D3D12_BARRIER_SYNC_NONE;
						tb.SyncAfter = isComputeQueue ? D3D12_BARRIER_SYNC_COMPUTE_SHADING : D3D12_BARRIER_SYNC_ALL;
						tb.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
						tb.AccessAfter = D3D12_BARRIER_ACCESS_COMMON;
						tb.LayoutBefore = D3D12_BARRIER_LAYOUT_UNDEFINED;
						tb.LayoutAfter = D3D12_BARRIER_LAYOUT_COMMON;
						tb.pResource = p.resAfter;
						tb.Subresources.IndexOrFirstMipLevel = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
						tb.Subresources.NumMipLevels = 0;
						tb.Subresources.FirstArraySlice = 0;
						tb.Subresources.NumArraySlices = 0;
						tb.Subresources.FirstPlane = 0;
						tb.Subresources.NumPlanes = 0;
						tb.Flags = D3D12_TEXTURE_BARRIER_FLAG_DISCARD;
					}
					continue;
				}
				aliasingGlobalEmittedForRun = false;
				if (p.kind == EKind::Uav)
				{
					hasUavGlobal = true;
					continue;
				}

				const auto mb = MapLegacyStateToEnhanced(p.before, p.isBuffer, p.isDepth, isComputeQueue, true, allowRaytracingSync);
				const auto ma = MapLegacyStateToEnhanced(p.after, p.isBuffer, p.isDepth, isComputeQueue, false, allowRaytracingSync);

				if (p.isBuffer)
				{
					if (bufCount >= 32)
						flushEnhancedChunk();
					D3D12_BUFFER_BARRIER& bb = bufBarriers[bufCount++];
					bb.SyncBefore = mb.sync;
					bb.SyncAfter = ma.sync;
					bb.AccessBefore = mb.access;
					bb.AccessAfter = ma.access;
					bb.pResource = p.res;
					bb.Offset = 0;
					bb.Size = UINT64_MAX;
				}
				else
				{
					if (texCount >= 64)
						flushEnhancedChunk();
					D3D12_TEXTURE_BARRIER& tb = texBarriers[texCount++];
					tb.SyncBefore = mb.sync;
					tb.SyncAfter = ma.sync;
					tb.AccessBefore = mb.access;
					tb.AccessAfter = ma.access;
					tb.LayoutBefore = mb.layout;
					tb.LayoutAfter = ma.layout;
					tb.pResource = p.res;
					// D3D12 spec: NumMipLevels == 0 means IndexOrFirstMipLevel is a single subresource index (or 0xFFFFFFFF for all).
					tb.Subresources.IndexOrFirstMipLevel = p.subresource;
					tb.Subresources.NumMipLevels = 0;
					tb.Subresources.FirstArraySlice = 0;
					tb.Subresources.NumArraySlices = 0;
					tb.Subresources.FirstPlane = 0;
					tb.Subresources.NumPlanes = 0;
					tb.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
				}
			}

			flushEnhancedChunk();
			m_pending.clear();
			return;
		}

		// Batched legacy ResourceBarrier path (also handles aliasing barriers cleanly)
		D3D12_RESOURCE_BARRIER legacy[64]{};
		uint32_t count = 0;
		auto flushLegacyChunk = [&]()
		{
			if (count > 0)
			{
				cmd->ResourceBarrier(count, legacy);
				++m_curFrameStats.legacyFlushes;
				count = 0;
			}
		};

		for (const auto& p : m_pending)
		{
			if (count >= 64)
				flushLegacyChunk();
			D3D12_RESOURCE_BARRIER& b = legacy[count++];
			b = {};
			if (p.kind == EKind::Transition)
			{
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
				b.Transition.pResource = p.res;
				b.Transition.Subresource = p.subresource;
				b.Transition.StateBefore = p.before;
				b.Transition.StateAfter = p.after;
			}
			else if (p.kind == EKind::Uav)
			{
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
				b.UAV.pResource = p.res;
			}
			else
			{
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
				b.Aliasing.pResourceBefore = p.res;
				b.Aliasing.pResourceAfter = p.resAfter;
			}
		}

		flushLegacyChunk();
		m_pending.clear();
	}
}
