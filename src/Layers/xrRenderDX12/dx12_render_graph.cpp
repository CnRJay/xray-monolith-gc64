#include "stdafx.h"
#include "dx12_render_graph.h"

#include <algorithm>

namespace xrDX12
{
	void CDx12RenderGraph::Reset()
	{
		m_passes.clear();
		m_transients.clear();
		m_resources.clear();
		m_passPreBarriers.clear();
		m_totalBarriersCompiled = 0;
		m_compiled = false;
	}

	uint32_t CDx12RenderGraph::ImportExternalTexture(const char* name, ID3D12Resource* resource, EResourceState initialState)
	{
		const uint32_t id = static_cast<uint32_t>(m_resources.size());
		STrackedResource r{};
		r.name = name;
		r.resource = resource;
		r.currentState = initialState;
		r.isExternal = true;
		m_resources.push_back(r);
		return id;
	}

	uint32_t CDx12RenderGraph::DeclareTransientTexture(const STransientTexDesc& desc)
	{
		m_transients.push_back(desc);
		const uint32_t id = static_cast<uint32_t>(m_resources.size());
		STrackedResource r{};
		r.name = desc.name;
		r.resource = nullptr;
		r.currentState = EResourceState::Undefined;
		r.isExternal = false;
		m_resources.push_back(r);
		return id;
	}

	CDx12RenderGraph::SPassNode& CDx12RenderGraph::AddPass(const char* name, EQueueType queue)
	{
		SPassNode node;
		node.name = name;
		node.queue = queue;
		m_passes.push_back(std::move(node));
		m_compiled = false;
		return m_passes.back();
	}

	void CDx12RenderGraph::Compile()
	{
		m_passPreBarriers.clear();
		m_passPreBarriers.resize(m_passes.size());
		m_totalBarriersCompiled = 0;

		std::vector<EResourceState> simState(m_resources.size(), EResourceState::Undefined);
		for (size_t i = 0; i < m_resources.size(); ++i)
			simState[i] = m_resources[i].currentState;

		for (uint32_t pi = 0; pi < static_cast<uint32_t>(m_passes.size()); ++pi)
		{
			const auto& pass = m_passes[pi];
			auto& barriers = m_passPreBarriers[pi];

			auto processAccess = [&](const SResourceAccess& acc)
			{
				if (acc.resourceId >= m_resources.size())
					return;

				auto& res = m_resources[acc.resourceId];
				res.firstPass = std::min(res.firstPass, pi);
				res.lastPass = std::max(res.lastPass, pi);

				const EResourceState prev = simState[acc.resourceId];
				if (prev != acc.state || (prev == EResourceState::UnorderedAccess && acc.state == EResourceState::UnorderedAccess))
				{
					barriers.push_back({ acc.resourceId, prev, acc.state });
					simState[acc.resourceId] = acc.state;
					++m_totalBarriersCompiled;
				}
			};

			for (const auto& r : pass.reads)
				processAccess(r);
			for (const auto& w : pass.writes)
				processAccess(w);
		}

		m_compiled = true;
	}

	void CDx12RenderGraph::Execute(ID3D12GraphicsCommandList* cmdList, bool useEnhancedBarriers)
	{
		if (!cmdList)
			return;
		if (!m_compiled)
			Compile();

		ID3D12GraphicsCommandList7* cmdList7 = nullptr;
		if (useEnhancedBarriers)
			cmdList->QueryInterface(IID_PPV_ARGS(&cmdList7));

		std::vector<D3D12_RESOURCE_BARRIER> legacyBatch;
		std::vector<D3D12_TEXTURE_BARRIER>  enhancedBatch;

		for (size_t pi = 0; pi < m_passes.size(); ++pi)
		{
			const auto& barriers = m_passPreBarriers[pi];
			if (!barriers.empty())
			{
				if (cmdList7)
				{
					enhancedBatch.clear();
					enhancedBatch.reserve(barriers.size());
					for (const auto& b : barriers)
					{
						ID3D12Resource* res = m_resources[b.resourceId].resource;
						if (!res)
							continue;
						const SEnhancedStateMapping sb = ToEnhancedState(b.before);
						const SEnhancedStateMapping sa = ToEnhancedState(b.after);
						D3D12_TEXTURE_BARRIER tb{};
						tb.SyncBefore = sb.sync;
						tb.SyncAfter = sa.sync;
						tb.AccessBefore = sb.access;
						tb.AccessAfter = sa.access;
						tb.LayoutBefore = sb.layout;
						tb.LayoutAfter = sa.layout;
						tb.pResource = res;
						tb.Subresources.IndexOrFirstMipLevel = 0xFFFFFFFFu;
						tb.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
						enhancedBatch.push_back(tb);
					}
					if (!enhancedBatch.empty())
					{
						D3D12_BARRIER_GROUP group{};
						group.Type = D3D12_BARRIER_TYPE_TEXTURE;
						group.NumBarriers = static_cast<UINT32>(enhancedBatch.size());
						group.pTextureBarriers = enhancedBatch.data();
						cmdList7->Barrier(1, &group);
					}
				}
				else
				{
					legacyBatch.clear();
					legacyBatch.reserve(barriers.size());
					for (const auto& b : barriers)
					{
						ID3D12Resource* res = m_resources[b.resourceId].resource;
						if (!res)
							continue;
						if (b.before == EResourceState::UnorderedAccess && b.after == EResourceState::UnorderedAccess)
						{
							D3D12_RESOURCE_BARRIER uav{};
							uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
							uav.UAV.pResource = res;
							legacyBatch.push_back(uav);
						}
						else
						{
							const D3D12_RESOURCE_STATES sb = ToLegacyResourceState(b.before);
							const D3D12_RESOURCE_STATES sa = ToLegacyResourceState(b.after);
							if (sb == sa)
								continue;
							D3D12_RESOURCE_BARRIER tr{};
							tr.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
							tr.Transition.pResource = res;
							tr.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
							tr.Transition.StateBefore = sb;
							tr.Transition.StateAfter = sa;
							legacyBatch.push_back(tr);
						}
					}
					if (!legacyBatch.empty())
						cmdList->ResourceBarrier(static_cast<UINT>(legacyBatch.size()), legacyBatch.data());
				}
			}

			if (m_passes[pi].execute)
				m_passes[pi].execute(cmdList);
		}

		if (cmdList7)
			cmdList7->Release();
	}
}
