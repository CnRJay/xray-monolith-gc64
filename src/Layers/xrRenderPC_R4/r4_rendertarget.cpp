#include "stdafx.h"
#include "../xrRender/resourcemanager.h"
#include "blender_light_occq.h"
#include "r4_volumetric_froxels.h"
#include "r4_native_graphics.h"
#include "r4_native_lighting.h"
#include "r4_native_wind.h"
#include "r4_native_world_gi.h"
#include "blender_light_mask.h"
#include "blender_light_direct.h"
#include "blender_light_point.h"
#include "blender_light_spot.h"
#include "blender_light_reflected.h"
#include "blender_combine.h"
#include "blender_bloom_build.h"
#include "blender_luminance.h"
#include "blender_ssao.h"
#include "dx11MinMaxSMBlender.h"
#include "dx11HDAOCSBlender.h"
#include "../xrRenderDX10/msaa/dx10MSAABlender.h"
#include "../xrRenderDX10/DX10 Rain/dx10RainBlender.h"
////////////////////////////lvutner
#include "blender_ss_sunshafts.h"
#include "blender_gasmask_drops.h"
#include "blender_gasmask_dudv.h"
#include "blender_smaa.h"
#include "blender_blur.h"
#include "blender_dof.h"
#include "blender_pp_bloom.h"
#include "blender_nightvision.h"
#include "blender_lut.h"

// HDR10
#include "blender_hdr10_bloom.h"
#include "blender_hdr10_lens_flare.h"

#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/xrRender_console.h"

#include <D3DX10Tex.h>

D3D_VIEWPORT custom_viewport[1] = { 0, 0, 0, 0, 0.f, 1.f };

void CRenderTarget::set_viewport_size(ID3DDeviceContext * dev, float w, float h)
{
	custom_viewport[0].Width = w;
	custom_viewport[0].Height = h;
	dev->RSSetViewports(1, custom_viewport);
}

void CRenderTarget::u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, const ref_rt& _4, ID3DDepthStencilView* zb)
{
	VERIFY(_1 || zb);
	if (_1)
	{
		dwWidth = _1->dwWidth;
		dwHeight = _1->dwHeight;
	}
	else
	{
		D3D_DEPTH_STENCIL_VIEW_DESC desc;
		zb->GetDesc(&desc);

		if (!RImplementation.o.dx10_msaa)
			VERIFY(desc.ViewDimension == D3D_DSV_DIMENSION_TEXTURE2D);

		ID3DResource* pRes;

		zb->GetResource(&pRes);

		ID3DTexture2D* pTex = (ID3DTexture2D*)pRes;

		D3D_TEXTURE2D_DESC TexDesc;

		pTex->GetDesc(&TexDesc);

		dwWidth = TexDesc.Width;
		dwHeight = TexDesc.Height;
		_RELEASE(pRes);
	}

	if (_1) RCache.set_RT(_1->pRT, 0);
	else RCache.set_RT(NULL, 0);
	if (_2) RCache.set_RT(_2->pRT, 1);
	else RCache.set_RT(NULL, 1);
	if (_3) RCache.set_RT(_3->pRT, 2);
	else RCache.set_RT(NULL, 2);
	if (_4) RCache.set_RT(_4->pRT, 3);
	else RCache.set_RT(NULL, 3);
	RCache.set_ZB(zb);
	//	RImplementation.rmNormal				();
}

void CRenderTarget::u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, ID3DDepthStencilView* zb)
{
	VERIFY(_1||zb);
	if (_1)
	{
		dwWidth = _1->dwWidth;
		dwHeight = _1->dwHeight;
	}
	else if (zb && (!ps_r__light_lean || !RCache.get_smapsize_memo(zb, dwWidth, dwHeight)))
	{
		D3D_DEPTH_STENCIL_VIEW_DESC desc;
		zb->GetDesc(&desc);

		if (!RImplementation.o.dx10_msaa)
			VERIFY(desc.ViewDimension==D3D_DSV_DIMENSION_TEXTURE2D);

		ID3DResource* pRes;

		zb->GetResource(&pRes);

		ID3DTexture2D* pTex = (ID3DTexture2D *)pRes;

		D3D_TEXTURE2D_DESC TexDesc;

		pTex->GetDesc(&TexDesc);

		dwWidth = TexDesc.Width;
		dwHeight = TexDesc.Height;
		_RELEASE(pRes);

		if (ps_r__light_lean)
			RCache.set_smapsize_memo(zb, dwWidth, dwHeight);
	}

	if (_1) RCache.set_RT(_1->pRT, 0);
	else RCache.set_RT(NULL, 0);
	if (_2) RCache.set_RT(_2->pRT, 1);
	else RCache.set_RT(NULL, 1);
	if (_3) RCache.set_RT(_3->pRT, 2);
	else RCache.set_RT(NULL, 2);
	RCache.set_ZB(zb);
	//	RImplementation.rmNormal				();
}

void CRenderTarget::u_setrt(const ref_rt& _1, const ref_rt& _2, ID3DDepthStencilView* zb)
{
	VERIFY(_1||zb);
	if (_1)
	{
		dwWidth = _1->dwWidth;
		dwHeight = _1->dwHeight;
	}
	else if (zb)
	{
		D3D_DEPTH_STENCIL_VIEW_DESC desc;
		zb->GetDesc(&desc);
		if (! RImplementation.o.dx10_msaa)
			VERIFY(desc.ViewDimension==D3D_DSV_DIMENSION_TEXTURE2D);

		ID3DResource* pRes;

		zb->GetResource(&pRes);

		ID3DTexture2D* pTex = (ID3DTexture2D *)pRes;

		D3D_TEXTURE2D_DESC TexDesc;

		pTex->GetDesc(&TexDesc);

		dwWidth = TexDesc.Width;
		dwHeight = TexDesc.Height;
		_RELEASE(pRes);
	}

	if (_1) RCache.set_RT(_1->pRT, 0);
	else RCache.set_RT(NULL, 0);
	if (_2) RCache.set_RT(_2->pRT, 1);
	else RCache.set_RT(NULL, 1);
	RCache.set_ZB(zb);
	//	RImplementation.rmNormal				();
}

void CRenderTarget::u_setrt(u32 W, u32 H, ID3DRenderTargetView* _1, ID3DRenderTargetView* _2, ID3DRenderTargetView* _3,
                            ID3DDepthStencilView* zb)
{
	//VERIFY									(_1);
	dwWidth = W;
	dwHeight = H;
	//VERIFY									(_1);
	RCache.set_RT(_1, 0);
	RCache.set_RT(_2, 1);
	RCache.set_RT(_3, 2);
	RCache.set_ZB(zb);
	//	RImplementation.rmNormal				();
}

void CRenderTarget::u_stencil_optimize(eStencilOptimizeMode eSOM)
{
	//	TODO: DX10: remove half pixel offset?
	VERIFY(RImplementation.o.nvstencil);
	//RCache.set_ColorWriteEnable	(FALSE);
	u32 Offset;
	float _w = float(Device.m_rt_view.dwWidth);
	float _h = float(Device.m_rt_view.dwHeight);
	u32 C = color_rgba(255, 255, 255, 255);
	float eps = 0;
	float _dw = 0.5f;
	float _dh = 0.5f;
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(-_dw, _h - _dh, eps, 1.f, C, 0, 0);
	pv++;
	pv->set(-_dw, -_dh, eps, 1.f, C, 0, 0);
	pv++;
	pv->set(_w - _dw, _h - _dh, eps, 1.f, C, 0, 0);
	pv++;
	pv->set(_w - _dw, -_dh, eps, 1.f, C, 0, 0);
	pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);
	RCache.set_Element(s_occq->E[1]);

	switch (eSOM)
	{
	case SO_Light:
		StateManager.SetStencilRef(dwLightMarkerID);
		break;
	case SO_Combine:
		StateManager.SetStencilRef(0x01);
		break;
	default:
		VERIFY(!"CRenderTarget::u_stencil_optimize. switch no default!");
	}

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}

// 2D texgen (texture adjustment matrix)
void CRenderTarget::u_compute_texgen_screen(Fmatrix& m_Texgen)
{
	//float	_w						= float(Device.dwWidth);
	//float	_h						= float(Device.dwHeight);
	//float	o_w						= (.5f / _w);
	//float	o_h						= (.5f / _h);
	Fmatrix m_TexelAdjust =
	{
		0.5f, 0.0f, 0.0f, 0.0f,
		0.0f, -0.5f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		//	Removing half pixel offset
		//0.5f + o_w,			0.5f + o_h,			0.0f,			1.0f
		0.5f, 0.5f, 0.0f, 1.0f
	};
	m_Texgen.mul(m_TexelAdjust, RCache.xforms.m_wvp);
}

// 2D texgen for jitter (texture adjustment matrix)
void CRenderTarget::u_compute_texgen_jitter(Fmatrix& m_Texgen_J)
{
	// place into	0..1 space
	Fmatrix m_TexelAdjust =
	{
		0.5f, 0.0f, 0.0f, 0.0f,
		0.0f, -0.5f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.5f, 0.5f, 0.0f, 1.0f
	};
	m_Texgen_J.mul(m_TexelAdjust, RCache.xforms.m_wvp);

	// rescale - tile it
	float scale_X = float(Device.m_rt_view.dwWidth) / float(TEX_jitter);
	float scale_Y = float(Device.m_rt_view.dwHeight) / float(TEX_jitter);
	//float	offset			= (.5f / float(TEX_jitter));
	m_TexelAdjust.scale(scale_X, scale_Y, 1.f);
	//m_TexelAdjust.translate_over(offset,	offset,	0	);
	m_Texgen_J.mulA_44(m_TexelAdjust);
}

u8 fpack(float v)
{
	s32 _v = iFloor(((v + 1) * .5f) * 255.f + .5f);
	clamp(_v, 0, 255);
	return u8(_v);
}

u8 fpackZ(float v)
{
	s32 _v = iFloor(_abs(v) * 255.f + .5f);
	clamp(_v, 0, 255);
	return u8(_v);
}

Fvector vunpack(s32 x, s32 y, s32 z)
{
	Fvector pck;
	pck.x = (float(x) / 255.f - .5f) * 2.f;
	pck.y = (float(y) / 255.f - .5f) * 2.f;
	pck.z = -float(z) / 255.f;
	return pck;
}

Fvector vunpack(Ivector src)
{
	return vunpack(src.x, src.y, src.z);
}

Ivector vpack(Fvector src)
{
	Fvector _v;
	int bx = fpack(src.x);
	int by = fpack(src.y);
	int bz = fpackZ(src.z);
	// dumb test
	float e_best = flt_max;
	int r = bx, g = by, b = bz;
#ifdef DEBUG
	int		d=0;
#else
	int d = 3;
#endif
	for (int x = _max(bx - d, 0); x <= _min(bx + d, 255); x++)
		for (int y = _max(by - d, 0); y <= _min(by + d, 255); y++)
			for (int z = _max(bz - d, 0); z <= _min(bz + d, 255); z++)
			{
				_v = vunpack(x, y, z);
				float m = _v.magnitude();
				float me = _abs(m - 1.f);
				if (me > 0.03f) continue;
				_v.div(m);
				float e = _abs(src.dotproduct(_v) - 1.f);
				if (e < e_best)
				{
					e_best = e;
					r = x, g = y, b = z;
				}
			}
	Ivector ipck;
	ipck.set(r, g, b);
	return ipck;
}

void generate_jitter(DWORD* dest, u32 elem_count)
{
	const int cmax = 8;
	svector<Ivector2, cmax> samples;
	while (samples.size() < elem_count * 2)
	{
		Ivector2 test;
		test.set(::Random.randI(0, 256), ::Random.randI(0, 256));
		BOOL valid = TRUE;
		for (u32 t = 0; t < samples.size(); t++)
		{
			int dist = _abs(test.x - samples[t].x) + _abs(test.y - samples[t].y);
			if (dist < 32)
			{
				valid = FALSE;
				break;
			}
		}
		if (valid) samples.push_back(test);
	}
	for (u32 it = 0; it < elem_count; it++, dest++)
		*dest = color_rgba(samples[2 * it].x, samples[2 * it].y, samples[2 * it + 1].y, samples[2 * it + 1].x);
}

