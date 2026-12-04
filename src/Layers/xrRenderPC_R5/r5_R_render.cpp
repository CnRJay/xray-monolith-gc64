#include "stdafx.h"
#include "r5.h"
#include "r5_rendertarget.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/FBasicVisual.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../../xrEngine/customhud.h"

#include <tbb/task_group.h>
#include <cmath>

// ============================================================================
// xrRenderPC_R5 — Main Deferred Render Loop, Sun Cascades, Lights & True PIP
// ============================================================================

extern float OLES_SUN_LIMIT_27_01_07;
extern int   ps_r4_parallel_cull;

void CRender::init_cacades()
{
	const u32 cascade_count = 3;
	m_sun_cascades.resize(cascade_count);

	float fBias = -0.0000025f;
	m_sun_cascades[0].reset_chain = true;
	m_sun_cascades[0].size = 15.0f;
	m_sun_cascades[0].bias = m_sun_cascades[0].size * fBias;

	m_sun_cascades[1].size = 50.0f;
	m_sun_cascades[1].bias = m_sun_cascades[1].size * fBias;

	m_sun_cascades[2].size = 160.0f;
	m_sun_cascades[2].bias = m_sun_cascades[2].size * fBias;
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

void CRender::Render()
{
	rmNormal();

	// 1. Main Menu / Pause PPUI takes priority when active
	const bool _menu_pp = g_pGamePersistent ? g_pGamePersistent->OnRenderPPUI_query() : false;
	if (_menu_pp)
	{
		render_menu();
		return;
	}

	IMainMenu* pMainMenu = g_pGamePersistent ? g_pGamePersistent->m_pMainMenu : nullptr;
	const bool bMenu = pMainMenu ? pMainMenu->CanSkipSceneRendering() : false;
	if (!(g_pGameLevel && g_hud) || bMenu || !TargetMain)
	{
		if (TargetMain)
			TargetMain->SwitchToDisplayResolution();
		xrDX12::CDx12Device::Instance().BindBackBuffer();
		return;
	}

	if (m_bFirstFrameAfterReset)
	{
		for (light* L : v_all_lights)
			if (L) L->m_moving_frames = 0;
		m_bFirstFrameAfterReset = false;
		return;
	}

	// Ensure view snapshot mirrors live Device matrices for shared xrRender code
	Device.m_rt_view.dwWidth = Device.dwWidth;
	Device.m_rt_view.dwHeight = Device.dwHeight;
	Device.m_rt_view.dwFrame = Device.dwFrame;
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
	Device.m_rt_view.mFullTransform = Device.mFullTransform;

	// Lock optic config for this frame
	Device.m_SecondViewport.LatchOpticConfig(Device.dwFrame, Device.m_SecondViewport.GetSVPSession());

	o.distortion = FALSE;
	light* sunLight = static_cast<light*>(Lights.sun_adapted._get());
	const BOOL bSUN = sunLight && ps_r2_ls_flags.test(R2FLAG_SUN) &&
		(u_diffuse2s(sunLight->color.r, sunLight->color.g, sunLight->color.b) > EPS) && !o.sunstatic;

	// Frustum + HOM / Intel MOC software occlusion
	ViewBase.CreateFromMatrix(Device.mFullTransform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	HOM.MT_RENDER();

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

	const bool svp = Device.true_pip_on && Device.m_SecondViewport.IsSVPActive();

	// 2. Main Viewport G-Buffer Pass
	TargetMain->SetActive();
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);
	renderGBuffer(!svp);

	// 3. Optional True PIP SVP G-Buffer Replay
	if (svp)
	{
		EnsureTargetSVP();
		if (TargetSVP)
		{
			Device.m_SecondViewport.m_render_pass_is_svp = true;
			TargetSVP->SetActive();
			RCache.set_xform_view(Device.matrices[1].mView);
			RCache.set_xform_project(Device.matrices[1].mProject);
			renderGBuffer(true);
			Device.m_SecondViewport.m_render_pass_is_svp = false;
			TargetMain->SetActive();
			RCache.set_xform_view(Device.mView);
			RCache.set_xform_project(Device.mProject);
		}
	}

	// 4. Deferred Lighting (Sun Shadow Cascades + Dynamic Lights)
	Device.m_SecondViewport.dual_accum = nullptr;
	if (svp && TargetSVP)
	{
		Device.m_SecondViewport.dual_accum = [this](const std::function<void()>& accum)
		{
			Device.m_SecondViewport.m_render_pass_is_svp = true;
			TargetSVP->SetActive();
			RCache.set_xform_view(Device.matrices[1].mView);
			RCache.set_xform_project(Device.matrices[1].mProject);
			accum();
			Device.m_SecondViewport.m_render_pass_is_svp = false;
			TargetMain->SetActive();
			RCache.set_xform_view(Device.mView);
			RCache.set_xform_project(Device.mProject);
		};
	}

	TargetMain->phase_accumulator_init();
	if (svp && TargetSVP)
	{
		TargetSVP->SetActive();
		TargetSVP->phase_accumulator_init();
		TargetMain->SetActive();
	}

	if (bSUN)
		render_sun_cascades();

	// Emissive geometry writes directly to accumulator
	TargetMain->phase_accumulator();
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);
	GMBase.r_dsgraph_render_emissive();

	// Dynamic lights
	render_lights(LP_normal);
	render_lights(LP_pending);
	Device.m_SecondViewport.dual_accum = nullptr;

	// 5. True PIP SVP Combine -> rt_secondVP
	if (svp && TargetSVP)
	{
		Device.m_SecondViewport.m_render_pass_is_svp = true;
		TargetSVP->SetActive();
		RCache.set_xform_view(Device.matrices[1].mView);
		RCache.set_xform_project(Device.matrices[1].mProject);
		TargetSVP->phase_combine();
		if (TargetMain->rt_secondVP && TargetSVP->rt_baseRT)
			TargetMain->copy_rt(TargetMain->rt_secondVP, TargetSVP->rt_baseRT);
		Device.m_SecondViewport.m_render_pass_is_svp = false;
	}

	// 6. Main Combine + Sky + Forward + HUD + Tonemap -> Swapchain Backbuffer
	TargetMain->SetActive();
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);
	TargetMain->phase_combine();

	// Restore backbuffer binding for UI/Console/ImGui
	xrDX12::CDx12Device::Instance().BindBackBuffer();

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
			Msg("* [DX12 DIAG] frame=%u bSUN=%d sunColor=(%.3f,%.3f,%.3f) sunDir=(%.2f,%.2f,%.2f) cam=(%.1f,%.1f,%.1f) LP_norm=(p=%zu,s=%zu,sh=%zu)",
				Device.dwFrame, int(bSUN),
				sunLight ? sunLight->color.r : -1.f, sunLight ? sunLight->color.g : -1.f, sunLight ? sunLight->color.b : -1.f,
				sunLight ? sunLight->direction.x : 0.f, sunLight ? sunLight->direction.y : 0.f, sunLight ? sunLight->direction.z : 0.f,
				Device.vCameraPosition.x, Device.vCameraPosition.y, Device.vCameraPosition.z,
				LP_normal.v_point.size(), LP_normal.v_spot.size(), LP_normal.v_shadowed.size());
		}
	}
}

