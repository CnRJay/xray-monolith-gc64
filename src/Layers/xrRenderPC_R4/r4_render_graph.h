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

	// Saved OM targets restored automatically at FinishPass so legacy X-Ray passes never lose RTV/DSV
	ID3D11RenderTargetView* m_savedRtvs[8]{};
	ID3D11DepthStencilView* m_savedDsv = nullptr;
	bool m_omUnboundForPass = false;
};
