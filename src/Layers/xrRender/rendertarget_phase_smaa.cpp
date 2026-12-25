#include "stdafx.h"


void CRenderTarget::phase_smaa()
{
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);
	FLOAT ColorRGBA[4] = {0.0f, 0.0f, 0.0f, 0.0f};

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	Fvector2 p0, p1;
#if defined(USE_DX10) || defined(USE_DX11)	
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);
#else
	p0.set(0.5f / w, 0.5f / h);
	p1.set((w + 0.5f) / w, (h + 0.5f) / h);
#endif

	//////////////////////////////////////////////////////////////////////////
	//Edge detection
	u_setrt(rt_smaa_edgetex, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x1, 0, 0, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
#if defined(USE_DX10) || defined(USE_DX11)	
	HW.pContext->ClearRenderTargetView(rt_smaa_edgetex->pRT, ColorRGBA);
#else
	CHK_DX( HW.pDevice->Clear(0L, NULL, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0L) );
#endif

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_smaa->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	//////////////////////////////////////////////////////////////////////////
	//Blending
	u_setrt(rt_smaa_blendtex, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x1, 0, 0, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
#if defined(USE_DX10) || defined(USE_DX11)	
	HW.pContext->ClearRenderTargetView(rt_smaa_blendtex->pRT, ColorRGBA);
#else
	CHK_DX( HW.pDevice->Clear(0L, NULL, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0L) );	
#endif

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_smaa->E[1]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	//////////////////////////////////////////////////////////////////////////
	//Set MSAA/NonMSAA rendertarget
#if defined(USE_DX11)
	ref_rt& dest_rt = post_dest_rt();
	u_setrt(dest_rt, nullptr, nullptr, nullptr);
#elif defined(USE_DX10)
	ref_rt& dest_rt = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;
	u_setrt(dest_rt, nullptr, nullptr, nullptr);
#else
	u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
#endif	

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_smaa->E[2]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

#if defined(USE_DX11)
	post_commit(dest_rt);
#elif defined(USE_DX10)
	{
		ID3DBaseTexture* dst_s = rt_Generic_0->pTexture->surface_get();
		ID3DBaseTexture* src_s = dest_rt->pTexture->surface_get();
		if (dst_s && src_s)
			HW.pContext->CopyResource(dst_s, src_s);
		_RELEASE(dst_s);
		_RELEASE(src_s);
	}
#endif
}

#if defined(USE_DX11)
#include "../xrRenderPC_R4/r4_native_graphics.h"
#include "../xrRenderPC_R4/r4_upscaler.h"

void CRenderTarget::phase_ssfx_taa()
{
	const bool isMainTarget = (this == RImplementation.TargetMain);
	const bool isSvpPass = (Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp);
	const bool isScaledMain = (isMainTarget && !isSvpPass && IsScaled() && rt_scene_aa);
	const bool hwUpscalerActive = (isMainTarget && !isSvpPass && ps_r4_upscaler >= 2 &&
		CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler) &&
		RImplementation.o.dx10_msaa == 0 && m_native_gfx && rt_Generic_0 && rt_Position);
	const bool nativeTaaActive = (ps_r4_native_graphics &&
		(ps_r4_upscaler >= 2 || (ps_r4_upscaler == 1 && ps_r4_native_taa != 0)) &&
		m_native_gfx && m_native_gfx->HasHiZThisFrame() && rt_Generic_0 && rt_Position);

	// Unified Native Upscaler / Temporal Reconstruction seam (NVIDIA DLSS 4.5 / AMD FSR 3.1 / Native Compute TAA+RCAS)
	if (hwUpscalerActive || nativeTaaActive)
	{
		// Preserve True PIP scope lens hard-skip mask in rt_ssfx_motion_vectors.a before Native TAA resolve.
		// Under DLSS/FSR (hwUpscalerActive / isScaledMain), True PIP is deferred post-upscaling at full display
		// resolution so no pre-upscale lens mask or raw low-res copy is needed.
		bool svpLensMasked = false;
		if (!hwUpscalerActive && !isScaledMain && ps_r__svp_taa_mask && Device.true_pip_on && !isSvpPass
			&& isMainTarget && Device.IsRenderSVPActive()
			&& !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty() && rt_ssfx_motion_vectors)
		{
			PIX_EVENT(SVP_TAA_HARD_MASK);
			EnsureScopeShaders();
			u_setrt(rt_ssfx_motion_vectors, nullptr, nullptr, nullptr);
			const u32 calls_before = RCache.stat.calls;
			draw_scope(s_svp_taa_stamp, []()
			{
				RCache.set_c("scope_phase", 0);
				RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_ALPHA);
			});
			RCache.set_ColorWriteEnable();
			if (RCache.stat.calls != calls_before)
			{
				svpLensMasked = true;
				if (ps_r__svp_stats)
					++svp_stats_taa_stamp;
			}
		}

		const u32 renderW = Width > 0 ? Width : Device.m_rt_view.dwWidth;
		const u32 renderH = Height > 0 ? Height : Device.m_rt_view.dwHeight;
		const u32 dispW = isScaledMain ? DisplayWidth : renderW;
		const u32 dispH = isScaledMain ? DisplayHeight : renderH;

		SNativeUpscalerInputs uin{};
		uin.colorInputTex = static_cast<ID3D11Texture2D*>(rt_Generic_0->pTexture->surface_get());
		uin.colorSrv = rt_Generic_0->pTexture->get_SRView();
		uin.colorRtv = isScaledMain ? rt_scene_aa->pRT : rt_Generic_0->pRT;
		uin.depthTex = GetHardwareDepthTex();
		uin.posSrv = rt_Position->pTexture->get_SRView();
		uin.motionVecSrv = rt_ssfx_motion_vectors ? rt_ssfx_motion_vectors->pTexture->get_SRView() : nullptr;
		uin.exposureSrv = rt_LUM_pool[0] ? rt_LUM_pool[0]->pTexture->get_SRView() : nullptr;
		// Preserve crisp pre-upscale True PIP scope lens & reticle so DLSS/DLAA/FSR never blur them.
		if (svpLensMasked && hwUpscalerActive)
		{
			if (isScaledMain)
			{
				uin.rawLensSrv = rt_Generic_0->pTexture->get_SRView();
			}
			else if (rt_Generic && rt_Generic->pSurface && rt_Generic_0->pSurface)
			{
				HW.pContext->CopyResource(rt_Generic->pSurface, rt_Generic_0->pSurface);
				uin.rawLensSrv = rt_Generic->pTexture->get_SRView();
			}
		}
		uin.frameIndex = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame;
		uin.renderWidth = renderW;
		uin.renderHeight = renderH;
		uin.displayWidth = dispW;
		uin.displayHeight = dispH;
		uin.dlssPreset = ps_r4_dlss_preset;
		uin.sharpness = ps_r4_native_rcas_sharpness;
		uin.msaa = (RImplementation.o.dx10_msaa != 0);
		uin.isSVP = isSvpPass;
		uin.isHDR = (RImplementation.o.dx11_hdr10 != 0);
		const bool cameraCut = (!isSvpPass && m_native_gfx) ? m_native_gfx->ConsumeCameraCut() : false;
		uin.resetHistory = m_taa_seed_history || cameraCut;

		const bool evalOk = CNativeUpscalerManager::Instance().Evaluate(m_native_gfx, ps_r4_upscaler, ps_r4_upscaler_quality, HW.Caps.id_vendor, uin);
		_RELEASE(uin.colorInputTex);
		if (evalOk)
		{
			m_taa_seed_history = false;
			if (isScaledMain && rt_upscaled_pos)
			{
				const bool needHeat = rt_upscaled_heat && (ps_r2_heatvision > 0 || ps_r2_nightvision > 0
					|| (!RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty()
						&& ((!Device.true_pip_on && scope_3D_fake_enabled) || !Device.IsRenderSVPActive())));
				m_native_gfx->UpscalePosAndHeat(
					rt_Position->pTexture->get_SRView(),
					(needHeat && rt_Heat) ? rt_Heat->pTexture->get_SRView() : nullptr,
					rt_upscaled_pos->pRT,
					needHeat ? rt_upscaled_heat->pRT : nullptr,
					dispW, dispH, RImplementation.o.dx10_msaa != 0);
			}
			return;
		}
	}

	// When Native Graphics is enabled, never silently fall back to external shader-pack TAA if the user turned
	// off upscaling/TAA (r4_upscaler 0 or r4_native_taa 0) or if s_ssfx_taa is unavailable.
	// If engine upscaling/Native TAA is disabled, allow external SSS TAA to run cleanly when enabled in SSS MCM.
	if (!RImplementation.o.ssfx_taa || ps_ssfx_taa.x <= 0.0f)
		return;

	// a scope edge swaps the content source under the resolve, seed the history with the current
	// frame so a stale scene never ghosts through
	if (m_taa_seed_history)
	{
		m_taa_seed_history = false;
		svp_copy_begin(SVP_CP_HIST, rt_copy_bytes(rt_ssfx_prev_frame));
		{
			ID3DBaseTexture* dst_s = rt_ssfx_prev_frame->pTexture->surface_get();
			ID3DBaseTexture* src_s = rt_Generic_0->pTexture->surface_get();
			if (dst_s && src_s)
				HW.pContext->CopyResource(dst_s, src_s);
			_RELEASE(dst_s);
			_RELEASE(src_s);
		}
		svp_copy_end(SVP_CP_HIST);
	}

	u32 Offset = 0;
	Fvector2 p0, p1;

	u32 C = color_rgba(255, 255, 255, 255);
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);
	float d_Z = EPS_S;
	float d_W = 1.f;

	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	// Temp motion vectors
	u_setrt(rt_ssfx_accum, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_taa->E[0]);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	
	svp_copy_begin(SVP_CP_HIST, rt_copy_bytes(rt_ssfx_taa));
	{
		ID3DBaseTexture* dst_s = rt_ssfx_taa->pTexture->surface_get();
		ID3DBaseTexture* src_s = rt_ssfx_accum->pTexture->surface_get();
		if (dst_s && src_s)
			HW.pContext->CopyResource(dst_s, src_s);
		_RELEASE(dst_s);
		_RELEASE(src_s);
	}
	svp_copy_end(SVP_CP_HIST);

	// stamp the raw TAA skip mask over the lens after prepare
	// the main resolve then keeps the SVP resolved image
	if (ps_r__svp_taa_mask && Device.true_pip_on && !Device.m_SecondViewport.m_render_pass_is_svp
		&& this == RImplementation.TargetMain && Device.IsRenderSVPActive()
		&& !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
	{
		PIX_EVENT(SVP_TAA_HARD_MASK);
		EnsureScopeShaders();
		u_setrt(rt_ssfx_motion_vectors, nullptr, nullptr, nullptr);
		const u32 calls_before = RCache.stat.calls;
		draw_scope(s_svp_taa_stamp, []()
		{
			RCache.set_c("scope_phase", 0);
			RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_ALPHA);
		});
		RCache.set_ColorWriteEnable();
		const u32 draws = RCache.stat.calls - calls_before;
		if (draws && ps_r__svp_stats)
			++svp_stats_taa_stamp;
		if (draws && ps_r__svp_diag)
		{
			static u32 s_taa_mask_ms = 0;
			if (Device.dwTimeGlobal - s_taa_mask_ms > 1000)
			{
				s_taa_mask_ms = Device.dwTimeGlobal;
				auto& vp = Device.m_SecondViewport;
				const bool hybrid = vp.svp_reflex_capture_ok
					&& vp.svp_reflex_capture_epoch == vp.svp_optic_epoch
					&& vp.svp_reflex_capture_session == vp.GetSVPSession();
				PipMsg("[SVP-TAA] hard-mask target=motion-vectors draws=%u continuity=%d hybrid=%d capture_epoch=%u optic_epoch=%u frame=%u session=%u",
					draws, ps_r__svp_weapon_continuity, hybrid ? 1 : 0,
					vp.svp_reflex_capture_epoch, vp.svp_optic_epoch,
					Device.dwFrame, vp.GetSVPSession());
			}
		}
	}

	// TAA
	ref_rt& dest_rt = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;

	u_setrt(dest_rt, nullptr, nullptr, nullptr); // rt_ssfx_taa
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_taa->E[1]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	// Accumulate
	svp_copy_begin(SVP_CP_HIST, rt_copy_bytes(rt_ssfx_prev_frame));
	{
		ID3DBaseTexture* dst_s = rt_ssfx_prev_frame->pTexture->surface_get();
		ID3DBaseTexture* src_s = dest_rt->pTexture->surface_get();
		if (dst_s && src_s)
			HW.pContext->CopyResource(dst_s, src_s);
		_RELEASE(dst_s);
		_RELEASE(src_s);
	}
	svp_copy_end(SVP_CP_HIST);

	// Sharpening phase
	u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_taa->E[2]);
	
	RCache.set_c("taa_setup", ps_ssfx_taa);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}

#endif
