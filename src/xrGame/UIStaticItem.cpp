#include "stdafx.h"
#include "UIStaticItem.h"
#include "ui_base.h"


void CreateUIGeom()
{
	UIRender->CreateUIGeom();
}

void DestroyUIGeom()
{
	UIRender->DestroyUIGeom();
}

CUIStaticItem::CUIStaticItem()
{
	uFlags.zero();
	vSize.set(0, 0);
	TextureRect.set(0, 0, 0, 0);
	vHeadingPivot.set(0, 0);
	vHeadingOffset.set(0, 0);
	dwColor = 0xffffffff;
	m_fit = tfFill;
}

void CUIStaticItem::ComputeRenderUV(Frect& uv) const
{
	uv = TextureRect;
	if (m_fit != tfCover)
		return;

	float rw = TextureRect.width();
	float rh = TextureRect.height();
	if (rw <= 0.0f || rh <= 0.0f || vSize.y <= 0.0f)
		return;

	float aspect = vSize.x / vSize.y;
	float vw = rw;
	float vh = rh;
	if (rw / rh > aspect)
		vw = rh * aspect;
	else
		vh = rw / aspect;

	uv.x1 = TextureRect.x1 + (rw - vw) * 0.5f;
	uv.y1 = TextureRect.y1 + (rh - vh) * 0.5f;
	uv.x2 = uv.x1 + vw;
	uv.y2 = uv.y1 + vh;
}

void CUIStaticItem::ResetHeadingPivot()
{
	uFlags.set(flValidHeadingPivot, FALSE);
	uFlags.set(flFixedLTWhileHeading,FALSE);
}

void CUIStaticItem::SetHeadingPivot(const Fvector2& p, const Fvector2& offset, bool fixedLT)
{
	vHeadingPivot = p;
	vHeadingOffset = offset;
	uFlags.set(flValidHeadingPivot, TRUE);
	if (fixedLT)
		uFlags.set(flFixedLTWhileHeading,TRUE);
	else
		uFlags.set(flFixedLTWhileHeading,FALSE);
}

