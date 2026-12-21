#include "stdafx.h"
#include "../xrRender/FBasicVisual.h" // pip dxRender_Visual (GetTexture/Render) for draw_scope
#include "../xrRender/SkeletonX.h" // pip lens bone latch compensation for the skinned lens draws
#include "../../xrEngine/igame_persistent.h" // pip env-driven eye pupil for the exit-pupil twilight dimming
#include "../../xrEngine/environment.h"
#if defined(USE_DX11) || defined(USE_DX12)
#include "../../../gamedata/shaders/r3/scope_defines.h" // SCOPE_PHASE_* (kept in sync with the shader)
#include "svp_optics.h" // pip svp_optic_eye_coupled, the data driven eyepiece gate
#endif

#if defined(USE_DX11) || defined(USE_DX12)

// per-scope objective diameter in mm, resolved by the optics bus (spec cvar then authored w), 0 = none
static float svp_objective_mm()
{
	return Device.m_SecondViewport.svp_opt_obj_mm;
}

// thin-lens blur of the scope objective, y = k in px*m (CoC px = k * (1/z - 1/focus)), maxR at the svp near plane
void svp_near_coc(float w, float h, float& focus, float& k, float& maxR)
{
	extern float ps_r__svp_near_blur;
	extern float ps_r__svp_focus_m;
	const bool on_rt = CRenderThread::IsOnRenderThread();
	const float omm = on_rt ? Device.m_rt_view.svp_opt_obj_mm : svp_objective_mm();
	const float A = (omm > 0.01f) ? omm * 0.001f : 0.024f; // typical 24mm when no per-scope data
	const float raw_fov = on_rt ? Device.m_rt_view.svp_fov : Device.m_SecondViewport.svp_fov;
	const float vfov = (raw_fov > 0.01f) ? raw_fov : 0.35f;
	k = A * h / vfov * _min(ps_r__svp_near_blur, 3.f);
	focus = _max(ps_r__svp_focus_m, 1.f);
	// max radius is the physical coc at the svp near plane capped at the inscribed disc
	const float z_near = on_rt ? Device.m_rt_view.svp_near : Device.m_SecondViewport.svp_near;
	const float coc_near = k * _max(1.f / _max(z_near, 0.05f) - 1.f / focus, 0.f);
	maxR = _min(coc_near, 0.5f * _min(w, h));
}