void CRender::renderGBuffer(bool clearGraph)
{
	phase = PHASE_NORMAL;
	Target->phase_scene_prepare();

	// Part 0: Opaque static + dynamic level geometry
	Target->phase_scene_begin();
	GMBase.r_dsgraph_render_static(0, clearGraph);
	GMBase.r_dsgraph_render_dynamic(0, clearGraph);
	Target->disable_aniso();

	// Light visibility capture (main view only)
	if (Target == TargetMain)
	{
		Target->phase_occq();
		LP_normal.clear();
		LP_pending.clear();
		GMBase.r_dsgraph_capture_lights();
	}

	// Part 1: Priority 1 geometry + HUD + Grass + Wallmarks
	Target->phase_scene_begin();
	GMBase.r_dsgraph_render_static(1, clearGraph);
	GMBase.r_dsgraph_render_dynamic(1, clearGraph);
	GMBase.r_dsgraph_render_hud();
	GMBase.r_dsgraph_render_lods(true, true);

	if (Details)
		Details->Render();

	if (Wallmarks)
	{
		Target->phase_wallmarks();
		Wallmarks->Render();
	}

	Target->phase_scene_end();
}

void CRender::render_forward()
{
	phase = PHASE_NORMAL;
	RImplementation.o.distortion = RImplementation.o.distortion_enabled;

	// Water + Transparent / sorted alpha geometry & particles
	GMBase.r_dsgraph_render_water(Target == TargetMain);
	GMBase.r_dsgraph_render_sorted(true);

	// Rain & weather effects
	if (g_pGamePersistent)
		g_pGamePersistent->Environment().RenderLast();

	// HUD sorted / scope lenses / reflex reticles
	GMBase.r_dsgraph_render_sorted_hud();
	render_Reticle();
}