void CUIStaticItem::RenderInternal(const Fvector2& in_pos)
{
	Fvector2 pos;
	UI().ClientToScreenScaled(pos, in_pos.x, in_pos.y);
	UI().AlignPixel(pos.x);
	UI().AlignPixel(pos.y);

	Fvector2 ts;
	UIRender->GetActiveTextureResolution(ts);
	if (ts.x <= 0.0f || ts.y <= 0.0f)
		return;

	if (!uFlags.test(flValidSize))
		SetSize(ts);

	if (!uFlags.test(flValidTextureRect))
		SetTextureRect(Frect().set(0, 0, ts.x, ts.y));

	Fvector2 LTp, RBp;
	Fvector2 LTt, RBt;
	//координаты на экране в пикселях
	LTp.set(pos);

	UI().ClientToScreenScaled(RBp, vSize.x, vSize.y);
	RBp.add(pos);

	//текстурные координаты
	Frect uv;
	ComputeRenderUV(uv);
	LTt.set(uv.x1 / ts.x, uv.y1 / ts.y);
	RBt.set(uv.x2 / ts.x, uv.y2 / ts.y);

	float offset = -0.5f;
	if (UI().m_currentPointType == IUIRender::pttLIT)
		offset = 0.0f;

	LTp.x += offset;
	LTp.y += offset;
	RBp.x += offset;
	RBp.y += offset;

	// Fast axis-aligned clip path for standard 2D UI quads (avoids sPoly2D + 4-plane Sutherland-Hodgman)
	if (UI().m_currentPointType != IUIRender::pttLIT && !UI().HasCustomClip())
	{
		const Frect fr = { 0.0f, 0.0f, UI().ClientToScreenScaledX(UI_BASE_WIDTH), UI().ClientToScreenScaledY(UI_BASE_HEIGHT) };
		if (RBp.x <= fr.x1 || LTp.x >= fr.x2 || RBp.y <= fr.y1 || LTp.y >= fr.y2)
			return;

		const float invW = (RBp.x > LTp.x) ? (1.0f / (RBp.x - LTp.x)) : 0.0f;
		const float invH = (RBp.y > LTp.y) ? (1.0f / (RBp.y - LTp.y)) : 0.0f;
		const float du = RBt.x - LTt.x;
		const float dv = RBt.y - LTt.y;

		if (LTp.x < fr.x1) { LTt.x += (fr.x1 - LTp.x) * invW * du; LTp.x = fr.x1; }
		if (RBp.x > fr.x2) { RBt.x -= (RBp.x - fr.x2) * invW * du; RBp.x = fr.x2; }
		if (LTp.y < fr.y1) { LTt.y += (fr.y1 - LTp.y) * invH * dv; LTp.y = fr.y1; }
		if (RBp.y > fr.y2) { RBt.y -= (RBp.y - fr.y2) * invH * dv; RBp.y = fr.y2; }

		UIRender->PushPoint(LTp.x, LTp.y, 0, dwColor, LTt.x, LTt.y);
		UIRender->PushPoint(RBp.x, LTp.y, 0, dwColor, RBt.x, LTt.y);
		UIRender->PushPoint(RBp.x, RBp.y, 0, dwColor, RBt.x, RBt.y);

		UIRender->PushPoint(LTp.x, LTp.y, 0, dwColor, LTt.x, LTt.y);
		UIRender->PushPoint(RBp.x, RBp.y, 0, dwColor, RBt.x, RBt.y);
		UIRender->PushPoint(LTp.x, RBp.y, 0, dwColor, LTt.x, RBt.y);
		return;
	}

	// clip poly
	sPoly2D S;
	S.resize(4);

	S[0].set(LTp.x, LTp.y, LTt.x, LTt.y); // LT
	S[1].set(RBp.x, LTp.y, RBt.x, LTt.y); // RT
	S[2].set(RBp.x, RBp.y, RBt.x, RBt.y); // RB
	S[3].set(LTp.x, RBp.y, LTt.x, RBt.y); // LB

	sPoly2D D;
	sPoly2D C;
	sPoly2D* R = NULL;

	if (UI().m_currentPointType != IUIRender::pttLIT)
		R = UI().ActiveClipFrustum().ClipPoly(S, D);
	else
	{
		R = UI().ScreenFrustumLIT().ClipPoly(S, D);
		if (R && UI().HasCustomClip())
			R = UI().ActiveClipFrustum().ClipPoly(*R, C);
	}

	if (R && R->size())
	{
		for (u32 k = 0; k < R->size() - 2; ++k)
		{
			UIRender->PushPoint((*R)[0 + 0].pt.x, (*R)[0 + 0].pt.y, 0, dwColor, (*R)[0 + 0].uv.x, (*R)[0 + 0].uv.y);
			UIRender->PushPoint((*R)[k + 1].pt.x, (*R)[k + 1].pt.y, 0, dwColor, (*R)[k + 1].uv.x, (*R)[k + 1].uv.y);
			UIRender->PushPoint((*R)[k + 2].pt.x, (*R)[k + 2].pt.y, 0, dwColor, (*R)[k + 2].uv.x, (*R)[k + 2].uv.y);
		}
	}
}

