#include "stdafx.h"
#include "r5.h"
#include "r5_ui_render.h"
#include "r5_native_wind.h"
#include "r5_gpu_grass_cull.h"
#include "r5_texture_streamer.h"
#include "r5_meshlet_culler.h"
#include "r5_upscaler.h"
#include "r5_dxr.h"
#include "../xrRenderPC_R4/r4_shader_cache.h"
#include "../xrRenderPC_R4/svp_stats.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_rt.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderDX10/3DFluid/dx103DFluidManager.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/dxEnvironmentRender.h"
#include "../xrRender/dxWallMarkArray.h"
#include "../xrRender/dxUIShader.h"
#include "../xrRender/dxDebugRender.h"
#include "../xrRender/SkeletonCustom.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"

#include "../xrRender/Blender_BmmD.h"
#include "../xrRender/Blender_detail_still.h"
#include "../xrRender/Blender_Editor_Selection.h"
#include "../xrRender/Blender_Editor_Wire.h"
#include "../xrRender/Blender_Lm(EbB).h"
#include "../xrRender/Blender_Model_EbB.h"
#include "../xrRender/Blender_Particle.h"
#include "../xrRender/Blender_Screen_SET.h"
#include "../xrRender/Blender_tree.h"

#include "../xrRenderPC_R4/blender_deffer_flat.h"
#include "../xrRenderPC_R4/blender_deffer_aref.h"
#include "../xrRenderPC_R4/blender_deffer_model.h"

CRender RImplementation;

// Helper used by shared xrRender/ code
BOOL R_b_is_sun_static() { return RImplementation.o.sunstatic != 0; }

extern float r_dtex_range;

namespace
{
	class cl_parallax_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			const float h = ps_r2_df_parallax_h;
			RCache.set_c(C, h, -h / 2.0f, 1.0f / r_dtex_range, 1.0f / r_dtex_range);
		}
	} binder_parallax_r5;

	class cl_LOD_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			RCache.LOD.set_LOD(C);
		}
	} binder_LOD_r5;

	class cl_pos_decompress_params_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			const bool on_rt = CRenderThread::IsOnRenderThread();
			const Fmatrix& projection = on_rt ? Device.m_rt_view.mProject : Device.mProject;
			const float w = float(on_rt ? Device.m_rt_view.dwWidth : Device.dwWidth);
			const float h = float(on_rt ? Device.m_rt_view.dwHeight : Device.dwHeight);
			const bool svp_projection = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;
			if (svp_projection && _valid(projection._11) && _valid(projection._22) &&
				_abs(projection._11) > EPS && _abs(projection._22) > EPS)
			{
				const float inv_x = 1.0f / projection._11;
				const float inv_y = 1.0f / projection._22;
				RCache.set_c(C,
					(1.0f + projection._31) * inv_x,
					(projection._32 - 1.0f) * inv_y,
					2.0f * inv_x / w,
					-2.0f * inv_y / h);
				return;
			}

			const float fov = on_rt ? Device.m_rt_view.fFOV : Device.fFOV;
			const float aspect = on_rt ? Device.m_rt_view.fASPECT : Device.fASPECT;
			const float VertTan = -1.0f * tanf(deg2rad(fov / 2.0f));
			const float HorzTan = -VertTan / aspect;
			RCache.set_c(C, HorzTan, VertTan, (2.0f * HorzTan) / w, (2.0f * VertTan) / h);
		}
	} binder_pos_decompress_params_r5;

	class cl_pos_decompress_params2_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			const bool on_rt = CRenderThread::IsOnRenderThread();
			const float w = float(on_rt ? Device.m_rt_view.dwWidth : Device.dwWidth);
			const float h = float(on_rt ? Device.m_rt_view.dwHeight : Device.dwHeight);
			RCache.set_c(C, w, h, 1.0f / w, 1.0f / h);
		}
	} binder_pos_decompress_params2_r5;

	class cl_water_intensity_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			float fValue = 0.0f;
			if (Device.m_rt_env.valid)
				fValue = Device.m_rt_env.water_intensity;
			else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
				fValue = g_pGamePersistent->Environment().CurrentEnv->m_fWaterIntensity;
			RCache.set_c(C, fValue, fValue, fValue, 0.0f);
		}
	} binder_water_intensity_r5;

	class cl_sun_shafts_intensity_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			float fValue = 0.0f;
			if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
				fValue = g_pGamePersistent->Environment().CurrentEnv->m_fSunShaftsIntensity;
			RCache.set_c(C, fValue, fValue, fValue, 0.0f);
		}
	} binder_sun_shafts_intensity_r5;

	class cl_alpha_ref_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			StateManager.BindAlphaRef(C);
		}
	} binder_alpha_ref_r5;

	class cl_meatchunks_stuff_r5 : public R_constant_setup
	{
		void setup(R_constant* C) override
		{
			float f1 = 1.0f, f2 = 1.0f, f3 = 0.0f;
			if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
			{
				const CEnvDescriptor& E = *g_pGamePersistent->Environment().CurrentEnv;
				f1 = E.m_fHemiVibrance;
				f2 = E.m_fHemiContrast;
				f3 = E.m_fWetSurfaces;
			}
			RCache.set_c(C, f1, f2, f3, 0.0f);
		}
	} binder_meatchunks_stuff_r5;
}

CRender::CRender()
{
	ZeroMemory(&o, sizeof(o));
	ZeroMemory(&stats, sizeof(stats));
	c_sbase = "s_base";
	c_lmaterial = "L_material";
	phase = PHASE_NORMAL;
}

CRender::~CRender()
{
	destroy();
}

bool CRender::is_sun()
{
	if (!g_pGamePersistent) return false;
	CEnvDescriptor& desc = *g_pGamePersistent->Environment().CurrentEnv;
	return (desc.sun_color.x > EPS || desc.sun_color.y > EPS || desc.sun_color.z > EPS);
}