#if USE_DX11
void CRenderTarget::SetActive(bool force)
{
	const bool isMain = this == RImplementation.TargetMain;
	if (isMain)
	{
		// main restores from the persistent swapchain RTV/DSV (or scaled render DSV when dynamic resolution is active),
		// not HW.pBaseRT, which SetActive clobbers per target
		baseRT = HW.secret_pBaseRT;
		baseZB = m_scaledDepthDsv ? m_scaledDepthDsv : HW.secret_pBaseZB;
	}
	HW.pBaseRT = baseRT;
	HW.pBaseZB = baseZB;

	auto syncGenericOverrides = [this, isMain]()
	{
		static const shared_str rtNameGeneric0(r2_RT_generic0);
		static const shared_str rtNameGeneric(r2_RT_generic);
		static const shared_str rtNameAlbedo(r2_RT_albedo);
		static const shared_str rtNamePos(r2_RT_P);
		static const shared_str rtNameSceneAA(r2_RT_scene_aa);
		static const shared_str rtNameSceneFinal(r2_RT_scene_final);
		static const shared_str rtNameUpscaledPos(r2_RT_upscaled_pos);
		static const shared_str rtNameUpscaledHeat(r2_RT_upscaled_heat);
		if (rt_Generic_0 && rt_Generic_0->pTexture)
			RCache.override_Texture(rtNameGeneric0, rt_Generic_0->pTexture);
		if (rt_Generic && rt_Generic->pTexture)
			RCache.override_Texture(rtNameGeneric, rt_Generic->pTexture);
		if (rt_Color && rt_Color->pTexture)
			RCache.override_Texture(rtNameAlbedo, rt_Color->pTexture);
		if (rt_Position && rt_Position->pTexture)
			RCache.override_Texture(rtNamePos, rt_Position->pTexture);
		if (isMain && !IsScaled())
		{
			if (rt_Generic_0 && rt_Generic_0->pTexture)
				RCache.override_Texture(rtNameSceneAA, rt_Generic_0->pTexture);
			if (rt_Position && rt_Position->pTexture)
				RCache.override_Texture(rtNameUpscaledPos, rt_Position->pTexture);
			if (rt_Heat && rt_Heat->pTexture)
				RCache.override_Texture(rtNameUpscaledHeat, rt_Heat->pTexture);
			ref_rt& finalSrc = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;
			if (finalSrc && finalSrc->pTexture)
				RCache.override_Texture(rtNameSceneFinal, finalSrc->pTexture);
		}
		else if (isMain)
		{
			if (rt_scene_aa && rt_scene_aa->pTexture)
				RCache.override_Texture(rtNameSceneAA, rt_scene_aa->pTexture);
			if (rt_upscaled_pos && rt_upscaled_pos->pTexture)
				RCache.override_Texture(rtNameUpscaledPos, rt_upscaled_pos->pTexture);
			if (rt_upscaled_heat && rt_upscaled_heat->pTexture)
				RCache.override_Texture(rtNameUpscaledHeat, rt_upscaled_heat->pTexture);
			if (rt_scene_final && rt_scene_final->pTexture)
				RCache.override_Texture(rtNameSceneFinal, rt_scene_final->pTexture);
		}
	};

	if (!force && RImplementation.Target == this)
	{
		auto& RV = Device.m_rt_view;
		if (dwWidth != Width || dwHeight != Height || RV.dwWidth != Width || RV.dwHeight != Height)
		{
			dwWidth = Width;
			dwHeight = Height;
			RV.dwWidth = Width;
			RV.dwHeight = Height;
			RV.fASPECT = (float)Height / (float)_max(Width, 1u);
			RV.fWidth_2 = float(Width >> 1);
			RV.fHeight_2 = float(Height >> 1);
			set_viewport_size(HW.pContext, (float)Width, (float)Height);
			RCache.set_RT(baseRT, 0);
			RCache.set_RT(nullptr, 1);
			RCache.set_RT(nullptr, 2);
			RCache.set_RT(nullptr, 3);
			RCache.set_ZB(baseZB);
		}
		for (auto& r : RenderTargetRemaps)
		{
			if (r.second->pCachedSRV)
				r.first->surface_set_cached(r.second->pSurface, r.second->pCachedSRV, r.second->CachedDesc);
			else
				r.first->surface_set(r.second->pSurface);
		}
		syncGenericOverrides();
		return;
	}

	auto& RV = Device.m_rt_view;
	auto m = RV.matrices[isMain ? 0 : 1];
	if (g_pGamePersistent)
	{
		Device.m_rt_env.hud_params.w = !isMain ? 1.f : 0.f;
		if (!CRenderThread::IsOnRenderThread() && g_pGamePersistent->m_pGShaderConstants)
			g_pGamePersistent->m_pGShaderConstants->hud_params.w = !isMain ? 1.f : 0.f;
		Device.m_SecondViewport.m_render_pass_is_svp = !isMain;
		RImplementation.SetMatrices(m.mView, m.mProject, m.mProjectHud);
	}
	RImplementation.Target = this;

	// Never mutate shared RImplementation.ViewBase on the decoupled Render Thread while Main Thread
	// FrameMove() reads ::Render->ViewBase (GrassBendersUpdate / CParticleEffect::OnFrame).
	if (!CRenderThread::IsOnRenderThread())
		RImplementation.ViewBase.CreateFromMatrix(RV.mFullTransform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);

	dwWidth = Width;
	dwHeight = Height;
	RV.dwWidth = Width;
	RV.dwHeight = Height;
	RV.fASPECT = (float)Height / (float)_max(Width, 1u);
	RV.fWidth_2 = float(Width >> 1);
	RV.fHeight_2 = float(Height >> 1);

	// the bind cache keys on STextureList/CTexture identity (R_Backend set_Textures), so the
	// surface_set remap below is invisible to it, a full invalidate forces every RT/texture/
	// matrix/constant to re-bind for this viewport (non-MT calls RCache.Invalidate here too)
	RCache.Invalidate();

	// point the stock-named textures at this viewport's RTs (restore for the main)
	for (auto& r : RenderTargetRemaps)
	{
		if (r.second->pCachedSRV)
			r.first->surface_set_cached(r.second->pSurface, r.second->pCachedSRV, r.second->CachedDesc);
		else
			r.first->surface_set(r.second->pSurface);
	}
	syncGenericOverrides();

	set_viewport_size(HW.pContext, (float)Width, (float)Height);
	RCache.set_RT(baseRT, 0);
	RCache.set_RT(nullptr, 1);
	RCache.set_RT(nullptr, 2);
	RCache.set_RT(nullptr, 3);
	RCache.set_ZB(baseZB);
}

ID3D11Texture2D* CRenderTarget::GetHardwareDepthTex() const
{
	if (m_scaledDepthTex)
		return m_scaledDepthTex;
	if (this == RImplementation.TargetMain)
		return HW.secret_pBaseDepthTex;
	return rt_baseZB && rt_baseZB->pSurface ? static_cast<ID3D11Texture2D*>(rt_baseZB->pSurface) : nullptr;
}

void CRenderTarget::SwitchToDisplayResolution()
{
	const u32 dw = DisplayWidth > 0 ? DisplayWidth : Device.dwWidth;
	const u32 dh = DisplayHeight > 0 ? DisplayHeight : Device.dwHeight;

	baseRT = HW.secret_pBaseRT;
	baseZB = HW.secret_pBaseZB;
	HW.pBaseRT = baseRT;
	HW.pBaseZB = baseZB;
	dwWidth = dw;
	dwHeight = dh;

	auto& RV = Device.m_rt_view;
	RV.dwWidth = dw;
	RV.dwHeight = dh;
	RV.fASPECT = float(dh) / float(_max(dw, 1u));
	RV.fWidth_2 = float(dw >> 1);
	RV.fHeight_2 = float(dh >> 1);

	set_viewport_size(HW.pContext, float(dw), float(dh));
	RCache.set_RT(baseRT, 0);
	RCache.set_RT(nullptr, 1);
	RCache.set_RT(nullptr, 2);
	RCache.set_RT(nullptr, 3);
	RCache.set_ZB(baseZB);
}
#endif

CRenderTarget::CRenderTarget()
	: CRenderTarget(nullptr, Device.dwWidth, Device.dwHeight)
{
}

