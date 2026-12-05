#include "stdafx.h"
#include "r5.h"
#include "r5_rendertarget.h"
#include "r5_native_graphics.h"
#include "r5_native_lighting.h"
#include "r5_volumetric_froxels.h"
#include "r5_native_wind.h"
#include "../xrRenderPC_R4/svp_camera.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/dxEnvironmentRender.h"
#include "../xrRender/CHudInitializer.h"
#include "../xrRender/SkeletonCustom.h"
#include "../xrRender/FBasicVisual.h"
#include "../../Include/xrRender/UIRender.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../../xrEngine/customhud.h"

#include <tbb/task_group.h>
#include <algorithm>
#include <cmath>

// ============================================================================
// xrRenderPC_R5 — Main Deferred Render Loop, Sun Cascades, Lights & True PIP
// ============================================================================

extern float OLES_SUN_LIMIT_27_01_07;
extern int   ps_r4_parallel_cull;
extern int   ps_r4_sun_cascade_cache;

namespace
{
	enum ER5GpuTs : uint32_t
	{
		TS_FrameBegin = 0,
		TS_GBuf0End   = 1,
		TS_GBuf1End   = 2,
		TS_SunEnd     = 3,
		TS_DynLEnd    = 4,
		TS_Comb1End   = 5,
		TS_FwdEnd     = 6,
		TS_BloomEnd   = 7,
		TS_Comb2End   = 8,
	};

	xr_vector<light*> s_frameClusterPts;
	xr_vector<light*> s_frameClusterSpots;
	xr_vector<light*> s_frameClusterShadowed;

	void DispatchNativeShadowedLightsPBR_R5(const xr_vector<light*>& spots, xrDX12::CDx12RenderTarget* atlasRt)
	{
		if (!ps_r4_native_graphics || !ps_r4_native_pbr_lighting || spots.empty() || !atlasRt)
			return;
		auto* targetMain = RImplementation.TargetMain;
		if (!targetMain || !targetMain->m_native_gfx || !targetMain->m_native_gfx->HasHiZThisFrame() ||
			!targetMain->m_native_lighting || !targetMain->rt_Position || !targetMain->rt_Color ||
			!targetMain->m_native_gfx->GetSTBNTex())
			return;

		static SNativeShadowedLightGPU gpuLights[CNativeLighting::MAX_SHADOWED_LIGHTS_PER_BATCH];
		u32 count = 0;

		const float smapSize = float(_max(RImplementation.o.smapsize, 512));
		const float invSmap = 1.0f / smapSize;
		const float fTexelOffs = 0.5f * invSmap;
		const Fmatrix& mView = Device.m_rt_view.mView;
		const Fvector& camPos = Device.m_rt_view.vCameraPosition;

		for (light* L : spots)
		{
			if (!L || count >= CNativeLighting::MAX_SHADOWED_LIGHTS_PER_BATCH)
				break;
			if (L->flags.type != IRender_Light::SPOT && L->flags.type != IRender_Light::OMNIPART)
				continue;
			if (L->range <= 0.1f || L->X.S.size <= 2)
				continue;
			if (camPos.distance_to(L->position) > 110.0f + L->range)
				continue;

			const float lod = L->get_LOD();
			if (lod <= 0.01f)
				continue;
			const float maxC = _max(L->color.r, _max(L->color.g, L->color.b)) * lod;
			if (maxC <= 0.008f)
				continue;

			const float view_dim = float(L->X.S.size - 2) * invSmap;
			const float view_sx = float(L->X.S.posX + 1) * invSmap;
			const float view_sy = float(L->X.S.posY + 1) * invSmap;
			if (view_dim <= 0.0f)
				continue;

			Fmatrix mTexelAdjust = {
				view_dim * 0.5f, 0.0f, 0.0f, 0.0f,
				0.0f, -view_dim * 0.5f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				view_dim * 0.5f + view_sx + fTexelOffs, view_dim * 0.5f + view_sy + fTexelOffs, 0.0f, 1.0f
			};
			Fmatrix xfProject;
			xfProject.mul(mTexelAdjust, L->X.S.project);

			Fvector vPos, vDir;
			mView.transform_tiny(vPos, L->position);
			mView.transform_dir(vDir, L->direction);
			if (vDir.square_magnitude() > 1e-6f)
				vDir.normalize();
			else
				vDir.set(0.0f, 0.0f, 1.0f);

			const bool isSpot = (L->flags.type == IRender_Light::SPOT);
			const float outerCos = isSpot ? _cos(L->cone * 0.5f) : -2.0f;
			const float innerCos = isSpot ? _cos(L->cone * 0.35f) : -1.0f;

			SNativeShadowedLightGPU& dst = gpuLights[count++];
			dst.mWorldToShadow.mul(xfProject, L->X.S.view);
			dst.posRange.set(vPos.x, vPos.y, vPos.z, L->range);
			dst.colorType.set(L->color.r * lod, L->color.g * lod, L->color.b * lod, isSpot ? 1.0f : 0.0f);
			dst.dirCone.set(vDir.x, vDir.y, vDir.z, outerCos);
			const float margin = 1.5f * invSmap;
			dst.atlasBounds.set(view_sx + margin, view_sy + margin, view_sx + view_dim - margin, view_sy + view_dim - margin);
			const float filterRad = invSmap * clampr(1.1f * ps_r4_native_pcss_softness, 0.5f, 1.8f);
			dst.extra.set(1.0f / _max(innerCos - outerCos, 0.01f), invSmap, filterRad, 0.0012f);
		}

		if (count > 0)
		{
			auto* posRt = targetMain->rt_Position->pSurface ? targetMain->rt_Position->pSurface->renderTarget : nullptr;
			auto* colRt = targetMain->rt_Color->pSurface ? targetMain->rt_Color->pSurface->renderTarget : nullptr;
			if (posRt && colRt)
			{
				targetMain->m_native_lighting->AccumulateShadowedLightsPBR(
					targetMain->m_native_gfx->GetViewContext(),
					gpuLights, count, atlasRt, posRt, colRt,
					*targetMain->m_native_gfx->GetSTBNTex(),
					targetMain->m_native_gfx->GetWidth(),
					targetMain->m_native_gfx->GetHeight());
			}
		}
	}

	void DispatchNativeLightClusters_R5(const xr_vector<light*>& pts, const xr_vector<light*>& spots, const xr_vector<light*>& shadowed)
	{
		if (!ps_r4_native_graphics || !ps_r4_clustered_lights)
			return;
		auto* targetMain = RImplementation.TargetMain;
		if (!targetMain || !targetMain->m_native_gfx || !targetMain->m_native_gfx->HasHiZThisFrame() || !targetMain->m_native_lighting)
			return;

		static xr_vector<SNativeClusterLightGPU> gpuLights;
		gpuLights.clear();
		const Fmatrix& mView = Device.m_rt_view.mView;

		auto pushLight = [&](light* L, bool isSpot, bool isShadowed)
		{
			if (!L || !L->vis.visible || L->range <= 0.1f)
				return;
			if (gpuLights.size() >= CNativeLighting::MAX_CLUSTER_LIGHTS)
				return;
			const float maxC = _max(L->color.r, _max(L->color.g, L->color.b));
			if (maxC <= 0.005f)
				return;

			Fvector vPos, vDir;
			mView.transform_tiny(vPos, L->position);
			mView.transform_dir(vDir, L->direction);
			if (vDir.square_magnitude() > 1e-6f)
				vDir.normalize();
			else
				vDir.set(0.0f, 0.0f, 1.0f);

			SNativeClusterLightGPU g{};
			g.posRange.set(vPos.x, vPos.y, vPos.z, L->range);
			g.colorType.set(L->color.r, L->color.g, L->color.b, isSpot ? 1.0f : 0.0f);
			const float outerCos = isSpot ? _cos(L->cone * 0.5f) : -2.0f;
			const float innerCos = isSpot ? _cos(L->cone * 0.35f) : -1.0f;
			g.dirCone.set(vDir.x, vDir.y, vDir.z, outerCos);
			g.spotExtra.set(1.0f / _max(innerCos - outerCos, 0.01f), L->m_volumetric_intensity, 1.0f, isShadowed ? 1.0f : 0.0f);
			gpuLights.push_back(g);
		};

		for (light* L : pts) pushLight(L, false, false);
		for (light* L : spots) pushLight(L, true, false);
		for (light* L : shadowed)
			pushLight(L, L && L->flags.type == IRender_Light::SPOT, true);

		if (!gpuLights.empty())
		{
			targetMain->m_native_lighting->BuildLightClusters(
				targetMain->m_native_gfx->GetViewContext(),
				gpuLights.data(), static_cast<u32>(gpuLights.size()),
				targetMain->m_native_gfx->GetWidth(),
				targetMain->m_native_gfx->GetHeight());
		}
	}
}

void CRender::init_cacades()
{
	const u32 cascade_count = 3;
	m_sun_cascades.resize(cascade_count);

	const float fBias = -0.0000025f;
	m_sun_cascades[0].reset_chain = true;
	m_sun_cascades[0].size = _max(ps_ssfx_shadow_cascades.x, 8.0f);
	m_sun_cascades[0].bias = m_sun_cascades[0].size * fBias;

	m_sun_cascades[1].size = _max(ps_ssfx_shadow_cascades.y, 20.0f);
	m_sun_cascades[1].bias = m_sun_cascades[1].size * fBias;

	m_sun_cascades[2].size = _max(ps_ssfx_shadow_cascades.z, 60.0f);
	m_sun_cascades[2].bias = m_sun_cascades[2].size * fBias;
	m_cascade2_cache.valid = false;
}

void CRender::render_menu()
{
	if (TargetMain)
		TargetMain->SetActive();

	xrDX12::CDx12Device::Instance().BindBackBuffer();
	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable();

	if (g_pGamePersistent)
		g_pGamePersistent->OnRenderPPUI_main();
}

