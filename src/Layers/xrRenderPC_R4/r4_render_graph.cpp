#include "stdafx.h"
#include "r4_render_graph.h"

void CRenderGraph::BeginFrame(const SRenderViewContext& viewCtx)
{
	m_viewCtx = viewCtx;
	m_trackedCount = 0;
	m_passCount = 0;
	m_barrierCount = 0;
}

void CRenderGraph::EndFrame()
{
	m_trackedCount = 0;
}

CRenderGraph::SPassBuilder CRenderGraph::Pass(const char* name)
{
	SPassBuilder b;
	b.graph = this;
	b.passName = name;
	b.accessCount = 0;
	return b;
}

ERgState CRenderGraph::FindOrInsertState(ID3D11Resource* res, ERgState newState, bool& outChanged)
{
	outChanged = false;
	if (!res)
		return ERgState::Undefined;

	for (u32 i = 0; i < m_trackedCount; ++i)
	{
		if (m_tracked[i].resource == res)
		{
			const ERgState prev = m_tracked[i].state;
			if (prev != newState || newState == ERgState::UnorderedAccess)
			{
				m_tracked[i].state = newState;
				outChanged = true;
			}
			return prev;
		}
	}

	if (m_trackedCount < MAX_TRACKED_RESOURCES)
	{
		m_tracked[m_trackedCount++] = { res, newState };
		outChanged = true;
	}
	return ERgState::Undefined;
}

void CRenderGraph::UnbindComputeSlots(ID3D11DeviceContext* ctx, u32 srvCount, u32 uavCount)
{
	if (!ctx)
		return;
	if (srvCount > 0)
	{
		ID3D11ShaderResourceView* nullSrvs[16] = {};
		const u32 n = srvCount > 16 ? 16 : srvCount;
		ctx->CSSetShaderResources(0, n, nullSrvs);
		RCache.InvalidateCSResources(n);
	}
	if (uavCount > 0)
	{
		ID3D11UnorderedAccessView* nullUavs[8] = {};
		const u32 n = uavCount > 8 ? 8 : uavCount;
		ctx->CSSetUnorderedAccessViews(0, n, nullUavs, nullptr);
	}
}

void CRenderGraph::PreparePassTransitions(ID3D11DeviceContext* ctx, const char* /*passName*/,
	const SRgResourceRef* accesses, u32 accessCount)
{
	bool needUnbindPsSrv = false;
	bool needUnbindCsSrv = false;
	bool needUnbindCsUav = false;
	bool needUnbindOm = false;

	for (u32 i = 0; i < accessCount; ++i)
	{
		bool changed = false;
		const ERgState prev = FindOrInsertState(accesses[i].resource, accesses[i].state, changed);
		if (!changed)
			continue;

		++m_barrierCount;
		const ERgState next = accesses[i].state;

		// DX11 hazard prevention: clear conflicting slots before rebinding
		if (next == ERgState::UnorderedAccess)
		{
			needUnbindPsSrv = true;
			needUnbindCsSrv = true;
			if (prev == ERgState::RenderTarget || prev == ERgState::DepthWrite || prev == ERgState::Undefined)
				needUnbindOm = true;
		}
		else if (next == ERgState::RenderTarget || next == ERgState::DepthWrite)
		{
			needUnbindPsSrv = true;
			needUnbindCsSrv = true;
			needUnbindCsUav = true;
		}
		else if (next == ERgState::ShaderRead)
		{
			if (prev == ERgState::UnorderedAccess)
				needUnbindCsUav = true;
			if (prev == ERgState::RenderTarget || prev == ERgState::DepthWrite)
				needUnbindOm = true;
		}
	}

	m_omUnboundForPass = false;
	if (needUnbindOm)
	{
		ctx->OMGetRenderTargets(8, m_savedRtvs, &m_savedDsv);
		ID3D11RenderTargetView* nullRtvs[8] = {};
		ctx->OMSetRenderTargets(8, nullRtvs, nullptr);
		m_omUnboundForPass = true;
	}
	if (needUnbindCsUav)
	{
		ID3D11UnorderedAccessView* nullUavs[8] = {};
		ctx->CSSetUnorderedAccessViews(0, 8, nullUavs, nullptr);
	}
	if (needUnbindCsSrv)
	{
		ID3D11ShaderResourceView* nullSrvs[16] = {};
		ctx->CSSetShaderResources(0, 16, nullSrvs);
		RCache.InvalidateCSResources(16);
	}
	if (needUnbindPsSrv)
	{
		ID3D11ShaderResourceView* nullSrvs[16] = {};
		ctx->PSSetShaderResources(0, 16, nullSrvs);
		RCache.InvalidatePSResources(16);
	}

	++m_passCount;
}

void CRenderGraph::FinishPass(ID3D11DeviceContext* ctx, const char* /*passName*/,
	const SRgResourceRef* accesses, u32 accessCount)
{
	bool hadComputeWrite = false;
	for (u32 i = 0; i < accessCount; ++i)
	{
		if (accesses[i].state == ERgState::UnorderedAccess)
		{
			hadComputeWrite = true;
			break;
		}
	}
	if (hadComputeWrite)
		UnbindComputeSlots(ctx, 12, 4);

	if (m_omUnboundForPass)
	{
		ctx->OMSetRenderTargets(8, m_savedRtvs, m_savedDsv);
		for (auto*& rtv : m_savedRtvs)
		{
			if (rtv) { rtv->Release(); rtv = nullptr; }
		}
		if (m_savedDsv) { m_savedDsv->Release(); m_savedDsv = nullptr; }
		m_omUnboundForPass = false;
	}
}