CRenderTarget::CRenderTarget(LPCSTR name, u32 width, u32 height)
	: Width(width), Height(height)
{
	u32 SampleCount = 1;

	if (ps_r_ssao_mode != 2/*hdao*/)
		ps_r_ssao = _min(ps_r_ssao, 3);

	RImplementation.o.ssao_ultra = ps_r_ssao > 3;
	if (RImplementation.o.dx10_msaa)
		SampleCount = RImplementation.o.dx10_msaa_samples;

#ifdef DEBUG
	Msg			("MSAA samples = %d", SampleCount );
	if( RImplementation.o.dx10_msaa_opt )
		Msg		("dx10_MSAA_opt = on" );
#endif // DEBUG
	m_pp_staged = SPostprocessState{};
	m_pp_render = SPostprocessState{};

	im_noise_time = 1.0f / 100.0f; //Alundaio should be float?
	im_noise_shift_w = 0;
	im_noise_shift_h = 0;

	dwAccumulatorClearMark = 0;
	dxRenderDeviceRender::Instance().Resources->Evict();

	// Blenders
	b_occq = xr_new<CBlender_light_occq>();
	b_accum_mask = xr_new<CBlender_accum_direct_mask>();
	b_accum_direct = xr_new<CBlender_accum_direct>();
	b_accum_point = xr_new<CBlender_accum_point>();
	b_accum_spot = xr_new<CBlender_accum_spot>();
	b_accum_reflected = xr_new<CBlender_accum_reflected>();
	b_bloom = xr_new<CBlender_bloom_build>();
	if (RImplementation.o.dx10_msaa)
	{
		b_bloom_msaa = xr_new<CBlender_bloom_build_msaa>();
		b_postprocess_msaa = xr_new<CBlender_postprocess_msaa>();
	}
	else
	{
		b_bloom_msaa = nullptr;
		b_postprocess_msaa = nullptr;
	}
	b_luminance = xr_new<CBlender_luminance>();
	b_combine = xr_new<CBlender_combine>();
	b_ssao = xr_new<CBlender_SSAO_noMSAA>();
	///////////////////////////////////lvutner
	b_sunshafts = xr_new<CBlender_sunshafts>();
	b_blur = xr_new<CBlender_blur>();
	b_pp_bloom = xr_new<CBlender_pp_bloom>();
	b_dof = xr_new<CBlender_dof>();
	b_gasmask_drops = xr_new<CBlender_gasmask_drops>();
	b_gasmask_dudv = xr_new<CBlender_gasmask_dudv>();
	b_nightvision = xr_new<CBlender_nightvision>();
	b_fakescope = xr_new<CBlender_fakescope>(); //crookr
	b_heatvision = xr_new<CBlender_heatvision>(); //--DSR-- HeatVision
	b_lut = xr_new<CBlender_lut>();
	b_smaa = xr_new<CBlender_smaa>();

	// HDR10
	b_hdr10_bloom_downsample = xr_new<CBlender_hdr10_bloom_downsample>();
	b_hdr10_bloom_blur 		 = xr_new<CBlender_hdr10_bloom_blur>();
	b_hdr10_bloom_upsample   = xr_new<CBlender_hdr10_bloom_upsample>();
	
	b_hdr10_lens_flare_downsample = xr_new<CBlender_hdr10_lens_flare_downsample>();
	b_hdr10_lens_flare_fgen 	  = xr_new<CBlender_hdr10_lens_flare_fgen>();
	b_hdr10_lens_flare_blur       = xr_new<CBlender_hdr10_lens_flare_blur>();
	b_hdr10_lens_flare_upsample   = xr_new<CBlender_hdr10_lens_flare_upsample>();

	// Screen Space Shaders Stuff
	b_ssfx_fog_scattering = xr_new<CBlender_ssfx_fog_scattering>();
	b_ssfx_motion_blur = xr_new<CBlender_ssfx_motion_blur>();
	b_ssfx_taa = xr_new<CBlender_ssfx_taa>();
	b_ssfx_rain = xr_new<CBlender_ssfx_rain>();
	b_ssfx_water_blur = xr_new<CBlender_ssfx_water_blur>();
	b_ssfx_bloom = xr_new<CBlender_ssfx_bloom_build>();
	b_ssfx_bloom_lens = xr_new<CBlender_ssfx_bloom_lens>();
	b_ssfx_bloom_downsample = xr_new<CBlender_ssfx_bloom_downsample>();
	b_ssfx_bloom_upsample = xr_new<CBlender_ssfx_bloom_upsample>();
	b_ssfx_sss_ext = xr_new<CBlender_ssfx_sss_ext>(); // SSS
	b_ssfx_sss = xr_new<CBlender_ssfx_sss>(); // SSS
	b_ssfx_ssr = xr_new<CBlender_ssfx_ssr>(); // SSR
	b_ssfx_volumetric_blur = xr_new<CBlender_ssfx_volumetric_blur>(); // Volumetric Blur
	b_ssfx_ao = xr_new<CBlender_ssfx_ao>(); // AO
	b_ssfx_terrain = xr_new<CBlender_ssfx_terrain>(); // SSS24 Terrain Height Build

	// HDAO
	b_hdao_cs = xr_new<CBlender_CS_HDAO>();
	if (RImplementation.o.dx10_msaa)
	{
		b_hdao_msaa_cs = xr_new<CBlender_CS_HDAO_MSAA>();
	}

	if (RImplementation.o.dx10_msaa)
	{
		int bound = RImplementation.o.dx10_msaa_samples;

		if (RImplementation.o.dx10_msaa_opt)
			bound = 1;

		for (int i = 0; i < bound; ++i)
		{
			static LPCSTR SampleDefs[] = {"0", "1", "2", "3", "4", "5", "6", "7"};
			b_combine_msaa[i] = xr_new<CBlender_combine_msaa>();
			b_accum_mask_msaa[i] = xr_new<CBlender_accum_direct_mask_msaa>();
			b_accum_direct_msaa[i] = xr_new<CBlender_accum_direct_msaa>();
			b_accum_direct_volumetric_msaa[i] = xr_new<CBlender_accum_direct_volumetric_msaa>();
			//b_accum_direct_volumetric_sun_msaa[i]	= xr_new<CBlender_accum_direct_volumetric_sun_msaa>			();
			b_accum_spot_msaa[i] = xr_new<CBlender_accum_spot_msaa>();
			b_accum_volumetric_msaa[i] = xr_new<CBlender_accum_volumetric_msaa>();
			b_accum_point_msaa[i] = xr_new<CBlender_accum_point_msaa>();
			b_accum_reflected_msaa[i] = xr_new<CBlender_accum_reflected_msaa>();
			b_ssao_msaa[i] = xr_new<CBlender_SSAO_MSAA>();
			static_cast<CBlender_accum_direct_mask_msaa*>(b_accum_mask_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_accum_direct_volumetric_msaa*>(b_accum_direct_volumetric_msaa[i])->SetDefine(
				"ISAMPLE", SampleDefs[i]);
			//static_cast<CBlender_accum_direct_volumetric_sun_msaa*>(b_accum_direct_volumetric_sun_msaa[i])->SetDefine( "ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_accum_direct_msaa*>(b_accum_direct_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_accum_volumetric_msaa*>(b_accum_volumetric_msaa[i])->SetDefine(
				"ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_accum_spot_msaa*>(b_accum_spot_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_accum_point_msaa*>(b_accum_point_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_accum_reflected_msaa*>(b_accum_reflected_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_combine_msaa*>(b_combine_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
			static_cast<CBlender_SSAO_MSAA*>(b_ssao_msaa[i])->SetDefine("ISAMPLE", SampleDefs[i]);
		}
	}
	// SVP target builds $id-suffixed RTs and remaps them over the stock names in SetActive
	// for the main target (name == nullptr) createUnique is a verbatim passthrough to rt.create
	const bool isMain = (name == nullptr);
	auto createUnique = [this, isMain, name](LPCSTR Name, u32 cw, u32 ch, D3DFORMAT f, u32 sc = 1, bool uav = false, bool mips = false) -> ref_rt
	{
		ref_rt rt;
		if (isMain)
			rt.create(Name, cw, ch, f, sc, uav, mips);
		else
		{
			string256 rtname;
			xr_sprintf(rtname, "%s$%s", Name, name);
			rt.create(rtname, cw, ch, f, sc, uav, mips);
		}
		// remap entry, stock-named texture -> this target's RT, SetActive surface_sets the texture
		// to rt->pSurface so the deferred shaders sample the active viewport, main restores the stock
		// surface, SVP points it at the SVP RT, never applied when PiP is off (SetActive gated)
		ref_texture t;
		t.create(Name);
		RenderTargetRemaps.push_back({ t, rt });
		return rt;
	};

	if (isMain)
	{
		m_froxels = xr_new<CVolumetricFroxels>();
		m_native_world_gi = xr_new<CNativeWorldGI>();
	}
	m_native_gfx = xr_new<CNativeGraphics>();
	m_native_lighting = xr_new<CNativeLighting>();
	m_native_wind = xr_new<CNativeWindField>();

	//	NORMAL
	{
		u32 w = Width, h = Height;

		// PiP base RT/ZB, main restores from the swapchain (or scaled render DSV when dynamic resolution is active), SVP renders into its own
		if (isMain)
		{
			DisplayWidth = (HW.m_ChainDesc.Width > 0) ? HW.m_ChainDesc.Width : Device.dwWidth;
			DisplayHeight = (HW.m_ChainDesc.Height > 0) ? HW.m_ChainDesc.Height : Device.dwHeight;
			baseRT = HW.secret_pBaseRT;
			baseZB = HW.secret_pBaseZB;

			if (IsScaled() && HW.pDevice)
			{
				D3D11_TEXTURE2D_DESC td{};
				td.Width = w;
				td.Height = h;
				td.MipLevels = 1;
				td.ArraySize = 1;
				td.Format = DXGI_FORMAT_R24G8_TYPELESS;
				td.SampleDesc.Count = 1;
				td.SampleDesc.Quality = 0;
				td.Usage = D3D11_USAGE_DEFAULT;
				td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

				if (SUCCEEDED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_scaledDepthTex)))
				{
					D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
					dsvd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
					dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
					if (SUCCEEDED(HW.pDevice->CreateDepthStencilView(m_scaledDepthTex, &dsvd, &m_scaledDepthDsv)))
					{
						D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
						srvd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
						srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
						srvd.Texture2D.MipLevels = 1;
						HW.pDevice->CreateShaderResourceView(m_scaledDepthTex, &srvd, &m_scaledDepthSrv);
						baseZB = m_scaledDepthDsv;
						Msg("* [UPSCALER] Allocated scaled main depth buffer (%ux%u -> display %ux%u).", w, h, DisplayWidth, DisplayHeight);
					}
					else
					{
						_RELEASE(m_scaledDepthTex);
					}
				}
			}
		}
		else
		{
			D3DFORMAT colorfmt = RImplementation.o.dx11_hdr10 ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8;
			rt_baseRT = createUnique("$user$baseRT", w, h, colorfmt);
			rt_baseZB = createUnique("$user$baseZB", w, h, D3DFMT_D24S8);
			baseRT = rt_baseRT->pRT;
			baseZB = rt_baseZB->pZRT;
		}

		rt_Position = createUnique(r2_RT_P, w, h, D3DFMT_A16B16G16R16F, SampleCount);

		if (RImplementation.o.dx10_msaa)
		{
			rt_MSAADepth = createUnique(r2_RT_MSAAdepth, w, h, D3DFMT_D24S8, SampleCount);
		}

		rt_tempzb = createUnique("$user$temp_zb", w, h, D3DFMT_D24S8); // Redotix99: for 3D Shader Based Scopes

		// select albedo & accum
		if (RImplementation.o.mrtmixdepth)
		{
			// NV50
			if (RImplementation.o.dx11_hdr10) {
				rt_Color = createUnique(r2_RT_albedo, w, h, D3DFMT_A16B16G16R16F, SampleCount);
			} else {
				rt_Color = createUnique(r2_RT_albedo, w, h, D3DFMT_A8R8G8B8, SampleCount);
			}
			rt_Accumulator = createUnique(r2_RT_accum, w, h, D3DFMT_A16B16G16R16F, SampleCount);
		}
		else
		{
			// can't - mix-depth
			if (RImplementation.o.fp16_blend)
			{
				// NV40
				rt_Color = createUnique(r2_RT_albedo, w, h, D3DFMT_A16B16G16R16F, SampleCount); // expand to full
				rt_Accumulator = createUnique(r2_RT_accum, w, h, D3DFMT_A16B16G16R16F, SampleCount);
			}
			else
			{
				// R4xx, no-fp-blend,-> albedo_wo
				VERIFY(RImplementation.o.albedo_wo);
				rt_Color = createUnique(r2_RT_albedo, w, h, D3DFMT_A8R8G8B8, SampleCount); // normal
				rt_Accumulator = createUnique(r2_RT_accum, w, h, D3DFMT_A16B16G16R16F, SampleCount);
				rt_Accumulator_temp = createUnique(r2_RT_accum_temp, w, h, D3DFMT_A16B16G16R16F, SampleCount);
			}
		}

		// generic(LDR) RTs
		//LV - we should change their formats into D3DFMT_A16B16G16R16F for better HDR support.
		// IMPORTANT: Only track ping-pong remap indices on !isMain (SVP). On TargetMain (isMain),
		// RenderTargetRemaps[i].first IS the exact same CTexture* as CRT::pTexture ($user$generic0 /
		// $user$generic). Swapping .second on TargetMain causes SetActive() to mutate CRT::pTexture's
		// SRV to point to the OPPOSITE ping-pong surface from CRT::pRT, breaking both Native TAA
		// (sampling stale frame N-1 color against frame N depth/MVs) and render_menu() (invisible pause menu).
		// TargetMain's post-commit swaps are routed cleanly through RCache.override_Texture() in syncGenericOverrides().
		if (RImplementation.o.dx11_hdr10) {
			rt_Generic_0 = createUnique(r2_RT_generic0, w, h, D3DFMT_A16B16G16R16F, 1);
			if (!isMain) m_remap_generic0_idx = (int)RenderTargetRemaps.size() - 1;
			rt_Generic_1 = createUnique(r2_RT_generic1, w, h, D3DFMT_A16B16G16R16F, 1);
			rt_Generic = createUnique(r2_RT_generic, w, h, D3DFMT_A16B16G16R16F, 1);
			if (!isMain) m_remap_generic_idx = (int)RenderTargetRemaps.size() - 1;
		} else {
			rt_Generic_0 = createUnique(r2_RT_generic0, w, h, D3DFMT_A8R8G8B8, 1);
			if (!isMain) m_remap_generic0_idx = (int)RenderTargetRemaps.size() - 1;
			rt_Generic_1 = createUnique(r2_RT_generic1, w, h, D3DFMT_A8R8G8B8, 1);
			rt_Generic = createUnique(r2_RT_generic, w, h, D3DFMT_A8R8G8B8, 1);
			if (!isMain) m_remap_generic_idx = (int)RenderTargetRemaps.size() - 1;
		}

		rt_fakescope = createUnique(r2_RT_scopert, w, h, D3DFMT_A8R8G8B8, 1); //crookr fakescope

		//--DSR-- HeatVision_start
		rt_Heat = createUnique(r2_RT_heat, w, h, D3DFMT_A8R8G8B8, SampleCount);
		//--DSR-- HeatVision_end

		if (RImplementation.o.dx11_hdr10) {
			rt_Generic_temp = createUnique("$user$generic_temp", w, h, D3DFMT_A16B16G16R16F, RImplementation.o.dx10_msaa ? SampleCount : 1);
		} else {
			rt_Generic_temp = createUnique("$user$generic_temp", w, h, D3DFMT_A8R8G8B8, RImplementation.o.dx10_msaa ? SampleCount : 1);
		}

		rt_dof = createUnique(r2_RT_dof, w, h, RImplementation.o.dx11_hdr10 ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8);

		// pip rt_secondVP format must match rt_Generic_0/rt_Color so phase_svp_capture's CopyResource
		// (and the legacy fakescope copy) have matching formats, else D3D rejects the copy
		// pip the SVP rt_secondVP is the eval OUTPUT, pin it to display-res (svp_height) so a render-
		// extent SVP upsamples into it, at gate 0 the SVP target already is svp_height so this is a no-op
		// pip rt_secondVP follows the SVP target (render extent), the DLSS stub copies the scene into it and
		// the scope lens upscales it. Ascii repoints out_rtv to a display-res UAV target for the real eval
		u32 svp_out_w = w;
		u32 svp_out_h = h;
		// pip DLSS output usually needs a UAV, add it ONLY on the SVP rt_secondVP at gate != 0. a BGRA
		// (A8R8G8B8) target cannot take a typed UAV on many GPUs, so create it only on the UAV-safe HDR
		// format, Ascii must pick a UAV-capable SVP output for real DLSS. gate 0 keeps the stock target
		m_svp_dlss_built = (!isMain && ps_r__svp_dlss != 0);
		bool svp_uav = (m_svp_dlss_built && rt_Color->fmt == D3DFMT_A16B16G16R16F);
		// 3D PDA UI is copied straight from the swapchain backbuffer via CopyResource(rt_ui_pda, backBuffer),
		// so on the main target rt_ui_pda MUST stay at native display resolution even when DLSS/FSR scaling is active.
		const u32 pda_w = (isMain && DisplayWidth > 0) ? DisplayWidth : w;
		const u32 pda_h = (isMain && DisplayHeight > 0) ? DisplayHeight : h;
		if (RImplementation.o.dx11_hdr10) {
			rt_secondVP = createUnique(r2_RT_secondVP, svp_out_w, svp_out_h, rt_Color->fmt, 1, svp_uav); //--#SM+#-- +SecondVP+
			rt_ui_pda = createUnique(r2_RT_ui, pda_w, pda_h, D3DFMT_A2R10G10B10); // NOTE: this is a hack to use DXGI R10G10B10A2_UNORM
		} else {
			rt_secondVP = createUnique(r2_RT_secondVP, svp_out_w, svp_out_h, rt_Color->fmt, 1, svp_uav); //--#SM+#-- +SecondVP+
			rt_ui_pda = createUnique(r2_RT_ui, pda_w, pda_h, D3DFMT_A8R8G8B8);
		}

		// pip mipped svp color source, feeds the near-blur prefilter so each sparse ring area-averages
		if (!isMain && rt_secondVP && rt_secondVP->pSurface)
		{
			D3D_TEXTURE2D_DESC md;
			rt_secondVP->pSurface->GetDesc(&md);
			md.MipLevels = 0;
			md.BindFlags = D3D_BIND_SHADER_RESOURCE | D3D_BIND_RENDER_TARGET;
			md.MiscFlags = D3D_RESOURCE_MISC_GENERATE_MIPS;
			md.CPUAccessFlags = 0;
			if (SUCCEEDED(HW.pDevice->CreateTexture2D(&md, 0, &m_svp_nb_mip_surf)) && m_svp_nb_mip_surf)
			{
				m_svp_nb_mip_surf->GetDesc(&m_svp_nb_mip_desc);
				m_svp_nb_mip_tex = dxRenderDeviceRender::Instance().Resources->_CreateTexture("$user$svp_nb_mip");
				m_svp_nb_mip_tex->surface_set(m_svp_nb_mip_surf);
			}

			// 16x16 tile max-CoC targets for fast whole-tile early-out in svp_nearblur
			const u32 q4W = _max((w + 3u) / 4u, 1u);
			const u32 q4H = _max((h + 3u) / 4u, 1u);
			const u32 tileW = _max((q4W + 3u) / 4u, 1u);
			const u32 tileH = _max((q4H + 3u) / 4u, 1u);
			rt_svp_nb_q4 = createUnique("$user$svp_nb_q4", q4W, q4H, D3DFMT_R16F);
			rt_svp_nb_tile0 = createUnique("$user$svp_nb_tile0", tileW, tileH, D3DFMT_R16F);
			rt_svp_nb_tile1 = createUnique("$user$svp_nb_tile1", tileW, tileH, D3DFMT_R16F);

			const u32 gunW = (w + 1u) / 2u;
			const u32 gunH = (h + 1u) / 2u;
			rt_svp_gun = createUnique("$user$svp_gun", gunW, gunH, rt_Color->fmt, 1, false, true);
			rt_svp_gun_size = createUnique("$user$svp_gun_size", gunW, gunH, D3DFMT_R16F);
			rt_svp_gun_blur = createUnique("$user$svp_gun_blur", gunW, gunH, rt_Color->fmt);
			rt_svp_gun_tmp = createUnique("$user$svp_gun_tmp", w, h, D3DFMT_A16B16G16R16F);
		}

		// TODO: R11G11B10F? needs another horrible hack + cast + update to converter function
		if (RImplementation.o.dx11_hdr10) {
			rt_HDR10_HalfRes[0] = createUnique(r4_RT_HDR10_halfres0, w/2,  h/2,  D3DFMT_A16B16G16R16F);
			rt_HDR10_HalfRes[1] = createUnique(r4_RT_HDR10_halfres1, w/2,  h/2,  D3DFMT_A16B16G16R16F);
		}
		// PDA, probably not ideal though
// RT - KD
		rt_sunshafts_0 = createUnique(r2_RT_sunshafts0, w, h, D3DFMT_A8R8G8B8);
		rt_sunshafts_1 = createUnique(r2_RT_sunshafts1, w, h, D3DFMT_A8R8G8B8);

		// RT Blur
		rt_blur_h_2 = createUnique(r2_RT_blur_h_2, u32(w/2), u32(h/2), D3DFMT_A8R8G8B8);
		rt_blur_2 = createUnique(r2_RT_blur_2, u32(w/2), u32(h/2), D3DFMT_A8R8G8B8);

		rt_blur_h_4 = createUnique(r2_RT_blur_h_4, u32(w/4), u32(h/4), D3DFMT_A8R8G8B8);
		rt_blur_4 = createUnique(r2_RT_blur_4, u32(w/4), u32(h/4), D3DFMT_A8R8G8B8);

		rt_blur_h_8 = createUnique(r2_RT_blur_h_8, u32(w/8), u32(h/8), D3DFMT_A8R8G8B8);
		rt_blur_8 = createUnique(r2_RT_blur_8, u32(w/8), u32(h/8), D3DFMT_A8R8G8B8);

		rt_pp_bloom = createUnique(r2_RT_pp_bloom, w, h, D3DFMT_A8R8G8B8);

		// Screen Space Shaders Stuff
		rt_ssfx_taa = createUnique(r2_RT_ssfx_taa, w, h, D3DFMT_A16B16G16R16F, SampleCount); // Temp RT

		if (RImplementation.o.dx11_hdr10)
			rt_ssfx_prev_frame = createUnique(r2_RT_ssfx_prev_frame, w, h, D3DFMT_A16B16G16R16F); // Temp RT
		else
			rt_ssfx_prev_frame = createUnique(r2_RT_ssfx_prev_frame, w, h, D3DFMT_A8R8G8B8); // Temp RT

		rt_ssfx_motion_vectors = createUnique(r2_RT_ssfx_motion_vectors, w, h, D3DFMT_A16B16G16R16F, SampleCount); // HUD mask & Velocity buffer
		
		rt_ssfx = createUnique(r2_RT_ssfx, w, h, D3DFMT_A8R8G8B8); // Temp RT
		rt_ssfx_temp = createUnique(r2_RT_ssfx_temp, w, h, D3DFMT_A8R8G8B8); // Temp RT
		rt_ssfx_temp2 = createUnique(r2_RT_ssfx_temp2, w, h, D3DFMT_A8R8G8B8); // Temp RT
		rt_ssfx_temp3 = createUnique(r2_RT_ssfx_temp3, w, h, D3DFMT_A8R8G8B8); // Temp RT

		rt_ssfx_accum = createUnique(r2_RT_ssfx_accum, w, h, D3DFMT_A16B16G16R16F, SampleCount); // Volumetric Acc
		rt_ssfx_ssr = createUnique(r2_RT_ssfx_ssr, w, h, D3DFMT_A8R8G8B8); // SSR Acc
		rt_ssfx_water = createUnique(r2_RT_ssfx_water, w, h, D3DFMT_A8R8G8B8); // Water Acc
		rt_ssfx_ao = createUnique(r2_RT_ssfx_ao, w, h, D3DFMT_A8R8G8B8); // AO Acc
		rt_ssfx_il = createUnique(r2_RT_ssfx_il, w, h, D3DFMT_A8R8G8B8); // IL Acc

		if (RImplementation.o.ssfx_sss)
		{
			rt_ssfx_sss = createUnique(r2_RT_ssfx_sss, w, h, D3DFMT_A8R8G8B8); // SSS Acc
			rt_ssfx_sss_ext = createUnique(r2_RT_ssfx_sss_ext, w, h, D3DFMT_A8R8G8B8); // SSS EXT Acc
			rt_ssfx_sss_ext2 = createUnique(r2_RT_ssfx_sss_ext2, w, h, D3DFMT_A8R8G8B8); // SSS EXT Acc
			rt_ssfx_sss_tmp = createUnique(r2_RT_ssfx_sss_tmp, w, h, D3DFMT_A8R8G8B8); // SSS EXT Acc

			// Initialize to unshadowed (1.0) so a target that skips SSS (e.g. TargetSVP when r__svp_sss_sun=0)
			// never samples uninitialized 0.0 black and kills dynamic point/spot lights.
			const FLOAT sssWhite[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			if (rt_ssfx_sss && rt_ssfx_sss->pRT)           HW.pContext->ClearRenderTargetView(rt_ssfx_sss->pRT, sssWhite);
			if (rt_ssfx_sss_ext && rt_ssfx_sss_ext->pRT)   HW.pContext->ClearRenderTargetView(rt_ssfx_sss_ext->pRT, sssWhite);
			if (rt_ssfx_sss_ext2 && rt_ssfx_sss_ext2->pRT) HW.pContext->ClearRenderTargetView(rt_ssfx_sss_ext2->pRT, sssWhite);
			if (rt_ssfx_sss_tmp && rt_ssfx_sss_tmp->pRT)   HW.pContext->ClearRenderTargetView(rt_ssfx_sss_tmp->pRT, sssWhite);
		}

		if (RImplementation.o.ssfx_bloom)
		{
			rt_ssfx_bloom1 = createUnique(r2_RT_ssfx_bloom1, w / 2.0f, h / 2.0f, D3DFMT_A16B16G16R16F); // Bloom
			rt_ssfx_bloom_emissive = createUnique(r2_RT_ssfx_bloom_emissive, w, h, D3DFMT_A8R8G8B8, SampleCount); // Emissive
			if (rt_ssfx_bloom_emissive && rt_ssfx_bloom_emissive->pRT)
			{
				const FLOAT bloomBlack[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				HW.pContext->ClearRenderTargetView(rt_ssfx_bloom_emissive->pRT, bloomBlack);
			}
			rt_ssfx_bloom_lens = createUnique(r2_RT_ssfx_bloom_lens, w / 4.0f, h / 4.0f, D3DFMT_A8R8G8B8); // Lens

			rt_ssfx_bloom_tmp2 = createUnique(r2_RT_ssfx_bloom_tmp2, w / 2.0f, h / 2.0f, D3DFMT_A16B16G16R16F); // Bloom / 2
			rt_ssfx_bloom_tmp4 = createUnique(r2_RT_ssfx_bloom_tmp4, w / 4.0f, h / 4.0f, D3DFMT_A16B16G16R16F); // Bloom / 4
			rt_ssfx_bloom_tmp8 = createUnique(r2_RT_ssfx_bloom_tmp8, w / 8.0f, h / 8.0f, D3DFMT_A16B16G16R16F); // Bloom / 8
			rt_ssfx_bloom_tmp16 = createUnique(r2_RT_ssfx_bloom_tmp16, w / 16.0f, h / 16.0f, D3DFMT_A16B16G16R16F); // Bloom / 16
			rt_ssfx_bloom_tmp32 = createUnique(r2_RT_ssfx_bloom_tmp32, w / 32.0f, h / 32.0f, D3DFMT_A16B16G16R16F); // Bloom / 32
			rt_ssfx_bloom_tmp64 = createUnique(r2_RT_ssfx_bloom_tmp64, w / 64.0f, h / 64.0f, D3DFMT_A16B16G16R16F); // Bloom / 64

			rt_ssfx_bloom_tmp32_2 = createUnique(r2_RT_ssfx_bloom_tmp32_2, w / 32.0f, h / 32.0f, D3DFMT_A16B16G16R16F); // Bloom / 32
			rt_ssfx_bloom_tmp16_2 = createUnique(r2_RT_ssfx_bloom_tmp16_2, w / 16.0f, h / 16.0f, D3DFMT_A16B16G16R16F); // Bloom / 16
			rt_ssfx_bloom_tmp8_2 = createUnique(r2_RT_ssfx_bloom_tmp8_2, w / 8.0f, h / 8.0f, D3DFMT_A16B16G16R16F); // Bloom / 8
			rt_ssfx_bloom_tmp4_2 = createUnique(r2_RT_ssfx_bloom_tmp4_2, w / 4.0f, h / 4.0f, D3DFMT_A16B16G16R16F); // Bloom / 4
		}

		rt_ssfx_volumetric = createUnique(r2_RT_ssfx_volumetric, w / 8.0f, h / 8.0f, D3DFMT_A16B16G16R16F); // Volumetric
		rt_ssfx_volumetric_tmp = createUnique(r2_RT_ssfx_volumetric_tmp, w / 8.0f, h / 8.0f, D3DFMT_A16B16G16R16F); // Volumetric
		rt_ssfx_rain = createUnique(r2_RT_ssfx_rain, w / 8.0f, h / 8.0f, D3DFMT_A8R8G8B8); // Rain refraction buffer
		if (RImplementation.o.ssfx_special_pos)
			rt_ssfx_pos_special = createUnique(r2_RT_ssfx_pos_special, w, h, D3DFMT_A16B16G16R16F, 1);

		rt_ssfx_prevPos = createUnique(r2_RT_ssfx_prevPos, w, h, D3DFMT_A16B16G16R16F, SampleCount);

		if (isMain)
		{
			const u32 dw = DisplayWidth > 0 ? DisplayWidth : w;
			const u32 dh = DisplayHeight > 0 ? DisplayHeight : h;
			const D3DFORMAT finalFmt = RImplementation.o.dx11_hdr10 ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8;

			rt_scene_aa = createUnique(r2_RT_scene_aa, dw, dh, finalFmt);
			rt_scene_final = createUnique(r2_RT_scene_final, dw, dh, finalFmt);
			rt_upscaled_pos = createUnique(r2_RT_upscaled_pos, dw, dh, D3DFMT_A16B16G16R16F);
			if (dw != w || dh != h)
				rt_upscaled_pos_copy = createUnique(r2_RT_upscaled_pos_copy, dw, dh, D3DFMT_A16B16G16R16F);
			rt_upscaled_heat = createUnique(r2_RT_upscaled_heat, dw, dh, D3DFMT_A8R8G8B8);
			rt_3dssmask = createUnique(r2_RT_3dssmask, w, h, D3DFMT_A8R8G8B8);

			// Shared world-space animated/baked SSS24 textures (created on Main only; SVP samples same stock $user$ names)
			const bool wavesBuild = (RImplementation.o.ssfx_water_waves_build != 0);
			rt_ssfx_water_waves.create(r2_RT_ssfx_water_waves, wavesBuild ? 256 : 512, wavesBuild ? 256 : 512, D3DFMT_A8R8G8B8, wavesBuild ? u32(-1) : 1);
			rt_ssfx_water_waves_tmp.create(r2_RT_ssfx_water_waves_tmp, 256, 256, D3DFMT_A8R8G8B8, 1);
			rt_ssfx_rain_ripples.create(r2_RT_ssfx_rain_ripples, 512, 512, D3DFMT_G16R16F, u32(-1));
			rt_ssfx_rain_ripples_prev.create(r2_RT_ssfx_rain_ripples_prev, 512, 512, D3DFMT_G16R16F, 1);
			if (RImplementation.o.ssfx_terrain && RImplementation.o.ssfx_terrain_build)
				rt_ssfx_terrain_height.create(r2_RT_ssfx_terrain_h, 2048, 2048, D3DFMT_A8R8G8B8, u32(-1));

			const FLOAT zeroRGBA[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			if (rt_ssfx_water_waves && rt_ssfx_water_waves->pRT) HW.pContext->ClearRenderTargetView(rt_ssfx_water_waves->pRT, zeroRGBA);
			if (rt_ssfx_water_waves_tmp && rt_ssfx_water_waves_tmp->pRT) HW.pContext->ClearRenderTargetView(rt_ssfx_water_waves_tmp->pRT, zeroRGBA);
			if (rt_ssfx_rain_ripples && rt_ssfx_rain_ripples->pRT) HW.pContext->ClearRenderTargetView(rt_ssfx_rain_ripples->pRT, zeroRGBA);
			if (rt_ssfx_rain_ripples_prev && rt_ssfx_rain_ripples_prev->pRT) HW.pContext->ClearRenderTargetView(rt_ssfx_rain_ripples_prev->pRT, zeroRGBA);
			if (rt_ssfx_terrain_height && rt_ssfx_terrain_height->pRT) HW.pContext->ClearRenderTargetView(rt_ssfx_terrain_height->pRT, zeroRGBA);
		}

		//rt_ssfx_hud = createUnique(r2_RT_ssfx_hud, w, h, D3DFMT_A16B16G16R16F); // Deprecated

		if (RImplementation.o.dx10_msaa)
		{
            rt_Generic_0_r = createUnique(r2_RT_generic0_r, w, h, ps_r4_hdr10_on ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8, SampleCount);
            rt_Generic_1_r = createUnique(r2_RT_generic1_r, w, h, ps_r4_hdr10_on ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8, SampleCount);
			//rt_Generic.create		      (r2_RT_generic,w,h,   D3DFMT_A8R8G8B8, 1		);
		}
		//	Igor: for volumetric lights
		//rt_Generic_2.create			(r2_RT_generic2,w,h,D3DFMT_A8R8G8B8		);
		//	temp: for higher quality blends
		if (RImplementation.o.advancedpp)
			rt_Generic_2 = createUnique(r2_RT_generic2, w, h, D3DFMT_A16B16G16R16F, SampleCount);
	}

	s_hdr10_bloom_downsample.create(b_hdr10_bloom_downsample, "hdr10_bloom_downsample");
	s_hdr10_bloom_blur.create(b_hdr10_bloom_blur, "hdr10_bloom_blur");
	s_hdr10_bloom_upsample.create(b_hdr10_bloom_upsample, "hdr10_bloom_upsample");

	s_hdr10_lens_flare_downsample.create(b_hdr10_lens_flare_downsample, "hdr10_lens_flare_downsample");
	s_hdr10_lens_flare_fgen.create(b_hdr10_lens_flare_fgen, "hdr10_lens_flare_fgen");
	s_hdr10_lens_flare_blur.create(b_hdr10_lens_flare_blur, "hdr10_lens_flare_blur");
	s_hdr10_lens_flare_upsample.create(b_hdr10_lens_flare_upsample, "hdr10_lens_flare_upsample");

	s_sunshafts.create(b_sunshafts, "r2\\sunshafts");
	s_blur.create(b_blur, "r2\\blur");
	s_pp_bloom.create(b_pp_bloom, "r2\\pp_bloom");
	s_dof.create(b_dof, "r2\\dof");
	s_gasmask_drops.create(b_gasmask_drops, "r2\\gasmask_drops");
	s_gasmask_dudv.create(b_gasmask_dudv, "r2\\gasmask_dudv");
	s_nightvision.create(b_nightvision, "r2\\nightvision");

	s_fakescope.create(b_fakescope, "r2\\fakescope"); //crookr

	s_heatvision.create(b_heatvision, "r2\\heatvision"); //--DSR-- HeatVision
	s_lut.create(b_lut, "r2\\lut");
	if (isMain)
	{
		if (ps_r4_atlas)
		{
			const u32 atlas_width = ps_r4_atlas_width;
			const u32 atlas_height = ps_r4_atlas_height;
			const u32 atlas_samples = 1u << ps_r4_atlas_msaa;
			rt_ui_3d_icons.create(r2_RT_ui_3d_icons, atlas_width, atlas_height, D3DFMT_A8R8G8B8);
			rt_ui_3d_icons_raw.create(r2_RT_ui_3d_icons_raw, atlas_width, atlas_height, D3DFMT_A8R8G8B8);
			if (atlas_samples > 1)
				rt_ui_3d_icons_raw_msaa.create(r2_RT_ui_3d_icons_raw_msaa, atlas_width,
					atlas_height, D3DFMT_A8R8G8B8, atlas_samples);
			rt_ui_3d_icons_depth.create(r2_RT_ui_3d_icons_depth, atlas_width, atlas_height,
				D3DFMT_D24S8, atlas_samples);
		}
		const s32 saved_skinning = Engine.External.GetSkinningMode();
		for (s32 skinning = -1; skinning <= 4; ++skinning)
		{
			Engine.External.SetSkinningMode(skinning);
			s_ui_icons[skinning + 1].create("ui_icons");
		}
		Engine.External.SetSkinningMode(saved_skinning);
		if (ps_r4_atlas)
			s_ui_3d_icons_postprocess.create("ui_icons_pp");
	}
	// OCCLUSION
	s_occq.create(b_occq, "r2\\occq");

	// Screen Space Shaders Stuff
	if (RImplementation.o.ssfx_special_pos)
		s_ssfx_special_pos.create("ssfx_special_pos"); // Special Pos buffer ( No HUD POS, POS and MAT_ID )
	s_ssfx_fog_scattering.create(b_ssfx_fog_scattering, "ssfx_fog_scattering"); // SSS Fog Scattering
	s_ssfx_motion_blur.create(b_ssfx_motion_blur, "ssfx_motion_blur"); // SSS Motion Blur
	s_ssfx_taa.create(b_ssfx_taa, "ssfx_taa"); // SSS TAA
	s_ssfx_rain.create(b_ssfx_rain, "ssfx_rain"); // SSS Rain
	s_ssfx_bloom.create(b_ssfx_bloom, "ssfx_bloom"); // SSS Bloom
	s_ssfx_bloom_lens.create(b_ssfx_bloom_lens, "ssfx_bloom_flares"); // SSS Bloom Lens flare
	s_ssfx_bloom_downsample.create(b_ssfx_bloom_downsample, "ssfx_bloom_downsample"); // SSS Bloom
	s_ssfx_bloom_upsample.create(b_ssfx_bloom_upsample, "ssfx_bloom_upsample"); // SSS Bloom
	s_ssfx_sss_ext.create(b_ssfx_sss_ext, "ssfx_sss_ext"); // SSS Extended
	s_ssfx_sss.create(b_ssfx_sss, "ssfx_sss"); // SSS
	s_ssfx_ssr.create(b_ssfx_ssr, "ssfx_ssr"); // SSR
	s_ssfx_volumetric_blur.create(b_ssfx_volumetric_blur, "ssfx_volumetric_blur"); // Volumetric Blur
	
	s_ssfx_water_ssr.create("ssfx_water_ssr"); // Water SSR
	s_ssfx_water.create("ssfx_water"); // Water
	if (RImplementation.o.ssfx_ice)
		s_ssfx_ice.create("ssfx_ice"); // Ice
	s_ssfx_water_blur.create(b_ssfx_water_blur, "ssfx_water_blur"); // Water

	s_ssfx_ao.create(b_ssfx_ao, "ssfx_ao"); // SSR

	// Recreate SSS24 terrain height build shader when TargetMain is rebuilt mid-level
	// (e.g. DLSS/FSR dynamic render scale resize or vid_restart/device reset) so $user$ssfx_terrain_h
	// is re-baked instead of staying cleared to zeros.
	if (isMain && RImplementation.b_loaded && RImplementation.o.ssfx_terrain && RImplementation.o.ssfx_terrain_build &&
		RImplementation.MapTextures[0][0] && b_ssfx_terrain)
	{
		s_ssfx_terrain.create(b_ssfx_terrain, "ssfx_terrain_build");
		RImplementation.UpdateSSFXTerrain_Textures = true;
	}

	// SSS 23: Deprecated
	/*string32 cskin_buffer;
	for (int skin_num = 0; skin_num < 5; skin_num++)
	{
		sprintf(cskin_buffer, "ssfx_hud_skin%i", skin_num);
		s_ssfx_hud[skin_num].create(cskin_buffer);
	}*/

	// DIRECT (spot)
	D3DFORMAT depth_format = (D3DFORMAT)RImplementation.o.HW_smap_FORMAT;

	if (RImplementation.o.HW_smap)
	{
		D3DFORMAT nullrt = D3DFMT_R5G6B5;
		if (RImplementation.o.nullrt) nullrt = (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L');

		u32 size = RImplementation.o.smapsize;
		// the svp never rasterizes a shadow map, it reads the main atlas through the stock texture name
		const bool smap_alloc = isMain || ps_r__svp_smap_alloc != 0;
		if (smap_alloc)
			rt_smap_depth = createUnique(r2_RT_smap_depth, size, size, depth_format);
		if (isMain)
		{
			rt_smap_depth_mid.create("$user$smap_depth_mid", size, size, depth_format);
			rt_smap_depth_far.create("$user$smap_depth_far", size, size, depth_format);
			rt_smap_rain.create("$user$smap_rain", size, size, depth_format);

			// Persistent static light shadow cache page (2x1 atlas, main target only).
			// Created together with the fullscreen-triangle depth clear/copy helper passes;
			// falls back cleanly to normal per-frame shadow rasterization if unavailable.
			if (ps_r4_static_shadow_cache && size <= 4096)
			{
				static const char clear_vs[] =
					"float4 main(uint id : SV_VertexID) : SV_Position"
					"{ return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 1, 1); }";
				static const char copy_ps[] =
					"Texture2D<float> s_cache : register(t0); cbuffer c : register(b0) { int4 offset; };"
					"float main(float4 p : SV_Position) : SV_Depth { return s_cache.Load(int3(int2(p.xy) + offset.xy, 0)); }";
				auto compile = [](const char* source, size_t length, const char* profile) -> ID3DBlob*
				{
					ID3DBlob* code = nullptr;
					return SUCCEEDED(D3DCompile(source, length, nullptr, nullptr, nullptr, "main", profile,
						D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr)) ? code : nullptr;
				};
				if (ID3DBlob* code = compile(clear_vs, sizeof(clear_vs) - 1, "vs_4_0"))
				{
					HW.pDevice->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
						&smap_cache_clear_vs);
					code->Release();
				}
				if (ID3DBlob* code = compile(copy_ps, sizeof(copy_ps) - 1, "ps_4_0"))
				{
					HW.pDevice->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
						&smap_cache_copy_ps);
					code->Release();
				}
				D3D11_BUFFER_DESC cb = { 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
				HW.pDevice->CreateBuffer(&cb, nullptr, &smap_cache_copy_cb);
				D3D11_DEPTH_STENCIL_DESC depth = {};
				depth.DepthEnable = TRUE;
				depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
				depth.DepthFunc = D3D11_COMPARISON_ALWAYS;
				HW.pDevice->CreateDepthStencilState(&depth, &smap_cache_clear_depth);
				D3D11_RASTERIZER_DESC raster = {};
				raster.FillMode = D3D11_FILL_SOLID;
				raster.CullMode = D3D11_CULL_NONE;
				raster.DepthClipEnable = TRUE;
				HW.pDevice->CreateRasterizerState(&raster, &smap_cache_clear_raster);
				if (smap_cache_clear_vs && smap_cache_copy_ps && smap_cache_copy_cb && smap_cache_clear_depth &&
					smap_cache_clear_raster)
				{
					rt_smap_cache.create(r2_RT_smap_cache, size * 2, size, depth_format);
				}
			}
		}

		if (RImplementation.o.dx10_minmax_sm)
		{
			if (smap_alloc)
				rt_smap_depth_minmax = createUnique(r2_RT_smap_depth_minmax, size / 4, size / 4, D3DFMT_R32F);
			CBlender_createminmax TempBlender;
			s_create_minmax_sm.create(&TempBlender, "null");
		}

		//rt_smap_surf.create			(r2_RT_smap_surf,			size,size,nullrt		);
		//rt_smap_ZB					= NULL;
		s_accum_mask.create(b_accum_mask, "r3\\accum_mask");
		s_accum_direct.create(b_accum_direct, "r3\\accum_direct");


		if (RImplementation.o.dx10_msaa)
		{
			int bound = RImplementation.o.dx10_msaa_samples;

			if (RImplementation.o.dx10_msaa_opt)
				bound = 1;

			for (int i = 0; i < bound; ++i)
			{
				s_accum_direct_msaa[i].create(b_accum_direct_msaa[i], "r3\\accum_direct");
				s_accum_mask_msaa[i].create(b_accum_mask_msaa[i], "r3\\accum_direct");
			}
		}
		if (RImplementation.o.advancedpp)
		{
			s_accum_direct_volumetric.create("accum_volumetric_sun_nomsaa");

			if (RImplementation.o.dx10_minmax_sm)
				s_accum_direct_volumetric_minmax.create("accum_volumetric_sun_nomsaa_minmax");

			if (RImplementation.o.dx10_msaa)
			{
				static LPCSTR snames[] = {
					"accum_volumetric_sun_msaa0",
					"accum_volumetric_sun_msaa1",
					"accum_volumetric_sun_msaa2",
					"accum_volumetric_sun_msaa3",
					"accum_volumetric_sun_msaa4",
					"accum_volumetric_sun_msaa5",
					"accum_volumetric_sun_msaa6",
					"accum_volumetric_sun_msaa7"
				};
				int bound = RImplementation.o.dx10_msaa_samples;

				if (RImplementation.o.dx10_msaa_opt)
					bound = 1;

				for (int i = 0; i < bound; ++i)
				{
					//s_accum_direct_volumetric_msaa[i].create		(b_accum_direct_volumetric_sun_msaa[i],			"r3\\accum_direct");
					s_accum_direct_volumetric_msaa[i].create(snames[i]);
				}
			}
		}
	}
	else
	{
		//	TODO: DX10: Check if we need old-style SMap
		VERIFY(!"Use HW SMAPs only!");
		//u32	size					=RImplementation.o.smapsize	;
		//rt_smap_surf.create			(r2_RT_smap_surf,			size,size,D3DFMT_R32F);
		//rt_smap_depth				= NULL;
		//R_CHK						(HW.pDevice->CreateDepthStencilSurface	(size,size,D3DFMT_D24X8,D3DMULTISAMPLE_NONE,0,TRUE,&rt_smap_ZB,NULL));
		//s_accum_mask.create			(b_accum_mask,				"r2\\accum_mask");
		//s_accum_direct.create		(b_accum_direct,			"r2\\accum_direct");
		//if (RImplementation.o.advancedpp)
		//	s_accum_direct_volumetric.create("accum_volumetric_sun");
	}

	//	RAIN
	//	TODO: DX10: Create resources only when DX10 rain is enabled.
	//	Or make DX10 rain switch dynamic?
	{
		CBlender_rain TempBlender;
		s_rain.create(&TempBlender, "null");

		if (RImplementation.o.dx10_msaa)
		{
			static LPCSTR SampleDefs[] = {"0", "1", "2", "3", "4", "5", "6", "7"};
			CBlender_rain_msaa TempBlender[8];

			int bound = RImplementation.o.dx10_msaa_samples;

			if (RImplementation.o.dx10_msaa_opt)
				bound = 1;

			for (int i = 0; i < bound; ++i)
			{
				TempBlender[i].SetDefine("ISAMPLE", SampleDefs[i]);
				s_rain_msaa[i].create(&TempBlender[i], "null");
				s_accum_spot_msaa[i].create(b_accum_spot_msaa[i], "r2\\accum_spot_s", "lights\\lights_spot01");
				s_accum_point_msaa[i].create(b_accum_point_msaa[i], "r2\\accum_point_s");
				//s_accum_volume_msaa[i].create(b_accum_direct_volumetric_msaa[i], "lights\\lights_spot01");
				s_accum_volume_msaa[i].create(b_accum_volumetric_msaa[i], "lights\\lights_spot01");
				s_combine_msaa[i].create(b_combine_msaa[i], "r2\\combine");
			}
		}
	}

	if (RImplementation.o.dx10_msaa)
	{
		CBlender_msaa TempBlender;

		s_mark_msaa_edges.create(&TempBlender, "null");
	}

	// POINT
	{
		s_accum_point.create(b_accum_point, "r2\\accum_point_s");
		accum_point_geom_create();
		g_accum_point.create(D3DFVF_XYZ, g_accum_point_vb, g_accum_point_ib);
		accum_omnip_geom_create();
		g_accum_omnipart.create(D3DFVF_XYZ, g_accum_omnip_vb, g_accum_omnip_ib);
	}

	// SPOT
	{
		s_accum_spot.create(b_accum_spot, "r2\\accum_spot_s", "lights\\lights_spot01");
		accum_spot_geom_create();
		g_accum_spot.create(D3DFVF_XYZ, g_accum_spot_vb, g_accum_spot_ib);
	}

	{
		s_accum_volume.create("accum_volumetric", "lights\\lights_spot01");
		accum_volumetric_geom_create();
		g_accum_volumetric.create(D3DFVF_XYZ, g_accum_volumetric_vb, g_accum_volumetric_ib);
	}


	// REFLECTED
	{
		s_accum_reflected.create(b_accum_reflected, "r2\\accum_refl");
		if (RImplementation.o.dx10_msaa)
		{
			int bound = RImplementation.o.dx10_msaa_samples;

			if (RImplementation.o.dx10_msaa_opt)
				bound = 1;

			for (int i = 0; i < bound; ++i)
			{
				s_accum_reflected_msaa[i].create(b_accum_reflected_msaa[i], "null");
			}
		}
	}

	// BLOOM
	{
		D3DFORMAT fmt = D3DFMT_A8R8G8B8; //;		// D3DFMT_X8R8G8B8
		u32 w = BLOOM_size_X, h = BLOOM_size_Y;
		u32 fvf_build = D3DFVF_XYZRHW | D3DFVF_TEX4 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE2(1) |
			D3DFVF_TEXCOORDSIZE2(2) | D3DFVF_TEXCOORDSIZE2(3);
		u32 fvf_filter = (u32)D3DFVF_XYZRHW | D3DFVF_TEX8 | D3DFVF_TEXCOORDSIZE4(0) | D3DFVF_TEXCOORDSIZE4(1) |
			D3DFVF_TEXCOORDSIZE4(2) | D3DFVF_TEXCOORDSIZE4(3) | D3DFVF_TEXCOORDSIZE4(4) | D3DFVF_TEXCOORDSIZE4(5) |
			D3DFVF_TEXCOORDSIZE4(6) | D3DFVF_TEXCOORDSIZE4(7);
		rt_Bloom_1 = createUnique(r2_RT_bloom1, w, h, fmt);
		rt_Bloom_2 = createUnique(r2_RT_bloom2, w, h, fmt);
		g_bloom_build.create(fvf_build, RCache.Vertex.Buffer(), RCache.QuadIB);
		g_bloom_filter.create(fvf_filter, RCache.Vertex.Buffer(), RCache.QuadIB);
		s_bloom_dbg_1.create("effects\\screen_set", r2_RT_bloom1);
		s_bloom_dbg_2.create("effects\\screen_set", r2_RT_bloom2);
		s_bloom.create(b_bloom, "r2\\bloom");
		if (RImplementation.o.dx10_msaa)
		{
			s_bloom_msaa.create(b_bloom_msaa, "r2\\bloom");
			s_postprocess_msaa.create(b_postprocess_msaa, "r2\\post");
		}
		f_bloom_factor = 0.5f;
	}

	//SMAA
	{
		u32 w = Width;
		u32 h = Height;

		rt_smaa_edgetex = createUnique(r2_RT_smaa_edgetex, w, h, D3DFMT_A8R8G8B8);
		rt_smaa_blendtex = createUnique(r2_RT_smaa_blendtex, w, h, D3DFMT_A8R8G8B8);

		s_smaa.create(b_smaa, "r3\\smaa");
	}

	// TONEMAP
	{
		rt_LUM_64 = createUnique(r2_RT_luminance_t64, 64, 64, D3DFMT_A16B16G16R16F);
		rt_LUM_8 = createUnique(r2_RT_luminance_t8, 8, 8, D3DFMT_A16B16G16R16F);
		s_luminance.create(b_luminance, "r2\\luminance");
		f_luminance_adapt = 0.5f;

		t_LUM_src.create(r2_RT_luminance_src);
		t_LUM_dest.create(r2_RT_luminance_cur);

		// create pool
		for (u32 it = 0; it < 2; it++)
		{
			shared_str name; name.printf("%s_%d", r2_RT_luminance_pool, it);
			rt_LUM_pool[it] = createUnique(name.c_str(), 1, 1, D3DFMT_R32F);

			FLOAT ColorRGBA[4] = { 127.0f / 255.0f, 127.0f / 255.0f, 127.0f / 255.0f, 127.0f / 255.0f };
			HW.pContext->ClearRenderTargetView(rt_LUM_pool[it]->pRT, ColorRGBA);
		}
		if (isMain)
			u_setrt(DisplayWidth > 0 ? DisplayWidth : Device.dwWidth, DisplayHeight > 0 ? DisplayHeight : Device.dwHeight, HW.secret_pBaseRT, NULL, NULL, HW.secret_pBaseZB);
		else
			u_setrt(Width, Height, baseRT, NULL, NULL, baseZB);
	}

	// HBAO
	if (RImplementation.o.ssao_opt_data)
	{
		u32 w = 0;
		u32 h = 0;
		if (RImplementation.o.ssao_half_data)
		{
			w = Width / 2;
			h = Height / 2;
		}
		else
		{
			w = Width;
			h = Height;
		}

		D3DFORMAT fmt = HW.Caps.id_vendor == 0x10DE ? D3DFMT_R32F : D3DFMT_R16F;
		rt_half_depth = createUnique(r2_RT_half_depth, w, h, fmt);

		s_ssao.create(b_ssao, "r2\\ssao");
	}

	//if (RImplementation.o.ssao_blur_on)
	//{
	//	u32		w = Device.dwWidth, h = Device.dwHeight;
	//	rt_ssao_temp.create			(r2_RT_ssao_temp, w, h, D3DFMT_G16R16F, SampleCount);
	//	s_ssao.create				(b_ssao, "r2\\ssao");

	//	if( RImplementation.o.dx10_msaa )
	//	{
	//		int bound = RImplementation.o.dx10_msaa_opt ? 1 : RImplementation.o.dx10_msaa_samples;

	//		for( int i = 0; i < bound; ++i )
	//		{
	//			s_ssao_msaa[i].create( b_ssao_msaa[i], "null");
	//		}
	//	}
	//}

	// HDAO
	if (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra)
	{
		u32 w = Width, h = Height;
		rt_ssao_temp = createUnique(r2_RT_ssao_temp, w, h, D3DFMT_R16F, 1, true);
		s_hdao_cs.create(b_hdao_cs, "r2\\ssao");
		if (RImplementation.o.dx10_msaa)
		{
			s_hdao_cs_msaa.create(b_hdao_msaa_cs, "r2\\ssao");
		}
	}

	// COMBINE
	{
		static D3DVERTEXELEMENT9 dwDecl[] =
		{
			{0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0}, // pos+uv
			D3DDECL_END()
		};
		s_combine.create(b_combine, "r2\\combine");
		s_combine_volumetric.create("combine_volumetric");
		s_combine_dbg_0.create("effects\\screen_set", r2_RT_smap_surf);
		s_combine_dbg_1.create("effects\\screen_set", r2_RT_luminance_t8);
		s_combine_dbg_Accumulator.create("effects\\screen_set", r2_RT_accum);
		g_combine_VP.create(dwDecl, RCache.Vertex.Buffer(), RCache.QuadIB);
		g_combine.create(FVF::F_TL, RCache.Vertex.Buffer(), RCache.QuadIB);
		g_combine_2UV.create(FVF::F_TL2uv, RCache.Vertex.Buffer(), RCache.QuadIB);
		g_combine_cuboid.create(dwDecl, RCache.Vertex.Buffer(), RCache.Index.Buffer());

		u32 fvf_aa_blur = D3DFVF_XYZRHW | D3DFVF_TEX4 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE2(1) |
			D3DFVF_TEXCOORDSIZE2(2) | D3DFVF_TEXCOORDSIZE2(3);
		g_aa_blur.create(fvf_aa_blur, RCache.Vertex.Buffer(), RCache.QuadIB);

		u32 fvf_aa_AA = D3DFVF_XYZRHW | D3DFVF_TEX7 | D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE2(1) |
			D3DFVF_TEXCOORDSIZE2(2) | D3DFVF_TEXCOORDSIZE2(3) | D3DFVF_TEXCOORDSIZE2(4) | D3DFVF_TEXCOORDSIZE4(5) |
			D3DFVF_TEXCOORDSIZE4(6);
		g_aa_AA.create(fvf_aa_AA, RCache.Vertex.Buffer(), RCache.QuadIB);

		u32 fvf_KD = D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE2(0);
		g_KD.create(fvf_KD, RCache.Vertex.Buffer(), RCache.QuadIB);

		t_envmap_0.create(r2_T_envs0);
		t_envmap_1.create(r2_T_envs1);
	}
	t_reticle.create("$user$reticle"); // pip per-lens reticle texture for the scope color shader

	// Build textures
	{
		// Testure for async sreenshots
		{
			D3D_TEXTURE2D_DESC desc;
			desc.Width = Device.dwWidth;
			desc.Height = Device.dwHeight;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;
			desc.Format = DXGI_FORMAT_R8G8B8A8_SNORM;
			desc.Usage = D3D_USAGE_STAGING;
			desc.BindFlags = 0;
			desc.CPUAccessFlags = D3D_CPU_ACCESS_READ;
			desc.MiscFlags = 0;

			R_CHK(HW.pDevice->CreateTexture2D(&desc, 0, &t_ss_async));
		}
		// Build material(s)
		{
			//	Create immutable texture.
			//	So we need to init data _before_ the creation.
			// Surface
			//R_CHK						(D3DXCreateVolumeTexture(HW.pDevice,TEX_material_LdotN,TEX_material_LdotH,4,1,0,D3DFMT_A8L8,D3DPOOL_MANAGED,&t_material_surf));
			//t_material					= dxRenderDeviceRender::Instance().Resources->_CreateTexture(r2_material);
			//t_material->surface_set		(t_material_surf);
			//	Use DXGI_FORMAT_R8G8_UNORM

			u16 tempData[TEX_material_LdotN * TEX_material_LdotH * TEX_material_Count];

			D3D_TEXTURE3D_DESC desc;
			desc.Width = TEX_material_LdotN;
			desc.Height = TEX_material_LdotH;
			desc.Depth = TEX_material_Count;
			desc.MipLevels = 1;
			desc.Format = DXGI_FORMAT_R8G8_UNORM;
			desc.Usage = D3D_USAGE_IMMUTABLE;
			desc.BindFlags = D3D_BIND_SHADER_RESOURCE;
			desc.CPUAccessFlags = 0;
			desc.MiscFlags = 0;

			D3D_SUBRESOURCE_DATA subData;

			subData.pSysMem = tempData;
			subData.SysMemPitch = desc.Width * 2;
			subData.SysMemSlicePitch = desc.Height * subData.SysMemPitch;

			// Fill it (addr: x=dot(L,N),y=dot(L,H))
			//D3DLOCKED_BOX				R;
			//R_CHK						(t_material_surf->LockBox	(0,&R,0,0));
			for (u32 slice = 0; slice < TEX_material_Count; slice++)
			{
				for (u32 y = 0; y < TEX_material_LdotH; y++)
				{
					for (u32 x = 0; x < TEX_material_LdotN; x++)
					{
						u16* p = (u16*)
						(LPBYTE(subData.pSysMem)
							+ slice * subData.SysMemSlicePitch
							+ y * subData.SysMemPitch + x * 2);
						float ld = float(x) / float(TEX_material_LdotN - 1);
						float ls = float(y) / float(TEX_material_LdotH - 1) + EPS_S;
						ls *= powf(ld, 1 / 32.f);
						float fd, fs;

						switch (slice)
						{
						case 0:
							{
								// looks like OrenNayar
								fd = powf(ld, 0.75f); // 0.75
								fs = powf(ls, 16.f) * .5f;
							}
							break;
						case 1:
							{
								// looks like Blinn
								fd = powf(ld, 0.90f); // 0.90
								fs = powf(ls, 24.f);
							}
							break;
						case 2:
							{
								// looks like Phong
								fd = ld; // 1.0
								fs = powf(ls * 1.01f, 128.f);
							}
							break;
						case 3:
							{
								// looks like Metal
								float s0 = _abs(1 - _abs(0.05f * _sin(33.f * ld) + ld - ls));
								float s1 = _abs(1 - _abs(0.05f * _cos(33.f * ld * ls) + ld - ls));
								float s2 = _abs(1 - _abs(ld - ls));
								fd = ld; // 1.0
								fs = powf(_max(_max(s0, s1), s2), 24.f);
								fs *= powf(ld, 1 / 7.f);
							}
							break;
						default:
							fd = fs = 0;
						}
						s32 _d = clampr(iFloor(fd * 255.5f), 0, 255);
						s32 _s = clampr(iFloor(fs * 255.5f), 0, 255);
						if ((y == (TEX_material_LdotH - 1)) && (x == (TEX_material_LdotN - 1)))
						{
							_d = 255;
							_s = 255;
						}
						*p = u16(_s * 256 + _d);
					}
				}
			}
			//R_CHK		(t_material_surf->UnlockBox	(0));

			R_CHK(HW.pDevice->CreateTexture3D(&desc, &subData, &t_material_surf));
			t_material = dxRenderDeviceRender::Instance().Resources->_CreateTexture(r2_material);
			t_material->surface_set(t_material_surf);
			//R_CHK						(D3DXCreateVolumeTexture(HW.pDevice,TEX_material_LdotN,TEX_material_LdotH,4,1,0,D3DFMT_A8L8,D3DPOOL_MANAGED,&t_material_surf));
			//t_material					= dxRenderDeviceRender::Instance().Resources->_CreateTexture(r2_material);
			//t_material->surface_set		(t_material_surf);

			// #ifdef DEBUG
			// R_CHK	(D3DXSaveTextureToFile	("x:\\r2_material.dds",D3DXIFF_DDS,t_material_surf,0));
			// #endif
		}

		// Build noise table
		if (1)
		{
			// Surfaces
			//D3DLOCKED_RECT				R[TEX_jitter_count];

			//for (int it=0; it<TEX_jitter_count; it++)
			//{
			//	string_path					name;
			//	xr_sprintf						(name,"%s%d",r2_jitter,it);
			//	R_CHK	(D3DXCreateTexture	(HW.pDevice,TEX_jitter,TEX_jitter,1,0,D3DFMT_Q8W8V8U8,D3DPOOL_MANAGED,&t_noise_surf[it]));
			//	t_noise[it]					= dxRenderDeviceRender::Instance().Resources->_CreateTexture	(name);
			//	t_noise[it]->surface_set	(t_noise_surf[it]);
			//	R_CHK						(t_noise_surf[it]->LockRect	(0,&R[it],0,0));
			//}
			//	Use DXGI_FORMAT_R8G8B8A8_SNORM

			static const int sampleSize = 4;
			u32 tempData[TEX_jitter_count][TEX_jitter * TEX_jitter];

			D3D_TEXTURE2D_DESC desc;
			desc.Width = TEX_jitter;
			desc.Height = TEX_jitter;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.SampleDesc.Count = 1;
			desc.SampleDesc.Quality = 0;
			desc.Format = DXGI_FORMAT_R8G8B8A8_SNORM;
			//desc.Usage = D3D_USAGE_IMMUTABLE;
			desc.Usage = D3D_USAGE_DEFAULT;
			desc.BindFlags = D3D_BIND_SHADER_RESOURCE;
			desc.CPUAccessFlags = 0;
			desc.MiscFlags = 0;

			D3D_SUBRESOURCE_DATA subData[TEX_jitter_count];

			for (int it = 0; it < TEX_jitter_count - 1; it++)
			{
				subData[it].pSysMem = tempData[it];
				subData[it].SysMemPitch = desc.Width * sampleSize;
			}

			// Fill it,
			for (u32 y = 0; y < TEX_jitter; y++)
			{
				for (u32 x = 0; x < TEX_jitter; x++)
				{
					DWORD data [TEX_jitter_count - 1];
					generate_jitter(data, TEX_jitter_count - 1);
					for (u32 it = 0; it < TEX_jitter_count - 1; it++)
					{
						u32* p = (u32*)
						(LPBYTE(subData[it].pSysMem)
							+ y * subData[it].SysMemPitch
							+ x * 4);

						*p = data[it];
					}
				}
			}

			//for (int it=0; it<TEX_jitter_count; it++)	{
			//	R_CHK						(t_noise_surf[it]->UnlockRect(0));
			//}

			for (int it = 0; it < TEX_jitter_count - 1; it++)
			{
				string_path name;
				xr_sprintf(name, "%s%d",r2_jitter, it);
				//R_CHK	(D3DXCreateTexture	(HW.pDevice,TEX_jitter,TEX_jitter,1,0,D3DFMT_Q8W8V8U8,D3DPOOL_MANAGED,&t_noise_surf[it]));
				R_CHK(HW.pDevice->CreateTexture2D(&desc, &subData[it], &t_noise_surf[it]));
				t_noise[it] = dxRenderDeviceRender::Instance().Resources->_CreateTexture(name);
				t_noise[it]->surface_set(t_noise_surf[it]);
				//R_CHK						(t_noise_surf[it]->LockRect	(0,&R[it],0,0));
			}

			float tempDataHBAO[TEX_jitter * TEX_jitter * 4];

			// generate HBAO jitter texture (last)
			D3D_TEXTURE2D_DESC descHBAO;
			descHBAO.Width = TEX_jitter;
			descHBAO.Height = TEX_jitter;
			descHBAO.MipLevels = 1;
			descHBAO.ArraySize = 1;
			descHBAO.SampleDesc.Count = 1;
			descHBAO.SampleDesc.Quality = 0;
			descHBAO.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			//desc.Usage = D3D_USAGE_IMMUTABLE;
			descHBAO.Usage = D3D_USAGE_DEFAULT;
			descHBAO.BindFlags = D3D_BIND_SHADER_RESOURCE;
			descHBAO.CPUAccessFlags = 0;
			descHBAO.MiscFlags = 0;

			int it = TEX_jitter_count - 1;
			subData[it].pSysMem = tempDataHBAO;
			subData[it].SysMemPitch = descHBAO.Width * sampleSize * sizeof(float);

			// Fill it,
			for (u32 y = 0; y < TEX_jitter; y++)
			{
				for (u32 x = 0; x < TEX_jitter; x++)
				{
					float numDir = 1.0f;
					switch (ps_r_ssao)
					{
					case 1: numDir = 4.0f;
						break;
					case 2: numDir = 6.0f;
						break;
					case 3: numDir = 8.0f;
						break;
					case 4: numDir = 8.0f;
						break;
					}
					float angle = 2 * PI * ::Random.randF(0.0f, 1.0f) / numDir;
					float dist = ::Random.randF(0.0f, 1.0f);

					float* p = (float*)
					(LPBYTE(subData[it].pSysMem)
						+ y * subData[it].SysMemPitch
						+ x * 4 * sizeof(float));
					*p = (float)(_cos(angle));
					*(p + 1) = (float)(_sin(angle));
					*(p + 2) = (float)(dist);
					*(p + 3) = 0;
				}
			}

			string_path name;
			xr_sprintf(name, "%s%d",r2_jitter, it);
			//R_CHK	(D3DXCreateTexture	(HW.pDevice,TEX_jitter,TEX_jitter,1,0,D3DFMT_Q8W8V8U8,D3DPOOL_MANAGED,&t_noise_surf[it]));
			R_CHK(HW.pDevice->CreateTexture2D(&descHBAO, &subData[it], &t_noise_surf[it]));
			t_noise[it] = dxRenderDeviceRender::Instance().Resources->_CreateTexture(name);
			t_noise[it]->surface_set(t_noise_surf[it]);


			//	Create noise mipped (point-sampled mip chain without D3DX11FilterTexture)
			{
				u32 mipCount = 1;
				for (u32 s = TEX_jitter; s > 1; s >>= 1) ++mipCount;

				std::vector<std::vector<u32>> mipStorage(mipCount);
				std::vector<D3D_SUBRESOURCE_DATA> mipData(mipCount);

				mipStorage[0].assign(tempData[0], tempData[0] + size_t(TEX_jitter) * TEX_jitter);
				mipData[0].pSysMem = mipStorage[0].data();
				mipData[0].SysMemPitch = TEX_jitter * sizeof(u32);
				mipData[0].SysMemSlicePitch = 0;

				for (u32 m = 1; m < mipCount; ++m)
				{
					const u32 pw = std::max(1u, TEX_jitter >> (m - 1));
					const u32 w = std::max(1u, TEX_jitter >> m);
					mipStorage[m].resize(size_t(w) * w);
					for (u32 y = 0; y < w; ++y)
						for (u32 x = 0; x < w; ++x)
							mipStorage[m][size_t(y) * w + x] = mipStorage[m - 1][size_t(y * 2u) * pw + (x * 2u)];
					mipData[m].pSysMem = mipStorage[m].data();
					mipData[m].SysMemPitch = w * sizeof(u32);
					mipData[m].SysMemSlicePitch = 0;
				}

				desc.MipLevels = mipCount;
				R_CHK(HW.pDevice->CreateTexture2D(&desc, mipData.data(), &t_noise_surf_mipped));
				t_noise_mipped = dxRenderDeviceRender::Instance().Resources->_CreateTexture(r2_jitter_mipped);
				t_noise_mipped->surface_set(t_noise_surf_mipped);
			}
		}
	}

	// PP
	s_postprocess.create("postprocess");
	g_postprocess.create(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX3, RCache.Vertex.Buffer(),
	                     RCache.QuadIB);

	// Menu
	s_menu.create("distort");
	g_menu.create(FVF::F_TL, RCache.Vertex.Buffer(), RCache.QuadIB);

	//
	dwWidth = Width;
	dwHeight = Height;
}

extern int ps_r4_post_pingpong;

ref_rt& CRenderTarget::post_dest_rt()
{
	if (m_post_display_res && rt_scene_final)
		return rt_scene_final;
	return rt_Generic;
}

void CRenderTarget::post_commit(ref_rt& dest_rt)
{
	if (m_post_display_res && rt_scene_aa)
	{
		RCache.unbind_texture(rt_scene_aa->pTexture._get());
		RCache.unbind_texture(dest_rt->pTexture._get());
		svp_copy_begin(SVP_CP_TAIL, rt_copy_bytes(rt_scene_aa));
		HW.pContext->CopyResource(rt_scene_aa->pSurface, dest_rt->pSurface);
		svp_copy_end(SVP_CP_TAIL);
		return;
	}

	if (!ps_r4_post_pingpong)
	{
		RCache.unbind_texture(rt_Generic_0->pTexture._get());
		RCache.unbind_texture(dest_rt->pTexture._get());
		svp_copy_begin(SVP_CP_TAIL, rt_copy_bytes(rt_Generic_0));
		HW.pContext->CopyResource(rt_Generic_0->pSurface, dest_rt->pSurface);
		svp_copy_end(SVP_CP_TAIL);
		return;
	}

	RCache.unbind_texture(rt_Generic_0->pTexture._get());
	RCache.unbind_texture(dest_rt->pTexture._get());

	std::swap(rt_Generic_0, dest_rt);

	if (m_remap_generic0_idx >= 0 && m_remap_generic0_idx < (int)RenderTargetRemaps.size())
		RenderTargetRemaps[m_remap_generic0_idx].second = rt_Generic_0;
	if (m_remap_generic_idx >= 0 && m_remap_generic_idx < (int)RenderTargetRemaps.size())
		RenderTargetRemaps[m_remap_generic_idx].second = rt_Generic;

	static const shared_str rtNameGeneric0(r2_RT_generic0);
	static const shared_str rtNameGeneric(r2_RT_generic);
	static const shared_str rtNameSceneAA(r2_RT_scene_aa);
	RCache.override_Texture(rtNameGeneric0, rt_Generic_0->pTexture);
	RCache.override_Texture(rtNameGeneric, rt_Generic->pTexture);
	if (this == RImplementation.TargetMain && !IsScaled())
		RCache.override_Texture(rtNameSceneAA, rt_Generic_0->pTexture);
}

void CRenderTarget::phase_ui_3d_icons_postprocess()
{
	const float w = float(Device.m_rt_view.dwWidth ? Device.m_rt_view.dwWidth : Device.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight ? Device.m_rt_view.dwHeight : Device.dwHeight);
	const u32 color = color_rgba(255, 255, 255, 255);
	u32 offset;

	u_setrt(rt_ui_3d_icons, nullptr, nullptr, nullptr);
	set_viewport_size(HW.pContext, rt_ui_3d_icons->dwWidth, rt_ui_3d_icons->dwHeight);

	FVF::TL* vertices = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, offset);
	vertices->set(0.f, h, EPS_S, 1.f, color, 0.f, 1.f); ++vertices;
	vertices->set(0.f, 0.f, EPS_S, 1.f, color, 0.f, 0.f); ++vertices;
	vertices->set(w, h, EPS_S, 1.f, color, 1.f, 1.f); ++vertices;
	vertices->set(w, 0.f, EPS_S, 1.f, color, 1.f, 0.f);
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ui_3d_icons_postprocess->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, offset, 0, 4, 0, 2);
}