void CRender::create()
{
	CTimer createTimer;
	createTimer.Start();
	Device.seqFrame.Add(this, REG_PRIORITY_HIGH + 0x12345678);

	// Must assign shared_str names here (after Core._initialize() creates g_pStringContainer);
	// assignments in CRender::CRender() run during static init when g_pStringContainer == nullptr!
	c_sbase = "s_base";
	c_lmaterial = "L_material";

	ZeroMemory(&o, sizeof(o));
	o.smapsize = 2048;
	if (strstr(Core.Params, "-smap1536")) o.smapsize = 1536;
	if (strstr(Core.Params, "-smap2048")) o.smapsize = 2048;
	if (strstr(Core.Params, "-smap2560")) o.smapsize = 2560;
	if (strstr(Core.Params, "-smap3072")) o.smapsize = 3072;
	if (strstr(Core.Params, "-smap4096")) o.smapsize = 4096;
	if (strstr(Core.Params, "-smap8192")) o.smapsize = 8192;

	o.volsize = 2;
	o.mrt = 1;
	o.mrtmixdepth = 1;
	o.fp16_filter = 1;
	o.fp16_blend = 1;
	o.HW_smap = 1;
	o.HW_smap_PCF = 1;
	o.HW_smap_FETCH4 = 0;
	o.HW_smap_FORMAT = D3DFMT_D24S8;
	o.advancedpp = 1;
	o.volumetricfog = ps_r2_ls_flags.test(R3FLAG_VOLUMETRIC_SMOKE) ? 1 : 0;
	o.distortion = 1;
	o.distortion_enabled = 1;
	o.sjitter = Core.ParamsData.test(ECoreParams::sjitter);
	o.sunstatic = 0;
	o.noshadows = (strstr(Core.Params, "-noshadows") != nullptr) ? 1 : 0;
	o.Tshadows = 0;
	o.dx10_msaa = 0;
	o.dx10_msaa_samples = 1;
	o.dx10_msaa_alphatest = MSAA_ATEST_NONE;
	o.dx10_sm4_1 = 1;
	o.dx11_enable_tessellation = 0;
	o.ssao_blur_on    = (ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_BLUR) && (ps_r_ssao != 0)) ? 1 : 0;
	o.ssao_opt_data   = (ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_OPT_DATA) && (ps_r_ssao != 0)) ? 1 : 0;
	o.ssao_half_data  = (ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_HALF_DATA) && o.ssao_opt_data && (ps_r_ssao != 0)) ? 1 : 0;
	o.ssao_hdao       = (ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_HDAO) && (ps_r_ssao != 0)) ? 1 : 0;
	o.ssao_hbao       = (!o.ssao_hdao && ps_r2_ls_flags_ext.test(R2FLAGEXT_SSAO_HBAO) && (ps_r_ssao != 0)) ? 1 : 0;
	o.hbao_vectorized = 0;
	if (o.ssao_hbao)
	{
		if (HW.Caps.id_vendor == 0x1002)
			o.hbao_vectorized = 1;
		o.ssao_opt_data = 1;
	}
	if (o.ssao_hdao)
		o.ssao_opt_data = 0;
	o.dx11_hdr10 = xrDX12::CDx12Device::Instance().IsHdr10Active() ? 1 : 0;

	// Detect optional shader-pack feature files in $game_shaders$ (100% parity with R4)
	Engine.External.SetSkinningMode();
	auto shaderExists = [](LPCSTR rel) -> u32
	{
		string_path fn, path;
		strconcat(sizeof(path), path, ::Render->getShaderPath(), rel);
		return FS.exist(fn, "$game_shaders$", path) ? 1u : 0u;
	};
	o.ssfx_core          = shaderExists("screenspace_common.h");
	o.ssfx_rain          = shaderExists("effects_rain_splash.ps");
	o.ssfx_blood         = shaderExists("effects_wallmark_blood.ps");
	o.ssfx_branches      = shaderExists("deffer_tree_branch_aref_bump-hq.ps");
	o.ssfx_hud_raindrops = shaderExists("deffer_base_hud_bump.ps");
	o.ssfx_ssr           = shaderExists("ssfx_ssr.ps");
	o.ssfx_terrain       = shaderExists("deffer_terrain_high_flat_d.ps");
	o.ssfx_volumetric    = shaderExists("ssfx_volumetric_blur.ps");
	o.ssfx_water         = shaderExists("ssfx_water.ps");
	o.ssfx_ice           = shaderExists("ssfx_ice.ps");
	o.ssfx_ao            = shaderExists("ssfx_ao.ps");
	o.ssfx_il            = shaderExists("ssfx_il.ps");
	o.ssfx_sss           = shaderExists("ssfx_sss.ps");
	o.ssfx_bloom             = shaderExists("ssfx_bloom.ps");
	o.ssfx_taa               = shaderExists("ssfx_taa.ps");
	o.ssfx_fog               = shaderExists("ssfx_fog_scattering.ps");
	o.ssfx_motionblur        = shaderExists("ssfx_motion_blur.ps");
	o.ssfx_mv_header         = shaderExists("screenspace_mvectors.h");
	bool iostructs_has_vel_curr = false;
	bool iostructs_has_sss_extra = false;
	{
		string_path ioPath;
		strconcat(sizeof(ioPath), ioPath, ::Render->getShaderPath(), "common_iostructs.h");
		if (IReader* ioR = FS.r_open("$game_shaders$", ioPath))
		{
			const char* src = static_cast<const char*>(ioR->pointer());
			const u32 len = ioR->length();
			xr_string stripped;
			stripped.reserve(len);
			bool in_line = false;
			bool in_block = false;
			for (u32 i = 0; i < len; ++i)
			{
				const char c = src[i];
				if (in_line)
				{
					if (c == '\n') { in_line = false; stripped += c; }
					continue;
				}
				if (in_block)
				{
					if (c == '*' && i + 1 < len && src[i + 1] == '/') { in_block = false; ++i; }
					continue;
				}
				if (c == '/' && i + 1 < len && src[i + 1] == '/') { in_line = true; ++i; continue; }
				if (c == '/' && i + 1 < len && src[i + 1] == '*') { in_block = true; ++i; continue; }
				stripped += c;
			}
			FS.r_close(ioR);
			iostructs_has_vel_curr = (stripped.find("vel_curr") != xr_string::npos);
			iostructs_has_sss_extra = (stripped.find("sss_extra") != xr_string::npos);
		}
	}
	o.ssfx_motionvectors     = (o.ssfx_mv_header && iostructs_has_vel_curr) ? 1u : 0u;
	o.ssfx_sss_extra         = iostructs_has_sss_extra ? 1u : 0u;
	o.ssfx_glass             = shaderExists("ssfx_glass.ps");
	o.ssfx_special_pos       = shaderExists("ssfx_special_pos.ps");
	o.ssfx_terrain_build     = shaderExists("ssfx_terrain_build.ps");
	o.ssfx_rain_ripples      = (shaderExists("ssfx_rain_ripples.ps") && shaderExists("ssfx_rain_ripples_build.ps")) ? 1u : 0u;
	o.ssfx_water_waves_build = shaderExists("ssfx_water_waves_build.ps");

	Msg("- Supports SSS UPDATE 24 (DX12 R5)");
	Msg("- SSS CORE INSTALLED %i", o.ssfx_core);
	Msg("- SSS RAIN SHADER INSTALLED %i (RIPPLES %i)", o.ssfx_rain, o.ssfx_rain_ripples);
	Msg("- SSS TERRAIN SHADER INSTALLED %i (HEIGHT BUILD %i)", o.ssfx_terrain, o.ssfx_terrain_build);
	Msg("- SSS WATER SHADER INSTALLED %i (WAVES BUILD %i)", o.ssfx_water, o.ssfx_water_waves_build);
	Msg("- SSS ICE SHADER INSTALLED %i", o.ssfx_ice);
	Msg("- SSS AO SHADER INSTALLED %i (SPECIAL POS %i)", o.ssfx_ao, o.ssfx_special_pos);
	Msg("- SSS IL=%i SSR=%i SSS=%i BLOOM=%i FOG=%i VOL=%i MBLUR=%i TAA=%i",
		o.ssfx_il, o.ssfx_ssr, o.ssfx_sss, o.ssfx_bloom, o.ssfx_fog, o.ssfx_volumetric, o.ssfx_motionblur, o.ssfx_taa);

	CDX11ShaderCache::Instance().Initialize();
	CDX11ShaderCache::Instance().PrewarmNativeShaders();

	o.forcegloss = FALSE;
	o.forcegloss_v = 0.0f;

	// Register core deferred constant binders (100% parity with R4)
	if (CResourceManager* RM = dxRenderDeviceRender::Instance().Resources)
	{
		RM->RegisterConstantSetup("parallax", &binder_parallax_r5);
		RM->RegisterConstantSetup("water_intensity", &binder_water_intensity_r5);
		RM->RegisterConstantSetup("sun_shafts_intensity", &binder_sun_shafts_intensity_r5);
		RM->RegisterConstantSetup("m_AlphaRef", &binder_alpha_ref_r5);
		RM->RegisterConstantSetup("pos_decompression_params", &binder_pos_decompress_params_r5);
		RM->RegisterConstantSetup("pos_decompression_params2", &binder_pos_decompress_params2_r5);
		RM->RegisterConstantSetup("triLOD", &binder_LOD_r5);
		RM->RegisterConstantSetup("hmodel_stuff", &binder_meatchunks_stuff_r5);
	}

	PSLibrary.OnCreate();
	HWOCC.occq_create(occq_size);
	Models = xr_new<CModelPool>();

	CTimer targetTimer;
	targetTimer.Start();
	initializeTargets();
	const u32 targetMs = targetTimer.GetElapsed_ms();
	init_cacades();

	GMBase.initialize();
	GMBaseSVP.initialize();
	GMRainWet.initialize();
	FluidManager.Initialize(70, 70, 70);
	FluidManager.SetScreenSize(Device.dwWidth, Device.dwHeight);
	Device.ModelDefferClear = xr_make_delegate(this, &CRender::FlushDeferredDeletes);

	CDX11ShaderCache::Instance().FlushIfDirty();
	xrDX12::CDx12Device::Instance().FlushUploadBatch(false);
	Msg("* [DX12 R5] CRender::create complete in %u ms (targets=%u ms, smap=%u, ssfx_core=%d)",
		createTimer.GetElapsed_ms(), targetMs, u32(o.smapsize), int(o.ssfx_core));
}