void CRender::render_Reticle()
{
	if (!Target || Target != TargetMain)
		return;
	GMBase.r_dsgraph_render_ScopeSorted();
}

// ----------------------------------------------------------------------------
// 3-Cascade Directional Sun Shadows
// ----------------------------------------------------------------------------
void CRender::render_sun_cascades()
{
	if (m_sun_cascades.empty())
		init_cacades();

	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	for (u32 i = 0; i < m_sun_cascades.size(); ++i)
		render_sun_cascade(i);

	// Advance light stencil marker so dynamic lights don't collide with sun stencil mask
	if (TargetMain)
		TargetMain->increment_light_marker();
	if (TargetSVP && Device.true_pip_on && Device.m_SecondViewport.IsSVPActive())
		TargetSVP->increment_light_marker();

	// Restore main camera matrices
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);
	phase = PHASE_NORMAL;
}

void CRender::render_sun_cascade(u32 cascade_ind)
{
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || cascade_ind >= m_sun_cascades.size())
		return;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const float halfSize = cascade.size * 0.5f;
	const float smapRes = float(o.smapsize ? o.smapsize : 2048u);

	// Build stable texel-snapped orthographic light view/proj around camera slice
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

	// Texel-snap light space origin to eliminate shadow shimmer
	const float worldUnitsPerTexel = cascade.size / smapRes;
	Fmatrix mLightView;
	mLightView.build_camera_dir(center, L_dir, L_up);
	Fvector lsOrigin;
	mLightView.transform_tiny(lsOrigin, Fvector{ 0, 0, 0 });
	const float snapX = floorf(lsOrigin.x / worldUnitsPerTexel) * worldUnitsPerTexel - lsOrigin.x;
	const float snapY = floorf(lsOrigin.y / worldUnitsPerTexel) * worldUnitsPerTexel - lsOrigin.y;
	center.mad(L_right, -snapX);
	center.mad(L_up, -snapY);

	const float depthRange = _max(cascade.size * 2.5f, 160.0f);
	Fvector lightPos = center;
	lightPos.mad(L_dir, -depthRange * 0.5f);

	mLightView.build_camera_dir(lightPos, L_dir, L_up);
	Fmatrix mLightProj;
	mLightProj.build_projection_ortho(cascade.size, cascade.size, 0.1f, depthRange);

	Fmatrix mCombined;
	mCombined.mul(mLightProj, mLightView);
	cascade.xform = mCombined;
	fuckingsun->X.D.combine = mCombined;
	fuckingsun->X.D.minX = 0;
	fuckingsun->X.D.maxX = int(o.smapsize);
	fuckingsun->X.D.minY = 0;
	fuckingsun->X.D.maxY = int(o.smapsize);
	fuckingsun->X.D.transluent = FALSE;

	// Build frustum and capture shadow casters (PHASE_SMAP must be active BEFORE capture so E[SE_R2_SHADOW] is selected!)
	phase = PHASE_SMAP;
	CFrustum cullFrustum;
	cullFrustum.CreateFromMatrix(mCombined, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	cascade.cull_xform = mCombined;
	cascade.GMCascade.clear();
	cascade.GMCascade.traverse(pOutdoorSector ? pOutdoorSector : pLastSector, cullFrustum, lightPos, mCombined);
	cascade.GMCascade.r_dsgraph_capture_static();
	cascade.GMCascade.r_dsgraph_capture_dynamic();

	// Render shadow depth map with null-PS optimization for opaque casters
	const u32 subPhase = (cascade_ind == 0) ? SE_SUN_NEAR : (cascade_ind == 1 ? SE_SUN_MIDDLE : SE_SUN_FAR);
	TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth);
	TargetMain->phase_smap_direct(fuckingsun, TargetMain->rt_smap_depth, subPhase);
	RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(mLightView);
	RCache.set_xform_project(mLightProj);
	cascade.GMCascade.r_dsgraph_render_static(0, true);
	cascade.GMCascade.r_dsgraph_render_dynamic(0, true);
	cascade.GMCascade.r_dsgraph_render_static(1, true);
	cascade.GMCascade.r_dsgraph_render_dynamic(1, true);
	RCache.arm_smap_null_ps(false);

	// Restore camera matrices and accumulate sun cascade into G-Buffer accumulator
	phase = PHASE_NORMAL;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);

	Fmatrix xformPrev = (cascade_ind > 0) ? m_sun_cascades[cascade_ind - 1].xform : cascade.xform;
	auto doAccum = [&]()
	{
		Target->accum_direct_cascade(subPhase, cascade.xform, xformPrev, cascade.bias);
	};

	TargetMain->SetActive();
	doAccum();
	if (Device.m_SecondViewport.dual_accum)
		Device.m_SecondViewport.dual_accum(doAccum);
}