void CUIStaticItem::RenderInternal(float angle)
{
	Fvector2 ts;
	Fvector2 hp;

	UIRender->GetActiveTextureResolution(ts);
	if (ts.x <= 0.0f || ts.y <= 0.0f)
		return;
	hp.set(0.5f / ts.x, 0.5f / ts.y);

	if (!uFlags.test(flValidSize))
		SetSize(ts);

	if (!uFlags.test(flValidTextureRect))
		SetTextureRect(Frect().set(0, 0, ts.x, ts.y));

	Fvector2 pivot, offset, SZ;
	SZ.set(vSize);


	float cosA = _cos(angle);
	float sinA = _sin(angle);

	// Rotation
	if (!uFlags.test(flValidHeadingPivot))
		pivot.set(vSize.x / 2.f, vSize.y / 2.f);
	else
		pivot.set(vHeadingPivot.x, vHeadingPivot.y);

	offset.set(vPos);
	offset.add(vHeadingOffset);

	Fvector2 LTt, RBt;
	Frect uv;
	ComputeRenderUV(uv);
	LTt.set(uv.x1 / ts.x + hp.x, uv.y1 / ts.y + hp.y);
	RBt.set(uv.x2 / ts.x + hp.x, uv.y2 / ts.y + hp.y);

	float kx = UI().get_current_kx();

	// clip poly
	sPoly2D S;
	S.resize(4);
	// LT
	S[0].set(0.f, 0.f, LTt.x, LTt.y);
	S[0].rotate_pt(pivot, cosA, sinA, kx);
	S[0].pt.add(offset);

	// RT
	S[1].set(SZ.x, 0.f, RBt.x, LTt.y);
	S[1].rotate_pt(pivot, cosA, sinA, kx);
	S[1].pt.add(offset);
	// RB
	S[2].set(SZ.x, SZ.y, RBt.x, RBt.y);
	S[2].rotate_pt(pivot, cosA, sinA, kx);
	S[2].pt.add(offset);
	// LB
	S[3].set(0.f, SZ.y, LTt.x, RBt.y);
	S[3].rotate_pt(pivot, cosA, sinA, kx);
	S[3].pt.add(offset);

	for (int i = 0; i < 4; ++i)
		UI().ClientToScreenScaled(S[i].pt);

	sPoly2D D;
	sPoly2D* R = UI().ActiveClipFrustum().ClipPoly(S, D);
	if (R && R->size())
	{
		for (u32 k = 0; k < R->size() - 2; k++)
		{
			UIRender->PushPoint((*R)[0 + 0].pt.x, (*R)[0 + 0].pt.y, 0, dwColor, (*R)[0 + 0].uv.x, (*R)[0 + 0].uv.y);
			UIRender->PushPoint((*R)[k + 1].pt.x, (*R)[k + 1].pt.y, 0, dwColor, (*R)[k + 1].uv.x, (*R)[k + 1].uv.y);
			UIRender->PushPoint((*R)[k + 2].pt.x, (*R)[k + 2].pt.y, 0, dwColor, (*R)[k + 2].uv.x, (*R)[k + 2].uv.y);
		}
	}
}

//---from static-item

void CUIStaticItem::Render()
{
	VERIFY(g_bRendering);

	// Early scissor & viewport reject before emitting shader/primitive commands
	if (UI().m_currentPointType != IUIRender::pttLIT && uFlags.test(flValidSize))
	{
		if (vSize.x <= 0.0f || vSize.y <= 0.0f)
			return;

		const float x1 = vPos.x;
		const float y1 = vPos.y;
		const float x2 = x1 + vSize.x;
		const float y2 = y1 + vSize.y;

		if (!UI().m_Scissors.empty())
		{
			const Frect& sc = UI().m_Scissors.top();
			if (x2 <= sc.x1 || x1 >= sc.x2 || y2 <= sc.y1 || y1 >= sc.y2)
				return;
		}
		else if (!UI().HasCustomClip())
		{
			if (x2 <= 0.0f || x1 >= UI_BASE_WIDTH || y2 <= 0.0f || y1 >= UI_BASE_HEIGHT)
				return;
		}
	}

	UIRender->SetShader(*hShader);

	// the world space pass clips twice, so a clipped quad can have up to eight vertices (6 triangles = 18 verts)
	u32 budget = (UI().m_currentPointType == IUIRender::pttLIT) ? 18 : 8;
	if (UI().HasCustomClip())
		budget = UI().ActiveClipFrustum().ClipBudget(UI().m_currentPointType == IUIRender::pttLIT ? 8 : 4);

	UIRender->StartPrimitive(budget, IUIRender::ptTriList, UI().m_currentPointType);
	RenderInternal(vPos);
	UIRender->FlushPrimitive();
}