void CRender::FlushDeferredROS()
{
	xr_vector<IRender_ObjectSpecific*> pending;
	{
		xrCriticalSectionGuard guard(&m_deferred_ros_lock);
		pending.swap(m_deferred_ros);
	}
	for (IRender_ObjectSpecific* ros : pending)
		xr_delete(ros);
}

void CRender::FlushDeferredDeletes()
{
	if (Models)
		Models->DeleteQueuedDeffer();
	xr_list<light*> pending_lights;
	{
		xrCriticalSectionGuard guard(&v_all_lights_dque_lock);
		pending_lights.swap(v_all_lights_dque);
	}
	for (light* L : pending_lights)
		xr_delete(L);
	FlushDeferredROS();
}

void CRender::destroy()
{
	Device.seqFrame.Remove(this);
	Device.ModelDefferClear = nullptr;
	svp_stats::release();
	CDX11ShaderCache::Instance().Shutdown();
	GMBase.destroy();
	GMBaseSVP.destroy();
	GMRainWet.destroy();
	FluidManager.Destroy();
	deleteTargets();
	m_rain_smap_cache.valid = false;
	CTextureStreamerDX12::Instance().DrainAndShutdown();
	CMeshletManagerDX12::Instance().Destroy();
	CGpuGrassCuller::Instance().Destroy();
	xr_delete(Wallmarks);
	xr_delete(Details);
	xr_delete(Models);
	FlushDeferredROS();
	HWOCC.occq_destroy();
	PSLibrary.OnDestroy();
}

void CRender::initializeTargets()
{
	deleteTargets();
	const u32 dispW = std::max(xrDX12::CDx12Device::Instance().GetWidth(), std::max(Device.dwWidth, 1u));
	const u32 dispH = std::max(xrDX12::CDx12Device::Instance().GetHeight(), std::max(Device.dwHeight, 1u));
	u32 renderW = dispW;
	u32 renderH = dispH;
	if (ps_r4_native_graphics && ps_r4_upscaler >= 2)
		CNativeUpscalerManager::Instance().ComputeOptimalRenderExtent(ps_r4_upscaler, ps_r4_upscaler_quality, dispW, dispH, renderW, renderH);
	TargetMain = xr_new<CRenderTarget>(renderW, renderH, true);
	Target = TargetMain;
	Target->SetActive();
	Target->SwitchToDisplayResolution();
}

void CRender::deleteTargets()
{
	Target = nullptr;
	xr_delete(TargetSVP);
	xr_delete(TargetMain);
}

void CRender::reset_begin()
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	CDxrManagerDX12::Instance().OnDeviceResetBegin();
	smap_cache_invalidate();
	svp_stats::release();
	CDX11ShaderCache::Instance().OnDeviceReset();
	CGpuGrassCuller::Instance().Destroy();
	deleteTargets();
	m_rain_smap_cache.valid = false;
	HWOCC.occq_destroy();
	RCache.Vertex.reset_begin();
	RCache.Index.reset_begin();
}

void CRender::reset_end()
{
	RCache.Vertex.reset_end();
	RCache.Index.reset_end();
	HWOCC.occq_create(occq_size);
	initializeTargets();
	FluidManager.SetScreenSize(Device.dwWidth, Device.dwHeight);
	m_bFirstFrameAfterReset = true;
}

