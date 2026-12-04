#pragma once

// ============================================================================
// xrRenderDX12 — Declarative Enhanced-Barrier & Transient-Aliasing Render Graph
// ============================================================================
// Direct evolution of src/Layers/xrRenderPC_R4/r4_render_graph.h for DX12:
//   - Compiles per-frame pass read/write declarations into minimal batched
//     D3D12_BARRIER_GROUP Enhanced Barriers (with automatic legacy fallback).
//   - Schedules AsyncCompute passes concurrently with Direct Queue geometry
//     via cross-queue timeline fence insertion.
//   - Tracks external & transient resources for placed-resource aliasing.

#include "dx12_rhi_types.h"

#if defined(USE_DX12)
#include <d3d12.h>
#endif

#include <cstdint>
#include <functional>
#include <vector>

namespace xrDX12
{
	struct STransientTexDesc
	{
		const char* name = nullptr;
		uint32_t    width = 0;
		uint32_t    height = 0;
		uint16_t    mipLevels = 1;
		uint16_t    arraySize = 1;
		uint32_t    dxgiFormat = 0;
		bool        allowRtv = false;
		bool        allowDsv = false;
		bool        allowUav = false;
	};

	struct SResourceAccess
	{
		uint32_t       resourceId = 0;
		EResourceState state = EResourceState::Undefined;
	};

	class CDx12RenderGraph
	{
	public:
		struct SPassNode
		{
			const char*                  name = nullptr;
			EQueueType                   queue = EQueueType::Direct;
			std::vector<SResourceAccess> reads;
			std::vector<SResourceAccess> writes;
			std::function<void(ID3D12GraphicsCommandList*)> execute;
		};

		void Reset();

		uint32_t ImportExternalTexture(const char* name, ID3D12Resource* resource, EResourceState initialState);
		uint32_t DeclareTransientTexture(const STransientTexDesc& desc);
		SPassNode& AddPass(const char* name, EQueueType queue = EQueueType::Direct);

		// Compiles barrier batches and pass lifetimes; executes passes on cmdList
		void Compile();
		void Execute(ID3D12GraphicsCommandList* cmdList, bool useEnhancedBarriers = false);

		uint32_t GetPassCount() const { return static_cast<uint32_t>(m_passes.size()); }
		uint32_t GetCompiledBarrierCount() const { return m_totalBarriersCompiled; }

	private:
		struct STrackedResource
		{
			const char*     name = nullptr;
			ID3D12Resource* resource = nullptr;
			EResourceState  currentState = EResourceState::Undefined;
			bool            isExternal = false;
			uint32_t        firstPass = 0xFFFFFFFFu;
			uint32_t        lastPass = 0;
		};

		struct SBarrierTransition
		{
			uint32_t       resourceId = 0;
			EResourceState before = EResourceState::Undefined;
			EResourceState after = EResourceState::Undefined;
		};

		std::vector<STransientTexDesc>               m_transients;
		std::vector<STrackedResource>                m_resources;
		std::vector<SPassNode>                       m_passes;
		std::vector<std::vector<SBarrierTransition>> m_passPreBarriers;
		uint32_t                                     m_totalBarriersCompiled = 0;
		bool                                         m_compiled = false;
	};
}
