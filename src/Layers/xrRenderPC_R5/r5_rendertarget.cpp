#include "stdafx.h"
#include "r5_rendertarget.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRender/dxRenderDeviceRender.h"

#include "../xrRenderPC_R4/blender_light_occq.h"
#include "../xrRenderPC_R4/blender_light_mask.h"
#include "../xrRenderPC_R4/blender_light_direct.h"
#include "../xrRenderPC_R4/blender_light_point.h"
#include "../xrRenderPC_R4/blender_light_spot.h"
#include "../xrRenderPC_R4/blender_light_reflected.h"
#include "../xrRenderPC_R4/blender_bloom_build.h"
#include "../xrRenderPC_R4/blender_luminance.h"
#include "../xrRenderPC_R4/blender_combine.h"
#include "../xrRenderPC_R4/blender_smaa.h"
#include "../xrRenderDX12/dx12_shader.h"

u32 svp_render_extent()
{
	const u32 raw = Device.svp_height();
	return std::max(64u, (raw + 7u) & ~7u);
}

CRenderTarget::CRenderTarget(u32 w, u32 h, bool mainTarget)
	: dwWidth(std::max(w, 1u))
	, dwHeight(std::max(h, 1u))
	, Width(std::max(w, 1u))
	, Height(std::max(h, 1u))
	, DisplayWidth(std::max(w, 1u))
	, DisplayHeight(std::max(h, 1u))
	, isMain(mainTarget)
{
	if (isMain)
	{
		baseRT = HW.secret_pBaseRT;
		baseZB = HW.secret_pBaseZB;
	}
	else
	{
		rt_baseRT.create(r2_RT_secondVP, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_baseZB.create("$user$svp_depth", dwWidth, dwHeight, D3DFMT_D24S8);
		baseRT = rt_baseRT ? rt_baseRT->pRT : nullptr;
		baseZB = rt_baseZB ? rt_baseZB->pZRT : nullptr;
	}

	auto makeSuffix = [&](const char* baseName, string256& out) -> LPCSTR
	{
		if (isMain)
			xr_strcpy(out, baseName);
		else
			xr_sprintf(out, "%s_svp", baseName);
		return out;
	};

	auto createMappedRT = [&](ref_rt& rt, const char* canonicalName, u32 rw, u32 rh, D3DFORMAT fmt, bool useUAV = false)
	{
		string256 actualName;
		makeSuffix(canonicalName, actualName);
		rt.create(actualName, rw, rh, fmt, 1, useUAV);
		if (!isMain && DEV && rt)
		{
			ref_texture canonicalTex;
			canonicalTex.create(canonicalName);
			RenderTargetRemaps.push_back(std::make_pair(canonicalTex, rt));
		}
	};

	// Core deferred G-Buffer & Lighting RTs (formats matched 1:1 with R4)
	const D3DFORMAT ldrFmt = RImplementation.o.dx11_hdr10 ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8;
	createMappedRT(rt_Position,         r2_RT_P,              dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_Color,            r2_RT_albedo,         dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_Accumulator,      r2_RT_accum,          dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_Generic_0,        r2_RT_generic0,       dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_Generic_1,        r2_RT_generic1,       dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_Generic,          r2_RT_generic,        dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_Generic_2,        r2_RT_generic2,       dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_Generic_temp,     "$user$generic_temp", dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_Heat,             "$user$heat",         dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_motion_vectors, r2_RT_ssfx_motion_vectors, dwWidth, dwHeight, D3DFMT_A16B16G16R16F);

	// Bloom & Luminance RTs (match R4 256x256 BLOOM_size so phase_bloom & phase_luminance downsamples align)
	createMappedRT(rt_Bloom_1, r2_RT_bloom1, BLOOM_size_X, BLOOM_size_Y, D3DFMT_A8R8G8B8);
	createMappedRT(rt_Bloom_2, r2_RT_bloom2, BLOOM_size_X, BLOOM_size_Y, D3DFMT_A8R8G8B8);
	createMappedRT(rt_LUM_64,  r2_RT_luminance_t64, 64, 64, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_LUM_8,   r2_RT_luminance_t8,  8,  8,  D3DFMT_A16B16G16R16F);
	createMappedRT(rt_LUM_pool[0], "$user$lum_pool_0", 1, 1, D3DFMT_R32F);
	createMappedRT(rt_LUM_pool[1], "$user$lum_pool_1", 1, 1, D3DFMT_R32F);

	// Shadow Maps
	const u32 smapSize = RImplementation.o.smapsize ? RImplementation.o.smapsize : 2048u;
	if (isMain)
	{
		rt_smap_depth.create(r2_RT_smap_depth, smapSize, smapSize, D3DFMT_D24S8);
		rt_smap_depth_far.create("$user$smap_depth_far", smapSize, smapSize, D3DFMT_D24S8);
		rt_smap_depth_vista.create("$user$smap_depth_vista", smapSize, smapSize, D3DFMT_D24S8);
		rt_ui_pda.create(r2_RT_ui, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_secondVP.create(r2_RT_secondVP, svp_render_extent(), svp_render_extent(), D3DFMT_A8R8G8B8);
	}
	else if (RImplementation.TargetMain)
	{
		rt_smap_depth = RImplementation.TargetMain->rt_smap_depth;
	}

	// Neutral mod-compat RTs (prevent stale/white reads by combine & community shaders)
	if (isMain)
	{
		rt_ssao_temp.create(r2_RT_ssao_temp, 4, 4, D3DFMT_R16F);
		rt_half_depth.create(r2_RT_half_depth, 4, 4, D3DFMT_R32F);
		rt_pp_bloom.create(r2_RT_pp_bloom, 4, 4, D3DFMT_A8R8G8B8);
		rt_blur_2.create(r2_RT_blur_2, dwWidth, dwHeight, ldrFmt);
		rt_blur_4.create(r2_RT_blur_4, 4, 4, D3DFMT_A8R8G8B8);
		rt_blur_8.create(r2_RT_blur_8, 4, 4, D3DFMT_A8R8G8B8);
		rt_ssfx.create("$user$ssfx", dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_ssfx_temp.create("$user$ssfx_temp", dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_ssfx_temp2.create("$user$ssfx_temp2", dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_ssfx_temp3.create("$user$ssfx_temp3", dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_ssfx_ao.create("$user$ssfx_ao", std::max(dwWidth / 2, 1u), std::max(dwHeight / 2, 1u), D3DFMT_A8R8G8B8);
		rt_ssfx_il.create("$user$ssfx_il", std::max(dwWidth / 2, 1u), std::max(dwHeight / 2, 1u), D3DFMT_A8R8G8B8);
		rt_ssfx_ssr.create("$user$ssfx_ssr", std::max(dwWidth / 2, 1u), std::max(dwHeight / 2, 1u), D3DFMT_A8R8G8B8);
		rt_ssfx_water.create("$user$ssfx_water", dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_ssfx_sss.create(r2_RT_ssfx_sss, 4, 4, D3DFMT_A8R8G8B8);
		rt_ssfx_sss_tmp.create(r2_RT_ssfx_sss_tmp, 4, 4, D3DFMT_A8R8G8B8);
		rt_ssfx_bloom1.create(r2_RT_ssfx_bloom1, BLOOM_size_X, BLOOM_size_Y, D3DFMT_A8R8G8B8);

		// Anti-Aliasing RTs: SMAA scratch + Native DX12 TAA ping-pong history (UAV+SRV)
		rt_smaa_edgetex.create(r2_RT_smaa_edgetex, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_smaa_blendtex.create(r2_RT_smaa_blendtex, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_taa_history[0].create("$user$dx12_taa_hist0", dwWidth, dwHeight, D3DFMT_A16B16G16R16F, 1, true);
		rt_taa_history[1].create("$user$dx12_taa_hist1", dwWidth, dwHeight, D3DFMT_A16B16G16R16F, 1, true);
	}

	// Standard blenders
	b_occq            = xr_new<CBlender_light_occq>();
	b_accum_mask      = xr_new<CBlender_accum_direct_mask>();
	b_accum_direct    = xr_new<CBlender_accum_direct>();
	b_accum_point     = xr_new<CBlender_accum_point>();
	b_accum_spot      = xr_new<CBlender_accum_spot>();
	b_accum_reflected = xr_new<CBlender_accum_reflected>();
	b_bloom           = xr_new<CBlender_bloom_build>();
	b_luminance       = xr_new<CBlender_luminance>();
	b_combine         = xr_new<CBlender_combine>();
	b_smaa            = xr_new<CBlender_smaa>();

	// Procedural material 3D LUT + jitter noise textures (must exist before shader creation)
	if (isMain)
		build_textures();

	if (DEV)
	{
		t_LUM_src.create(r2_RT_luminance_src);
		t_LUM_dest.create(r2_RT_luminance_cur);
		t_envmap_0.create(r2_T_envs0);
		t_envmap_1.create(r2_T_envs1);
		t_reticle.create("$user$reticle");
	}

	// Standard vertices/geometries matching R4/HLSL SM 5.0 input layouts
	static D3DVERTEXELEMENT9 dwDeclCombineVP[] =
	{
		{ 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		D3DDECL_END()
	};
	g_combine.create(FVF::F_TL, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_combine_VP.create(dwDeclCombineVP, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_combine_2UV.create(FVF::F_TL2uv, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_combine_cuboid.create(dwDeclCombineVP, RCache.Vertex.Buffer(), RCache.Index.Buffer());

	const u32 fvf_bloom_build = D3DFVF_XYZRHW | D3DFVF_TEX4 |
		D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE2(1) | D3DFVF_TEXCOORDSIZE2(2) | D3DFVF_TEXCOORDSIZE2(3);
	const u32 fvf_bloom_filter = D3DFVF_XYZRHW | D3DFVF_TEX8 |
		D3DFVF_TEXCOORDSIZE4(0) | D3DFVF_TEXCOORDSIZE4(1) | D3DFVF_TEXCOORDSIZE4(2) | D3DFVF_TEXCOORDSIZE4(3) |
		D3DFVF_TEXCOORDSIZE4(4) | D3DFVF_TEXCOORDSIZE4(5) | D3DFVF_TEXCOORDSIZE4(6) | D3DFVF_TEXCOORDSIZE4(7);
	const u32 fvf_aa_AA = D3DFVF_XYZRHW | D3DFVF_TEX7 |
		D3DFVF_TEXCOORDSIZE2(0) | D3DFVF_TEXCOORDSIZE2(1) | D3DFVF_TEXCOORDSIZE2(2) |
		D3DFVF_TEXCOORDSIZE2(3) | D3DFVF_TEXCOORDSIZE2(4) | D3DFVF_TEXCOORDSIZE4(5) | D3DFVF_TEXCOORDSIZE4(6);
	const u32 fvf_KD = D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE2(0);

	g_bloom_build.create(fvf_bloom_build, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_bloom_filter.create(fvf_bloom_filter, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_aa_blur.create(fvf_bloom_build, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_aa_AA.create(fvf_aa_AA, RCache.Vertex.Buffer(), RCache.QuadIB);
	g_KD.create(fvf_KD, RCache.Vertex.Buffer(), RCache.QuadIB);

	// Light volume meshes
	accum_point_geom_create();
	accum_omnip_geom_create();
	accum_spot_geom_create();
	accum_volumetric_geom_create();

	// Core deferred shaders (compiled via FXC SM 5.0 DXBC + disk cached)
	s_occq.create(b_occq, "r2\\occq");
	s_accum_mask.create(b_accum_mask, "r2\\accum_mask");
	s_accum_direct.create(b_accum_direct, "r2\\accum_direct");
	s_accum_point.create(b_accum_point, "r2\\accum_point");
	s_accum_spot.create(b_accum_spot, "r2\\accum_spot");
	s_accum_reflected.create(b_accum_reflected, "r2\\accum_reflected");
	s_bloom.create(b_bloom, "r2\\bloom");
	s_luminance.create(b_luminance, "r2\\luminance");
	s_combine.create(b_combine, "r2\\combine");
	if (isMain && b_smaa)
		s_smaa.create(b_smaa, "r3\\smaa");
	s_postprocess.create("postprocess");
}

CRenderTarget::~CRenderTarget()
{
	accum_point_geom_destroy();
	accum_omnip_geom_destroy();
	accum_spot_geom_destroy();
	accum_volumetric_geom_destroy();

	xr_delete(b_smaa);
	xr_delete(b_combine);
	xr_delete(b_luminance);
	xr_delete(b_bloom);
	xr_delete(b_accum_reflected);
	xr_delete(b_accum_spot);
	xr_delete(b_accum_point);
	xr_delete(b_accum_direct);
	xr_delete(b_accum_mask);
	xr_delete(b_occq);
}

void CRenderTarget::SetActive()
{
	RImplementation.Target = this;
	HW.pBaseRT = baseRT;
	HW.pBaseZB = baseZB;

	RCache.clear_TextureOverrides();
	for (auto& kv : RenderTargetRemaps)
	{
		if (kv.first && kv.second && kv.second->pTexture)
			RCache.override_Texture(kv.first->cName, kv.second->pTexture);
	}
	RCache.MarkRTDirty();
}

void CRenderTarget::SwitchToDisplayResolution()
{
	Width = DisplayWidth;
	Height = DisplayHeight;
	dwWidth = DisplayWidth;
	dwHeight = DisplayHeight;
	RCache.set_RT(HW.secret_pBaseRT);
	RCache.set_ZB(HW.secret_pBaseZB);
	set_viewport_size(HW.pContext, float(DisplayWidth), float(DisplayHeight));
}

void CRenderTarget::SwitchToRenderResolution()
{
	SetActive();
}

void CRenderTarget::u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, const ref_rt& _4, ID3DDepthStencilView* zb)
{
	if (_1)
	{
		dwWidth = _1->dwWidth;
		dwHeight = _1->dwHeight;
	}
	else if (zb && zb->ownerRT)
	{
		dwWidth = zb->ownerRT->GetWidth();
		dwHeight = zb->ownerRT->GetHeight();
	}
	else
	{
		dwWidth = Width;
		dwHeight = Height;
	}

	RCache.set_RT(_1 ? _1->pRT : nullptr, 0);
	RCache.set_RT(_2 ? _2->pRT : nullptr, 1);
	RCache.set_RT(_3 ? _3->pRT : nullptr, 2);
	RCache.set_RT(_4 ? _4->pRT : nullptr, 3);
	RCache.set_ZB(zb);
	set_viewport_size(HW.pContext, float(dwWidth), float(dwHeight));
}

void CRenderTarget::u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, ID3DDepthStencilView* zb)
{
	u_setrt(_1, _2, _3, ref_rt(nullptr), zb);
}

void CRenderTarget::u_setrt(const ref_rt& _1, const ref_rt& _2, ID3DDepthStencilView* zb)
{
	u_setrt(_1, _2, ref_rt(nullptr), zb);
}

void CRenderTarget::u_setrt(u32 W, u32 H, ID3DRenderTargetView* _1, ID3DRenderTargetView* _2, ID3DRenderTargetView* _3, ID3DDepthStencilView* zb)
{
	dwWidth = W;
	dwHeight = H;
	RCache.set_RT(_1, 0);
	RCache.set_RT(_2, 1);
	RCache.set_RT(_3, 2);
	RCache.set_RT(nullptr, 3);
	RCache.set_ZB(zb);
	set_viewport_size(HW.pContext, float(W), float(H));
}

void CRenderTarget::set_viewport_size(ID3DDeviceContext* /*dev*/, float w, float h)
{
	xrDX12::CDx12Backend::Instance().SetViewport(0.0f, 0.0f, w, h, 0.0f, 1.0f);
	xrDX12::CDx12Backend::Instance().SetScissor(0, 0, static_cast<int>(w), static_cast<int>(h));
}

void CRenderTarget::clear_rt_neutral(const ref_rt& rt, float r, float g, float b, float a)
{
	if (!rt || !rt->pSurface || !rt->pSurface->renderTarget)
		return;
	if (!xrDX12::CDx12Device::Instance().IsFrameActive())
		return;
	const float rgba[4] = { r, g, b, a };
	rt->pSurface->renderTarget->ClearColor(xrDX12::CDx12Device::Instance().GetCommandList(), rgba);
}

void CRenderTarget::increment_light_marker()
{
	dwLightMarkerID += 2;
	const u32 iMaxMarkerValue = 255;
	if (dwLightMarkerID > iMaxMarkerValue)
		reset_light_marker(true);
}

void CRenderTarget::reset_light_marker(bool bResetStencil)
{
	dwLightMarkerID = 5;
	if (bResetStencil)
		u_stencil_optimize(SO_Light);
}

void CRenderTarget::u_stencil_optimize(eStencilOptimizeMode /*eSOM*/) {}
void CRenderTarget::u_compute_texgen_screen(Fmatrix& dest)
{
	Fmatrix mTexelAdjust = {
		0.5f, 0.0f, 0.0f, 0.0f,
		0.0f, -0.5f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.5f, 0.5f, 0.0f, 1.0f
	};
	dest.mul(mTexelAdjust, RCache.xforms.m_wvp);
}
void CRenderTarget::u_compute_texgen_jitter(Fmatrix& dest)
{
	Fmatrix scale;
	scale.scale(float(dwWidth) / float(TEX_jitter), float(dwHeight) / float(TEX_jitter), 1.0f);
	dest.mul(scale, RCache.xforms.m_wvp);
}
void CRenderTarget::u_calc_tc_noise(Fvector2& p0, Fvector2& p1)
{
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);
}
void CRenderTarget::u_calc_tc_duality_ss(Fvector2& r0, Fvector2& r1, Fvector2& l0, Fvector2& l1)
{
	r0.set(0.0f, 0.0f); r1.set(1.0f, 1.0f);
	l0.set(0.0f, 0.0f); l1.set(1.0f, 1.0f);
}
BOOL CRenderTarget::u_need_PP() { return FALSE; }
bool CRenderTarget::u_need_CM() { return param_color_map_influence > 0.001f; }
void CRenderTarget::clear_dsv(ID3DDepthStencilView* dsv, D3D12_CLEAR_FLAGS flags, float depth, u8 stencil)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dsv || !dev.IsFrameActive())
		return;
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd)
		return;
	if (dsv->isSwapchainDepth)
	{
		cmd->ClearDepthStencilView(dev.GetMainDepthDsv(), flags, depth, stencil, 0, nullptr);
	}
	else if (dsv->ownerRT)
	{
		dsv->ownerRT->ClearDepthStencil(cmd, flags, depth, stencil);
	}
}

void CRenderTarget::copy_rt(const ref_rt& dst, const ref_rt& src)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive() || !dst || !src || !dst->pSurface || !src->pSurface)
		return;
	auto* dstRt = dst->pSurface->renderTarget;
	auto* srcRt = src->pSurface->renderTarget;
	if (!dstRt || !srcRt || dstRt == srcRt)
		return;
	if (dstRt->GetWidth() != srcRt->GetWidth() ||
		dstRt->GetHeight() != srcRt->GetHeight() ||
		dstRt->GetFormat() != srcRt->GetFormat())
		return;
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (cmd)
		dstRt->CopyFrom(cmd, *srcRt);
}

void CRenderTarget::ensure_neutral_rts_cleared()
{
	if (m_neutralRTsCleared || !xrDX12::CDx12Device::Instance().IsFrameActive())
		return;
	m_neutralRTsCleared = true;

	// Luminance exposure pool starts at natural daylight exposure (1.5) until phase_luminance adapts
	clear_rt_neutral(rt_LUM_64, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_LUM_8, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_LUM_pool[0], 1.5f, 1.5f, 1.5f, 1.5f);
	clear_rt_neutral(rt_LUM_pool[1], 1.5f, 1.5f, 1.5f, 1.5f);
	clear_rt_neutral(rt_Bloom_1, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Bloom_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Generic, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Generic_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Generic_temp, 0.0f, 0.0f, 0.0f, 0.0f);

	// Initialize shadow depth + stencil planes so DX12 NOT_ZEROED heaps are always valid
	if (rt_smap_depth && rt_smap_depth->pZRT)
		clear_dsv(rt_smap_depth->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	if (rt_smap_depth_far && rt_smap_depth_far->pZRT)
		clear_dsv(rt_smap_depth_far->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	if (rt_smap_depth_vista && rt_smap_depth_vista->pZRT)
		clear_dsv(rt_smap_depth_vista->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	// Mod/SSFX compatibility RTs initialized to neutral values (AO/SSS=1, Bloom/IL/SSR/Blur/Water=0)
	clear_rt_neutral(rt_ssao_temp, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_half_depth, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_pp_bloom, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_4, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_8, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx, 0.0f, 0.0f, 0.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_temp, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_temp2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_temp3, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_ao, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_il, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_ssr, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_water, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_sss, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_sss_tmp, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_bloom1, 0.0f, 0.0f, 0.0f, 0.0f);
}

bool CRenderTarget::need_to_render_sunshafts() { return false; }