CRenderTarget::~CRenderTarget()
{
	if (m_svp_nb_mip_tex)
	{
		m_svp_nb_mip_tex->surface_set(NULL);
		m_svp_nb_mip_tex.destroy();
	}
	_RELEASE(m_svp_nb_mip_surf);
	_RELEASE(m_scaledDepthSrv);
	_RELEASE(m_scaledDepthDsv);
	_RELEASE(m_scaledDepthTex);
	_RELEASE(t_ss_async);

	// Textures
	t_material->surface_set(NULL);

#ifdef DEBUG
	_SHOW_REF					("t_material_surf",t_material_surf);
#endif // DEBUG
	_RELEASE(t_material_surf);

	t_LUM_src->surface_set(NULL);
	t_LUM_dest->surface_set(NULL);

#ifdef DEBUG
	ID3DBaseTexture*	pSurf = 0;

	pSurf = t_envmap_0->surface_get();
	if (pSurf) pSurf->Release();
	_SHOW_REF("t_envmap_0 - #small",pSurf);

	pSurf = t_envmap_1->surface_get();
	if (pSurf) pSurf->Release();
	_SHOW_REF("t_envmap_1 - #small",pSurf);
	//_SHOW_REF("t_envmap_0 - #small",t_envmap_0->pSurface);
	//_SHOW_REF("t_envmap_1 - #small",t_envmap_1->pSurface);
#endif // DEBUG
	t_envmap_0->surface_set(NULL);
	t_envmap_1->surface_set(NULL);
	t_envmap_0.destroy();
	t_envmap_1.destroy();

	//	TODO: DX10: Check if we need old style SMAPs
	//	_RELEASE					(rt_smap_ZB);

	// Jitter
	for (int it = 0; it < TEX_jitter_count; it++)
	{
		t_noise[it]->surface_set(NULL);
#ifdef DEBUG
		_SHOW_REF("t_noise_surf[it]",t_noise_surf[it]);
#endif // DEBUG
		_RELEASE(t_noise_surf[it]);
	}

	t_noise_mipped->surface_set(NULL);
#ifdef DEBUG
	_SHOW_REF("t_noise_surf_mipped",t_noise_surf_mipped);
#endif // DEBUG
	_RELEASE(t_noise_surf_mipped);

	//
	accum_spot_geom_destroy();
	accum_omnip_geom_destroy();
	accum_point_geom_destroy();
	accum_volumetric_geom_destroy();

	// Blenders
	xr_delete(b_combine);
	xr_delete(b_luminance);
	xr_delete(b_bloom);
	xr_delete(b_accum_reflected);
	xr_delete(b_accum_spot);
	xr_delete(b_accum_point);
	xr_delete(b_accum_direct);
	xr_delete(b_ssao);

	////////////lvutner
	xr_delete(b_blur);
	xr_delete(b_dof);
	xr_delete(b_pp_bloom);
	xr_delete(b_gasmask_drops);
	xr_delete(b_gasmask_dudv);
	xr_delete(b_nightvision);
	xr_delete(b_fakescope); //crookr
	xr_delete(b_heatvision); //--DSR-- HeatVision
	xr_delete(b_lut);
	xr_delete(b_smaa);

	// [ SSS Stuff ]
	xr_delete(b_ssfx_fog_scattering); // SSS MotionBlur
	xr_delete(b_ssfx_motion_blur); // SSS MotionBlur
	xr_delete(b_ssfx_taa); // SSS TAA
	xr_delete(b_ssfx_rain); // SSS Rain
	xr_delete(b_ssfx_water_blur); // SSS Water Blur
	xr_delete(b_ssfx_bloom); // SSS Bloom
	xr_delete(b_ssfx_bloom_lens); // SSS Bloom Lens
	xr_delete(b_ssfx_bloom_downsample); // SSS Bloom Blur
	xr_delete(b_ssfx_bloom_upsample); // SSS Bloom Blur
	xr_delete(b_ssfx_sss_ext); // SSS Phase Ext
	xr_delete(b_ssfx_sss); // SSS Phase
	xr_delete(b_ssfx_ssr); // SSR Phase
	xr_delete(b_ssfx_volumetric_blur); // Volumetric Phase
	xr_delete(b_ssfx_ao); // AO Phase
	xr_delete(b_ssfx_terrain); // SSS24 Terrain Height Build

	// HDR10
	xr_delete(b_hdr10_bloom_downsample);
	xr_delete(b_hdr10_bloom_blur);
	xr_delete(b_hdr10_bloom_upsample);
	
	xr_delete(b_hdr10_lens_flare_downsample);
	xr_delete(b_hdr10_lens_flare_fgen);
	xr_delete(b_hdr10_lens_flare_blur);
	xr_delete(b_hdr10_lens_flare_upsample);

	if (RImplementation.o.dx10_msaa)
	{
		int bound = RImplementation.o.dx10_msaa_samples;

		if (RImplementation.o.dx10_msaa_opt)
			bound = 1;

		for (int i = 0; i < bound; ++i)
		{
			xr_delete(b_combine_msaa[i]);
			xr_delete(b_accum_direct_msaa[i]);
			xr_delete(b_accum_mask_msaa[i]);
			xr_delete(b_accum_direct_volumetric_msaa[i]);
			//xr_delete					(b_accum_direct_volumetric_sun_msaa[i]);
			xr_delete(b_accum_spot_msaa[i]);
			xr_delete(b_accum_volumetric_msaa[i]);
			xr_delete(b_accum_point_msaa[i]);
			xr_delete(b_accum_reflected_msaa[i]);
			xr_delete(b_ssao_msaa[i]);
		}
		xr_delete(b_postprocess_msaa);
		xr_delete(b_bloom_msaa);
	}
	xr_delete(b_accum_mask);
	xr_delete(b_occq);
	xr_delete(b_sunshafts);

	if (rt_smap_cache._get())
	{
		extern void ClearStaticShadowCache();
		ClearStaticShadowCache();
	}
	_RELEASE(smap_cache_clear_vs);
	_RELEASE(smap_cache_copy_ps);
	_RELEASE(smap_cache_copy_cb);
	_RELEASE(smap_cache_clear_depth);
	_RELEASE(smap_cache_clear_raster);
	xr_delete(m_native_world_gi);
	xr_delete(m_native_wind);
	xr_delete(m_native_lighting);
	xr_delete(m_native_gfx);
	xr_delete(m_froxels);
	xr_delete(b_hdao_cs);
	if (RImplementation.o.dx10_msaa)
	{
		xr_delete(b_hdao_msaa_cs);
	}
}