IBlender* CRender::blender_create(CLASS_ID cls)
{
	switch (cls)
	{
	case B_DEFAULT:        return xr_new<CBlender_deffer_flat>();
	case B_DEFAULT_AREF:   return xr_new<CBlender_deffer_aref>(true);
	case B_VERT:           return xr_new<CBlender_deffer_flat>();
	case B_VERT_AREF:      return xr_new<CBlender_deffer_aref>(false);
	case B_SCREEN_SET:     return xr_new<CBlender_Screen_SET>();
	case B_SCREEN_GRAY:    return nullptr;
	case B_EDITOR_WIRE:    return xr_new<CBlender_Editor_Wire>();
	case B_EDITOR_SEL:     return xr_new<CBlender_Editor_Selection>();
	case B_LIGHT:          return nullptr;
	case B_LmBmmD:         return xr_new<CBlender_BmmD>();
	case B_LaEmB:          return nullptr;
	case B_LmEbB:          return xr_new<CBlender_LmEbB>();
	case B_B:              return nullptr;
	case B_BmmD:           return xr_new<CBlender_BmmD>();
	case B_SHADOW_TEX:     return nullptr;
	case B_SHADOW_WORLD:   return nullptr;
	case B_BLUR:           return nullptr;
	case B_MODEL:          return xr_new<CBlender_deffer_model>();
	case B_MODEL_EbB:      return xr_new<CBlender_Model_EbB>();
	case B_DETAIL:         return xr_new<CBlender_Detail_Still>();
	case B_TREE:           return xr_new<CBlender_Tree>();
	case B_PARTICLE:       return xr_new<CBlender_Particle>();
	default:               return nullptr;
	}
}

void CRender::blender_destroy(IBlender*& B)
{
	xr_delete(B);
}

void CRender::OnFrame()
{
	if (details_reload_pending)
	{
		details_reload_pending = false;
		if (b_loaded)
		{
			Device.FlushRenderThread();
			details_reload(Details);
		}
	}
	if (!Device.IsDecoupledRenderBusy())
	{
		if (Models)
			Models->DeleteQueue();
		for (IRenderVisual* v : m_deferredDeletes)
		{
			if (Models && v)
				Models->Delete(reinterpret_cast<dxRender_Visual*&>(v), FALSE);
		}
		m_deferredDeletes.clear();
		xr_list<light*> pending_lights;
		{
			xrCriticalSectionGuard guard(&v_all_lights_dque_lock);
			pending_lights.swap(v_all_lights_dque);
		}
		for (light* L : pending_lights)
			xr_delete(L);
	}
	if (Details && g_pGamePersistent)
		g_pGamePersistent->GrassBendersUpdateAnimations();
}

void CRender::CaptureDebugRender()
{
	DebugRenderImpl.CaptureForRenderThread();
	if (rdebug_render)
		rdebug_render->CaptureForRenderThread();
}

void CRender::FlushDebugRender()
{
	DebugRenderImpl.Render();
	if (rdebug_render)
		rdebug_render->Render();
}

namespace
{
	bool s_ui3dIconAtlasActive = false;
	Fmatrix s_ui3dIconProjectSaved = Fidentity;
	Fmatrix s_ui3dIconFullTransformSaved = Fidentity;
}