void CRender::ExtractFrame()
{
	PROF_EVENT("CRender::ExtractFrame", PROF_CAT(Visibility));

	m_rt_extracted = false;
	m_rt_skip_scene = false;
	m_rt_menu_pp = false;
	m_rt_bSUN = FALSE;
	m_rt_svp = false;
	m_rt_far_vista_render_pending = false;

	// Safe quiescent window: drain any deferred light/visual deletions from prior frame
	if (!v_all_lights_dque.empty())
	{
		for (light* L : v_all_lights_dque)
			xr_delete(L);
		v_all_lights_dque.clear();
	}
	if (!m_deferredDeletes.empty())
	{
		for (IRenderVisual* v : m_deferredDeletes)
		{
			if (Models && v)
				Models->Delete(reinterpret_cast<dxRender_Visual*&>(v), FALSE);
		}
		m_deferredDeletes.clear();
	}

	const bool _menu_pp = g_pGamePersistent ? g_pGamePersistent->OnRenderPPUI_query() : false;
	if (_menu_pp)
	{
		m_rt_menu_pp = true;
		m_rt_extracted = true;
		return;
	}

	IMainMenu* pMainMenu = g_pGamePersistent ? g_pGamePersistent->m_pMainMenu : nullptr;
	const bool bMenu = pMainMenu ? pMainMenu->CanSkipSceneRendering() : false;
	if (!(g_pGameLevel && g_hud) || bMenu || !TargetMain)
	{
		m_rt_skip_scene = true;
		m_rt_extracted = true;
		return;
	}

	if (m_bFirstFrameAfterReset)
	{
		for (light* L : v_all_lights)
			if (L) L->m_moving_frames = 0;
		m_bFirstFrameAfterReset = false;
		m_rt_skip_scene = true;
		m_rt_extracted = true;
		return;
	}

	Calculate();

	// Lock optic config for this frame
	Device.m_SecondViewport.LatchOpticConfig(Device.dwFrame, Device.m_SecondViewport.GetSVPSession());

	o.distortion = FALSE;
	light* sunLight = static_cast<light*>(Lights.sun_adapted._get());
	const BOOL bSUN = sunLight && ps_r2_ls_flags.test(R2FLAG_SUN) &&
		(u_diffuse2s(sunLight->color.r, sunLight->color.g, sunLight->color.b) > EPS) && !o.sunstatic;

	// Freeze bone palettes and sync sky textures before Render Thread takes over
	g_rt_bone_arena.begin_frame(Device.dwFrame);
	if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv && g_pGamePersistent->Environment().m_pRender)
	{
		dxEnvironmentRender& envRen = *static_cast<dxEnvironmentRender*>(&*g_pGamePersistent->Environment().m_pRender);
		envRen.SyncSkyTextures(g_pGamePersistent->Environment());
	}

	// Frustum + Sun Cascades + Cached Rain Occlusion + HOM / Intel MOC + Details
	ViewBase.CreateFromMatrix(Device.mFullTransform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	if (bSUN)
		extract_sun_cascades();
	extract_rain_occlusion();
	HOM.MT_RENDER();

	if (Details && psDeviceFlags.is(rsDetails) && !Details->IsMTCalcRegistered())
		Details->MT_CALC();

	// Traverse sectors & capture main render graph (parallel static + dynamic)
	phase = PHASE_NORMAL;
	GMBase.traverse(pLastSector, ViewBase, Device.vCameraPosition, Device.mFullTransform);
	if (ps_r4_parallel_cull && !PortalTraverseDbg_Enabled())
	{
		tbb::task_group static_cull_task;
		static_cull_task.run([this]() { GMBase.r_dsgraph_capture_static(); });
		GMBase.r_dsgraph_capture_dynamic();
		static_cull_task.wait();
	}
	else
	{
		GMBase.r_dsgraph_capture_static();
		GMBase.r_dsgraph_capture_dynamic();
	}

	// Reset per-frame lens state
	{
		auto& vp = Device.m_SecondViewport;
		if (vp.eyepiece.radius > EPS)
		{
			vp.dbg_eyepiece_r = vp.eyepiece.radius;
			vp.dbg_objective_r = vp.objective.radius;
		}
		if (!(Device.true_pip_on && vp.IsSVPActive()))
		{
			vp.dbg_eyepiece_r = 0.f;
			vp.dbg_objective_r = 0.f;
		}
		vp.eyepiece.radius = 0;
		vp.objective.radius = 0;
	}

	bool svp = Device.true_pip_on && Device.m_SecondViewport.IsSVPActive();

	// True PIP session edge & adaptive disc latch (mirrors R4)
	static bool s_prev_svp = false;
	static u32 s_disc_epoch = 0;
	const bool disc_swap = (svp && Device.m_SecondViewport.svp_optic_epoch != s_disc_epoch);
	if ((!svp && s_prev_svp) || disc_swap)
		Device.m_SecondViewport.svp_disc_applied = Device.m_SecondViewport.svp_disc_px;
	s_disc_epoch = Device.m_SecondViewport.svp_optic_epoch;
	const bool svp_edge = (svp != s_prev_svp);
	s_prev_svp = svp;

	if (Device.true_pip_on && g_pGamePersistent &&
		g_pGamePersistent->m_pGShaderConstants->hud_params.y > 0.005f)
		EnsureTargetSVP();
	if (svp_edge)
		ResetSVPHistory();
	if (svp && !TargetSVP)
		svp = false;

	// Extract HUD geometry & derive SVP lens/camera on Main Thread while objects & skeletons are quiescent
	GMBase.r_dsgraph_capture_hud();
	if (Device.true_pip_on)
		GMBase.svp_latch_hud_poses();
	if (scope_svp_enabled || scope_debug >= 2)
		svp_snapshot_hud_geom();

	if (scope_svp_enabled && g_pGamePersistent &&
		(g_pGamePersistent->m_pGShaderConstants->hud_params.y > 0.005f
			|| (g_pGamePersistent->m_pGShaderConstants->hud_params.x > 0.05f
				&& !GMBase.RGraph.mapScopeHUDSorted.empty())))
	{
		deriveScopeLens();
		{
			auto& vp = Device.m_SecondViewport;
			if (vp.eyepiece.radius <= EPS && vp.dbg_eyepiece_r > EPS)
			{
				vp.eyepiece.radius = vp.dbg_eyepiece_r;
				vp.objective.radius = vp.dbg_objective_r;
			}
		}
		if (Device.m_SecondViewport.eyepiece.radius > EPS && TargetSVP && svpCamera())
			ResetSVPHistory();
		Device.m_rt_view.matrices[1] = Device.matrices[1];
		Device.m_rt_view.matrices_previous[1] = Device.matrices_previous[1];
	}

	if (svp)
		EnsureTargetSVP();
	TargetMain->svp_objective_hud_prepare(svp);

	// Capture scene lights & pre-extract shadowed light frustum/graphs on Main Thread (zero CObject reads on RT)
	LP_normal.clear();
	LP_pending.clear();
	GMBase.r_dsgraph_capture_lights();
	extract_lights_shadowmaps(LP_normal);
	extract_lights_shadowmaps(LP_pending);

	phase = PHASE_NORMAL;
	m_rt_bSUN = bSUN;
	m_rt_svp = svp;
	m_rt_extracted = true;
}

void CRender::Render()
{
	// Coupled fallback path: mirror live Device camera into m_rt_view, then run ExtractFrame + RenderSubmit
	Device.m_rt_view.dwWidth = Device.dwWidth;
	Device.m_rt_view.dwHeight = Device.dwHeight;
	Device.m_rt_view.dwFrame = Device.dwFrame;
	Device.m_rt_view.dwTimeGlobal = Device.dwTimeGlobal;
	Device.m_rt_view.fTimeDelta = Device.fTimeDelta;
	Device.m_rt_view.fTimeGlobal = Device.fTimeGlobal;
	Device.m_rt_view.fFOV = Device.fFOV;
	Device.m_rt_view.fASPECT = Device.fASPECT;
	Device.m_rt_view.vCameraPosition = Device.vCameraPosition;
	Device.m_rt_view.vCameraDirection = Device.vCameraDirection;
	Device.m_rt_view.vCameraTop = Device.vCameraTop;
	Device.m_rt_view.vCameraRight = Device.vCameraRight;
	Device.m_rt_view.mView = Device.mView;
	Device.m_rt_view.mInvView = Device.mInvView;
	Device.m_rt_view.mProject = Device.mProject;
	Device.m_rt_view.mInvProject = Device.mInvProject;
	Device.m_rt_view.mProjectHud = Device.mProjectHud;
	Device.m_rt_view.mInvProjectHud = Device.mInvProjectHud;
	Device.m_rt_view.mFullTransform = Device.mFullTransform;
	Device.m_rt_view.mInvFullTransform = Device.mInvFullTransform;
	Device.m_rt_view.mFullTransformHud = Device.mFullTransformHud;
	Device.m_rt_view.mView_prev = Device.mView_prev;
	Device.m_rt_view.mProject_prev = Device.mProject_prev;
	Device.m_rt_view.matrices[0] = Device.matrices[0];
	Device.m_rt_view.matrices[1] = Device.matrices[1];
	Device.m_rt_view.matrices_previous[0] = Device.matrices_previous[0];
	Device.m_rt_view.matrices_previous[1] = Device.matrices_previous[1];
	if (Device.m_pRender)
		Device.m_pRender->SetCacheXform_prev(Device.mView_prev, Device.mProject_prev);

	ExtractFrame();
	RenderSubmit();
}

