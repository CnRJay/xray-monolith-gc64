#include "stdafx.h"
#include "svp_optics.h"
#include "../xrRender/svp_console.h"

// The weapon in front of a scope is far out of focus, so at low zoom it is a soft veil and at high zoom it is gone.
// It draws into every second scope pixel, so the world behind it is lit too. Before the scope anti-aliasing the
// weapon is lifted out, its pixels are filled from the world around them, and the blurred weapon is blended back.

extern float g_pip_scope_magnification;
extern float g_pip_scope_ratio;
extern bool g_svp_hud_measure_only;

enum
{
	SVP_GUN_SOLID = 0,
	SVP_GUN_BLEND = 1,
	SVP_GUN_HIDDEN = 2,
};

// 1 is the solid weapon, constant up to 2x and gone from 4x
static float svp_gun_opacity()
{
	if (ps_r__svp_hide_gun)
		return 0.f;
	const float fade = clampr(ps_r__svp_gun_fade, 0.f, 1.f);
	const float mag = _max(g_pip_scope_ratio * g_pip_scope_magnification, 1.f);
	const float t = clampr((mag - 2.f) * 0.5f, 0.f, 1.f);
	const float see_through = 0.7f * (1.f - t * t * (3.f - 2.f * t));
	return 1.f + (see_through - 1.f) * fade;
}

static void svp_gun_copy(CRenderTarget* T, ref_rt& dst, ref_rt& src)
{
#if defined(USE_DX12)
	T->copy_rt(dst, src);
#else
	HW.pContext->CopyResource(dst->pSurface, src->pSurface);
#endif
}

// covers w x h pixels of the bound target, the viewport stays at the full scope size for the vertex shader
static void svp_gun_draw(CRenderTarget* T, ref_geom& G, ref_shader& S, float w, float h, const Fvector4& params)
{
	T->set_viewport_size(HW.pContext, float(T->Width), float(T->Height));

	u32 Offset = 0;
	const u32 C = color_rgba(255, 255, 255, 255);
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(3, G->vb_stride, Offset);
	pv->set(0.f, h * 2.f, EPS_S, 1.f, C, 0.f, 2.f); pv++;
	pv->set(0.f, 0.f, EPS_S, 1.f, C, 0.f, 0.f); pv++;
	pv->set(w * 2.f, 0.f, EPS_S, 1.f, C, 2.f, 0.f); pv++;
	RCache.Vertex.Unlock(3, G->vb_stride);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(S->E[0]);
	RCache.set_c("screen_res", float(T->Width), float(T->Height), 1.f / float(T->Width), 1.f / float(T->Height));
	RCache.set_c("svp_gun_params", params);
	RCache.set_Geometry(G);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 3, 0, 1);
}

static void svp_gun_target(CRenderTarget* T, ref_rt& a, ref_rt* b = nullptr)
{
	RCache.unbind_texture(&*a->pTexture);
	if (b)
		RCache.unbind_texture(&*(*b)->pTexture);
	T->u_setrt(a->dwWidth, a->dwHeight, a->pRT, b ? (*b)->pRT : nullptr, nullptr, nullptr);
	RCache.set_RT(NULL, 3);
}

void CRenderTarget::svp_gun_fade_begin()
{
	m_svp_gun_frame = Device.GetRenderFrame();
	m_svp_gun_mode = SVP_GUN_SOLID;
	m_svp_gun_split = false;
	m_svp_gun_opacity = svp_gun_opacity();
	if (m_svp_gun_opacity > 0.995f)
		return;

	const bool can_blend = !RImplementation.o.dx10_msaa && ps_r__svp_dlss == 0 && !svp_thermal_overlay_active()
		&& rt_baseZB && rt_tempzb && rt_Position && rt_Generic_0 && rt_secondVP
		&& rt_svp_gun && rt_svp_gun_size && rt_svp_gun_blur && rt_svp_gun_tmp
		&& s_svp_gun_pattern && s_svp_gun_extract && s_svp_gun_blur && s_svp_gun_fill_color && s_svp_gun_fill_data
		&& s_svp_gun_composite;

	if (m_svp_gun_opacity < (can_blend ? 0.02f : 0.5f))
	{
		m_svp_gun_mode = SVP_GUN_HIDDEN;
		g_svp_hud_measure_only = true;
		return;
	}
	if (!can_blend)
		return;

	m_svp_gun_mode = SVP_GUN_BLEND;
	svp_gun_copy(this, rt_tempzb, rt_baseZB);
	svp_gun_pattern(false);
	// the pattern pass turned off the geometry stencil
	RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
	RCache.set_CullMode(CULL_CCW);
}

void CRenderTarget::svp_gun_fade_end()
{
	g_svp_hud_measure_only = false;
	if (svp_gun_blended())
		svp_gun_pattern(true);
}

bool CRenderTarget::svp_gun_blended() const
{
	return m_svp_gun_mode == SVP_GUN_BLEND && m_svp_gun_frame == Device.GetRenderFrame();
}