void CRender::RenderUI3DDirect()
{
	if (UIRender && UIRender->IsRecording())
	{
		const u32 batch_idx = static_cast<u32>(m_ui3d_direct_batches.size());
		m_ui3d_direct_batches.emplace_back();
		GMUI3D.r_dsgraph_capture_ui_3d(m_ui3d_direct_batches.back(), Device.mView, Device.mProject3DIcons);
		UIRender->RecordUI3DDirect(batch_idx);
		return;
	}

	if (TargetMain && HW.pBaseZB)
		TargetMain->clear_dsv(HW.pBaseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	RCache.set_Z(FALSE);
	RCache.set_RT(HW.pBaseRT, 0);
	GMUI3D.r_dsgraph_render_ui_3d();
}

void CRender::ReplayUI3DDirect(u32 batch_idx)
{
	if (batch_idx >= m_ui3d_direct_batches.size() || !Target)
		return;

	const u32 dispW = (TargetMain && TargetMain->DisplayWidth > 0) ? TargetMain->DisplayWidth : Device.dwWidth;
	const u32 dispH = (TargetMain && TargetMain->DisplayHeight > 0) ? TargetMain->DisplayHeight : Device.dwHeight;
	Target->u_setrt(dispW, dispH, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
	RCache.ApplyRTandZB();
	Target->set_viewport_size(HW.pContext, float(dispW), float(dispH));
	if (HW.secret_pBaseZB)
		Target->clear_dsv(HW.secret_pBaseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	RCache.set_Z(FALSE);
	GMUI3D.r_dsgraph_render_ui_3d_batch(m_ui3d_direct_batches[batch_idx]);

	Target->u_setrt(dispW, dispH, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
	RCache.ApplyRTandZB();
	Target->set_viewport_size(HW.pContext, float(dispW), float(dispH));
	RCache.set_Z(FALSE);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable();
	RCache.set_CullMode(CULL_CCW);
}

bool CRender::GetUI3DIconAtlasInfo(u32& width, u32& height, float& resolution)
{
	if (!ps_r4_atlas || !Target || !Target->rt_ui_3d_icons)
		return false;
	width = Target->rt_ui_3d_icons->dwWidth;
	height = Target->rt_ui_3d_icons->dwHeight;
	resolution = clampr(ps_r4_atlas_resolution, 0.1f, 1.f);
	return true;
}

bool CRender::BeginUI3DIconAtlas()
{
	if (s_ui3dIconAtlasActive || !ps_r4_atlas || !Target || !Target->rt_ui_3d_icons ||
		!Target->rt_ui_3d_icons_raw || !Target->rt_ui_3d_icons_depth)
		return false;

	s_ui3dIconAtlasActive = true;
	const u32 width = Target->rt_ui_3d_icons->dwWidth;
	const u32 height = Target->rt_ui_3d_icons->dwHeight;
	Fmatrix atlas_proj;
	atlas_proj.build_projection_ortho(UI_3D_ICON_ORTHO_HEIGHT * float(width) / float(height),
		UI_3D_ICON_ORTHO_HEIGHT, UI_3D_ICON_NEAR_PLANE, UI_3D_ICON_FAR_PLANE);

	if (UIRender && UIRender->IsRecording())
	{
		m_ui3d_atlas_deferred = true;
		m_ui3d_atlas_batch.clear();
		m_ui3d_atlas_batch.view = Device.mView;
		m_ui3d_atlas_batch.project = atlas_proj;
		return true;
	}

	m_ui3d_atlas_deferred = false;
	s_ui3dIconProjectSaved = Device.mProject3DIcons;
	s_ui3dIconFullTransformSaved = Device.mFullTransform3DIcons;

	Device.mProject3DIcons = atlas_proj;
	Device.mFullTransform3DIcons.mul(Device.mProject3DIcons, Device.mView);

	Target->u_setrt(Target->rt_ui_3d_icons_raw, nullptr, nullptr, Target->rt_ui_3d_icons_depth->pZRT);
	Target->set_viewport_size(HW.pContext, float(width), float(height));
	Target->clear_rt_neutral(Target->rt_ui_3d_icons_raw, 0.f, 0.f, 0.f, 0.f);
	Target->clear_dsv(Target->rt_ui_3d_icons_depth->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.f, 0);
	return true;
}

void CRender::BeginUI3DIconAtlasItem()
{
}

void CRender::EndUI3DIconAtlas()
{
	if (!s_ui3dIconAtlasActive)
		return;

	if (m_ui3d_atlas_deferred)
	{
		GMUI3D.r_dsgraph_capture_ui_3d(m_ui3d_atlas_batch, m_ui3d_atlas_batch.view, m_ui3d_atlas_batch.project);
		m_ui3d_atlas_pending = true;
		m_ui3d_atlas_deferred = false;
		s_ui3dIconAtlasActive = false;
		return;
	}

	RCache.set_Z(FALSE);
	GMUI3D.r_dsgraph_render_ui_3d();

	Target->phase_ui_3d_icons_postprocess();

	Device.mProject3DIcons = s_ui3dIconProjectSaved;
	Device.mFullTransform3DIcons = s_ui3dIconFullTransformSaved;
	Target->u_setrt(Device.dwWidth, Device.dwHeight, HW.pBaseRT, nullptr, nullptr, HW.pBaseZB);
	Target->set_viewport_size(HW.pContext, float(Device.dwWidth), float(Device.dwHeight));
	RCache.set_Z(FALSE);
	s_ui3dIconAtlasActive = false;
}

void CRender::FlushUI3DIconAtlas()
{
	if (!m_ui3d_atlas_pending)
		return;
	m_ui3d_atlas_pending = false;

	if (!ps_r4_atlas || !Target || !Target->rt_ui_3d_icons || !Target->rt_ui_3d_icons_raw || !Target->rt_ui_3d_icons_depth)
	{
		m_ui3d_atlas_batch.clear();
		return;
	}

	RCache.set_Scissor(nullptr);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable();

	const u32 width = Target->rt_ui_3d_icons->dwWidth;
	const u32 height = Target->rt_ui_3d_icons->dwHeight;
	Target->u_setrt(Target->rt_ui_3d_icons_raw, nullptr, nullptr, Target->rt_ui_3d_icons_depth->pZRT);
	Target->set_viewport_size(HW.pContext, float(width), float(height));
	Target->clear_rt_neutral(Target->rt_ui_3d_icons_raw, 0.f, 0.f, 0.f, 0.f);
	Target->clear_dsv(Target->rt_ui_3d_icons_depth->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.f, 0);

	RCache.set_Z(FALSE);
	GMUI3D.r_dsgraph_render_ui_3d_batch(m_ui3d_atlas_batch);

	Target->phase_ui_3d_icons_postprocess();

	const u32 dispW = (TargetMain && TargetMain->DisplayWidth > 0) ? TargetMain->DisplayWidth : Device.dwWidth;
	const u32 dispH = (TargetMain && TargetMain->DisplayHeight > 0) ? TargetMain->DisplayHeight : Device.dwHeight;
	Target->u_setrt(dispW, dispH, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
	RCache.ApplyRTandZB();
	Target->set_viewport_size(HW.pContext, float(dispW), float(dispH));
	RCache.set_Z(FALSE);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable();
	RCache.set_CullMode(CULL_CCW);
}

void CRender::EndDecoupledFrame()
{
	m_ui3d_atlas_pending = false;
	m_ui3d_atlas_deferred = false;
	m_ui3d_atlas_batch.clear();
	m_ui3d_direct_batches.clear();
	g_rt_object_arena.end_frame();
	g_rt_bone_arena.end_frame();
}

void CRender::SetMatrices(Fmatrix view, Fmatrix projection, Fmatrix projection_hud)
{
	auto& RV = Device.m_rt_view;
	RV.mView.set(view);
	RV.mProject.set(projection);
	RV.mProjectHud.set(projection_hud);
	RV.mFullTransform.mul(RV.mProject, RV.mView);
	RV.mFullTransformHud.mul(RV.mProjectHud, RV.mView);

	RV.mInvView.invert(view);
	D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&RV.mInvProject), nullptr, reinterpret_cast<const D3DXMATRIX*>(&projection));
	D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&RV.mInvProjectHud), nullptr, reinterpret_cast<const D3DXMATRIX*>(&projection_hud));
	D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&RV.mInvFullTransform), nullptr, reinterpret_cast<const D3DXMATRIX*>(&RV.mFullTransform));

	RV.mInvView.transform(RV.vCameraPosition.set(0, 0, 0));
	RV.mInvView.transform_dir(RV.vCameraDirection.set(0, 0, 1));
	RV.mInvView.transform_dir(RV.vCameraTop.set(0, 1, 0));
	RV.mInvView.transform_dir(RV.vCameraRight.set(1, 0, 0));

	RV.vCameraPosition_saved.set(RV.vCameraPosition);
	RV.mView_saved.set(RV.mView);
	RV.mProject_saved.set(RV.mProject);
	RV.mFullTransform_saved.set(RV.mFullTransform);

	float fFov = 0.f, fAspect = 1.f, _n = 0.f, _f = 1.f;
	projection.decompose_projection(fFov, fAspect, _n, _f);
	RV.fFOV = rad2deg(fFov);
	RV.fASPECT = fAspect;

	if (!CRenderThread::IsOnRenderThread())
	{
		Device.mView.set(RV.mView);
		Device.mProject.set(RV.mProject);
		Device.mProjectHud.set(RV.mProjectHud);
		Device.mFullTransform.set(RV.mFullTransform);
		Device.mFullTransformHud.set(RV.mFullTransformHud);
		Device.mInvView.set(RV.mInvView);
		Device.mInvProject.set(RV.mInvProject);
		Device.mInvProjectHud.set(RV.mInvProjectHud);
		Device.mInvFullTransform.set(RV.mInvFullTransform);
		Device.vCameraPosition.set(RV.vCameraPosition);
		Device.vCameraDirection.set(RV.vCameraDirection);
		Device.vCameraTop.set(RV.vCameraTop);
		Device.vCameraRight.set(RV.vCameraRight);
		Device.vCameraPosition_saved.set(RV.vCameraPosition_saved);
		Device.mView_saved.set(RV.mView_saved);
		Device.mProject_saved.set(RV.mProject_saved);
		Device.mFullTransform_saved.set(RV.mFullTransform_saved);
		Device.fFOV = RV.fFOV;
		Device.fASPECT = RV.fASPECT;
	}

	if (Device.m_pRender)
		Device.m_pRender->SetCacheXform(RV.mView, RV.mProject);
	const bool is_svp = Device.m_SecondViewport.IsSVPFrame();
	RV.mView_prev = RV.matrices_previous[is_svp].mView;
	RV.mProject_prev = RV.matrices_previous[is_svp].mProject;
	if (!CRenderThread::IsOnRenderThread())
	{
		Device.mView_prev = RV.mView_prev;
		Device.mProject_prev = RV.mProject_prev;
	}
	if (Device.m_pRender)
		Device.m_pRender->SetCacheXform_prev(RV.mView_prev, RV.mProject_prev);
}

