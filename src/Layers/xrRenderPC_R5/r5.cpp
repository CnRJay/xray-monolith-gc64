#include "stdafx.h"
#include "r5.h"
#include "r5_ui_render.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_rt.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/dxWallMarkArray.h"
#include "../xrRender/dxUIShader.h"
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
	o.ssao_hdao = 0;
	o.ssao_hbao = 0;
	o.dx11_hdr10 = 0;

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
	o.ssfx_ao            = shaderExists("ssfx_ao.ps");
	o.ssfx_il            = shaderExists("ssfx_il.ps");
	o.ssfx_sss           = shaderExists("ssfx_sss.ps");
	o.ssfx_bloom         = shaderExists("ssfx_bloom.ps");
	o.ssfx_taa           = 0;
	o.ssfx_fog           = shaderExists("ssfx_fog_scattering.ps");
	o.ssfx_motionblur    = shaderExists("ssfx_motion_blur.ps");
	o.ssfx_motionvectors = shaderExists("screenspace_mvectors.h");
	o.ssfx_glass         = shaderExists("ssfx_glass.ps");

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

	initializeTargets();
	init_cacades();

	GMBase.initialize();
	GMBaseSVP.initialize();
	Device.ModelDefferClear = xr_make_delegate(Models, &CModelPool::DeleteQueuedDeffer);

	Msg("* [DX12 R5] CRender::create complete (smap=%u, ssfx_core=%d)", u32(o.smapsize), int(o.ssfx_core));
}

void CRender::destroy()
{
	Device.seqFrame.Remove(this);
	Device.ModelDefferClear = nullptr;
	GMBase.destroy();
	GMBaseSVP.destroy();
	deleteTargets();
	xr_delete(Wallmarks);
	xr_delete(Details);
	xr_delete(Models);
	HWOCC.occq_destroy();
	PSLibrary.OnDestroy();
}

void CRender::initializeTargets()
{
	deleteTargets();
	const u32 w = std::max(Device.dwWidth, 1u);
	const u32 h = std::max(Device.dwHeight, 1u);
	TargetMain = xr_new<CRenderTarget>(w, h, true);
	Target = TargetMain;
	Target->SetActive();
}

void CRender::deleteTargets()
{
	Target = nullptr;
	xr_delete(TargetSVP);
	xr_delete(TargetMain);
}

void CRender::EnsureTargetSVP()
{
	if (TargetSVP)
		return;
	const u32 ext = svp_render_extent();
	TargetSVP = xr_new<CRenderTarget>(ext, ext, false);
	Msg("* [DX12 R5] Allocated True PIP TargetSVP (%ux%u)", ext, ext);
}

void CRender::reset_begin()
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	deleteTargets();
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
	if (Models)
		Models->DeleteQueue();
	for (IRenderVisual* v : m_deferredDeletes)
	{
		if (Models && v)
			Models->Delete(reinterpret_cast<dxRender_Visual*&>(v), FALSE);
	}
	m_deferredDeletes.clear();
}

void CRender::RenderUI3DDirect()
{
}

void CRender::SetMatrices(Fmatrix view, Fmatrix projection, Fmatrix /*projection_hud*/)
{
	RCache.set_xform_view(view);
	RCache.set_xform_project(projection);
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

void CRender::RenderToTarget(RRT /*target*/) {}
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

ShaderElement* CRender::rimp_select_sh_static(dxRender_Visual* pVisual, float cdist_sq)
{
	if (!pVisual || !pVisual->shader) return nullptr;
	int id = SE_R2_SHADOW;
	if (CRender::PHASE_NORMAL == RImplementation.phase)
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
ShaderElement* CRender::rimp_select_sh_dynamic(dxRender_Visual* pVisual, float cdist_sq)
{
	if (!pVisual || !pVisual->shader) return nullptr;
	int id = SE_R2_SHADOW;
	if (CRender::PHASE_NORMAL == RImplementation.phase)
	{
		id = ((_sqrt(cdist_sq) - pVisual->vis.sphere.R) < r_dtex_range) ? SE_R2_NORMAL_HQ : SE_R2_NORMAL_LQ;
	}
	return pVisual->shader->E[id]._get();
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
	m_deferredDeletes.push_back(V);
	V = nullptr;
}
void CRender::model_Logging(BOOL bEnable) { if (Models) Models->Logging(bEnable); }
void CRender::models_Prefetch() { if (Models) Models->Prefetch(); }
void CRender::models_PrefetchOne(LPCSTR name, bool assert) { if (Models) Models->Prefetch_One(name, assert); }
void CRender::models_Clear(BOOL b_complete) { if (Models) Models->ClearPool(b_complete); }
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
void CRender::ros_destroy(IRender_ObjectSpecific*& ros) { xr_delete(ros); }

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
