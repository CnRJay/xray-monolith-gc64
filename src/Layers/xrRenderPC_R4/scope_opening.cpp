#include "stdafx.h"

// 3DSS with PIP off hides the weapon behind the lens, then puts the world depth back inside the opening.
// Weapon glows draw later and would pass that depth test, so the opening is closed while they draw.

// clear the mask and hand it to the opening draw
ID3DRenderTargetView* CRenderTarget::scope_opening_begin()
{
	if (!rt_scope_opening || !rt_scope_opening->pRT)
		return nullptr;
#if defined(USE_DX12)
	clear_rt_neutral(rt_scope_opening, 0.f, 0.f, 0.f, 0.f);
#else
	const FLOAT zero[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->ClearRenderTargetView(rt_scope_opening->pRT, zero);
#endif
	m_scope_opening_frame = Device.GetRenderFrame();
	return rt_scope_opening->pRT;
}

bool CRenderTarget::scope_opening_ready() const
{
	return m_scope_opening_frame == Device.GetRenderFrame() && s_scope_opening_depth && rt_scope_opening && rt_tempzb;
}

// restore false closes the opening, true writes the world depth back
void CRenderTarget::scope_opening_depth(bool restore)
{
	PIX_EVENT(SCOPE_OPENING_DEPTH);

	// depth only, a bound color target would take undefined values from this shader
	ID3DRenderTargetView* color[4];
	for (u32 i = 0; i < 4; ++i)
	{
		color[i] = RCache.get_RT(i);
		RCache.set_RT(NULL, i);
	}

	u32 Offset = 0;
	const float w = float(Device.m_rt_view.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight);
	const u32 C = color_rgba(255, 255, 255, 255);
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.f, C, 0.f, 1.f); pv++;
	pv->set(0, 0, EPS_S, 1.f, C, 0.f, 0.f); pv++;
	pv->set(w, h, EPS_S, 1.f, C, 1.f, 1.f); pv++;
	pv->set(w, 0, EPS_S, 1.f, C, 1.f, 0.f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_scope_opening_depth->E[0]);
	RCache.set_c("scope_opening_restore", restore ? 1.f : 0.f, 0.f, 0.f, 0.f);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	for (u32 i = 0; i < 4; ++i)
		RCache.set_RT(color[i], i);
}