void CRender::ResetSVPHistory()
{
	if (TargetMain && !ps_r4_native_graphics)
		TargetMain->m_taa_seed_history = true;
	if (TargetSVP)
	{
		TargetSVP->m_taa_seed_history = true;
		TargetSVP->InvalidateNativeHistory();
		Device.matrices_previous[1] = Device.matrices[1];
		TargetSVP->Matrix_current.set(Device.matrices[1].mProject);
		TargetSVP->Matrix_previous.set(Device.matrices[1].mProject);
		TargetSVP->Position_previous.set(Device.m_SecondViewport.svp_cam_pos);

		// Invalid depth rejects every old screen-space sample across SSFX history buffers
		TargetSVP->clear_rt_neutral(TargetSVP->rt_ssfx_prevPos, 0.f, 0.f, -0.001f, 0.f);
		TargetSVP->clear_rt_neutral(TargetSVP->rt_ssfx_ao, 1.f, 1.f, 1.f, 1.f);
		TargetSVP->clear_rt_neutral(TargetSVP->rt_ssfx_il, 0.f, 0.f, 0.f, 0.f);
		TargetSVP->clear_rt_neutral(TargetSVP->rt_ssfx_ssr, 0.f, 0.f, 0.f, 0.f);
		if (TargetSVP->rt_ssfx_water && g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
		{
			const Fvector3& fc = g_pGamePersistent->Environment().CurrentEnv->fog_color;
			TargetSVP->clear_rt_neutral(TargetSVP->rt_ssfx_water, fc.x, fc.y, fc.z, 1.f);
		}
	}
	Device.m_SecondViewport.dlss_reset_next = true;
}

void CRender::rmNear()
{
	IRender_Target* T = getTarget();
	const u32 w = T ? T->get_width() : Device.dwWidth;
	const u32 h = T ? T->get_height() : Device.dwHeight;
	xrDX12::CDx12Backend::Instance().SetViewport(0.0f, 0.0f, float(w), float(h), 0.0f, 0.02f);
}

void CRender::rmFar()
{
	IRender_Target* T = getTarget();
	const u32 w = T ? T->get_width() : Device.dwWidth;
	const u32 h = T ? T->get_height() : Device.dwHeight;
	xrDX12::CDx12Backend::Instance().SetViewport(0.0f, 0.0f, float(w), float(h), 0.99999f, 1.0f);
}

void CRender::rmNormal()
{
	IRender_Target* T = getTarget();
	const u32 w = T ? T->get_width() : Device.dwWidth;
	const u32 h = T ? T->get_height() : Device.dwHeight;
	xrDX12::CDx12Backend::Instance().SetViewport(0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f);
}

void CRender::RenderToTarget(RRT target)
{
	ref_rt* RT = nullptr;
	switch (target)
	{
	case rtPDA:
		RT = TargetMain ? &TargetMain->rt_ui_pda : (Target ? &Target->rt_ui_pda : nullptr);
		break;
	case rtSVP:
		RT = Target ? &Target->rt_secondVP : nullptr;
		break;
	default:
		Debug.fatal(DEBUG_INFO, "None or wrong Target specified: %i", target);
		return;
	}

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive() || !RT || !(*RT) || !(*RT)->pSurface || !(*RT)->pSurface->renderTarget)
		return;

	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	ID3D12Resource* srcBackBuf = dev.GetCurrentBackBuffer();
	auto* dstRt = (*RT)->pSurface->renderTarget;
	ID3D12Resource* dstRes = dstRt->GetResource();
	if (!cmd || !srcBackBuf || !dstRes)
		return;

	const D3D12_RESOURCE_DESC srcDesc = srcBackBuf->GetDesc();
	const D3D12_RESOURCE_DESC dstDesc = dstRes->GetDesc();

	dev.TransitionTexture(cmd, srcBackBuf, xrDX12::EResourceState::RenderTarget, xrDX12::EResourceState::CopySrc);
	dstRt->TransitionTo(cmd, xrDX12::EResourceState::CopyDst);
	dev.FlushBarriers(cmd);

	if (srcDesc.Width == dstDesc.Width && srcDesc.Height == dstDesc.Height && srcDesc.Format == dstDesc.Format)
	{
		cmd->CopyResource(dstRes, srcBackBuf);
	}
	else if (srcDesc.Format == dstDesc.Format)
	{
		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = dstRes;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = 0;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = srcBackBuf;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		srcLoc.SubresourceIndex = 0;

		D3D12_BOX srcBox{};
		srcBox.left = 0;
		srcBox.top = 0;
		srcBox.front = 0;
		srcBox.right = static_cast<UINT>(std::min<UINT64>(srcDesc.Width, dstDesc.Width));
		srcBox.bottom = std::min<UINT>(srcDesc.Height, dstDesc.Height);
		srcBox.back = 1;
		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &srcBox);
	}

	dev.TransitionTexture(cmd, srcBackBuf, xrDX12::EResourceState::CopySrc, xrDX12::EResourceState::RenderTarget);
	dstRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourcePS);
	dev.FlushBarriers(cmd);
}
void CRender::Statistics(CGameFont* /*F*/) {}

ref_shader CRender::getShader(int id)
{
	if (id >= 0 && static_cast<size_t>(id) < Shaders.size())
		return Shaders[id];
	return nullptr;
}

IRender_Sector* CRender::getSector(int id)
{
	if (id >= 0 && static_cast<size_t>(id) < Sectors.size())
		return Sectors[id];
	return nullptr;
}

IRenderVisual* CRender::getVisual(int id)
{
	if (id >= 0 && static_cast<size_t>(id) < Visuals.size())
		return Visuals[id];
	return nullptr;
}