void CUIStaticItem::RenderClipped(const Frect& clip_client_rect)
{
	VERIFY(g_bRendering);

	bool shader_bound = false;
	Fvector2 ts;
	if (!uFlags.test(flValidSize))
	{
		UIRender->SetShader(*hShader);
		UIRender->GetActiveTextureResolution(ts);
		if (ts.x <= 0.0f || ts.y <= 0.0f)
			return;
		shader_bound = true;
		if (!uFlags.test(flValidTextureRect))
			SetTextureRect(Frect().set(0, 0, ts.x, ts.y));
		SetSize(Fvector2().set(TextureRect.width(), TextureRect.height()));
	}

	if (vSize.x <= 0.0f || vSize.y <= 0.0f)
		return;

	const float x0 = vPos.x;
	const float y0 = vPos.y;
	const float x1 = x0 + vSize.x;
	const float y1 = y0 + vSize.y;

	const float cx0 = _max(x0, clip_client_rect.x1);
	const float cy0 = _max(y0, clip_client_rect.y1);
	const float cx1 = _min(x1, clip_client_rect.x2);
	const float cy1 = _min(y1, clip_client_rect.y2);
	if (cx0 >= cx1 || cy0 >= cy1)
		return;

	if (!UI().m_Scissors.empty())
	{
		const Frect& sc = UI().m_Scissors.top();
		if (cx1 <= sc.x1 || cx0 >= sc.x2 || cy1 <= sc.y1 || cy0 >= sc.y2)
			return;
	}

	if (!shader_bound)
	{
		UIRender->SetShader(*hShader);
		UIRender->GetActiveTextureResolution(ts);
		if (ts.x <= 0.0f || ts.y <= 0.0f)
			return;
		if (!uFlags.test(flValidTextureRect))
			SetTextureRect(Frect().set(0, 0, ts.x, ts.y));
	}

	Fvector2 pos;
	UI().ClientToScreenScaled(pos, x0, y0);
	UI().AlignPixel(pos.x);
	UI().AlignPixel(pos.y);

	Fvector2 fullSz;
	UI().ClientToScreenScaled(fullSz, vSize.x, vSize.y);

	const float fx0 = (cx0 - x0) / vSize.x;
	const float fx1 = (cx1 - x0) / vSize.x;
	const float fy0 = (cy0 - y0) / vSize.y;
	const float fy1 = (cy1 - y0) / vSize.y;

	Fvector2 LTp, RBp;
	LTp.set(pos.x + fullSz.x * fx0 - 0.5f, pos.y + fullSz.y * fy0 - 0.5f);
	RBp.set(pos.x + fullSz.x * fx1 - 0.5f, pos.y + fullSz.y * fy1 - 0.5f);

	const Frect fr = { 0.0f, 0.0f, UI().ClientToScreenScaledX(UI_BASE_WIDTH), UI().ClientToScreenScaledY(UI_BASE_HEIGHT) };
	if (RBp.x <= fr.x1 || LTp.x >= fr.x2 || RBp.y <= fr.y1 || LTp.y >= fr.y2)
		return;

	Frect uv;
	ComputeRenderUV(uv);
	Fvector2 LTt, RBt;
	LTt.set((uv.x1 + (uv.x2 - uv.x1) * fx0) / ts.x, (uv.y1 + (uv.y2 - uv.y1) * fy0) / ts.y);
	RBt.set((uv.x1 + (uv.x2 - uv.x1) * fx1) / ts.x, (uv.y1 + (uv.y2 - uv.y1) * fy1) / ts.y);

	const float invW = (RBp.x > LTp.x) ? (1.0f / (RBp.x - LTp.x)) : 0.0f;
	const float invH = (RBp.y > LTp.y) ? (1.0f / (RBp.y - LTp.y)) : 0.0f;
	const float du = RBt.x - LTt.x;
	const float dv = RBt.y - LTt.y;

	if (LTp.x < fr.x1) { LTt.x += (fr.x1 - LTp.x) * invW * du; LTp.x = fr.x1; }
	if (RBp.x > fr.x2) { RBt.x -= (RBp.x - fr.x2) * invW * du; RBp.x = fr.x2; }
	if (LTp.y < fr.y1) { LTt.y += (fr.y1 - LTp.y) * invH * dv; LTp.y = fr.y1; }
	if (RBp.y > fr.y2) { RBt.y -= (RBp.y - fr.y2) * invH * dv; RBp.y = fr.y2; }

	UIRender->StartPrimitive(6, IUIRender::ptTriList, UI().m_currentPointType);
	UIRender->PushPoint(LTp.x, LTp.y, 0, dwColor, LTt.x, LTt.y);
	UIRender->PushPoint(RBp.x, LTp.y, 0, dwColor, RBt.x, LTt.y);
	UIRender->PushPoint(RBp.x, RBp.y, 0, dwColor, RBt.x, RBt.y);
	UIRender->PushPoint(LTp.x, LTp.y, 0, dwColor, LTt.x, LTt.y);
	UIRender->PushPoint(RBp.x, RBp.y, 0, dwColor, RBt.x, RBt.y);
	UIRender->PushPoint(LTp.x, RBp.y, 0, dwColor, LTt.x, RBt.y);
	UIRender->FlushPrimitive();
}