void CRender::RenderSubmit()
{
	rmNormal();

	if (!m_rt_extracted)
		return;

	if (m_rt_menu_pp)
	{
		render_menu();
		g_rt_bone_arena.end_frame();
		return;
	}

	if (m_rt_skip_scene || !TargetMain)
	{
		if (TargetMain)
			TargetMain->SwitchToDisplayResolution();
		xrDX12::CDx12Device::Instance().BindBackBuffer();
		g_rt_bone_arena.end_frame();
		return;
	}

	const bool svp = m_rt_svp;
	const BOOL bSUN = m_rt_bSUN;
	light* sunLight = static_cast<light*>(Lights.sun_adapted._get());

	auto& dxDev = xrDX12::CDx12Device::Instance();
	dxDev.WriteGpuTimestamp(TS_FrameBegin);

	// 1. Cached top-down rain occlusion depth pass (if pending from ExtractFrame)
	render_rain_occlusion();

	// 2. Main Viewport G-Buffer Pass
	TargetMain->SetActive(true);
	renderGBuffer(!svp, true);
	dxDev.WriteGpuTimestamp(TS_GBuf1End);

	// 3. Optional True PIP SVP G-Buffer Replay
	if (svp && TargetSVP)
	{
		TargetSVP->SetActive(true);
		renderGBuffer(true, true);
		TargetMain->svp_objective_hud_report();
		if (ps_r__svp_corner_mask && !o.dx10_msaa)
			TargetSVP->stamp_svp_corner_mask();
		TargetMain->SetActive(true);
	}

	// 4. Deferred Lighting (Sun Shadow Cascades + Dynamic Lights)
	Device.m_SecondViewport.dual_accum = nullptr;
	if (svp && TargetSVP)
	{
		Device.m_SecondViewport.dual_accum = [this](const std::function<void()>& accum)
		{
			TargetSVP->SetActive(true);
			Device.m_SecondViewport.force_svp_sss = (ps_r__svp_sss_sun != 0);
			accum();
			Device.m_SecondViewport.force_svp_sss = false;
			TargetMain->SetActive(true);
		};
	}

	TargetMain->phase_accumulator_init();
	if (svp && TargetSVP)
	{
		TargetSVP->SetActive(true);
		TargetSVP->phase_accumulator_init();
		TargetMain->SetActive(true);
	}

	if (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels &&
		TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame())
	{
		TargetMain->m_froxels->BeginFrame(TargetMain->m_native_gfx->GetViewContext(), bSUN != 0);
	}
	if (TargetMain->m_native_lighting)
		TargetMain->m_native_lighting->BeginFrame();
	if (svp && TargetSVP && TargetSVP->m_native_lighting)
		TargetSVP->m_native_lighting->BeginFrame();

	if (bSUN)
	{
		render_sun_cascades();

		// Native Compute PCSS Variable-Penumbra Soft Shadows (3+1 cascade STBN bilateral denoise + penumbra apply)
		if (ps_r4_native_graphics && ps_r4_native_pcss && TargetMain->m_native_gfx &&
			TargetMain->m_native_gfx->HasHiZThisFrame() && TargetMain->m_native_lighting &&
			TargetMain->rt_Position && TargetMain->rt_Accumulator)
		{
			auto* posRt = TargetMain->rt_Position->pSurface ? TargetMain->rt_Position->pSurface->renderTarget : nullptr;
			auto* accRt = TargetMain->rt_Accumulator->pSurface ? TargetMain->rt_Accumulator->pSurface->renderTarget : nullptr;
			if (posRt && accRt)
			{
				TargetMain->m_native_lighting->FinalizePCSS(
					TargetMain->m_native_gfx->GetViewContext(), posRt,
					TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
				if (TargetMain->m_native_lighting->HasPCSSThisFrame())
				{
					TargetMain->m_native_lighting->ApplyPCSSToAccumulator(accRt,
						TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
				}
			}
		}

		// Standalone Hi-Z Contact Shadow apply onto direct sun accumulator when no shader pass reads rt_ssfx_sss
		if (ps_r4_native_graphics && ps_r4_native_contact_shadows && !o.ssfx_sss)
		{
			if (TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasContactShadowsThisFrame() &&
				TargetMain->rt_Accumulator && TargetMain->rt_Accumulator->pSurface)
			{
				TargetMain->m_native_gfx->ApplyContactShadowsToAccumulator(
					TargetMain->rt_Accumulator->pSurface->renderTarget,
					TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
			}
			if (svp && TargetSVP && TargetSVP->m_native_gfx && TargetSVP->m_native_gfx->HasContactShadowsThisFrame() &&
				TargetSVP->rt_Accumulator && TargetSVP->rt_Accumulator->pSurface)
			{
				TargetSVP->m_native_gfx->ApplyContactShadowsToAccumulator(
					TargetSVP->rt_Accumulator->pSurface->renderTarget,
					TargetSVP->m_native_gfx->GetWidth(), TargetSVP->m_native_gfx->GetHeight());
			}
		}

		// Native 3D Volumetric Clouds + Moving World-Space Cloud Shadows onto direct sun accumulator
		if (ps_r4_native_graphics && ps_r4_native_clouds && ps_r4_native_cloud_shadows && TargetMain->m_native_gfx)
		{
			TargetMain->m_native_gfx->DispatchCloudsAndShadows(true, false);
			if (TargetMain->m_native_gfx->HasCloudShadowThisFrame())
			{
				const auto cloudShadowBind = TargetMain->m_native_gfx->GetCloudShadowSrvBind();
				if (TargetMain->rt_Accumulator && TargetMain->rt_Position &&
					TargetMain->rt_Accumulator->pSurface && TargetMain->rt_Position->pSurface)
				{
					TargetMain->m_native_gfx->ApplyCloudShadowsToAccumulator(
						TargetMain->rt_Accumulator->pSurface->renderTarget,
						TargetMain->rt_Position->pSurface->renderTarget,
						cloudShadowBind,
						TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
				}
				if (svp && TargetSVP && TargetSVP->m_native_gfx && TargetSVP->m_native_gfx->HasHiZThisFrame() &&
					TargetSVP->rt_Accumulator && TargetSVP->rt_Position &&
					TargetSVP->rt_Accumulator->pSurface && TargetSVP->rt_Position->pSurface)
				{
					TargetSVP->m_native_gfx->ApplyCloudShadowsToAccumulator(
						TargetSVP->rt_Accumulator->pSurface->renderTarget,
						TargetSVP->rt_Position->pSurface->renderTarget,
						cloudShadowBind,
						TargetSVP->m_native_gfx->GetWidth(), TargetSVP->m_native_gfx->GetHeight());
				}
			}
		}
	}

	// Emissive geometry writes directly to accumulator (SVP replay first so main can clear)
	if (svp && TargetSVP && ps_r__svp_emissive)
	{
		TargetSVP->SetActive(true);
		TargetSVP->phase_accumulator();
		RCache.set_xform_project(Device.m_rt_view.mProject);
		RCache.set_xform_view(Device.m_rt_view.mView);
		RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0xff, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
		RCache.set_CullMode(CULL_CCW);
		RCache.set_ColorWriteEnable();
		if (ps_r__svp_cull)
		{
			Fmatrix svp_full;
			svp_full.mul(Device.m_rt_view.matrices[1].mProject, Device.m_rt_view.matrices[1].mView);
			CDSGraphManager::svp_cull_begin(svp_full, true);
		}
		GMBase.r_dsgraph_render_emissive(false);
		CDSGraphManager::svp_cull_end();
		TargetMain->SetActive(true);
	}

	TargetMain->phase_accumulator();
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
	RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0xff, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable();
	GMBase.r_dsgraph_render_emissive(true);
	dxDev.WriteGpuTimestamp(TS_SunEnd);

	// Capture frame light counts before render_lights clears the packages
	const u32 dbgLP = u32(LP_normal.v_point.size() + LP_pending.v_point.size());
	const u32 dbgLS = u32(LP_normal.v_spot.size() + LP_pending.v_spot.size());
	const u32 dbgLSh = u32(LP_normal.v_shadowed.size() + LP_pending.v_shadowed.size());

	// Dynamic lights + Clustered Grid + Shadowed PBR + Froxel dynamic lights
	s_frameClusterPts.clear();
	s_frameClusterSpots.clear();
	s_frameClusterShadowed.clear();
	render_lights(LP_normal);
	render_lights(LP_pending);
	DispatchNativeLightClusters_R5(s_frameClusterPts, s_frameClusterSpots, s_frameClusterShadowed);
	s_frameClusterPts.clear();
	s_frameClusterSpots.clear();
	s_frameClusterShadowed.clear();
	Device.m_SecondViewport.dual_accum = nullptr;
	dxDev.WriteGpuTimestamp(TS_DynLEnd);

	// Solve 3D Froxel Volumetric Fog & Lighting once on TargetMain BEFORE SVP combine
	if (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels)
	{
		const auto windSrv = (TargetMain->m_native_wind && TargetMain->m_native_wind->IsReady())
			? TargetMain->m_native_wind->GetWindFieldSrvBind()
			: xrDX12::NativePass::SSrvBind::Null();
		const Fvector4 windOrigin = (TargetMain->m_native_wind && TargetMain->m_native_wind->IsReady())
			? TargetMain->m_native_wind->GetFieldOriginParams()
			: Fvector4{ 0.f, 0.f, 128.f, 0.f };
		TargetMain->m_froxels->DispatchVolumePasses(windSrv, windOrigin);
	}

	// 5. True PIP SVP Combine + Capture + Hybrid Reflex -> TargetSVP->rt_secondVP
	if (svp && TargetSVP)
	{
		TargetSVP->SetActive(true);
		phase = PHASE_NORMAL;
		TargetSVP->phase_combine();
		TargetSVP->phase_svp_capture();

		Device.m_SecondViewport.svp_reflex_capture_ok = false;
		Device.m_SecondViewport.svp_reflex_capture_epoch = u32(-1);
		Device.m_SecondViewport.svp_reflex_capture_session = 0;
		if (ps_r__svp_reflex_capture)
		{
			Device.m_SecondViewport.svp_reflex_capture_ok = TargetSVP->draw_hybrid_reflex();
			if (Device.m_SecondViewport.svp_reflex_capture_ok)
			{
				Device.m_SecondViewport.svp_reflex_capture_epoch = Device.m_SecondViewport.svp_optic_epoch;
				Device.m_SecondViewport.svp_reflex_capture_session = Device.GetRenderSVPSession();
			}
		}
		TargetMain->SetActive(true);
	}

	// 6. Main Combine + Sky + Forward + True PIP Reticle + Tonemap -> Swapchain Backbuffer
	TargetMain->SetActive(true);
	phase = PHASE_NORMAL;
	TargetMain->phase_combine();
	TargetMain->phase_scope_debug();
	dxDev.WriteGpuTimestamp(TS_Comb2End);

	if (Details)
		Details->details_clear();

	// 7. 3D Active Item & Cam-Attached HUD UI (3D PDA, detectors, wearable devices, backpack UI)
	if (CRenderThread::IsOnRenderThread())
	{
		{
			CHudInitializer initializer(true);
			rmNear();
			UIRender->Replay(2);
			rmNormal();
		}
		{
			CHudInitializer initializer(2);
			rmNear();
			UIRender->Replay(3);
			rmNormal();
		}
	}
	else if (g_hud)
	{
		if (g_hud->RenderActiveItemUIQuery())
			GMBase.r_dsgraph_render_hud_ui();
		if (g_hud->RenderCamAttachedUIQuery())
			GMBase.r_dsgraph_render_cam_ui();
	}

	// Restore backbuffer binding for 2D UI/Console/ImGui
	dxDev.BindBackBuffer();
	g_rt_bone_arena.end_frame();

	// Periodic zero-stall GPU pass timing summary (averaged over completed frames)
	{
		static double s_acc[9]{};
		static u32 s_samples = 0;
		static u32 s_frameCounter = 0;
		double dTot = 0, dG0 = 0, dG1 = 0, dSun = 0, dDyn = 0, dC1 = 0, dFwd = 0, dBlm = 0, dC2 = 0;
		if (dxDev.GetLastGpuTimestampMs(TS_FrameBegin, TS_Comb2End, dTot) &&
			dxDev.GetLastGpuTimestampMs(TS_FrameBegin, TS_GBuf0End, dG0) &&
			dxDev.GetLastGpuTimestampMs(TS_GBuf0End,   TS_GBuf1End, dG1) &&
			dxDev.GetLastGpuTimestampMs(TS_GBuf1End,   TS_SunEnd,   dSun) &&
			dxDev.GetLastGpuTimestampMs(TS_SunEnd,     TS_DynLEnd,  dDyn) &&
			dxDev.GetLastGpuTimestampMs(TS_DynLEnd,    TS_Comb1End, dC1) &&
			dxDev.GetLastGpuTimestampMs(TS_Comb1End,   TS_FwdEnd,   dFwd) &&
			dxDev.GetLastGpuTimestampMs(TS_FwdEnd,     TS_BloomEnd, dBlm) &&
			dxDev.GetLastGpuTimestampMs(TS_BloomEnd,   TS_Comb2End, dC2))
		{
			s_acc[0] += dTot; s_acc[1] += dG0; s_acc[2] += dG1; s_acc[3] += dSun;
			s_acc[4] += dDyn; s_acc[5] += dC1; s_acc[6] += dFwd; s_acc[7] += dBlm; s_acc[8] += dC2;
			++s_samples;
		}
		++s_frameCounter;
		const u32 interval = (dxDev.IsDebugLayerEnabled() || ps_r__gpu_timeline > 0) ? 120u : 300u;
		if (s_samples > 0 && (s_frameCounter == 90u || (s_frameCounter % interval) == 0u))
		{
			const double inv = 1.0 / double(s_samples);
			const auto& be = xrDX12::CDx12Backend::Instance();
			uint64_t vramUsed = 0, vramBudget = 0, upBytes = 0;
			uint32_t upOverflow = 0;
			dxDev.QueryVramBudget(vramUsed, vramBudget);
			xrDX12::CDx12Allocator::Instance().GetFrameUploadUsage(dxDev.GetFrameIndex(), upBytes, upOverflow);
			Msg("* [DX12 GPU] total=%.2fms | GBuf0=%.2f GBuf1=%.2f Sun=%.2f DynL=%.2f Comb1=%.2f Fwd=%.2f Bloom=%.2f Comb2=%.2f | draws=%u prims=%u lights=(p=%u,s=%u,sh=%u) vram=%llu/%lluMB up=%.1fMB(ov=%u)",
				s_acc[0] * inv, s_acc[1] * inv, s_acc[2] * inv, s_acc[3] * inv, s_acc[4] * inv,
				s_acc[5] * inv, s_acc[6] * inv, s_acc[7] * inv, s_acc[8] * inv,
				be.GetFrameDrawCalls(), be.GetFramePrimitives(), dbgLP, dbgLS, dbgLSh,
				static_cast<unsigned long long>(vramUsed >> 20),
				static_cast<unsigned long long>(vramBudget >> 20),
				double(upBytes) / (1024.0 * 1024.0), upOverflow);
			for (double& v : s_acc) v = 0.0;
			s_samples = 0;
		}
	}

	// Optional CLI diagnostic multi-RT dump flag (-dx12autoshot), consumed in dxRenderDeviceRender::End()
	extern bool g_dx12AutoShotArmed;
	static int s_autoShotFrames = 0;
	static bool s_autoShotDone = false;
	if (!s_autoShotDone && strstr(Core.Params, "-dx12autoshot"))
	{
		if (++s_autoShotFrames == 15)
		{
			s_autoShotDone = true;
			g_dx12AutoShotArmed = true;
			Msg("* [DX12 DIAG] frame=%u bSUN=%d sunColor=(%.3f,%.3f,%.3f) sunDir=(%.2f,%.2f,%.2f) cam=(%.1f,%.1f,%.1f) LP_norm=(p=%u,s=%u,sh=%u)",
				Device.m_rt_view.dwFrame, int(bSUN),
				sunLight ? sunLight->color.r : -1.f, sunLight ? sunLight->color.g : -1.f, sunLight ? sunLight->color.b : -1.f,
				sunLight ? sunLight->direction.x : 0.f, sunLight ? sunLight->direction.y : 0.f, sunLight ? sunLight->direction.z : 0.f,
				Device.m_rt_view.vCameraPosition.x, Device.m_rt_view.vCameraPosition.y, Device.m_rt_view.vCameraPosition.z,
				u32(LP_normal.v_point.size()), u32(LP_normal.v_spot.size()), u32(LP_normal.v_shadowed.size()));
		}
	}
}

void CRender::renderGBuffer(bool clearGraph, bool preExtracted)
{
	Device.dwViewport++;
	Device.m_rt_view.dwViewport = Device.dwViewport;

	const bool svp_pass = (Target == TargetSVP) && Device.true_pip_on;
	const bool svp_cull = svp_pass && ps_r__svp_cull;
	Fmatrix svp_full;
	if (svp_pass)
		svp_full.mul(Device.m_rt_view.matrices[1].mProject, Device.m_rt_view.matrices[1].mView);
	if (svp_cull)
		CDSGraphManager::svp_cull_begin(svp_full, svp_cull);
	if (svp_pass && TargetSVP && (ps_r__svp_lod > 0.f || ps_r__svp_cull_ssa > 0.f))
	{
		extern float g_pip_scope_magnification;
		const float mh = float(Device.m_rt_view.dwHeight);
		const float svp_eff = sqrtf(float(TargetSVP->Width) * float(TargetSVP->Height));
		float cov = (mh > 1.f) ? (g_pip_scope_magnification * svp_eff / mh) : 1.f;
		cov *= cov;
		if (cov > 1.f) cov = 1.f;
		if (ps_r__svp_lod > 0.f)
			CDSGraphManager::svp_set_lod_scale(1.f + (cov - 1.f) * ps_r__svp_lod);
		if (ps_r__svp_cull_ssa > 0.f)
			CDSGraphManager::svp_set_ssa_cull(ps_r__svp_cull_ssa, cov);
	}

	phase = PHASE_NORMAL;
	Target->phase_scene_prepare();

	// Part 0: Opaque static + dynamic level geometry (priority 0 only; priority 1 is forward alpha/particles!)
	Target->phase_scene_begin();
	GMBase.r_dsgraph_render_static(0, clearGraph);
	GMBase.r_dsgraph_render_dynamic(0, clearGraph);
	Target->disable_aniso();

	// Legacy 3DSS (r__svpscope 0) depth snapshot for scope Z-write restoration
	if (scope_3D_fake_enabled && Target == TargetMain &&
		!(Device.true_pip_on && Device.IsRenderSVPActive()) &&
		Target->rt_tempzb && Target->rt_tempzb->pSurface && Target->rt_tempzb->pSurface->renderTarget)
	{
		auto& dev = xrDX12::CDx12Device::Instance();
		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		ID3D12Resource* srcDepth = dev.GetMainDepthResource();
		auto* dstRt = Target->rt_tempzb->pSurface->renderTarget;
		if (cmd && srcDepth && dstRt && dstRt->GetResource())
		{
			const D3D12_RESOURCE_DESC sDesc = srcDepth->GetDesc();
			const D3D12_RESOURCE_DESC dDesc = dstRt->GetResource()->GetDesc();
			if (sDesc.Width == dDesc.Width && sDesc.Height == dDesc.Height)
			{
				dev.TransitionTexture(cmd, srcDepth, xrDX12::EResourceState::DepthWrite, xrDX12::EResourceState::CopySrc);
				dstRt->TransitionTo(cmd, xrDX12::EResourceState::CopyDst);
				cmd->CopyResource(dstRt->GetResource(), srcDepth);
				dev.TransitionTexture(cmd, srcDepth, xrDX12::EResourceState::CopySrc, xrDX12::EResourceState::DepthWrite);
				dstRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourcePS);
			}
		}
	}

	// Light visibility capture (main view only; skipped if already captured in ExtractFrame)
	if (Target == TargetMain)
	{
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(TS_GBuf0End);
		Target->phase_occq();
		if (!preExtracted)
		{
			LP_normal.clear();
			LP_pending.clear();
			GMBase.r_dsgraph_capture_lights();
		}
	}

	// Part 1: HUD (player hands, weapons, backpack, optics) + LODs + Grass + Wallmarks
	Target->phase_scene_begin();
	if (Target == TargetMain)
	{
		if (!preExtracted)
		{
			GMBase.r_dsgraph_capture_hud();
			if (Device.true_pip_on)
				GMBase.svp_latch_hud_poses();
			if (scope_svp_enabled || scope_debug >= 2)
				svp_snapshot_hud_geom();
		}

		extern bool g_svp_hud_frozen_pass;
		extern bool g_svp_hud_history_write;
		const bool frozen_was = g_svp_hud_frozen_pass;
		const bool history_was = g_svp_hud_history_write;
		const bool exact_pose = !clearGraph && scope_svp_enabled >= 2
			&& ps_r__svp_weapon_continuity && Device.true_pip_on;
		g_svp_hud_frozen_pass = exact_pose;
		g_svp_hud_history_write = exact_pose;
		GMBase.r_dsgraph_render_hud(clearGraph);
		g_svp_hud_frozen_pass = frozen_was;
		g_svp_hud_history_write = history_was;

		if (!preExtracted && scope_svp_enabled && g_pGamePersistent &&
			(g_pGamePersistent->m_pGShaderConstants->hud_params.y > 0.005f
				|| (g_pGamePersistent->m_pGShaderConstants->hud_params.x > 0.05f
					&& !GMBase.RGraph.mapScopeHUDSorted.empty())))
		{
			deriveScopeLens();
			{
				auto& vp = Device.m_SecondViewport;
				if (vp.eyepiece.radius <= EPS && vp.dbg_eyepiece_r > EPS)
				{
					vp.eyepiece.radius = vp.dbg_eyepiece_r;
					vp.objective.radius = vp.dbg_objective_r;
				}
			}
			if (Device.m_SecondViewport.eyepiece.radius > EPS && TargetSVP && svpCamera())
				ResetSVPHistory();
			Device.m_rt_view.matrices[1] = Device.matrices[1];
			Device.m_rt_view.matrices_previous[1] = Device.matrices_previous[1];
		}

		{
			extern int ps_r__3db_debug;
			extern void ballistics_debug_overlay();
			if (ps_r__3db_debug > 0 && scope_svp_enabled && g_pGamePersistent
				&& g_pGamePersistent->m_pGShaderConstants->hud_params.x > 0.05f
				&& !(Device.m_SecondViewport.eyepiece.radius > EPS && TargetSVP))
				ballistics_debug_overlay();
		}
	}
	else if (svp_pass)
	{
		auto& vp = Device.m_SecondViewport;
		if (scope_svp_enabled >= 2 && vp.eyepiece.radius > EPS && vp.svp_front_use_m > EPS)
		{
			const auto& svp_mat = Device.m_rt_view.matrices[1];
			RCache.set_xform_view(svp_mat.mView);
			RCache.set_xform_project(svp_mat.mProjectHud);
			rmNear();
			extern bool g_svp_hud_frozen_pass;
			extern bool g_svp_hud_history_write;
			extern bool svp_objective_hud_current();
			const bool frozen_was = g_svp_hud_frozen_pass;
			const bool history_was = g_svp_hud_history_write;
			const bool exact_pose = svp_objective_hud_current();
			g_svp_hud_frozen_pass = exact_pose;
			g_svp_hud_history_write = exact_pose;
			GMBase.r_dsgraph_render_hud_svp();
			g_svp_hud_frozen_pass = frozen_was;
			g_svp_hud_history_write = history_was;
			rmNormal();
			RCache.set_xform_project(svp_mat.mProject);
		}
		else
		{
			GMBase.RGraph.mapHUD.clear();
		}
	}

	GMBase.r_dsgraph_render_lods(true, clearGraph);

	if (Details && !(svp_pass && ps_r__svp_skip_grass))
	{
		extern bool g_svp_defer_detail_clear;
		g_svp_defer_detail_clear = (!svp_pass && !clearGraph && !ps_r__svp_skip_grass);
		if (svp_pass)
			Details->hw_Run_Begin_Scope(svp_full);
		Details->Render();
		if (svp_pass)
			Details->hw_Run_End();
		g_svp_defer_detail_clear = false;
	}

	Target->phase_scene_end();

	if (svp_cull)
		CDSGraphManager::svp_cull_end();
	if (svp_pass)
	{
		CDSGraphManager::svp_set_lod_scale(1.f);
		CDSGraphManager::svp_set_ssa_cull(0.f, 1.f);
	}

	if (Wallmarks)
	{
		Target->phase_wallmarks();
		Wallmarks->Render();
	}

	// Update per-viewport previous/current matrices for SSR/SSDO/motion reprojection
	{
		static Fmatrix mm_saved_viewproj = Fidentity;
		if (!Device.m_SecondViewport.IsSVPFrame())
		{
			Target->Matrix_previous.mul(mm_saved_viewproj, Device.m_rt_view.mInvView);
			Target->Matrix_current.set(Device.m_rt_view.mProject);
			mm_saved_viewproj.set(Device.m_rt_view.mFullTransform);
		}
		else if (svp_pass)
		{
			Fmatrix svp_prev_full, svp_inv_view, svp_prev_inv_view;
			svp_prev_full.mul(Device.m_rt_view.matrices_previous[1].mProject, Device.m_rt_view.matrices_previous[1].mView);
			svp_inv_view.invert(Device.m_rt_view.matrices[1].mView);
			Target->Matrix_previous.mul(svp_prev_full, svp_inv_view);
			Target->Matrix_current.set(Device.m_rt_view.matrices[1].mProject);
			svp_prev_inv_view.invert(Device.m_rt_view.matrices_previous[1].mView);
			Target->Position_previous.set(svp_prev_inv_view.c);
		}
	}

	// Native DX12 Tier 0: HUD Mask Stamp + Hi-Z Depth Pyramid + GPU Wind + In-Place Wetness/Puddles + Contact Shadows
	const bool allow_contact_vp = (!svp_pass || ps_r__svp_sss_sun != 0);
	if (ps_r4_native_graphics && Target->m_native_gfx && Target->rt_Position && Target->rt_Position->pSurface)
	{
		auto* posRt = Target->rt_Position->pSurface->renderTarget;
		auto* colRt = (Target->rt_Color && Target->rt_Color->pSurface) ? Target->rt_Color->pSurface->renderTarget : nullptr;
		auto* mvRt = (Target->rt_ssfx_motion_vectors && Target->rt_ssfx_motion_vectors->pSurface)
			? Target->rt_ssfx_motion_vectors->pSurface->renderTarget : nullptr;

		if (!svp_pass && mvRt && Target->baseZB)
			Target->m_native_gfx->StampHudMask(mvRt, Target->baseZB, Target->Width, Target->Height);

		Target->m_native_gfx->BuildHiZPyramid(posRt, Target->Width, Target->Height, svp_pass);

		if (!svp_pass && Target->m_native_wind && Target->m_native_gfx->HasHiZThisFrame())
			Target->m_native_wind->Update(Target->m_native_gfx->GetViewContext());

		if (ps_r4_native_wetness && colRt && Target->m_native_gfx->HasHiZThisFrame())
		{
			const auto rainOccBind = (TargetMain && TargetMain->m_native_gfx)
				? TargetMain->m_native_gfx->GetRainOccSrvBind() : xrDX12::NativePass::SSrvBind::Null();
			const Fmatrix& rainOccVp = (TargetMain && TargetMain->m_native_gfx)
				? TargetMain->m_native_gfx->GetRainOcclusionViewProj() : Fidentity;
			const bool rainOccOk = (TargetMain && TargetMain->m_native_gfx)
				? TargetMain->m_native_gfx->HasRainOcclusion() : false;
			Target->m_native_gfx->DispatchAndApplyWetness(
				posRt, colRt, mvRt, rainOccBind, rainOccVp, rainOccOk,
				Target->Width, Target->Height, svp_pass);
		}

		if (ps_r4_native_contact_shadows && allow_contact_vp && Target->m_native_gfx->HasHiZThisFrame())
		{
			const bool sunActive = ps_r2_ls_flags.test(R2FLAG_SUN) && Lights.sun_adapted != nullptr;
			Target->m_native_gfx->DispatchContactShadows(posRt, mvRt, sunActive, svp_pass);
			if (Target->m_native_gfx->HasContactShadowsThisFrame() && o.ssfx_sss &&
				Target->rt_ssfx_sss && Target->rt_ssfx_sss->pSurface)
			{
				Target->m_native_gfx->ExportContactShadows(
					Target->rt_ssfx_sss->pSurface->renderTarget, Target->Width, Target->Height);
			}
		}
	}
}

void CRender::render_forward()
{
	phase = PHASE_NORMAL;
	RImplementation.o.distortion = RImplementation.o.distortion_enabled;
	const bool fwd_clear = svp_clear_shared_list(true);

	// Priority-1 alpha/particles (campfire flames, smoke, glass) + strict-sorted + Rain + HUD
	// (Water is rendered just before forward pass inside phase_combine via Native PBR Water or fallback;
	//  3DSS / True PIP scopes & reflex sights are composited in phase_3DSSReticle inside phase_combine)
	GMBase.r_dsgraph_render_static(1, fwd_clear);
	GMBase.r_dsgraph_render_dynamic(1, fwd_clear);
	GMBase.fade_render();
	GMBase.r_dsgraph_render_sorted(false);

	// Rain & weather effects
	if (g_pGamePersistent)
		g_pGamePersistent->Environment().RenderLast();

	// HUD sorted translucents
	GMBase.r_dsgraph_render_sorted_hud();

	RImplementation.o.distortion = FALSE;
}

void CRender::render_Reticle()
{
	if (!Target || Target != TargetMain)
		return;
	GMBase.r_dsgraph_render_ScopeSorted();
}

// ----------------------------------------------------------------------------
// 3-Cascade Directional Sun Shadows (Extracted on Main Thread, Drawn on RT)
// ----------------------------------------------------------------------------
void CRender::extract_sun_cascades()
{
	if (m_sun_cascades.empty())
		init_cacades();

	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	// Prepare all 3 sun cascades on Main Thread (PHASE_SMAP selects E[SE_R2_SHADOW]; parallel via TBB)
	const u32 savedPhase = phase;
	phase = PHASE_SMAP;
	if (ps_r4_parallel_cull && m_sun_cascades.size() == 3)
	{
		tbb::task_group tg;
		for (u32 i = 0; i < 3; ++i)
			tg.run([this, i]() { prepare_sun_cascade(i); });
		tg.wait();
	}
	else
	{
		for (u32 i = 0; i < m_sun_cascades.size(); ++i)
			prepare_sun_cascade(i);
	}
	phase = savedPhase;

	m_rt_far_vista_render_pending = false;
	if (ps_r4_native_graphics && ps_r4_native_pcss && ps_r4_native_far_shadows &&
		TargetMain->rt_smap_depth_vista && TargetMain->rt_smap_depth_vista->pSurface)
	{
		m_rt_far_vista_render_pending = prepare_far_vista_cascade();
	}
}

bool CRender::prepare_sun_cascade(u32 cascade_ind)
{
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || cascade_ind >= m_sun_cascades.size())
		return false;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const float halfSize = cascade.size * 0.5f;
	const float smapRes = float(o.smapsize ? o.smapsize : 2048u);

	Fvector L_dir = fuckingsun->direction;
	L_dir.normalize();
	Fvector L_up{ 0.0f, 1.0f, 0.0f };
	if (_abs(L_dir.dotproduct(L_up)) > 0.99f)
		L_up.set(0.0f, 0.0f, 1.0f);
	Fvector L_right;
	L_right.crossproduct(L_up, L_dir).normalize();
	L_up.crossproduct(L_dir, L_right).normalize();

	Fvector center = Device.vCameraPosition;
	center.mad(Device.vCameraDirection, halfSize * 0.4f);

	const float worldUnitsPerTexel = cascade.size / smapRes;
	Fmatrix mLightView;
	mLightView.build_camera_dir(center, L_dir, L_up);
	Fvector lsOrigin;
	mLightView.transform_tiny(lsOrigin, Fvector{ 0, 0, 0 });
	const float snapX = floorf(lsOrigin.x / worldUnitsPerTexel) * worldUnitsPerTexel - lsOrigin.x;
	const float snapY = floorf(lsOrigin.y / worldUnitsPerTexel) * worldUnitsPerTexel - lsOrigin.y;
	center.mad(L_right, -snapX);
	center.mad(L_up, -snapY);

	const bool useFarCacheRt = (cascade_ind == 2) && (TargetMain && TargetMain->rt_smap_depth_far != nullptr);
	const u32 cacheCadence = (ps_r4_sun_cascade_cache <= 0) ? 1u : (ps_r4_sun_cascade_cache == 1 ? 4u : u32(ps_r4_sun_cascade_cache));

	bool reuseCachedFar = false;
	if (useFarCacheRt && cacheCadence > 1 && m_cascade2_cache.valid)
	{
		const u32 age = Device.dwFrame - m_cascade2_cache.last_frame;
		const float camDistSq = m_cascade2_cache.cam_pos.distance_to_sqr(Device.vCameraPosition);
		const float dirDot = m_cascade2_cache.cam_dir.dotproduct(Device.vCameraDirection);
		const float sunDot = m_cascade2_cache.sun_dir.dotproduct(L_dir);
		if (age < cacheCadence && camDistSq < 4.0f && dirDot > 0.998f && sunDot > 0.9999f)
			reuseCachedFar = true;
	}

	m_rt_sun_cascade_reused[cascade_ind] = reuseCachedFar;
	if (reuseCachedFar)
	{
		cascade.xform = m_cascade2_cache.xform;
		return false;
	}

	const float upstreamDist = _max(cascade.size * 1.5f, 320.0f);
	const float downstreamDist = _max(cascade.size * 1.0f, 80.0f);
	const float depthRange = upstreamDist + downstreamDist;
	Fvector lightPos = center;
	lightPos.mad(L_dir, -upstreamDist);

	const float recvHalfDepth = _max(halfSize * 1.5f, 25.0f);
	const float invDepthSpan = 1.0f / _max(depthRange - 0.1f, 1.0f);
	const float zNearRecv = clampr((upstreamDist - recvHalfDepth - 0.1f) * invDepthSpan, 0.0f, 0.95f);
	const float zFarRecv = clampr((upstreamDist + recvHalfDepth - 0.1f) * invDepthSpan, zNearRecv + 0.05f, 1.0f);
	if (cascade_ind < 3u)
		m_sun_cascade_zrecv[cascade_ind].set(zNearRecv, zFarRecv);

	mLightView.build_camera_dir(lightPos, L_dir, L_up);
	Fmatrix mLightProj;
	mLightProj.build_projection_ortho(cascade.size, cascade.size, 0.1f, depthRange);

	Fmatrix mCombined;
	mCombined.mul(mLightProj, mLightView);
	cascade.xform = mCombined;
	cascade.cull_xform = mCombined;
	m_rt_sun_light_view[cascade_ind] = mLightView;
	m_rt_sun_light_proj[cascade_ind] = mLightProj;

	// Build frustum and capture shadow casters (PHASE_SMAP selects E[SE_R2_SHADOW])
	CFrustum cullFrustum;
	cullFrustum.CreateFromMatrix(mCombined, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	cascade.GMCascade.clear();
	cascade.GMCascade.traverse(pOutdoorSector ? pOutdoorSector : pLastSector, cullFrustum, lightPos, mCombined);
	cascade.GMCascade.r_dsgraph_capture_static();
	cascade.GMCascade.r_dsgraph_capture_dynamic();

	if (useFarCacheRt)
	{
		m_cascade2_cache.valid = true;
		m_cascade2_cache.last_frame = Device.dwFrame;
		m_cascade2_cache.xform = mCombined;
		m_cascade2_cache.cam_pos = Device.vCameraPosition;
		m_cascade2_cache.cam_dir = Device.vCameraDirection;
		m_cascade2_cache.sun_dir = L_dir;
	}
	return true;
}

void CRender::draw_sun_cascade_smap(u32 cascade_ind)
{
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || cascade_ind >= m_sun_cascades.size())
		return;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const u32 subPhase = (cascade_ind == 0) ? SE_SUN_NEAR : (cascade_ind == 1 ? SE_SUN_MIDDLE : SE_SUN_FAR);
	const bool useFarCacheRt = (cascade_ind == 2) && (TargetMain->rt_smap_depth_far != nullptr);

	fuckingsun->X.D.combine = cascade.xform;
	fuckingsun->X.D.minX = 0;
	fuckingsun->X.D.maxX = int(o.smapsize);
	fuckingsun->X.D.minY = 0;
	fuckingsun->X.D.maxY = int(o.smapsize);
	fuckingsun->X.D.transluent = FALSE;

	if (m_rt_sun_cascade_reused[cascade_ind])
		return;

	phase = PHASE_SMAP;
	ref_rt& smapTarget = useFarCacheRt ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
	xrDX12::CDx12Backend::Instance().ResetScissor();
	TargetMain->phase_smap_spot_clear(smapTarget);
	TargetMain->phase_smap_direct(fuckingsun, smapTarget, subPhase);
	RCache.set_CullMode(CULL_CCW);
	RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(m_rt_sun_light_view[cascade_ind]);
	RCache.set_xform_project(m_rt_sun_light_proj[cascade_ind]);
	cascade.GMCascade.r_dsgraph_render_static(0, true);
	cascade.GMCascade.r_dsgraph_render_dynamic(0, true);
	RCache.arm_smap_null_ps(false);
}

void CRender::render_sun_cascades()
{
	if (m_sun_cascades.empty())
		init_cacades();

	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	for (u32 i = 0; i < m_sun_cascades.size(); ++i)
		render_sun_cascade(i);

	// 4th Far Vista Sun Cascade (160m-480m static vista shadows, 8-frame cached) for Native PCSS
	if (ps_r4_native_graphics && ps_r4_native_pcss && ps_r4_native_far_shadows &&
		TargetMain && TargetMain->rt_smap_depth_vista && TargetMain->rt_smap_depth_vista->pSurface &&
		TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() &&
		TargetMain->m_native_lighting && TargetMain->rt_Position && TargetMain->rt_Position->pSurface &&
		TargetMain->m_native_gfx->GetSTBNTex())
	{
		if (m_rt_far_vista_render_pending)
		{
			draw_far_vista_cascade_smap();
			m_rt_far_vista_render_pending = false;
		}
		if (m_far_vista_cache.valid)
		{
			const Fmatrix mTexelAdjust = {
				0.5f, 0.0f, 0.0f, 0.0f,
				0.0f, -0.5f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				0.5f, 0.5f, 0.0f, 1.0f
			};
			Fmatrix mShadowVista, mShadowPrev;
			mShadowVista.mul(mTexelAdjust, m_far_vista_cascade.xform);
			mShadowPrev.mul(mTexelAdjust, m_sun_cascades.back().xform);
			TargetMain->m_native_lighting->AccumulateSunCascadePCSS(
				TargetMain->m_native_gfx->GetViewContext(),
				3u, TargetMain->rt_smap_depth_vista->pSurface->renderTarget, 1024u,
				mShadowVista, mShadowPrev, m_far_vista_cascade.bias, m_far_vista_cascade.size,
				TargetMain->rt_Position->pSurface->renderTarget,
				*TargetMain->m_native_gfx->GetSTBNTex(),
				TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
		}
	}

	// Advance light stencil marker so dynamic lights don't collide with sun stencil mask
	if (TargetMain)
		TargetMain->increment_light_marker();
	if (TargetSVP && Device.true_pip_on && Device.m_SecondViewport.IsSVPActive())
		TargetSVP->increment_light_marker();

	// Restore main camera matrices
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
	phase = PHASE_NORMAL;
}

void CRender::render_sun_cascade(u32 cascade_ind)
{
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || cascade_ind >= m_sun_cascades.size())
		return;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const u32 subPhase = (cascade_ind == 0) ? SE_SUN_NEAR : (cascade_ind == 1 ? SE_SUN_MIDDLE : SE_SUN_FAR);
	const bool useFarCacheRt = (cascade_ind == 2) && (TargetMain->rt_smap_depth_far != nullptr);

	draw_sun_cascade_smap(cascade_ind);

	// Restore camera matrices and evaluate Native Froxels + PCSS for this cascade, then accumulate sun cascade
	phase = PHASE_NORMAL;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);

	{
		ref_rt& smapTarget = useFarCacheRt ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
		auto* smapRt = (smapTarget && smapTarget->pSurface) ? smapTarget->pSurface->renderTarget : nullptr;
		if (smapRt && ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels)
		{
			const float zMin = (cascade_ind == 0) ? 0.0f : m_sun_cascades[cascade_ind - 1].size * 0.45f;
			const float zMax = (cascade_ind == m_sun_cascades.size() - 1) ? ps_r4_volumetric_range : cascade.size * 0.45f;
			TargetMain->m_froxels->EvaluateSunCascade(cascade_ind, smapRt, cascade.xform, zMin, zMax, float(o.smapsize), cascade.bias);
		}
		if (smapRt && ps_r4_native_graphics && ps_r4_native_pcss &&
			TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() &&
			TargetMain->m_native_lighting && TargetMain->rt_Position && TargetMain->rt_Position->pSurface &&
			TargetMain->m_native_gfx->GetSTBNTex())
		{
			const Fmatrix mTexelAdjust = {
				0.5f, 0.0f, 0.0f, 0.0f,
				0.0f, -0.5f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				0.5f, 0.5f, 0.0f, 1.0f
			};
			Fmatrix mShadowCur, mShadowPrev;
			mShadowCur.mul(mTexelAdjust, cascade.xform);
			if (cascade_ind > 0)
				mShadowPrev.mul(mTexelAdjust, m_sun_cascades[cascade_ind - 1].xform);
			else
				mShadowPrev = mShadowCur;

			TargetMain->m_native_lighting->AccumulateSunCascadePCSS(
				TargetMain->m_native_gfx->GetViewContext(),
				cascade_ind, smapRt, o.smapsize,
				mShadowCur, mShadowPrev, cascade.bias, cascade.size,
				TargetMain->rt_Position->pSurface->renderTarget,
				*TargetMain->m_native_gfx->GetSTBNTex(),
				TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
		}
	}

	Fmatrix xformPrev = (cascade_ind > 0) ? m_sun_cascades[cascade_ind - 1].xform : cascade.xform;
	auto doAccum = [&]()
	{
		if (useFarCacheRt && TargetMain->rt_smap_depth_far->pTexture)
			RCache.override_Texture(r2_RT_smap_depth, TargetMain->rt_smap_depth_far->pTexture);
		Target->accum_direct_cascade(subPhase, cascade.xform, xformPrev, cascade.bias);
		if (useFarCacheRt && TargetMain->rt_smap_depth && TargetMain->rt_smap_depth->pTexture)
			RCache.override_Texture(r2_RT_smap_depth, TargetMain->rt_smap_depth->pTexture);
	};

	TargetMain->SetActive();
	doAccum();
	if (Device.m_SecondViewport.dual_accum)
		Device.m_SecondViewport.dual_accum(doAccum);
}

void CRender::render_smap_direct(Fmatrix& /*mCombined*/) {}

bool CRender::prepare_far_vista_cascade()
{
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth_vista)
		return false;

	Fvector L_dir = fuckingsun->direction;
	L_dir.normalize();

	if (m_far_vista_cache.valid)
	{
		const u32 age = Device.dwFrame - m_far_vista_cache.last_frame;
		const float camDistSq = m_far_vista_cache.cam_pos.distance_to_sqr(Device.vCameraPosition);
		const float sunDot = m_far_vista_cache.sun_dir.dotproduct(L_dir);
		if (age < 8u && camDistSq < 144.0f && sunDot > 0.9997f)
		{
			m_far_vista_cascade.xform = m_far_vista_cache.xform;
			return false;
		}
	}

	constexpr float kVistaSize = 480.0f;
	constexpr float kVistaRes = 1024.0f;
	m_far_vista_cascade.size = kVistaSize;
	m_far_vista_cascade.bias = kVistaSize * -0.0000025f;

	Fvector L_up{ 0.0f, 1.0f, 0.0f };
	if (_abs(L_dir.dotproduct(L_up)) > 0.99f)
		L_up.set(0.0f, 0.0f, 1.0f);
	Fvector L_right;
	L_right.crossproduct(L_up, L_dir).normalize();
	L_up.crossproduct(L_dir, L_right).normalize();

	Fvector center = Device.vCameraPosition;
	center.mad(Device.vCameraDirection, kVistaSize * 0.25f);

	const float worldUnitsPerTexel = kVistaSize / kVistaRes;
	Fmatrix mLightView;
	mLightView.build_camera_dir(center, L_dir, L_up);
	Fvector lsOrigin;
	mLightView.transform_tiny(lsOrigin, Fvector{ 0, 0, 0 });
	const float snapX = floorf(lsOrigin.x / worldUnitsPerTexel) * worldUnitsPerTexel - lsOrigin.x;
	const float snapY = floorf(lsOrigin.y / worldUnitsPerTexel) * worldUnitsPerTexel - lsOrigin.y;
	center.mad(L_right, -snapX);
	center.mad(L_up, -snapY);

	const float upstreamDist = 480.0f;
	const float downstreamDist = 320.0f;
	Fvector lightPos = center;
	lightPos.mad(L_dir, -upstreamDist);

	mLightView.build_camera_dir(lightPos, L_dir, L_up);
	Fmatrix mLightProj;
	mLightProj.build_projection_ortho(kVistaSize, kVistaSize, 0.5f, upstreamDist + downstreamDist);

	Fmatrix mCombined;
	mCombined.mul(mLightProj, mLightView);
	m_far_vista_cascade.xform = mCombined;
	m_far_vista_cascade.cull_xform = mCombined;

	const u32 savedPhase = phase;
	phase = PHASE_SMAP;
	CFrustum vistaFrustum;
	vistaFrustum.CreateFromMatrix(mCombined, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	m_far_vista_cascade.GMCascade.clear();
	m_far_vista_cascade.GMCascade.traverse(pOutdoorSector ? pOutdoorSector : pLastSector, vistaFrustum, lightPos, mCombined);
	m_far_vista_cascade.GMCascade.r_dsgraph_capture_static();
	phase = savedPhase;

	m_far_vista_cache.valid = true;
	m_far_vista_cache.last_frame = Device.dwFrame;
	m_far_vista_cache.xform = mCombined;
	m_far_vista_cache.cam_pos = Device.vCameraPosition;
	m_far_vista_cache.cam_dir = Device.vCameraDirection;
	m_far_vista_cache.sun_dir = L_dir;
	return true;
}

void CRender::draw_far_vista_cascade_smap()
{
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth_vista)
		return;

	const u32 savedPhase = phase;
	phase = PHASE_SMAP;

	xrDX12::CDx12Backend::Instance().ResetScissor();
	TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth_vista);
	TargetMain->phase_smap_direct(fuckingsun, TargetMain->rt_smap_depth_vista, SE_SUN_FAR);
	RCache.set_CullMode(CULL_CCW);
	RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Fidentity);
	RCache.set_xform_project(m_far_vista_cascade.xform);
	m_far_vista_cascade.GMCascade.r_dsgraph_render_static(0, true);
	RCache.arm_smap_null_ps(false);

	phase = savedPhase;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
}