IRender_Sector* CRender::getSectorActive() { return pLastSector; }
IRender_Portal* CRender::getPortal(int id) { return (id >= 0 && static_cast<size_t>(id) < Portals.size()) ? Portals[id] : nullptr; }

IRender_Target* CRender::getTarget() { return Target ? Target : TargetMain; }

D3DVERTEXELEMENT9* CRender::getVB_Format(int id, BOOL _alt)
{
	auto& vec = _alt ? xDC : nDC;
	return (id >= 0 && static_cast<size_t>(id) < vec.size()) ? vec[id].begin() : nullptr;
}
ID3DVertexBuffer* CRender::getVB(int id, BOOL _alt)
{
	auto& vec = _alt ? xVB : nVB;
	return (id >= 0 && static_cast<size_t>(id) < vec.size()) ? vec[id] : nullptr;
}
ID3DIndexBuffer* CRender::getIB(int id, BOOL _alt)
{
	auto& vec = _alt ? xIB : nIB;
	return (id >= 0 && static_cast<size_t>(id) < vec.size()) ? vec[id] : nullptr;
}
FSlideWindowItem* CRender::getSWI(int id)
{
	return (id >= 0 && static_cast<size_t>(id) < SWIs.size()) ? &SWIs[id] : nullptr;
}

ID3DBaseTexture* CRender::texture_load(LPCSTR fname, u32& msize, bool /*bStaging*/)
{
	auto tex = xrDX12::CDx12TextureManager::Instance().Load(fname);
	if (!tex)
	{
		msize = 0;
		return nullptr;
	}
	msize = tex->GetWidth() * tex->GetHeight() * 4;
	return xrDX12::SDx12ResourceHandle::FromTexture(tex);
}

// Level loading in r5_loader.cpp; render loop/sun/lights in r5_R_render.cpp; screenshots in r5_screenshot.cpp
void CRender::LoadPortals(IReader*) {}
float r_dtex_range = 50.0f;

ShaderElement* CRender::rimp_select_sh_static(dxRender_Visual* pVisual, float cdist_sq, bool normalPhase)
{
	if (!pVisual || !pVisual->shader) return nullptr;
	int id = SE_R2_SHADOW;
	if (normalPhase)
	{
		if (pVisual->shader->E[0] && pVisual->shader->E[0]->flags.isLandscape)
		{
			const float sec_dist = _sqrt(cdist_sq) - pVisual->vis.sphere.R;
			id = (sec_dist < ps_ssfx_terrain_quality.x * 10.0f) ? SE_R2_NORMAL_HQ : SE_R2_NORMAL_LQ;
			if (sec_dist > 240.0f && pVisual->shader->E[3])
				id = 3;
		}
		else
		{
			id = ((_sqrt(cdist_sq) - pVisual->vis.sphere.R) < r_dtex_range) ? SE_R2_NORMAL_HQ : SE_R2_NORMAL_LQ;
		}
	}
	return pVisual->shader->E[id]._get();
}
ShaderElement* CRender::rimp_select_sh_static(dxRender_Visual* pVisual, float cdist_sq)
{
	return rimp_select_sh_static(pVisual, cdist_sq, CRender::PHASE_NORMAL == RImplementation.phase);
}
ShaderElement* CRender::rimp_select_sh_dynamic(dxRender_Visual* pVisual, float cdist_sq, bool normalPhase)
{
	if (!pVisual || !pVisual->shader) return nullptr;
	int id = SE_R2_SHADOW;
	if (normalPhase)
	{
		id = ((_sqrt(cdist_sq) - pVisual->vis.sphere.R) < r_dtex_range) ? SE_R2_NORMAL_HQ : SE_R2_NORMAL_LQ;
	}
	return pVisual->shader->E[id]._get();
}
ShaderElement* CRender::rimp_select_sh_dynamic(dxRender_Visual* pVisual, float cdist_sq)
{
	return rimp_select_sh_dynamic(pVisual, cdist_sq, CRender::PHASE_NORMAL == RImplementation.phase);
}

IRenderVisual* CRender::model_CreatePE(LPCSTR name)
{
	if (!Models) return nullptr;
	PS::CPEDef* SE = PSLibrary.FindPED(name);
	R_ASSERT3(SE, "Particle effect doesn't exist", name);
	return Models->CreatePE(SE);
}
IRenderVisual* CRender::model_CreateParticles(LPCSTR name)
{
	if (!Models) return nullptr;
	PS::CPEDef* SE = PSLibrary.FindPED(name);
	if (SE) return Models->CreatePE(SE);
	PS::CPGDef* SG = PSLibrary.FindPGD(name);
	R_ASSERT3(SG, "Particle effect or group doesn't exist", name);
	return Models->CreatePG(SG);
}
IRenderVisual* CRender::model_Create(LPCSTR name, IReader* data) { return Models ? Models->Create(name, data) : nullptr; }
IRenderVisual* CRender::model_CreateChild(LPCSTR name, IReader* data) { return Models ? Models->CreateChild(name, data) : nullptr; }
IRenderVisual* CRender::model_Duplicate(IRenderVisual* V) { return Models ? Models->Instance_Duplicate(reinterpret_cast<dxRender_Visual*>(V)) : nullptr; }
void CRender::model_Delete(IRenderVisual*& V, BOOL bDiscard)
{
	if (!V) return;
	if (Models)
	{
		dxRender_Visual* pVisual = reinterpret_cast<dxRender_Visual*>(V);
		if (Device.isRendering || Device.IsDecoupledRenderBusy())
			Models->DeleteDeffered(pVisual);
		else
			Models->Delete(pVisual, bDiscard);
	}
	V = nullptr;
}
IRender_DetailModel* CRender::model_CreateDM(IReader* F)
{
	CDetail* D = xr_new<CDetail>();
	D->Load(F);
	return D;
}
void CRender::model_Delete(IRender_DetailModel*& F)
{
	if (F)
	{
		CDetail* D = static_cast<CDetail*>(F);
		D->Unload();
		xr_delete(D);
		F = nullptr;
	}
}
void CRender::model_Delete_Deffered(IRenderVisual*& V)
{
	if (!V) return;
	if (Models)
	{
		dxRender_Visual* pVisual = reinterpret_cast<dxRender_Visual*>(V);
		Models->DeleteDeffered(pVisual);
	}
	else
	{
		m_deferredDeletes.push_back(V);
	}
	V = nullptr;
}
void CRender::model_Logging(BOOL bEnable) { if (Models) Models->Logging(bEnable); }
void CRender::models_Prefetch() { if (Models) Models->Prefetch(); }
void CRender::models_PrefetchOne(LPCSTR name, bool assert) { if (Models) Models->Prefetch_One(name, assert); }
void CRender::models_Clear(BOOL b_complete)
{
	if (!Models)
		return;
	// A partial clear in remove_objects() drains the pool but keeps zero-ref bases.
	// Leave the instances for level_Unload() if it will perform a full clear.
	if (!b_complete && b_loaded && g_pGameLevel && !g_pGameLevel->bReady &&
		(psDeviceFlags2.test(rsClearModels) || psDeviceFlags2.test(rsClearAllResources)))
		return;
	Models->ClearPool(b_complete);
}
bool CRender::models_Exists(LPCSTR name, bool no_prefetch) { return Models ? Models->Exists(name, no_prefetch) : false; }