void CRenderTarget::reset_light_marker(bool bResetStencil)
{
	dwLightMarkerID = 5;
	if (bResetStencil)
	{
		u32 Offset;
		float _w = float(Device.m_rt_view.dwWidth ? Device.m_rt_view.dwWidth : Device.dwWidth);
		float _h = float(Device.m_rt_view.dwHeight ? Device.m_rt_view.dwHeight : Device.dwHeight);
		u32 C = color_rgba(255, 255, 255, 255);
		float eps = 0;
		float _dw = 0.5f;
		float _dh = 0.5f;
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(-_dw, _h - _dh, eps, 1.f, C, 0, 0);
		pv++;
		pv->set(-_dw, -_dh, eps, 1.f, C, 0, 0);
		pv++;
		pv->set(_w - _dw, _h - _dh, eps, 1.f, C, 0, 0);
		pv++;
		pv->set(_w - _dw, -_dh, eps, 1.f, C, 0, 0);
		pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Element(s_occq->E[2]);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
}

void CRenderTarget::increment_light_marker()
{
	dwLightMarkerID += 2;

	//if (dwLightMarkerID>10)
	const u32 iMaxMarkerValue = RImplementation.o.dx10_msaa ? 127 : 255;

	if (dwLightMarkerID > iMaxMarkerValue)
		reset_light_marker(true);
}

bool CRenderTarget::need_to_render_sunshafts()
{
	if (! (RImplementation.o.advancedpp && ps_sunshafts_mode))
		return false;

	{
		CEnvDescriptor& E = *g_pGamePersistent->Environment().CurrentEnv;
		float fValue = E.m_fSunShaftsIntensity;
		//	TODO: add multiplication by sun color here
		if (fValue < 0.0001) return false;
	}

	return true;
}

bool CRenderTarget::use_minmax_sm_this_frame()
{
	switch (RImplementation.o.dx10_minmax_sm)
	{
	case CRender::MMSM_ON:
		return true;
	case CRender::MMSM_AUTO:
		return need_to_render_sunshafts();
	case CRender::MMSM_AUTODETECT:
		{
			u32 dwScreenArea =
				HW.m_ChainDesc.Width *
				HW.m_ChainDesc.Height;

			if ((dwScreenArea >= RImplementation.o.dx10_minmax_sm_screenarea_threshold))
				return need_to_render_sunshafts();
			else
				return false;
		}

	default:
		return false;
	}
}