bool CRenderTarget::svp_gun_hidden() const
{
	return m_svp_gun_mode == SVP_GUN_HIDDEN && m_svp_gun_frame == Device.GetRenderFrame();
}

// sight dots draw on top of the finished image, so they go when the weapon turns see-through
bool CRenderTarget::svp_gun_glow_hidden() const
{
	return svp_gun_hidden() || (svp_gun_blended() && m_svp_gun_opacity < 0.9f);
}

// restore false keeps the weapon out of the world half of the pixels, true gives them their depth back
void CRenderTarget::svp_gun_pattern(bool restore)
{
	PIX_EVENT(SVP_GUN_PATTERN);

	// depth only, a bound color target would take undefined values from this shader
	ID3DRenderTargetView* color[4];
	for (u32 i = 0; i < 4; ++i)
	{
		color[i] = RCache.get_RT(i);
		RCache.set_RT(NULL, i);
	}
	svp_gun_draw(this, g_combine, s_svp_gun_pattern, float(Width), float(Height), Fvector4{ restore ? 1.f : 0.f, 0.f, 0.f, 0.f });
	for (u32 i = 0; i < 4; ++i)
		RCache.set_RT(color[i], i);
}

// before the scope anti-aliasing, leaves the world alone in the image, positions and motion vectors
void CRenderTarget::svp_gun_split()
{
	if (!svp_gun_blended())
		return;
	PIX_EVENT(SVP_GUN_SPLIT);

	const float w = float(Width), h = float(Height);
	float focus, k, maxR;
	svp_near_coc(w, h, focus, k, maxR);
	// the blur grows with the fade setting, so a low setting keeps a sharp, nearly solid weapon
	const float fade = ps_r__svp_hide_gun ? 1.f : clampr(ps_r__svp_gun_fade, 0.f, 1.f);
	k *= fade;
	maxR = _max(maxR * fade, 1.f);
	extern Fvector4 ps_s3ds_param_3;
	const int rtype = (int)ps_s3ds_param_3.y;
	const bool round = Width == Height && rtype != 6 && rtype != 8;

	svp_gun_copy(this, rt_tempzb, rt_baseZB);

	const float hw = float(rt_svp_gun->dwWidth), hh = float(rt_svp_gun->dwHeight);
	svp_gun_target(this, rt_svp_gun, &rt_svp_gun_size);
	svp_gun_draw(this, g_combine, s_svp_gun_extract, hw, hh, Fvector4{ focus, k, maxR, 0.f });

	RCache.set_RT(NULL, 0);
	RCache.set_RT(NULL, 1);
#if defined(USE_DX12)
	if (ID3D12GraphicsCommandList* cmd = xrDX12::CDx12Device::Instance().GetCommandList())
	{
		rt_svp_gun->pSurface->renderTarget->GenerateMips(cmd);
		RCache.MarkRTDirty();
	}
#else
	HW.pContext->GenerateMips(rt_svp_gun->pTexture->get_SRView());
#endif

	svp_gun_target(this, rt_svp_gun_blur);
	svp_gun_draw(this, g_combine, s_svp_gun_blur, hw, hh, Fvector4{ m_svp_gun_opacity, maxR, round ? 1.f : 0.f, h });

	// the scope output is rewritten at the end of the pass, so it holds the copy until then
	svp_gun_copy(this, rt_secondVP, rt_Generic_0);
	svp_gun_target(this, rt_Generic_0);
	svp_gun_draw(this, g_combine, s_svp_gun_fill_color, w, h, Fvector4{ 1.f, 0.f, 0.f, 0.f });

	svp_gun_copy(this, rt_svp_gun_tmp, rt_Position);
	svp_gun_target(this, rt_Position);
	svp_gun_draw(this, g_combine, s_svp_gun_fill_data, w, h, Fvector4{ 0.f, 0.f, 0.f, 0.f });

	if (rt_ssfx_motion_vectors && rt_ssfx_motion_vectors->pRT)
	{
		svp_gun_copy(this, rt_svp_gun_tmp, rt_ssfx_motion_vectors);
		svp_gun_target(this, rt_ssfx_motion_vectors);
		svp_gun_draw(this, g_combine, s_svp_gun_fill_data, w, h, Fvector4{ 0.f, 0.f, 0.f, 0.f });
	}

	u_setrt(Width, Height, rt_Generic_0->pRT, nullptr, nullptr, baseZB);
	m_svp_gun_split = true;
}

// after the scope anti-aliasing, so everything later treats the weapon and the world as one image
void CRenderTarget::svp_gun_composite()
{
	if (!m_svp_gun_split || !svp_gun_blended())
		return;
	PIX_EVENT(SVP_GUN_COMPOSITE);
	m_svp_gun_split = false;
	svp_gun_target(this, rt_Generic_0);
	svp_gun_draw(this, g_combine, s_svp_gun_composite, float(Width), float(Height), Fvector4{ 0.f, 0.f, 0.f, 0.f });
	u_setrt(Width, Height, rt_Generic_0->pRT, nullptr, nullptr, baseZB);
}
