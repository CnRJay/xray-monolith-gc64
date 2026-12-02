#pragma once

#include "r4_render_view_context.h"

// ============================================================================
// Lightweight Declarative Render Graph (DX11 Hazard-Free + DX12 Barrier Seam)
// ============================================================================
// Tracks logical resource states (SRV / UAV / RTV / DSV / Copy) per viewport.
// On DX11, declared transitions automatically clear conflicting SRV/UAV/RTV
// bindings before a pass executes so compute and graphics passes never suffer
// silent hazard unbinds. On DX12, the exact same Read/Write declarations map
// 1:1 to D3D12_RESOURCE_BARRIER batches without rewriting pass logic.

enum class ERgState : u8
{
	Undefined = 0,
	ShaderRead,
	UnorderedAccess,
	RenderTarget,
	DepthWrite,
	DepthRead,
	CopySrc,
	CopyDst,
};

enum class ERgQueue : u8
{
	Direct = 0,       // Graphics + inline compute queue
	AsyncCompute = 1, // Eligible for DX12 async compute overlap (e.g. Hi-Z, Froxels, World-Space GI, Clouds, Wind)
};

struct SRgResourceRef
{
	ID3D11Resource* resource = nullptr;
	ERgState state = ERgState::Undefined;
};

class CRenderGraph
{
public:
	static constexpr u32 MAX_TRACKED_RESOURCES = 128;
	static constexpr u32 MAX_PASS_ACCESSES = 16;

	struct SPassBuilder
	{
		CRenderGraph* graph = nullptr;
		const char* passName = nullptr;
		SRgResourceRef accesses[MAX_PASS_ACCESSES];
		u32 accessCount = 0;

		SPassBuilder& ReadSRV(ID3D11Resource* res) { return AddAccess(res, ERgState::ShaderRead); }
		SPassBuilder& ReadSRV(ID3D11View* view) { return AddViewAccess(view, ERgState::ShaderRead); }
		SPassBuilder& WriteUAV(ID3D11Resource* res) { return AddAccess(res, ERgState::UnorderedAccess); }
		SPassBuilder& WriteUAV(ID3D11View* view) { return AddViewAccess(view, ERgState::UnorderedAccess); }
		SPassBuilder& WriteRTV(ID3D11View* view) { return AddViewAccess(view, ERgState::RenderTarget); }
		SPassBuilder& WriteDSV(ID3D11View* view) { return AddViewAccess(view, ERgState::DepthWrite); }
		SPassBuilder& ReadDSV(ID3D11View* view) { return AddViewAccess(view, ERgState::DepthRead); }

		template <typename Fn>
		void Execute(ID3D11DeviceContext* ctx, Fn&& fn)
		{
			if (!graph || !ctx)
				return;
			graph->PreparePassTransitions(ctx, passName, accesses, accessCount);
			fn(ctx);
			graph->FinishPass(ctx, passName, accesses, accessCount);
		}

	private:
		SPassBuilder& AddAccess(ID3D11Resource* res, ERgState st)
		{
			if (res && accessCount < MAX_PASS_ACCESSES)
				accesses[accessCount++] = { res, st };
			return *this;
		}
		SPassBuilder& AddViewAccess(ID3D11View* view, ERgState st)
		{
			if (!view || accessCount >= MAX_PASS_ACCESSES)
				return *this;
			ID3D11Resource* res = nullptr;
			view->GetResource(&res);
			if (res)
			{
				accesses[accessCount++] = { res, st };
				res->Release();
			}
			return *this;
		}
	};

	void BeginFrame(const SRenderViewContext& viewCtx);
	void EndFrame();

	SPassBuilder Pass(const char* name);

	// Explicit state barrier helper (no-op on DX11 except clearing conflicting bindings)
	void PreparePassTransitions(ID3D11DeviceContext* ctx, const char* passName,
		const SRgResourceRef* accesses, u32 accessCount);
	void FinishPass(ID3D11DeviceContext* ctx, const char* passName,
		const SRgResourceRef* accesses, u32 accessCount);

	// Helper to unbind all compute SRVs/UAVs cleanly on DX11
	static void UnbindComputeSlots(ID3D11DeviceContext* ctx, u32 srvCount = 12, u32 uavCount = 4);

	const SRenderViewContext& GetViewContext() const { return m_viewCtx; }
	u32 GetPassCountThisFrame() const { return m_passCount; }
	u32 GetBarrierCountThisFrame() const { return m_barrierCount; }

private:
	struct STrackedEntry
	{
		ID3D11Resource* resource = nullptr;
		ERgState state = ERgState::Undefined;
	};

	ERgState FindOrInsertState(ID3D11Resource* res, ERgState newState, bool& outChanged);

	SRenderViewContext m_viewCtx;
	STrackedEntry m_tracked[MAX_TRACKED_RESOURCES];
	u32 m_trackedCount = 0;
	u32 m_passCount = 0;
	u32 m_barrierCount = 0;
};

// Lightweight zero-COM-query DX11 pass state guard.
// Replaces per-pass OMGet/RSGet/VSGet/PSGet/IAGet COM queries + AddRef/Release churn
// with clean hardware unbinding + RCache.InvalidateNativePassState(true).
struct SNativePassStateGuard
{
	ID3D11DeviceContext* ctx = nullptr;
	D3D11_VIEWPORT savedVp{};
	UINT numVp = 1;
	u32 srvUnbindCount = 8;
	bool restoreViewport = true;

	explicit SNativePassStateGuard(ID3D11DeviceContext* c, u32 maxSrvs = 8, bool preserveViewport = true)
		: ctx(c), srvUnbindCount(maxSrvs > 16 ? 16 : maxSrvs), restoreViewport(preserveViewport)
	{
		if (ctx && restoreViewport)
			ctx->RSGetViewports(&numVp, &savedVp);
	}

	~SNativePassStateGuard()
	{
		if (!ctx)
			return;

		if (srvUnbindCount > 0)
		{
			ID3D11ShaderResourceView* nullSrvs[16]{};
			ctx->PSSetShaderResources(0, srvUnbindCount, nullSrvs);
		}
		ID3D11Buffer* nullCbs[2]{};
		ctx->PSSetConstantBuffers(0, 2, nullCbs);
		ctx->VSSetShader(nullptr, nullptr, 0);
		ctx->PSSetShader(nullptr, nullptr, 0);
		ctx->GSSetShader(nullptr, nullptr, 0);
		ctx->HSSetShader(nullptr, nullptr, 0);
		ctx->DSSetShader(nullptr, nullptr, 0);
		ctx->OMSetRenderTargets(0, nullptr, nullptr);

		if (restoreViewport && numVp > 0)
			ctx->RSSetViewports(1, &savedVp);

		RCache.InvalidateNativePassState(true);
	}
};