void CRender::extract_rain_occlusion()
{
	m_rain_occ_render_pending = false;

	if (!ps_r4_native_graphics || (!ps_r4_native_wetness && !ps_r4_native_rain && !ps_r4_native_water))
		return;
	if (!pOutdoorSector || ps_ssfx_is_underground != 0 || !g_pGamePersistent || !g_pGamePersistent->Environment().CurrentEnv)
		return;

	const float rainDens = g_pGamePersistent->Environment().CurrentEnv->rain_density;
	const float wetFactor = (ps_r4_native_wetness_override >= 0.0f)
		? ps_r4_native_wetness_override
		: g_pGamePersistent->Environment().wetness_factor;
	if (rainDens < 0.005f && wetFactor < 0.003f)
		return;

	const Fvector cam = Device.vCameraPosition;
	if (m_rain_occ_valid)
	{
		const float dx = cam.x - m_rain_occ_cam_pos.x;
		const float dz = cam.z - m_rain_occ_cam_pos.z;
		const float dy = _abs(cam.y - m_rain_occ_cam_pos.y);
		if ((dx * dx + dz * dz) < 9.0f && dy < 6.0f)
			return;
	}

	constexpr float kBoxSize = 120.0f;
	constexpr float kTexelWorld = kBoxSize / float(CNativeGraphics::RAIN_OCC_RES);
	const float snapX = floorf(cam.x / kTexelWorld) * kTexelWorld;
	const float snapZ = floorf(cam.z / kTexelWorld) * kTexelWorld;
	const float snapY = floorf(cam.y * 0.5f) * 2.0f;

	Fvector eyePos{ snapX, snapY + 120.0f, snapZ };
	Fvector lookDir{ 0.0f, -1.0f, 0.0f };
	Fvector upDir{ 0.0f, 0.0f, 1.0f };

	Fmatrix mView, mProj;
	mView.build_camera_dir(eyePos, lookDir, upDir);
	mProj.build_projection_ortho(kBoxSize, kBoxSize, 0.5f, 200.0f);
	m_rain_occ_vp.mul(mProj, mView);

	CFrustum rainFrustum;
	rainFrustum.CreateFromMatrix(m_rain_occ_vp, FRUSTUM_P_LRTB + FRUSTUM_P_NEAR + FRUSTUM_P_FAR);

	const u32 savedPhase = phase;
	phase = PHASE_SMAP;
	GMRainWet.clear();
	GMRainWet.traverse(pOutdoorSector, rainFrustum, eyePos, m_rain_occ_vp);
	GMRainWet.r_dsgraph_capture_static();
	phase = savedPhase;

	m_rain_occ_cam_pos = cam;
	m_rain_occ_valid = true;
	m_rain_occ_render_pending = true;
}

