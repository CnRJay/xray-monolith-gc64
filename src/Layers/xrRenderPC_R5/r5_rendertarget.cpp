#include "stdafx.h"
#include "r5_rendertarget.h"
#include "r5.h"
#include "r5_native_graphics.h"
#include "r5_native_lighting.h"
#include "r5_native_world_gi.h"
#include "r5_volumetric_froxels.h"
#include "r5_native_wind.h"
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
#include "../xrRenderPC_R4/blender_blur.h"
#include "../xrRenderPC_R4/blender_dof.h"
#include "../xrRenderPC_R4/blender_gasmask_drops.h"
#include "../xrRenderPC_R4/blender_gasmask_dudv.h"
#include "../xrRenderPC_R4/blender_lut.h"
#include "../xrRenderPC_R4/blender_nightvision.h"
#include "../xrRenderPC_R4/blender_pp_bloom.h"
#include "../xrRenderPC_R4/blender_ss_sunshafts.h"
#include "../xrRenderPC_R4/blender_ssao.h"
#include "../xrRenderPC_R4/blender_luminance.h"
#include "../xrRenderPC_R4/blender_combine.h"
#include "../xrRenderPC_R4/blender_smaa.h"
#include "../xrRenderPC_R4/blender_hdr10_bloom.h"
#include "../xrRenderPC_R4/blender_hdr10_lens_flare.h"
#include "../xrRenderDX10/DX10 Rain/dx10RainBlender.h"
#include "../xrRenderDX12/dx12_shader.h"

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
		DisplayWidth = std::max(xrDX12::CDx12Device::Instance().GetWidth(), 1u);
		DisplayHeight = std::max(xrDX12::CDx12Device::Instance().GetHeight(), 1u);
		baseRT = HW.secret_pBaseRT;
		baseZB = HW.secret_pBaseZB;
		if (IsScaled())
		{
			rt_scaledDepth.create("$user$scaled_depth", dwWidth, dwHeight, D3DFMT_D24S8);
			if (rt_scaledDepth && rt_scaledDepth->pZRT)
			{
				baseZB = rt_scaledDepth->pZRT;
				Msg("* [UPSCALER DX12] Allocated scaled main depth buffer (%ux%u -> display %ux%u).",
					dwWidth, dwHeight, DisplayWidth, DisplayHeight);
			}
		}
	}
	else
	{
		const D3DFORMAT svpBaseFmt = RImplementation.o.dx11_hdr10 ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8;
		rt_baseRT.create("$user$svp_baseRT", dwWidth, dwHeight, svpBaseFmt);
		rt_baseZB.create("$user$svp_depth", dwWidth, dwHeight, D3DFMT_D24S8);
		baseRT = rt_baseRT ? rt_baseRT->pRT : nullptr;
		baseZB = rt_baseZB ? rt_baseZB->pZRT : nullptr;
		m_svp_dlss_built = (ps_r__svp_dlss != 0);
	}

	auto makeSuffix = [&](const char* baseName, string256& out) -> LPCSTR
	{
		if (isMain)
			xr_strcpy(out, baseName);
		else
			xr_sprintf(out, "%s_svp", baseName);
		return out;
	};

	auto createMappedRT = [&](ref_rt& rt, const char* canonicalName, u32 rw, u32 rh, D3DFORMAT fmt, bool useUAV = false, bool mips = false)
	{
		string256 actualName;
		makeSuffix(canonicalName, actualName);
		rt.create(actualName, rw, rh, fmt, 1, useUAV, mips);
		if (DEV && rt)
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
	createMappedRT(rt_Accumulator,      r2_RT_accum,          dwWidth, dwHeight, D3DFMT_A16B16G16R16F, true);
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
	if (isMain && RImplementation.o.dx11_hdr10)
	{
		const u32 halfW = std::max(dwWidth / 2u, 1u);
		const u32 halfH = std::max(dwHeight / 2u, 1u);
		createMappedRT(rt_HDR10_HalfRes[0], r4_RT_HDR10_halfres0, halfW, halfH, D3DFMT_A16B16G16R16F);
		createMappedRT(rt_HDR10_HalfRes[1], r4_RT_HDR10_halfres1, halfW, halfH, D3DFMT_A16B16G16R16F);
	}
	createMappedRT(rt_LUM_64,  r2_RT_luminance_t64, 64, 64, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_LUM_8,   r2_RT_luminance_t8,  8,  8,  D3DFMT_A16B16G16R16F);
	createMappedRT(rt_LUM_pool[0], "$user$lum_pool_0", 1, 1, D3DFMT_R32F);
	createMappedRT(rt_LUM_pool[1], "$user$lum_pool_1", 1, 1, D3DFMT_R32F);

	// Shadow Maps & Second Viewport
	const u32 smapSize = RImplementation.o.smapsize ? RImplementation.o.smapsize : 2048u;
	if (isMain)
	{
		const u32 dispW = DisplayWidth > 0 ? DisplayWidth : dwWidth;
		const u32 dispH = DisplayHeight > 0 ? DisplayHeight : dwHeight;
		rt_smap_depth.create(r2_RT_smap_depth, smapSize, smapSize, D3DFMT_D24S8);
		rt_smap_depth_mid.create("$user$smap_depth_mid", smapSize, smapSize, D3DFMT_D24S8);
		rt_smap_depth_far.create("$user$smap_depth_far", smapSize, smapSize, D3DFMT_D24S8);
		rt_smap_rain.create("$user$smap_rain", smapSize, smapSize, D3DFMT_D24S8);
		if (smapSize <= 4096)
			rt_smap_cache.create("$user$smap_cache", smapSize * 2, smapSize, D3DFMT_D24S8);
		// 3D PDA UI is copied directly from the swapchain backbuffer, so keep rt_ui_pda at native display resolution and format
		rt_ui_pda.create(r2_RT_ui, dispW, dispH, RImplementation.o.dx11_hdr10 ? D3DFMT_A2R10G10B10 : D3DFMT_A8R8G8B8);
		createMappedRT(rt_tempzb, "$user$temp_zb", dwWidth, dwHeight, D3DFMT_D24S8);
		createMappedRT(rt_secondVP, r2_RT_secondVP, dwWidth, dwHeight, ldrFmt);

		// Display-resolution upscaler & 3DSS targets
		rt_scene_aa.create(r2_RT_scene_aa, dispW, dispH, ldrFmt, 1, true);
		rt_scene_final.create(r2_RT_scene_final, dispW, dispH, ldrFmt);
		rt_upscaled_pos.create(r2_RT_upscaled_pos, dispW, dispH, D3DFMT_A16B16G16R16F);
		if (dispW != dwWidth || dispH != dwHeight)
			rt_upscaled_pos_copy.create(r2_RT_upscaled_pos_copy, dispW, dispH, D3DFMT_A16B16G16R16F);
		rt_upscaled_heat.create(r2_RT_upscaled_heat, dispW, dispH, D3DFMT_A8R8G8B8);
		rt_3dssmask.create(r2_RT_3dssmask, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	}
	else
	{
		createMappedRT(rt_secondVP, r2_RT_secondVP, dwWidth, dwHeight, ldrFmt);
		m_svp_nb_mip_rt.create("$user$svp_nb_mip", dwWidth, dwHeight, ldrFmt, 1, false, true);
		const u32 q4W = std::max((dwWidth + 3u) / 4u, 1u);
		const u32 q4H = std::max((dwHeight + 3u) / 4u, 1u);
		const u32 tileW = std::max((q4W + 3u) / 4u, 1u);
		const u32 tileH = std::max((q4H + 3u) / 4u, 1u);
		createMappedRT(rt_svp_nb_q4, "$user$svp_nb_q4", q4W, q4H, D3DFMT_R16F);
		createMappedRT(rt_svp_nb_tile0, "$user$svp_nb_tile0", tileW, tileH, D3DFMT_R16F);
		createMappedRT(rt_svp_nb_tile1, "$user$svp_nb_tile1", tileW, tileH, D3DFMT_R16F);

		const u32 gunW = (dwWidth + 1u) / 2u;
		const u32 gunH = (dwHeight + 1u) / 2u;
		createMappedRT(rt_tempzb, "$user$temp_zb", dwWidth, dwHeight, D3DFMT_D24S8);
		createMappedRT(rt_svp_gun, "$user$svp_gun", gunW, gunH, ldrFmt, false, true);
		createMappedRT(rt_svp_gun_size, "$user$svp_gun_size", gunW, gunH, D3DFMT_R16F);
		createMappedRT(rt_svp_gun_blur, "$user$svp_gun_blur", gunW, gunH, ldrFmt);
		createMappedRT(rt_svp_gun_tmp, "$user$svp_gun_tmp", dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
		if (RImplementation.TargetMain)
			rt_smap_depth = RImplementation.TargetMain->rt_smap_depth;
	}

	// Post-process & blur pyramid RTs (mapped per-viewport for Main + True PIP SVP)
	createMappedRT(rt_dof,         r2_RT_dof,        dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_pp_bloom,    r2_RT_pp_bloom,   dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_sunshafts_0, r2_RT_sunshafts0, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_sunshafts_1, r2_RT_sunshafts1, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_blur_h_2,    r2_RT_blur_h_2,   std::max(dwWidth / 2, 1u), std::max(dwHeight / 2, 1u), D3DFMT_A8R8G8B8);
	createMappedRT(rt_blur_2,      r2_RT_blur_2,     std::max(dwWidth / 2, 1u), std::max(dwHeight / 2, 1u), D3DFMT_A8R8G8B8);
	createMappedRT(rt_blur_h_4,    r2_RT_blur_h_4,   std::max(dwWidth / 4, 1u), std::max(dwHeight / 4, 1u), D3DFMT_A8R8G8B8);
	createMappedRT(rt_blur_4,      r2_RT_blur_4,     std::max(dwWidth / 4, 1u), std::max(dwHeight / 4, 1u), D3DFMT_A8R8G8B8);
	createMappedRT(rt_blur_h_8,    r2_RT_blur_h_8,   std::max(dwWidth / 8, 1u), std::max(dwHeight / 8, 1u), D3DFMT_A8R8G8B8);
	createMappedRT(rt_blur_8,      r2_RT_blur_8,     std::max(dwWidth / 8, 1u), std::max(dwHeight / 8, 1u), D3DFMT_A8R8G8B8);

	// Per-viewport SSS 24 / Screen Space Shaders RTs (mapped cleanly for Main + True PIP SVP)
	createMappedRT(rt_ssfx_taa,            r2_RT_ssfx_taa,            dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_ssfx_prev_frame,     r2_RT_ssfx_prev_frame,     dwWidth, dwHeight, ldrFmt);
	createMappedRT(rt_ssfx,                r2_RT_ssfx,                dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_temp,           r2_RT_ssfx_temp,           dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_temp2,          r2_RT_ssfx_temp2,          dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_temp3,          r2_RT_ssfx_temp3,          dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_accum,          r2_RT_ssfx_accum,          dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	createMappedRT(rt_ssfx_ssr,            r2_RT_ssfx_ssr,            dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_water,          r2_RT_ssfx_water,          dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_ao,             r2_RT_ssfx_ao,             dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_il,             r2_RT_ssfx_il,             dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_sss,            r2_RT_ssfx_sss,            dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_sss_ext,        r2_RT_ssfx_sss_ext,        dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_sss_ext2,       r2_RT_ssfx_sss_ext2,       dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_sss_tmp,        r2_RT_ssfx_sss_tmp,        dwWidth, dwHeight, D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_volumetric,     r2_RT_ssfx_volumetric,     std::max(dwWidth / 8, 1u), std::max(dwHeight / 8, 1u), D3DFMT_A16B16G16R16F);
	createMappedRT(rt_ssfx_volumetric_tmp, r2_RT_ssfx_volumetric_tmp, std::max(dwWidth / 8, 1u), std::max(dwHeight / 8, 1u), D3DFMT_A16B16G16R16F);
	createMappedRT(rt_ssfx_rain,           r2_RT_ssfx_rain,           std::max(dwWidth / 8, 1u), std::max(dwHeight / 8, 1u), D3DFMT_A8R8G8B8);
	createMappedRT(rt_ssfx_prevPos,        r2_RT_ssfx_prevPos,        dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	if (RImplementation.o.ssfx_special_pos)
		createMappedRT(rt_ssfx_pos_special, r2_RT_ssfx_pos_special, dwWidth, dwHeight, D3DFMT_A16B16G16R16F);

	if (RImplementation.o.ssfx_bloom)
	{
		createMappedRT(rt_ssfx_bloom1,         r2_RT_ssfx_bloom1,         std::max(dwWidth / 2,  1u), std::max(dwHeight / 2,  1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_emissive, r2_RT_ssfx_bloom_emissive, dwWidth,                    dwHeight,                    D3DFMT_A8R8G8B8);
		createMappedRT(rt_ssfx_bloom_lens,     r2_RT_ssfx_bloom_lens,     std::max(dwWidth / 4,  1u), std::max(dwHeight / 4,  1u), D3DFMT_A8R8G8B8);
		createMappedRT(rt_ssfx_bloom_tmp2,     r2_RT_ssfx_bloom_tmp2,     std::max(dwWidth / 2,  1u), std::max(dwHeight / 2,  1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp4,     r2_RT_ssfx_bloom_tmp4,     std::max(dwWidth / 4,  1u), std::max(dwHeight / 4,  1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp8,     r2_RT_ssfx_bloom_tmp8,     std::max(dwWidth / 8,  1u), std::max(dwHeight / 8,  1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp16,    r2_RT_ssfx_bloom_tmp16,    std::max(dwWidth / 16, 1u), std::max(dwHeight / 16, 1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp32,    r2_RT_ssfx_bloom_tmp32,    std::max(dwWidth / 32, 1u), std::max(dwHeight / 32, 1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp64,    r2_RT_ssfx_bloom_tmp64,    std::max(dwWidth / 64, 1u), std::max(dwHeight / 64, 1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp32_2,  r2_RT_ssfx_bloom_tmp32_2,  std::max(dwWidth / 32, 1u), std::max(dwHeight / 32, 1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp16_2,  r2_RT_ssfx_bloom_tmp16_2,  std::max(dwWidth / 16, 1u), std::max(dwHeight / 16, 1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp8_2,   r2_RT_ssfx_bloom_tmp8_2,   std::max(dwWidth / 8,  1u), std::max(dwHeight / 8,  1u), D3DFMT_A16B16G16R16F);
		createMappedRT(rt_ssfx_bloom_tmp4_2,   r2_RT_ssfx_bloom_tmp4_2,   std::max(dwWidth / 4,  1u), std::max(dwHeight / 4,  1u), D3DFMT_A16B16G16R16F);
	}
	else
	{
		createMappedRT(rt_ssfx_bloom1, r2_RT_ssfx_bloom1, BLOOM_size_X, BLOOM_size_Y, D3DFMT_A8R8G8B8);
	}

	// Neutral mod-compat & main-only RTs
	if (isMain)
	{
		rt_fakescope.create(r2_RT_scopert, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		const bool legacySsaoActive = (!RImplementation.o.ssfx_ao && ps_r_ssao > 0);
		if (legacySsaoActive)
		{
			const D3DFORMAT ssaoFmt = RImplementation.o.ssao_blur_on ? D3DFMT_G16R16F : D3DFMT_R16F;
			const bool ssaoUav = (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra);
			rt_ssao_temp.create(r2_RT_ssao_temp, dwWidth, dwHeight, ssaoFmt, 1, ssaoUav);
		}
		else
		{
			rt_ssao_temp.create(r2_RT_ssao_temp, 4, 4, D3DFMT_R16F);
		}

		if (legacySsaoActive && RImplementation.o.ssao_opt_data)
		{
			const u32 hdW = RImplementation.o.ssao_half_data ? std::max(dwWidth / 2u, 1u) : dwWidth;
			const u32 hdH = RImplementation.o.ssao_half_data ? std::max(dwHeight / 2u, 1u) : dwHeight;
			const D3DFORMAT hdFmt = (HW.Caps.id_vendor == 0x10DE) ? D3DFMT_R32F : D3DFMT_R16F;
			rt_half_depth.create(r2_RT_half_depth, hdW, hdH, hdFmt);
		}
		else
		{
			rt_half_depth.create(r2_RT_half_depth, 4, 4, D3DFMT_R32F);
		}

		// Shared world-space animated/baked SSS24 textures (Main only; SVP samples same stock $user$ names)
		const bool wavesBuild = (RImplementation.o.ssfx_water_waves_build != 0);
		rt_ssfx_water_waves.create(r2_RT_ssfx_water_waves, wavesBuild ? 256u : 512u, wavesBuild ? 256u : 512u, D3DFMT_A8R8G8B8, 1, false, wavesBuild);
		rt_ssfx_water_waves_tmp.create(r2_RT_ssfx_water_waves_tmp, 256u, 256u, D3DFMT_A8R8G8B8, 1, false, false);
		rt_ssfx_rain_ripples.create(r2_RT_ssfx_rain_ripples, 512u, 512u, D3DFMT_G16R16F, 1, false, true);
		rt_ssfx_rain_ripples_prev.create(r2_RT_ssfx_rain_ripples_prev, 512u, 512u, D3DFMT_G16R16F, 1, false, false);
		if (RImplementation.o.ssfx_terrain && RImplementation.o.ssfx_terrain_build)
			rt_ssfx_terrain_height.create(r2_RT_ssfx_terrain_h, 2048u, 2048u, D3DFMT_A8R8G8B8, 1, false, true);

		// Anti-Aliasing RTs: SMAA scratch
		rt_smaa_edgetex.create(r2_RT_smaa_edgetex, dwWidth, dwHeight, D3DFMT_A8R8G8B8);
		rt_smaa_blendtex.create(r2_RT_smaa_blendtex, dwWidth, dwHeight, D3DFMT_A8R8G8B8);

		// 3D UI Icon Atlas RTs
		if (ps_r4_atlas)
		{
			const u32 atlasW = std::max<u32>(ps_r4_atlas_width, 64u);
			const u32 atlasH = std::max<u32>(ps_r4_atlas_height, 64u);
			rt_ui_3d_icons.create(r2_RT_ui_3d_icons, atlasW, atlasH, D3DFMT_A8R8G8B8);
			rt_ui_3d_icons_raw.create(r2_RT_ui_3d_icons_raw, atlasW, atlasH, D3DFMT_A8R8G8B8);
			rt_ui_3d_icons_depth.create(r2_RT_ui_3d_icons_depth, atlasW, atlasH, D3DFMT_D24S8);
		}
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
	b_sunshafts       = xr_new<CBlender_sunshafts>();
	b_ssao            = xr_new<CBlender_SSAO_noMSAA>();
	b_blur            = xr_new<CBlender_blur>();
	b_pp_bloom        = xr_new<CBlender_pp_bloom>();
	b_dof             = xr_new<CBlender_dof>();
	b_gasmask_drops   = xr_new<CBlender_gasmask_drops>();
	b_gasmask_dudv    = xr_new<CBlender_gasmask_dudv>();
	b_nightvision     = xr_new<CBlender_nightvision>();
	b_fakescope       = xr_new<CBlender_fakescope>();
	b_heatvision      = xr_new<CBlender_heatvision>();
	b_lut             = xr_new<CBlender_lut>();
	b_smaa            = xr_new<CBlender_smaa>();
	if (isMain && RImplementation.o.dx11_hdr10)
	{
		b_hdr10_bloom_downsample      = xr_new<CBlender_hdr10_bloom_downsample>();
		b_hdr10_bloom_blur            = xr_new<CBlender_hdr10_bloom_blur>();
		b_hdr10_bloom_upsample        = xr_new<CBlender_hdr10_bloom_upsample>();
		b_hdr10_lens_flare_downsample = xr_new<CBlender_hdr10_lens_flare_downsample>();
		b_hdr10_lens_flare_fgen       = xr_new<CBlender_hdr10_lens_flare_fgen>();
		b_hdr10_lens_flare_blur       = xr_new<CBlender_hdr10_lens_flare_blur>();
		b_hdr10_lens_flare_upsample   = xr_new<CBlender_hdr10_lens_flare_upsample>();
	}

	// SSS 24 blenders
	b_ssfx_fog_scattering   = xr_new<CBlender_ssfx_fog_scattering>();
	b_ssfx_motion_blur      = xr_new<CBlender_ssfx_motion_blur>();
	b_ssfx_taa              = xr_new<CBlender_ssfx_taa>();
	b_ssfx_rain             = xr_new<CBlender_ssfx_rain>();
	b_ssfx_water_blur       = xr_new<CBlender_ssfx_water_blur>();
	b_ssfx_bloom            = xr_new<CBlender_ssfx_bloom_build>();
	b_ssfx_bloom_lens       = xr_new<CBlender_ssfx_bloom_lens>();
	b_ssfx_bloom_downsample = xr_new<CBlender_ssfx_bloom_downsample>();
	b_ssfx_bloom_upsample   = xr_new<CBlender_ssfx_bloom_upsample>();
	b_ssfx_sss_ext          = xr_new<CBlender_ssfx_sss_ext>();
	b_ssfx_sss              = xr_new<CBlender_ssfx_sss>();
	b_ssfx_ssr              = xr_new<CBlender_ssfx_ssr>();
	b_ssfx_volumetric_blur  = xr_new<CBlender_ssfx_volumetric_blur>();
	b_ssfx_ao               = xr_new<CBlender_ssfx_ao>();
	b_ssfx_terrain          = xr_new<CBlender_ssfx_terrain>();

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
	g_postprocess.create(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX3, RCache.Vertex.Buffer(), RCache.QuadIB);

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
	s_sunshafts.create(b_sunshafts, "r2\\sunshafts");
	if (isMain && !RImplementation.o.ssfx_ao && b_ssao &&
		(RImplementation.o.ssao_opt_data || RImplementation.o.ssao_blur_on || ps_r_ssao > 0))
	{
		s_ssao.create(b_ssao, "r2\\ssao");
	}
	s_blur.create(b_blur, "r2\\blur");
	s_pp_bloom.create(b_pp_bloom, "r2\\pp_bloom");
	s_dof.create(b_dof, "r2\\dof");
	s_gasmask_drops.create(b_gasmask_drops, "r2\\gasmask_drops");
	s_gasmask_dudv.create(b_gasmask_dudv, "r2\\gasmask_dudv");
	s_nightvision.create(b_nightvision, "r2\\nightvision");
	s_fakescope.create(b_fakescope, "r2\\fakescope");
	s_heatvision.create(b_heatvision, "r2\\heatvision");
	s_lut.create(b_lut, "r2\\lut");
	if (isMain && b_smaa)
		s_smaa.create(b_smaa, "r3\\smaa");
	if (isMain && RImplementation.o.dx11_hdr10 && b_hdr10_bloom_downsample)
	{
		s_hdr10_bloom_downsample.create(b_hdr10_bloom_downsample, "hdr10_bloom_downsample");
		s_hdr10_bloom_blur.create(b_hdr10_bloom_blur, "hdr10_bloom_blur");
		s_hdr10_bloom_upsample.create(b_hdr10_bloom_upsample, "hdr10_bloom_upsample");
		s_hdr10_lens_flare_downsample.create(b_hdr10_lens_flare_downsample, "hdr10_lens_flare_downsample");
		s_hdr10_lens_flare_fgen.create(b_hdr10_lens_flare_fgen, "hdr10_lens_flare_fgen");
		s_hdr10_lens_flare_blur.create(b_hdr10_lens_flare_blur, "hdr10_lens_flare_blur");
		s_hdr10_lens_flare_upsample.create(b_hdr10_lens_flare_upsample, "hdr10_lens_flare_upsample");
	}
	s_menu.create("distort");
	s_postprocess.create("postprocess");

	// Deferred rain & volumetric shaders
	{
		CBlender_rain rainBlender;
		s_rain.create(&rainBlender, "null");
	}
	if (RImplementation.o.advancedpp)
	{
		s_accum_direct_volumetric.create("accum_volumetric_sun_nomsaa");
		s_accum_volume.create("accum_volumetric", "lights\\lights_spot01");
		s_combine_volumetric.create("combine_volumetric");
	}

	// SSS 24 / Screen Space Shaders (only compile installed modules)
	if (RImplementation.o.ssfx_special_pos)
		s_ssfx_special_pos.create("ssfx_special_pos");
	if (RImplementation.o.ssfx_fog)
		s_ssfx_fog_scattering.create(b_ssfx_fog_scattering, "ssfx_fog_scattering");
	if (RImplementation.o.ssfx_motionblur)
		s_ssfx_motion_blur.create(b_ssfx_motion_blur, "ssfx_motion_blur");
	if (RImplementation.o.ssfx_taa)
		s_ssfx_taa.create(b_ssfx_taa, "ssfx_taa");
	if (RImplementation.o.ssfx_rain || RImplementation.o.ssfx_rain_ripples)
		s_ssfx_rain.create(b_ssfx_rain, "ssfx_rain");
	if (RImplementation.o.ssfx_bloom)
	{
		s_ssfx_bloom.create(b_ssfx_bloom, "ssfx_bloom");
		s_ssfx_bloom_lens.create(b_ssfx_bloom_lens, "ssfx_bloom_flares");
		s_ssfx_bloom_downsample.create(b_ssfx_bloom_downsample, "ssfx_bloom_downsample");
		s_ssfx_bloom_upsample.create(b_ssfx_bloom_upsample, "ssfx_bloom_upsample");
	}
	if (RImplementation.o.ssfx_sss)
	{
		s_ssfx_sss_ext.create(b_ssfx_sss_ext, "ssfx_sss_ext");
		s_ssfx_sss.create(b_ssfx_sss, "ssfx_sss");
	}
	if (RImplementation.o.ssfx_ssr)
		s_ssfx_ssr.create(b_ssfx_ssr, "ssfx_ssr");
	if (RImplementation.o.ssfx_volumetric)
		s_ssfx_volumetric_blur.create(b_ssfx_volumetric_blur, "ssfx_volumetric_blur");
	if (RImplementation.o.ssfx_water)
	{
		s_ssfx_water_ssr.create("ssfx_water_ssr");
		s_ssfx_water.create("ssfx_water");
		s_ssfx_water_blur.create(b_ssfx_water_blur, "ssfx_water_blur");
	}
	if (RImplementation.o.ssfx_ice)
		s_ssfx_ice.create("ssfx_ice");
	if (RImplementation.o.ssfx_ao || RImplementation.o.ssfx_il)
		s_ssfx_ao.create(b_ssfx_ao, "ssfx_ao");

	// Recreate SSS24 terrain height build shader when TargetMain is rebuilt mid-level
	// (e.g. DLSS/FSR dynamic render scale resize or vid_restart/device reset) so $user$ssfx_terrain_h
	// is re-baked instead of staying cleared to zeros.
	if (isMain && RImplementation.b_loaded && RImplementation.o.ssfx_terrain && RImplementation.o.ssfx_terrain_build &&
		RImplementation.MapTextures[0][0] && b_ssfx_terrain)
	{
		s_ssfx_terrain.create(b_ssfx_terrain, "ssfx_terrain_build");
		RImplementation.UpdateSSFXTerrain_Textures = true;
	}

	if (isMain)
	{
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

	// Instantiate Native DX12 Compute Graphics stack (lazy GPU shader/resource init on first active frame)
	m_native_gfx = xr_new<CNativeGraphics>();
	m_native_lighting = xr_new<CNativeLighting>();
	if (isMain)
	{
		m_native_world_gi = xr_new<CNativeWorldGI>();
		m_froxels = xr_new<CVolumetricFroxels>();
		m_native_wind = xr_new<CNativeWindField>();
	}
}

CRenderTarget::~CRenderTarget()
{
	if (rt_smap_cache._get())
		RImplementation.smap_cache_invalidate();

	xr_delete(m_fsrHudLessTex);
	xr_delete(m_native_wind);
	xr_delete(m_froxels);
	xr_delete(m_native_world_gi);
	xr_delete(m_native_lighting);
	xr_delete(m_native_gfx);

	accum_point_geom_destroy();
	accum_omnip_geom_destroy();
	accum_spot_geom_destroy();
	accum_volumetric_geom_destroy();

	xr_delete(b_ssfx_terrain);
	xr_delete(b_ssfx_ao);
	xr_delete(b_ssfx_volumetric_blur);
	xr_delete(b_ssfx_ssr);
	xr_delete(b_ssfx_sss);
	xr_delete(b_ssfx_sss_ext);
	xr_delete(b_ssfx_bloom_upsample);
	xr_delete(b_ssfx_bloom_downsample);
	xr_delete(b_ssfx_bloom_lens);
	xr_delete(b_ssfx_bloom);
	xr_delete(b_ssfx_water_blur);
	xr_delete(b_ssfx_rain);
	xr_delete(b_ssfx_taa);
	xr_delete(b_ssfx_motion_blur);
	xr_delete(b_ssfx_fog_scattering);
	xr_delete(b_hdr10_lens_flare_upsample);
	xr_delete(b_hdr10_lens_flare_blur);
	xr_delete(b_hdr10_lens_flare_fgen);
	xr_delete(b_hdr10_lens_flare_downsample);
	xr_delete(b_hdr10_bloom_upsample);
	xr_delete(b_hdr10_bloom_blur);
	xr_delete(b_hdr10_bloom_downsample);
	xr_delete(b_smaa);
	xr_delete(b_lut);
	xr_delete(b_heatvision);
	xr_delete(b_fakescope);
	xr_delete(b_nightvision);
	xr_delete(b_gasmask_dudv);
	xr_delete(b_gasmask_drops);
	xr_delete(b_dof);
	xr_delete(b_pp_bloom);
	xr_delete(b_blur);
	xr_delete(b_ssao);
	xr_delete(b_sunshafts);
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

void CRenderTarget::SetActive(bool force)
{
	if (isMain)
	{
		baseRT = HW.secret_pBaseRT;
		baseZB = (rt_scaledDepth && rt_scaledDepth->pZRT) ? rt_scaledDepth->pZRT : HW.secret_pBaseZB;
	}
	HW.pBaseRT = baseRT;
	HW.pBaseZB = baseZB;

	auto syncGenericOverrides = [this]()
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
			if (rt_Color && rt_Color->pTexture)
				RCache.override_Texture(rtNameSceneFinal, rt_Color->pTexture);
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
		if (dwWidth != Width || dwHeight != Height)
		{
			auto& RV = Device.m_rt_view;
			dwWidth = Width;
			dwHeight = Height;
			RV.dwWidth = Width;
			RV.dwHeight = Height;
			RV.fASPECT = float(Height) / float(std::max(Width, 1u));
			RV.fWidth_2 = float(Width >> 1);
			RV.fHeight_2 = float(Height >> 1);
			if (!CRenderThread::IsOnRenderThread())
			{
				Device.dwWidth = Width;
				Device.dwHeight = Height;
				Device.fASPECT = RV.fASPECT;
				Device.fWidth_2 = RV.fWidth_2;
				Device.fHeight_2 = RV.fHeight_2;
			}
			set_viewport_size(HW.pContext, float(Width), float(Height));
			RCache.set_RT(baseRT, 0);
			RCache.set_RT(nullptr, 1);
			RCache.set_RT(nullptr, 2);
			RCache.set_RT(nullptr, 3);
			RCache.set_ZB(baseZB);
		}
		for (auto& kv : RenderTargetRemaps)
		{
			if (kv.first && kv.second && kv.second->pSurface)
				kv.first->surface_set(kv.second->pSurface);
		}
		syncGenericOverrides();
		RCache.MarkRTDirty();
		return;
	}

	auto& RV = Device.m_rt_view;
	const auto m = RV.matrices[isMain ? 0 : 1];
	if (g_pGamePersistent)
	{
		Device.m_rt_env.hud_params.w = !isMain ? 1.f : 0.f;
		if (!CRenderThread::IsOnRenderThread() && g_pGamePersistent->m_pGShaderConstants)
			g_pGamePersistent->m_pGShaderConstants->hud_params.w = !isMain ? 1.f : 0.f;
		Device.m_SecondViewport.m_render_pass_is_svp = !isMain;
		RImplementation.SetMatrices(m.mView, m.mProject, m.mProjectHud);
	}
	RImplementation.Target = this;
	RImplementation.ViewBase.CreateFromMatrix(RV.mFullTransform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);

	dwWidth = Width;
	dwHeight = Height;
	RV.dwWidth = Width;
	RV.dwHeight = Height;
	RV.fASPECT = float(Height) / float(std::max(Width, 1u));
	RV.fWidth_2 = float(Width >> 1);
	RV.fHeight_2 = float(Height >> 1);
	if (!CRenderThread::IsOnRenderThread())
	{
		Device.dwWidth = Width;
		Device.dwHeight = Height;
		Device.fASPECT = RV.fASPECT;
		Device.fWidth_2 = RV.fWidth_2;
		Device.fHeight_2 = RV.fHeight_2;
	}

	RCache.clear_TextureOverrides();
	for (auto& kv : RenderTargetRemaps)
	{
		if (kv.first && kv.second && kv.second->pSurface)
			kv.first->surface_set(kv.second->pSurface);
	}
	syncGenericOverrides();
	RCache.Invalidate(false);
	RCache.MarkRTDirty();
}

ID3D12Resource* CRenderTarget::GetHardwareDepthResource() const
{
	if (rt_scaledDepth && rt_scaledDepth->pSurface && rt_scaledDepth->pSurface->renderTarget)
		return rt_scaledDepth->pSurface->renderTarget->GetResource();
	if (isMain)
		return xrDX12::CDx12Device::Instance().GetMainDepthResource();
	if (rt_baseZB && rt_baseZB->pSurface && rt_baseZB->pSurface->renderTarget)
		return rt_baseZB->pSurface->renderTarget->GetResource();
	return nullptr;
}

void CRenderTarget::SwitchToDisplayResolution()
{
	const u32 dw = DisplayWidth > 0 ? DisplayWidth : std::max(xrDX12::CDx12Device::Instance().GetWidth(), 1u);
	const u32 dh = DisplayHeight > 0 ? DisplayHeight : std::max(xrDX12::CDx12Device::Instance().GetHeight(), 1u);

	baseRT = HW.secret_pBaseRT;
	baseZB = HW.secret_pBaseZB;
	HW.pBaseRT = baseRT;
	HW.pBaseZB = baseZB;
	dwWidth = dw;
	dwHeight = dh;

	auto& RV = Device.m_rt_view;
	RV.dwWidth = dw;
	RV.dwHeight = dh;
	RV.fASPECT = float(dh) / float(std::max(dw, 1u));
	RV.fWidth_2 = float(dw >> 1);
	RV.fHeight_2 = float(dh >> 1);
	if (!CRenderThread::IsOnRenderThread())
	{
		Device.dwWidth = dw;
		Device.dwHeight = dh;
		Device.fASPECT = RV.fASPECT;
		Device.fWidth_2 = RV.fWidth_2;
		Device.fHeight_2 = RV.fHeight_2;
	}

	set_viewport_size(HW.pContext, float(dw), float(dh));
	RCache.set_RT(baseRT, 0);
	RCache.set_RT(nullptr, 1);
	RCache.set_RT(nullptr, 2);
	RCache.set_RT(nullptr, 3);
	RCache.set_ZB(baseZB);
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
	if (bResetStencil && s_occq && s_occq->E[2] && g_combine)
	{
		u32 Offset = 0;
		const float _w = float(dwWidth ? dwWidth : Device.dwWidth);
		const float _h = float(dwHeight ? dwHeight : Device.dwHeight);
		const u32 C = color_rgba(255, 255, 255, 255);
		const float _dw = 0.5f;
		const float _dh = 0.5f;
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(-_dw, _h - _dh, 0.0f, 1.0f, C, 0.0f, 0.0f); ++pv;
		pv->set(-_dw, -_dh,     0.0f, 1.0f, C, 0.0f, 0.0f); ++pv;
		pv->set(_w - _dw, _h - _dh, 0.0f, 1.0f, C, 0.0f, 0.0f); ++pv;
		pv->set(_w - _dw, -_dh,     0.0f, 1.0f, C, 0.0f, 0.0f); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Element(s_occq->E[2]);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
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
void CRenderTarget::SnapshotPostprocess()
{
	m_pp_render = m_pp_staged;
	color_map_manager.SetTextures(m_pp_render.cm_tex0, m_pp_render.cm_tex1);
}

bool CRenderTarget::EnsureDxrLightsRt()
{
	if (rt_dxr_lights && rt_dxr_lights->pSurface && rt_dxr_lights->pSurface->renderTarget)
		return true;
	string256 name;
	xr_sprintf(name, isMain ? "$user$dxr_lights" : "$user$dxr_lights_svp");
	rt_dxr_lights.create(name, dwWidth, dwHeight, D3DFMT_A16B16G16R16F);
	return rt_dxr_lights && rt_dxr_lights->pSurface && rt_dxr_lights->pSurface->renderTarget;
}

xrDX12::CDx12NativeTexture2D* CRenderTarget::EnsureFsrHudLessTex(u32 dispW, u32 dispH, DXGI_FORMAT fmt)
{
	if (dispW == 0 || dispH == 0 || fmt == DXGI_FORMAT_UNKNOWN)
		return nullptr;
	if (m_fsrHudLessTex && m_fsrHudLessTex->IsValid() &&
		m_fsrHudLessTex->GetWidth() == dispW && m_fsrHudLessTex->GetHeight() == dispH &&
		m_fsrHudLessTex->GetFormat() == fmt)
	{
		return m_fsrHudLessTex;
	}
	if (!m_fsrHudLessTex)
		m_fsrHudLessTex = xr_new<xrDX12::CDx12NativeTexture2D>();
	if (!m_fsrHudLessTex->Create("FSR_FG_HUDLessSnapshot", dispW, dispH, fmt, 1, false, false, false))
	{
		xr_delete(m_fsrHudLessTex);
		return nullptr;
	}
	return m_fsrHudLessTex;
}

void CRenderTarget::u_calc_tc_noise(Fvector2& p0, Fvector2& p1)
{
	CTexture* T = RCache.get_ActiveTexture(2);
	const u32 texW = (T && T->get_Width() > 0) ? T->get_Width() : 256u;
	const u32 texH = (T && T->get_Height() > 0) ? T->get_Height() : 256u;
	const u32 tw = std::max<u32>(iCeil(float(texW) * m_pp_render.noise_scale + EPS_S), 1u);
	const u32 th = std::max<u32>(iCeil(float(texH) * m_pp_render.noise_scale + EPS_S), 1u);

	im_noise_time -= Device.m_rt_view.fTimeDelta;
	if (im_noise_time < 0.0f)
	{
		im_noise_shift_w = ::Random.randI(tw);
		im_noise_shift_h = ::Random.randI(th);
		const float fps_time = 1.0f / std::max(m_pp_render.noise_fps, EPS_S);
		while (im_noise_time < 0.0f) im_noise_time += fps_time;
	}

	const float start_u = (float(im_noise_shift_w) + 0.5f) / float(tw);
	const float start_v = (float(im_noise_shift_h) + 0.5f) / float(th);
	const u32 cnt_w = Device.m_rt_view.dwWidth / tw;
	const u32 cnt_h = Device.m_rt_view.dwHeight / th;
	p0.set(start_u, start_v);
	p1.set(start_u + float(cnt_w) + 1.0f, start_v + float(cnt_h) + 1.0f);
}

void CRenderTarget::u_calc_tc_duality_ss(Fvector2& r0, Fvector2& r1, Fvector2& l0, Fvector2& l1)
{
	const float tw = float(std::max(dwWidth, 1u));
	const float th = float(std::max(dwHeight, 1u));
	float blur = m_pp_render.blur;
	if (dwHeight != Device.m_rt_view.dwHeight) blur = 1.0f;
	Fvector2 shift, p0, p1;
	shift.set(0.5f / tw, 0.5f / th);
	shift.mul(blur);
	p0.set(0.5f / tw, 0.5f / th).add(shift);
	p1.set((tw + 0.5f) / tw, (th + 0.5f) / th).add(shift);

	const float shift_u = m_pp_render.duality_h * 0.5f;
	const float shift_v = m_pp_render.duality_v * 0.5f;
	r0.set(p0.x, p0.y);
	r1.set(p1.x - shift_u, p1.y - shift_v);
	l0.set(p0.x + shift_u, p0.y + shift_v);
	l1.set(p1.x, p1.y);
}

BOOL CRenderTarget::u_need_PP()
{
	const bool _blur = (m_pp_render.blur > 0.001f);
	const bool _gray = (m_pp_render.gray > 0.001f);
	const bool _noise = (m_pp_render.noise > 0.001f);
	const bool _dual = (m_pp_render.duality_h > 0.001f) || (m_pp_render.duality_v > 0.001f);
	const int _rb = _abs(int(color_get_R(m_pp_render.color_base)) - 0x7f);
	const int _gb = _abs(int(color_get_G(m_pp_render.color_base)) - 0x7f);
	const int _bb = _abs(int(color_get_B(m_pp_render.color_base)) - 0x7f);
	const bool _cbase = (_rb > 2 || _gb > 2 || _bb > 2);
	const int _ra = _abs(int(m_pp_render.color_add.x * 255.0f));
	const int _ga = _abs(int(m_pp_render.color_add.y * 255.0f));
	const int _ba = _abs(int(m_pp_render.color_add.z * 255.0f));
	const bool _cadd = (_ra > 2 || _ga > 2 || _ba > 2);
	return _blur || _gray || _noise || _dual || _cbase || _cadd || u_need_CM();
}

bool CRenderTarget::u_need_CM() { return m_pp_render.cm_influence > 0.001f; }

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
		copy_rt(rt_scene_aa, dest_rt);
		return;
	}
	copy_rt(rt_Generic_0, dest_rt);
}

void CRenderTarget::phase_pp()
{
	PIX_EVENT(phase_pp);
	if (!s_postprocess)
		return;

	u_setrt(Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, baseRT, nullptr, nullptr, baseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	const bool bCMap = u_need_CM();
	auto& elem = s_postprocess->E[bCMap ? 4 : 0];
	if (!elem)
		return;
	RCache.set_Element(elem);

	const int gblend = clampr(iFloor((1.0f - m_pp_render.gray) * 255.0f), 0, 255);
	const int nblend = clampr(iFloor((1.0f - m_pp_render.noise) * 255.0f), 0, 255);
	const u32 p_color = subst_alpha(m_pp_render.color_base, nblend);
	const u32 p_gray = subst_alpha(m_pp_render.color_gray, gblend);

	struct TL_2c3uv
	{
		Fvector4 p;
		u32 color0;
		u32 color1;
		Fvector2 uv[3];
		IC void set(float x, float y, u32 c0, u32 c1, float u0, float v0, float u1, float v1, float u2, float v2)
		{
			p.set(x, y, EPS_S, 1.f);
			color0 = c0;
			color1 = c1;
			uv[0].set(u0, v0);
			uv[1].set(u1, v1);
			uv[2].set(u2, v2);
		}
	};

	Fvector2 n0, n1, r0, r1, l0, l1;
	u_calc_tc_duality_ss(r0, r1, l0, l1);
	u_calc_tc_noise(n0, n1);

	u32 Offset = 0;
	const float _w = float(Device.m_rt_view.dwWidth);
	const float _h = float(Device.m_rt_view.dwHeight);
	const float du = ps_r1_pps_u;
	const float dv = ps_r1_pps_v;

	TL_2c3uv* pv = static_cast<TL_2c3uv*>(RCache.Vertex.Lock(4, g_postprocess.stride(), Offset));
	pv->set(du + 0,  dv + _h, p_color, p_gray, r0.x, r1.y, l0.x, l1.y, n0.x, n1.y); ++pv;
	pv->set(du + 0,  dv + 0,  p_color, p_gray, r0.x, r0.y, l0.x, l0.y, n0.x, n0.y); ++pv;
	pv->set(du + _w, dv + _h, p_color, p_gray, r1.x, r1.y, l1.x, l1.y, n1.x, n1.y); ++pv;
	pv->set(du + _w, dv + 0,  p_color, p_gray, r1.x, r0.y, l1.x, l0.y, n1.x, n0.y); ++pv;
	RCache.Vertex.Unlock(4, g_postprocess.stride());

	static shared_str s_brightness = "c_brightness";
	static shared_str s_colormap = "c_colormap";
	RCache.set_c(s_brightness, m_pp_render.color_add.x, m_pp_render.color_add.y, m_pp_render.color_add.z, 0.0f);
	RCache.set_c(s_colormap, m_pp_render.cm_influence, m_pp_render.cm_interpolate, 0.0f, 0.0f);
	RCache.set_Geometry(g_postprocess);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}

void CRenderTarget::phase_ui_3d_icons_postprocess()
{
	if (!rt_ui_3d_icons || !s_ui_3d_icons_postprocess || !s_ui_3d_icons_postprocess->E[0])
		return;

	const float w = float(Device.m_rt_view.dwWidth ? Device.m_rt_view.dwWidth : Device.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight ? Device.m_rt_view.dwHeight : Device.dwHeight);
	const u32 color = color_rgba(255, 255, 255, 255);
	u32 offset = 0;

	u_setrt(rt_ui_3d_icons, nullptr, nullptr, nullptr);
	set_viewport_size(HW.pContext, float(rt_ui_3d_icons->dwWidth), float(rt_ui_3d_icons->dwHeight));
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* vertices = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, offset));
	vertices->set(0.f, h,   EPS_S, 1.f, color, 0.f, 1.f); ++vertices;
	vertices->set(0.f, 0.f, EPS_S, 1.f, color, 0.f, 0.f); ++vertices;
	vertices->set(w,   h,   EPS_S, 1.f, color, 1.f, 1.f); ++vertices;
	vertices->set(w,   0.f, EPS_S, 1.f, color, 1.f, 0.f);
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ui_3d_icons_postprocess->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, offset, 0, 4, 0, 2);
}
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
		dev.EnsureMainDepthWrite();
		dev.FlushBarriers(cmd);
		cmd->ClearDepthStencilView(dev.GetMainDepthDsv(), flags, depth, stencil, 0, nullptr);
	}
	else if (dsv->ownerRT)
	{
		dsv->ownerRT->ClearDepthStencil(cmd, flags, depth, stencil);
	}
}

void CRenderTarget::copy_rt(const ref_rt& dst, const ref_rt& src)
{
	PIX_EVENT(copy_rt);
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
	{
		dstRt->CopyFrom(cmd, *srcRt);
		// CopyFrom transitions srcRt/dstRt to CopySrc/CopyDst; force RCache to rebind/transition if either was cached as active RT
		RCache.MarkRTDirty();
	}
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
	clear_rt_neutral(rt_baseRT, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_secondVP, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(m_svp_nb_mip_rt, 0.0f, 0.0f, 0.0f, 0.0f);
	if (rt_baseZB && rt_baseZB->pZRT)
		clear_dsv(rt_baseZB->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	if (rt_tempzb && rt_tempzb->pZRT)
		clear_dsv(rt_tempzb->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	clear_rt_neutral(rt_scene_aa, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_scene_final, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_upscaled_pos, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_upscaled_pos_copy, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_upscaled_heat, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_3dssmask, 0.0f, 0.0f, 0.0f, 0.0f);

	// Initialize shadow depth + stencil planes so DX12 NOT_ZEROED heaps are always valid
	if (rt_smap_depth && rt_smap_depth->pZRT)
		clear_dsv(rt_smap_depth->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	if (rt_smap_depth_mid && rt_smap_depth_mid->pZRT)
		clear_dsv(rt_smap_depth_mid->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	if (rt_smap_depth_far && rt_smap_depth_far->pZRT)
		clear_dsv(rt_smap_depth_far->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
	if (rt_smap_cache && rt_smap_cache->pZRT)
		clear_dsv(rt_smap_cache->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	// Mod/SSFX compatibility RTs initialized to neutral values (AO/SSS=1, Bloom/IL/SSR/Blur/Water=0)
	clear_rt_neutral(rt_ssao_temp, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_half_depth, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_dof, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_fakescope, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_sunshafts_0, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_sunshafts_1, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_pp_bloom, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_h_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_h_4, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_4, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_h_8, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_blur_8, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx, 0.0f, 0.0f, 0.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_temp, 0.0f, 0.0f, 0.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_temp2, 0.0f, 0.0f, 0.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_temp3, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_ao, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_il, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_ssr, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_water, 0.0f, 0.0f, 0.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_water_waves, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_water_waves_tmp, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_rain, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_rain_ripples, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_rain_ripples_prev, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_terrain_height, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_volumetric, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_volumetric_tmp, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_accum, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_prevPos, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_pos_special, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_taa, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_prev_frame, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_sss, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_sss_ext, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_sss_ext2, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_sss_tmp, 1.0f, 1.0f, 1.0f, 1.0f);
	clear_rt_neutral(rt_ssfx_bloom1, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_emissive, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_lens, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp4, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp8, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp16, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp32, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp64, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp32_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp16_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp8_2, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_bloom_tmp4_2, 0.0f, 0.0f, 0.0f, 0.0f);
}

void CRenderTarget::InvalidateNativeHistory()
{
	if (m_native_gfx) m_native_gfx->InvalidateHistory();
	if (m_native_world_gi) m_native_world_gi->ResetHistory();
	if (m_froxels) m_froxels->InvalidateHistory();
	m_taa_seed_history = true;
}

bool CRenderTarget::need_to_render_sunshafts() { return false; }