// pip near-field defocus pass, true when it dispatched else the caller copies
bool CRenderTarget::svp_nearblur_pass()
{
	// pip near-field defocus replaces the plain copy in the realism mode, an uncoupled display
	// and a live thermal sensor keep full depth of field so they take the plain copy
	extern float ps_r__svp_near_blur;
	if (ps_r__svp_near_blur > 0.01f && scope_svp_enabled >= 2 && svp_optic_eye_coupled()
		&& !svp_thermal_overlay_active()
		&& rt_Position && rt_secondVP->pRT)
	{
		EnsureScopeShaders();
		if (s_svp_nearblur && s_svp_nearblur_tile && rt_svp_nb_q4 && rt_svp_nb_tile0 && rt_svp_nb_tile1)
		{
			// Resolve active rt_Generic_0 surface (respects r4_post_pingpong swaps)
#if defined(USE_DX11)
			ID3DBaseTexture* gen0Surf = rt_Generic_0->pTexture ? rt_Generic_0->pTexture->surface_get() : nullptr;
			ID3D11Resource* srcRes = gen0Surf ? gen0Surf : static_cast<ID3D11Resource*>(rt_Generic_0->pSurface);
			// pip prefilter the svp color into a mip chain so each sparse ring area-averages its cell
			if (m_svp_nb_mip_surf && srcRes)
			{
				HW.pContext->CopySubresourceRegion(m_svp_nb_mip_surf, 0, 0, 0, 0, srcRes, 0, nullptr);
				HW.pContext->GenerateMips(m_svp_nb_mip_tex->get_SRView());
			}
			if (t_svp_nearblur_src)
			{
				if (m_svp_nb_mip_surf && m_svp_nb_mip_tex && m_svp_nb_mip_tex->get_SRView())
					t_svp_nearblur_src->surface_set_cached(m_svp_nb_mip_surf, m_svp_nb_mip_tex->get_SRView(), m_svp_nb_mip_desc);
				else
					t_svp_nearblur_src->surface_set(gen0Surf ? gen0Surf : rt_Generic_0->pSurface);
			}
			_RELEASE(gen0Surf);
#elif defined(USE_DX12)
			if (m_svp_nb_mip_rt && m_svp_nb_mip_rt->pSurface && m_svp_nb_mip_rt->pSurface->renderTarget &&
				rt_Generic_0 && rt_Generic_0->pSurface && rt_Generic_0->pSurface->renderTarget)
			{
				copy_rt(m_svp_nb_mip_rt, rt_Generic_0);
				if (ID3D12GraphicsCommandList* cmd = xrDX12::CDx12Device::Instance().GetCommandList())
				{
					RCache.unbind_texture(&*m_svp_nb_mip_rt->pTexture);
					m_svp_nb_mip_rt->pSurface->renderTarget->GenerateMips(cmd);
				}
				if (t_svp_nearblur_src)
					t_svp_nearblur_src->surface_set(m_svp_nb_mip_rt->pSurface);
			}
			else if (t_svp_nearblur_src)
			{
				t_svp_nearblur_src->surface_set(rt_Generic_0->pSurface);
			}
#else
			if (t_svp_nearblur_src)
				t_svp_nearblur_src->surface_set(rt_Generic_0->pSurface);
#endif
			if (t_svp_nearblur_pos)
			{
#if defined(USE_DX11)
				if (rt_Position->pCachedSRV)
					t_svp_nearblur_pos->surface_set_cached(rt_Position->pSurface, rt_Position->pCachedSRV, rt_Position->CachedDesc);
				else
#endif
					t_svp_nearblur_pos->surface_set(rt_Position->pSurface);
			}

			const float w = float(Width), h = float(Height);

			// near-field defocus by the real thin-lens CoC of the objective aperture
			const bool on_rt = CRenderThread::IsOnRenderThread();
			float focus, k, maxR;
			svp_near_coc(w, h, focus, k, maxR);
			// the near field ends at the real muzzle, per weapon, clamped to the old design bound
			float md = 1.5f;
			CSecondVPParams::WeaponPoseSnapshot pose;
			const u32 cur_frame = Device.GetRenderFrame();
			const Fvector& cam_pos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
			if (Device.m_SecondViewport.ReadWeaponPose(pose)
				&& pose.frame == cur_frame && pose.session == Device.GetRenderSVPSession()
				&& pose.muzzle_pos.square_magnitude() > EPS)
				md = clampr(pose.muzzle_pos.distance_to(cam_pos), 0.5f, 3.f);

			auto drawFsTri = [](float tw, float th)
			{
#if defined(USE_DX12)
				// the vertex shader maps full scope pixels, u_setrt shrank the viewport to the small target
				CRenderTarget* T = RImplementation.Target;
				T->set_viewport_size(HW.pContext, float(T->Width), float(T->Height));
#endif
				u32 Offset = 0;
				const float d_Z = EPS_S, d_W = 1.f;
				const u32 C = color_rgba(255, 255, 255, 255);
				FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(3, RImplementation.Target->g_combine->vb_stride, Offset);
				pv->set(0, th * 2.f, d_Z, d_W, C, 0.f, 2.f); pv++;
				pv->set(0, 0, d_Z, d_W, C, 0.f, 0.f); pv++;
				pv->set(tw * 2.f, 0, d_Z, d_W, C, 2.f, 0.f); pv++;
				RCache.Vertex.Unlock(3, RImplementation.Target->g_combine->vb_stride);
				RCache.set_Geometry(RImplementation.Target->g_combine);
				RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 3, 0, 1);
			};

			auto unbindPsSrvs = [&]()
			{
				RCache.InvalidatePSResources(4);
#if defined(USE_DX11)
				SRVSManager.SetPSResource(0, nullptr);
				SRVSManager.SetPSResource(1, nullptr);
				SRVSManager.SetPSResource(2, nullptr);
				SRVSManager.Apply();
#elif defined(USE_DX12)
				if (t_svp_nearblur_tile)
					RCache.unbind_texture(&*t_svp_nearblur_tile);
#endif
			};

			auto bindTileSrc = [&](const ref_rt& rt)
			{
				if (t_svp_nearblur_tile)
				{
#if defined(USE_DX11)
					if (rt->pCachedSRV)
						t_svp_nearblur_tile->surface_set_cached(rt->pSurface, rt->pCachedSRV, rt->CachedDesc);
					else
#endif
						t_svp_nearblur_tile->surface_set(rt->pSurface);
				}
			};

			const u32 q4W = rt_svp_nb_q4->dwWidth;
			const u32 q4H = rt_svp_nb_q4->dwHeight;
			const u32 tileW = rt_svp_nb_tile0->dwWidth;
			const u32 tileH = rt_svp_nb_tile0->dwHeight;
			const float rTiles = _min(ceilf(maxR / 16.f) + 1.f, float(_max(tileW, tileH)));

			auto bindElemAndTextures = [](ref_selement& E)
			{
				RCache.set_Element(E);
				if (E && !E->passes.empty() && E->passes[0] && E->passes[0]->T)
					RCache.set_Textures(E->passes[0]->T);
			};

			// Pass 1A: 4x4 block max CoC (Width x Height -> q4W x q4H)
			unbindPsSrvs();
			u_setrt(q4W, q4H, rt_svp_nb_q4->pRT, nullptr, nullptr, nullptr);
			bindElemAndTextures(s_svp_nearblur_tile->E[1]);
			RCache.set_c("svp_nearblur_params", focus, k, maxR, md);
			RCache.set_c("svp_nb_tile_params", w, h, rTiles, 0.f);
			drawFsTri(float(q4W), float(q4H));

			// Pass 1B: 4x4 max reduce (q4W x q4H -> tileW x tileH = 16x16 px tiles)
			unbindPsSrvs();
			bindTileSrc(rt_svp_nb_q4);
			u_setrt(tileW, tileH, rt_svp_nb_tile0->pRT, nullptr, nullptr, nullptr);
			bindElemAndTextures(s_svp_nearblur_tile->E[1]);
			RCache.set_c("svp_nearblur_params", focus, k, maxR, md);
			RCache.set_c("svp_nb_tile_params", float(q4W), float(q4H), rTiles, 1.f);
			drawFsTri(float(tileW), float(tileH));

			// Pass 2A: Horizontal conservative CoC dilation (tile0 -> tile1)
			unbindPsSrvs();
			bindTileSrc(rt_svp_nb_tile0);
			u_setrt(tileW, tileH, rt_svp_nb_tile1->pRT, nullptr, nullptr, nullptr);
			bindElemAndTextures(s_svp_nearblur_tile->E[1]);
			RCache.set_c("svp_nearblur_params", focus, k, maxR, md);
			RCache.set_c("svp_nb_tile_params", float(tileW), float(tileH), rTiles, 2.f);
			drawFsTri(float(tileW), float(tileH));

			// Pass 2B: Vertical conservative CoC dilation (tile1 -> tile0)
			unbindPsSrvs();
			bindTileSrc(rt_svp_nb_tile1);
			u_setrt(tileW, tileH, rt_svp_nb_tile0->pRT, nullptr, nullptr, nullptr);
			bindElemAndTextures(s_svp_nearblur_tile->E[1]);
			RCache.set_c("svp_nearblur_params", focus, k, maxR, md);
			RCache.set_c("svp_nb_tile_params", float(tileW), float(tileH), rTiles, 3.f);
			drawFsTri(float(tileW), float(tileH));

			// Pass 3: Full-res near-field defocus with whole-tile early-out
			unbindPsSrvs();
			bindTileSrc(rt_svp_nb_tile0);
			u_setrt(Width, Height, rt_secondVP->pRT, nullptr, nullptr, nullptr);
			bindElemAndTextures(s_svp_nearblur->E[1]);
			// set_c is stateful, screen_res must be the SVP dims for the SV_Position uv
			RCache.set_c("screen_res", w, h, 1.f / w, 1.f / h);
			RCache.set_c("svp_nearblur_params", focus, k, maxR, md);
			// pip one-shot proof that the pass ran, throttled while r__svp_diag is on
			extern int ps_r__svp_diag;
			extern int ps_r__svp_nearblur_scatter;
			static u32 s_nb_ms = 0;
			if (ps_r__svp_diag && Device.dwTimeGlobal - s_nb_ms > 1000)
			{
				s_nb_ms = Device.dwTimeGlobal;
				const float g_dbg = powf(_max(maxR, 1.f), 1.f / 48.f) - 1.f; // 48 mirrors the shader NB_TAP_BUDGET
				u32 mips = 0;
#if defined(USE_DX11)
				if (m_svp_nb_mip_surf) mips = m_svp_nb_mip_desc.MipLevels;
#elif defined(USE_DX12)
				if (m_svp_nb_mip_rt && m_svp_nb_mip_rt->pSurface && m_svp_nb_mip_rt->pSurface->renderTarget)
					mips = m_svp_nb_mip_rt->pSurface->renderTarget->GetMipLevels();
#endif
				PipMsg("[SVP-NB] maxR=%.0fpx g=%.4f lodk=%.4f scatter=%d mips=%u tiles=%ux%u", maxR, g_dbg, g_dbg, ps_r__svp_nearblur_scatter, mips, tileW, tileH);
			}
			drawFsTri(w, h);
			return true;
		}
	}
	return false;
}
#endif