void CRender::render_rain_occlusion()
{
	if (!m_rain_occ_render_pending)
		return;
	m_rain_occ_render_pending = false;

	if (!TargetMain || !TargetMain->m_native_gfx)
		return;

	ID3DDepthStencilView* rainDsv = TargetMain->m_native_gfx->EnsureRainOcclusionTarget();
	if (!rainDsv)
		return;

	const bool hasStatic =
		!GMRainWet.RGraph.mapStaticPasses[0][0].empty() ||
		!GMRainWet.RGraph.mapStaticPasses[1][0].empty() ||
		!GMRainWet.RGraph.mapStaticSorted.Sorted.empty();

	const u32 savedPhase = phase;
	phase = PHASE_SMAP;

	TargetMain->u_setrt(CNativeGraphics::RAIN_OCC_RES, CNativeGraphics::RAIN_OCC_RES,
		nullptr, nullptr, nullptr, rainDsv);
	TargetMain->clear_dsv(rainDsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	if (hasStatic)
	{
		RCache.set_Stencil(FALSE);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_ColorWriteEnable(FALSE);
		RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(Fidentity);
		RCache.set_xform_project(m_rain_occ_vp);
		GMRainWet.r_dsgraph_render_static(0, true);
		RCache.arm_smap_null_ps(false);
	}

	RCache.set_ZB(nullptr);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable();
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
	rmNormal();

	phase = savedPhase;
	TargetMain->m_native_gfx->SetRainOcclusionState(m_rain_occ_vp, true);
}

void CRender::shadowmap_sun_cascades() {}
void CRender::shadowmap_sun_cascade(u32 /*cascade_ind*/) {}

// ----------------------------------------------------------------------------
// Dynamic Lights (Extracted on Main Thread, Drawn on RT)
// ----------------------------------------------------------------------------
void CRender::extract_lights_shadowmaps(light_Package& LP)
{
	// Precompute transforms for all unshadowed lights on Main Thread
	for (light* L : LP.v_point)
	{
		if (L && ViewBase.testSphere_dirty(L->position, L->range))
			L->xform_calc();
	}
	for (light* L : LP.v_spot)
	{
		if (L && ViewBase.testSphere_dirty(L->position, L->range))
			L->xform_calc();
	}

	if (LP.v_shadowed.empty() || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	const Fvector camPos = Device.vCameraPosition;
	std::stable_sort(LP.v_shadowed.begin(), LP.v_shadowed.end(), [&camPos](const light* a, const light* b)
	{
		if (!a || !b) return a != nullptr;
		const float da = a->position.distance_to_sqr(camPos);
		const float db = b->position.distance_to_sqr(camPos);
		if (da != db) return da < db;
		return a < b;
	});

	auto isLightConeVisible = [this](light* L) -> bool
	{
		if (!ViewBase.testSphere_dirty(L->position, L->range))
			return false;
		if (L->flags.type == IRender_Light::OMNIPART || L->flags.type == IRender_Light::SPOT)
		{
			const float halfCone = clampr(L->cone * 0.5f, 0.05f, 1.45f);
			const float extent = tanf(halfCone) * L->range;
			Fvector dir = L->direction;
			if (dir.square_magnitude() < EPS_S) return true;
			dir.normalize();
			Fvector right = L->right;
			if (right.square_magnitude() < EPS_S)
			{
				Fvector tmpUp{ 0.0f, 1.0f, 0.0f };
				if (_abs(dir.dotproduct(tmpUp)) > 0.99f) tmpUp.set(0.0f, 0.0f, 1.0f);
				right.crossproduct(tmpUp, dir).normalize();
			}
			else
			{
				right.normalize();
			}
			Fvector up;
			up.crossproduct(dir, right).normalize();

			Fbox bb;
			bb.invalidate();
			bb.modify(L->position);
			Fvector baseCenter = L->position;
			baseCenter.mad(dir, L->range);
			for (int sx = -1; sx <= 1; sx += 2)
			{
				for (int sy = -1; sy <= 1; sy += 2)
				{
					Fvector c = baseCenter;
					c.mad(right, float(sx) * extent);
					c.mad(up, float(sy) * extent);
					bb.modify(c);
				}
			}
			u32 mask = 0xff;
			if (ViewBase.testAABB(bb.data(), mask) == fcvNone)
				return false;
		}
		return true;
	};

	LP_smap_pool.initialize(o.smapsize);
	const u32 savedPhase = phase;
	phase = PHASE_SMAP;
	constexpr u32 kMaxShadowedLightsPerFrame = 24;
	u32 renderedShadows = 0;

	xr_vector<light*> activeLights;
	activeLights.reserve(kMaxShadowedLightsPerFrame);

	for (light* L : LP.v_shadowed)
	{
		if (!L) continue;
		L->X.S.size = 0;
		L->xform_calc();
		if (renderedShadows >= kMaxShadowedLightsPerFrame)
			continue;
		if (!isLightConeVisible(L))
			continue;
		L->optimize_smap_size();
		SMAP_Rect rect;
		if (!LP_smap_pool.push(rect, L->X.S.size))
		{
			L->X.S.size = 0;
			continue;
		}
		L->X.S.posX = rect.min.x;
		L->X.S.posY = rect.min.y;
		++renderedShadows;
		activeLights.push_back(L);
	}

	auto cullLight = [this](light* L)
	{
		CFrustum lightFrustum;
		lightFrustum.CreateFromMatrix(L->X.S.combine, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
		L->GMLight.clear();
		CSector* startSec = pLastSector;
		L->GMLight.traverse(startSec, lightFrustum, L->position, L->X.S.combine);
		L->GMLight.r_dsgraph_capture_static();
		L->GMLight.r_dsgraph_capture_dynamic();
	};

	if (ps_r4_parallel_cull && activeLights.size() >= 2)
	{
		tbb::task_group tg;
		for (light* L : activeLights)
			tg.run([L, &cullLight]() { cullLight(L); });
		tg.wait();
	}
	else
	{
		for (light* L : activeLights)
			cullLight(L);
	}

	phase = savedPhase;
}

void CRender::render_lights_shadowmaps(light_Package& LP)
{
	if (LP.v_shadowed.empty() || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth);

	phase = PHASE_SMAP;
	RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);

	for (light* L : LP.v_shadowed)
	{
		if (!L || L->X.S.size == 0)
			continue;
		TargetMain->phase_smap_spot(L);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(L->X.S.view);
		RCache.set_xform_project(L->X.S.project);
		L->GMLight.r_dsgraph_render_static(0, true);
		L->GMLight.r_dsgraph_render_dynamic(0, true);
	}
	RCache.arm_smap_null_ps(false);
	xrDX12::CDx12Backend::Instance().ResetScissor();

	phase = PHASE_NORMAL;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
}

void CRender::render_lights(light_Package& LP)
{
	// Feed Native Contact Shadows & Froxels & Clustered light lists before LP vectors are cleared
	if (ps_r4_native_graphics && TargetMain)
	{
		if (TargetMain->m_native_gfx)
		{
			TargetMain->m_native_gfx->ConsiderDynamicLightList(LP.v_shadowed, 2.0f);
			TargetMain->m_native_gfx->ConsiderDynamicLightList(LP.v_spot, 1.4f);
			TargetMain->m_native_gfx->ConsiderDynamicLightList(LP.v_point, 1.0f);
		}
		if (ps_r4_volumetric_froxels && TargetMain->m_froxels)
			TargetMain->m_froxels->CollectDynamicLights(LP.v_point, LP.v_spot);

		for (light* L : LP.v_point)    if (L) s_frameClusterPts.push_back(L);
		for (light* L : LP.v_spot)     if (L) s_frameClusterSpots.push_back(L);
		for (light* L : LP.v_shadowed) if (L) s_frameClusterShadowed.push_back(L);
	}

	// 1. Shadowed dynamic lights
	if (!LP.v_shadowed.empty())
	{
		render_lights_shadowmaps(LP);

		// Feed rendered shadowed spots into Froxels + Shadowed Dynamic Lights PBR before clearing
		if (ps_r4_native_graphics && TargetMain && TargetMain->rt_smap_depth && TargetMain->rt_smap_depth->pSurface)
		{
			xr_vector<light*> renderedSpots;
			renderedSpots.reserve(LP.v_shadowed.size());
			for (light* L : LP.v_shadowed)
			{
				if (L && L->X.S.size > 0)
					renderedSpots.push_back(L);
			}
			if (!renderedSpots.empty())
			{
				auto* atlasRt = TargetMain->rt_smap_depth->pSurface->renderTarget;
				if (ps_r4_volumetric_froxels && TargetMain->m_froxels)
					TargetMain->m_froxels->AccumulateShadowedSpots(renderedSpots, atlasRt);
				DispatchNativeShadowedLightsPBR_R5(renderedSpots, atlasRt);
			}
		}

		for (light* L : LP.v_shadowed)
		{
			if (!L || !ViewBase.testSphere_dirty(L->position, L->range))
				continue;
			const BOOL savedShadow = L->flags.bShadow;
			if (L->X.S.size == 0)
				L->flags.bShadow = FALSE;
			auto doLight = [&]() { Target->accum_spot(L); };
			TargetMain->SetActive();
			doLight();
			if (Device.m_SecondViewport.dual_accum)
				Device.m_SecondViewport.dual_accum(doLight);
			L->flags.bShadow = savedShadow;
		}
		LP.v_shadowed.clear();
	}

	// 2. Unshadowed point lights
	for (light* L : LP.v_point)
	{
		if (!L || !ViewBase.testSphere_dirty(L->position, L->range))
			continue;
		auto doLight = [&]() { Target->accum_point(L); };
		TargetMain->SetActive();
		doLight();
		if (Device.m_SecondViewport.dual_accum)
			Device.m_SecondViewport.dual_accum(doLight);
	}
	LP.v_point.clear();

	// 3. Unshadowed spot lights
	for (light* L : LP.v_spot)
	{
		if (!L || !ViewBase.testSphere_dirty(L->position, L->range))
			continue;
		auto doLight = [&]() { Target->accum_spot(L); };
		TargetMain->SetActive();
		doLight();
		if (Device.m_SecondViewport.dual_accum)
			Device.m_SecondViewport.dual_accum(doLight);
	}
	LP.v_spot.clear();
}

void CRender::render_indirect(light* L)
{
	if (L && Target)
		Target->accum_reflected(L);
}