void CRender::render_smap_direct(Fmatrix& /*mCombined*/) {}
bool CRender::prepare_sun_cascade(u32 /*cascade_ind*/) { return false; }
void CRender::draw_sun_cascade_smap(u32 /*cascade_ind*/) {}
bool CRender::prepare_far_vista_cascade() { return false; }
void CRender::draw_far_vista_cascade_smap() {}
void CRender::shadowmap_sun_cascades() {}
void CRender::shadowmap_sun_cascade(u32 /*cascade_ind*/) {}

// ----------------------------------------------------------------------------
// Dynamic Lights (Shadowed Spot/Omni Atlas + Unshadowed Point/Spot)
// ----------------------------------------------------------------------------
void CRender::render_lights_shadowmaps(light_Package& LP)
{
	if (LP.v_shadowed.empty() || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	LP_smap_pool.initialize(o.smapsize);
	TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth);

	phase = PHASE_SMAP;
	RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
	for (light* L : LP.v_shadowed)
	{
		if (!L) continue;
		L->xform_calc();
		L->optimize_smap_size();
		SMAP_Rect rect;
		if (!LP_smap_pool.push(rect, L->X.S.size))
		{
			L->flags.bShadow = FALSE;
			continue;
		}
		L->X.S.posX = rect.min.x;
		L->X.S.posY = rect.min.y;

		CFrustum lightFrustum;
		lightFrustum.CreateFromMatrix(L->X.S.combine, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
		L->GMLight.clear();
		CSector* startSec = pLastSector;
		L->GMLight.traverse(startSec, lightFrustum, L->position, L->X.S.combine);
		L->GMLight.r_dsgraph_capture_static();
		L->GMLight.r_dsgraph_capture_dynamic();

		TargetMain->phase_smap_spot(L);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(L->X.S.view);
		RCache.set_xform_project(L->X.S.project);
		L->GMLight.r_dsgraph_render_static(0, true);
		L->GMLight.r_dsgraph_render_dynamic(0, true);
	}
	RCache.arm_smap_null_ps(false);

	phase = PHASE_NORMAL;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);
}

void CRender::render_lights(light_Package& LP)
{
	// 1. Shadowed dynamic lights
	if (!LP.v_shadowed.empty())
	{
		render_lights_shadowmaps(LP);
		for (light* L : LP.v_shadowed)
		{
			if (!L) continue;
			auto doLight = [&]() { Target->accum_spot(L); };
			TargetMain->SetActive();
			doLight();
			if (Device.m_SecondViewport.dual_accum)
				Device.m_SecondViewport.dual_accum(doLight);
		}
		LP.v_shadowed.clear();
	}

	// 2. Unshadowed point lights
	for (light* L : LP.v_point)
	{
		if (!L) continue;
		L->xform_calc();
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
		if (!L) continue;
		L->xform_calc();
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