void CRender::add_Occluder(Fbox2& bb_screenspace) { HOM.occlude(bb_screenspace); }
void CRender::add_Visual(IRenderVisual* V)
{
	ActiveGM().add_Dynamic(V, nullptr);
}
void CRender::add_Geometry(IRenderVisual* V)
{
	ActiveGM().add_Static(V, ViewBase, ViewBase.getMask());
}
void CRender::add_StaticWallmark(ref_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* verts, float ttl, bool ignore_opt, bool random_rotation)
{
	add_StaticWallmark(S, P, s, T, verts, ttl, ignore_opt, random_rotation ? ::Random.randF(-20.f, 20.f) : 0.f);
}
void CRender::add_StaticWallmark(ref_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* verts, float ttl, bool ignore_opt, float rotation)
{
	if (!Wallmarks || !T || T->suppress_wm) return;
	Wallmarks->AddStaticWallmark(T, verts, P, &*S, s, ttl, ignore_opt, rotation);
}
void CRender::add_StaticWallmark(const wm_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* V)
{
	dxUIShader* pShader = reinterpret_cast<dxUIShader*>(&*S);
	if (pShader)
		add_StaticWallmark(pShader->hShader, P, s, T, V, 0.0f, false, true);
}
void CRender::add_StaticWallmark(IWallMarkArray* pArray, const Fvector& P, float s, CDB::TRI* T, Fvector* V, float ttl, bool ignore_opt, bool random_rotation)
{
	add_StaticWallmark(pArray, P, s, T, V, ttl, ignore_opt, random_rotation ? ::Random.randF(-20.f, 20.f) : 0.f);
}
void CRender::add_StaticWallmark(IWallMarkArray* pArray, const Fvector& P, float s, CDB::TRI* T, Fvector* V, float ttl, bool ignore_opt, float rotation)
{
	if (!pArray) return;
	dxWallMarkArray* pWMA = static_cast<dxWallMarkArray*>(pArray);
	ref_shader* pShader = pWMA->dxGenerateWallmark();
	if (pShader)
		add_StaticWallmark(*pShader, P, s, T, V, ttl, ignore_opt, rotation);
}
void CRender::clear_static_wallmarks() { if (Wallmarks) Wallmarks->clear(); }
void CRender::add_SkeletonWallmark(intrusive_ptr<CSkeletonWallmark> wm)
{
	if (Wallmarks) Wallmarks->AddSkeletonWallmark(std::move(wm));
}
void CRender::add_SkeletonWallmark(const Fmatrix* xf, CKinematics* obj, ref_shader& sh, const Fvector& start, const Fvector& dir, float size, float ttl, bool ignore_opt)
{
	if (Wallmarks) Wallmarks->AddSkeletonWallmark(xf, obj, sh, start, dir, size, ttl, ignore_opt);
}
void CRender::add_SkeletonWallmark(const Fmatrix* xf, IKinematics* obj, IWallMarkArray* pArray, const Fvector& start, const Fvector& dir, float size, float ttl, bool ignore_opt)
{
	if (!pArray || !obj) return;
	dxWallMarkArray* pWMA = static_cast<dxWallMarkArray*>(pArray);
	ref_shader* pShader = pWMA->dxGenerateWallmark();
	CKinematics* pKin = static_cast<CKinematics*>(obj);
	if (pShader && pKin)
		add_SkeletonWallmark(xf, pKin, *pShader, start, dir, size, ttl, ignore_opt);
}
void CRender::remove_SkeletonWallmarksFromObject(IKinematics* obj)
{
	if (Wallmarks && obj)
		Wallmarks->RemoveSkeletonWallmarksFromObject(static_cast<CKinematics*>(obj));
}
void CRender::update_Wallmarks() { if (Wallmarks) Wallmarks->UpdateWallmarks(); }

IRender_ObjectSpecific* CRender::ros_create(IRenderable* /*parent*/) { return xr_new<CROS_impl>(); }
void CRender::ros_destroy(IRender_ObjectSpecific*& ros)
{
	if (!ros)
		return;
	if (Device.isRendering || Device.IsDecoupledRenderBusy())
	{
		xrCriticalSectionGuard guard(&m_deferred_ros_lock);
		m_deferred_ros.push_back(ros);
		ros = nullptr;
		return;
	}
	xr_delete(ros);
}

IRender_Light* CRender::light_create() { return Lights.Create(); }
void CRender::light_destroy(IRender_Light* /*p_*/) {}
namespace
{
	class CGlowR5 final : public IRender_Glow
	{
	public:
		bool bActive = false;
		void set_active(bool b) override { bActive = b; }
		bool get_active() override { return bActive; }
		void set_position(const Fvector& /*P*/, const float /*eps*/ = EPS_L) override {}
		void set_direction(const Fvector& /*D*/) override {}
		void set_radius(float /*R*/) override {}
		void set_texture(LPCSTR /*name*/) override {}
		void set_color(const Fcolor& /*C*/) override {}
		void set_color(float /*r*/, float /*g*/, float /*b*/) override {}
	};
}

IRender_Glow* CRender::glow_create() { return xr_new<CGlowR5>(); }
void CRender::glow_destroy(IRender_Glow* /*p_*/) {}

BOOL CRender::occ_visible(vis_data& P) { return HOM.visible(P); }
BOOL CRender::occ_visible(Fbox& P) { return HOM.visible(P); }
BOOL CRender::occ_visible(sPoly& P) { return HOM.visible(P); }

void CRender::PushWindShockwave(const Fvector& worldPos, float maxRadius, float strength)
{
	if (TargetMain && TargetMain->m_native_wind)
		TargetMain->m_native_wind->PushShockwave(worldPos, maxRadius, strength);
}

float CRender::GetLiveWindGustFactor() const
{
	if (TargetMain && TargetMain->m_native_wind && TargetMain->m_native_wind->IsReady())
		return TargetMain->m_native_wind->GetLiveGustFactor();
	return 1.0f;
}