void CUIStaticItem::Render(float angle)
{
	VERIFY(g_bRendering);

	// Early scissor reject for off-screen rotated icons (e.g., rotated weapons inside scrollviews)
	if (UI().m_currentPointType != IUIRender::pttLIT && uFlags.test(flValidSize) && !UI().m_Scissors.empty())
	{
		const float cosA = _cos(angle);
		const float sinA = _sin(angle);
		const float kx = UI().get_current_kx();
		Fvector2 pivot;
		if (!uFlags.test(flValidHeadingPivot))
			pivot.set(vSize.x * 0.5f, vSize.y * 0.5f);
		else
			pivot.set(vHeadingPivot.x, vHeadingPivot.y);

		Fvector2 offset;
		offset.add(vPos, vHeadingOffset);

		const float cx[4] = { 0.f, vSize.x, vSize.x, 0.f };
		const float cy[4] = { 0.f, 0.f, vSize.y, vSize.y };
		float minX = flt_max, minY = flt_max, maxX = -flt_max, maxY = -flt_max;
		for (int i = 0; i < 4; ++i)
		{
			const float tx = cx[i] - pivot.x;
			const float ty = cy[i] - pivot.y;
			const float px = (tx * cosA + ty * sinA) * kx + pivot.x + offset.x;
			const float py = (ty * cosA - tx * sinA) + pivot.y + offset.y;
			if (px < minX) minX = px;
			if (px > maxX) maxX = px;
			if (py < minY) minY = py;
			if (py > maxY) maxY = py;
		}
		const Frect& sc = UI().m_Scissors.top();
		if (maxX <= sc.x1 || minX >= sc.x2 || maxY <= sc.y1 || minY >= sc.y2)
			return;
	}

	UIRender->SetShader(*hShader);
	UIRender->StartPrimitive(32, IUIRender::ptTriList, UI().m_currentPointType);
	RenderInternal(angle);
	UIRender->FlushPrimitive();
}


void CUIStaticItem::CreateShader(LPCSTR tex, LPCSTR sh)
{
    hShader->create(sh, tex, !!uFlags.test(flNoShaderCache));

#ifdef DEBUG
	dbg_tex_name = tex;
#endif
	uFlags.set(flValidSize, FALSE);
	uFlags.set(flValidTextureRect, FALSE);
}


void CUIStaticItem::Init(LPCSTR tex, LPCSTR sh, float left, float top)
{
	uFlags.set(flValidSize, FALSE);
	CreateShader(tex, sh);
	SetPos(left, top);
}
