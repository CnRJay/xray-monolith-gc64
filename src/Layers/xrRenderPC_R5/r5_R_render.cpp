#include "stdafx.h"
#include "r5.h"
#include "r5_rendertarget.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/FBasicVisual.h"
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
	Device.m_rt_view.mView_prev = Device.mView_prev;
	Device.m_rt_view.mProject_prev = Device.mProject_prev;
	if (Device.m_pRender)
		Device.m_pRender->SetCacheXform_prev(Device.mView_prev, Device.mProject_prev);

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

	auto& dxDev = xrDX12::CDx12Device::Instance();
	dxDev.WriteGpuTimestamp(TS_FrameBegin);

	// 2. Main Viewport G-Buffer Pass
	TargetMain->SetActive();
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);
	renderGBuffer(!svp);
	dxDev.WriteGpuTimestamp(TS_GBuf1End);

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
	dxDev.WriteGpuTimestamp(TS_SunEnd);

	// Capture frame light counts before render_lights clears the packages
	const u32 dbgLP = u32(LP_normal.v_point.size() + LP_pending.v_point.size());
	const u32 dbgLS = u32(LP_normal.v_spot.size() + LP_pending.v_spot.size());
	const u32 dbgLSh = u32(LP_normal.v_shadowed.size() + LP_pending.v_shadowed.size());

	// Dynamic lights
	render_lights(LP_normal);
	render_lights(LP_pending);
	Device.m_SecondViewport.dual_accum = nullptr;
	dxDev.WriteGpuTimestamp(TS_DynLEnd);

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
	dxDev.WriteGpuTimestamp(TS_Comb2End);

	// Restore backbuffer binding for UI/Console/ImGui
	dxDev.BindBackBuffer();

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
				Device.dwFrame, int(bSUN),
				sunLight ? sunLight->color.r : -1.f, sunLight ? sunLight->color.g : -1.f, sunLight ? sunLight->color.b : -1.f,
				sunLight ? sunLight->direction.x : 0.f, sunLight ? sunLight->direction.y : 0.f, sunLight ? sunLight->direction.z : 0.f,
				Device.vCameraPosition.x, Device.vCameraPosition.y, Device.vCameraPosition.z,
				u32(LP_normal.v_point.size()), u32(LP_normal.v_spot.size()), u32(LP_normal.v_shadowed.size()));
		}
	}
}

void CRender::renderGBuffer(bool clearGraph)
{
	Device.dwViewport++;
	Device.m_rt_view.dwViewport = Device.dwViewport;

	phase = PHASE_NORMAL;
	Target->phase_scene_prepare();

	// Part 0: Opaque static + dynamic level geometry (priority 0 only; priority 1 is forward alpha/particles!)
	Target->phase_scene_begin();
	GMBase.r_dsgraph_render_static(0, clearGraph);
	GMBase.r_dsgraph_render_dynamic(0, clearGraph);
	Target->disable_aniso();

	// Light visibility capture (main view only)
	if (Target == TargetMain)
	{
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(TS_GBuf0End);
		Target->phase_occq();
		LP_normal.clear();
		LP_pending.clear();
		GMBase.r_dsgraph_capture_lights();
	}

	// Part 1: HUD + LODs + Grass + Wallmarks (matching R4: priority 1 runs in render_forward!)
	Target->phase_scene_begin();
	GMBase.r_dsgraph_render_hud(clearGraph);
	GMBase.r_dsgraph_render_lods(true, clearGraph);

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
	const bool fwd_clear = (Target == TargetMain);

	// Water + Priority-1 alpha/particles (campfire flames, smoke, glass) + strict-sorted + Rain + HUD
	GMBase.r_dsgraph_render_water(fwd_clear);
	GMBase.r_dsgraph_render_static(1, fwd_clear);
	GMBase.r_dsgraph_render_dynamic(1, fwd_clear);
	GMBase.fade_render();
	GMBase.r_dsgraph_render_sorted(false);

	// Rain & weather effects
	if (g_pGamePersistent)
		g_pGamePersistent->Environment().RenderLast();

	// HUD sorted / scope lenses / reflex reticles
	GMBase.r_dsgraph_render_sorted_hud();
	render_Reticle();

	RImplementation.o.distortion = FALSE;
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

	const u32 subPhase = (cascade_ind == 0) ? SE_SUN_NEAR : (cascade_ind == 1 ? SE_SUN_MIDDLE : SE_SUN_FAR);
	const bool useFarCacheRt = (cascade_ind == 2) && (TargetMain->rt_smap_depth_far != nullptr);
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

	if (reuseCachedFar)
	{
		cascade.xform = m_cascade2_cache.xform;
		fuckingsun->X.D.combine = m_cascade2_cache.xform;
		fuckingsun->X.D.minX = 0;
		fuckingsun->X.D.maxX = int(o.smapsize);
		fuckingsun->X.D.minY = 0;
		fuckingsun->X.D.maxY = int(o.smapsize);
		fuckingsun->X.D.transluent = FALSE;
	}
	else
	{
		// Place lightPos far upstream toward the sun so tall trees/buildings at low sun angles
		// are never clipped by Cascade 0/1's near plane (prevents shadows flashing across cascades).
		const float upstreamDist = _max(cascade.size * 1.5f, 320.0f);
		const float downstreamDist = _max(cascade.size * 1.0f, 80.0f);
		const float depthRange = upstreamDist + downstreamDist;
		Fvector lightPos = center;
		lightPos.mad(L_dir, -upstreamDist);

		// Tight receiver-volume NDC Z slice around center so accum_direct_cascade cuboids
		// never extend 320m past low-visibility overcast far_plane and get clipped.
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
		ref_rt& smapTarget = useFarCacheRt ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
		xrDX12::CDx12Backend::Instance().ResetScissor();
		TargetMain->phase_smap_spot_clear(smapTarget);
		TargetMain->phase_smap_direct(fuckingsun, smapTarget, subPhase);
		RCache.set_CullMode(CULL_CCW);
		RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(mLightView);
		RCache.set_xform_project(mLightProj);
		cascade.GMCascade.r_dsgraph_render_static(0, true);
		cascade.GMCascade.r_dsgraph_render_dynamic(0, true);
		RCache.arm_smap_null_ps(false);

		if (useFarCacheRt)
		{
			m_cascade2_cache.valid = true;
			m_cascade2_cache.last_frame = Device.dwFrame;
			m_cascade2_cache.xform = mCombined;
			m_cascade2_cache.cam_pos = Device.vCameraPosition;
			m_cascade2_cache.cam_dir = Device.vCameraDirection;
			m_cascade2_cache.sun_dir = L_dir;
		}
	}

	// Restore camera matrices and accumulate sun cascade into G-Buffer accumulator
	phase = PHASE_NORMAL;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.mView);
	RCache.set_xform_project(Device.mProject);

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

	// Prioritize closest lights deterministically (tie-break by pointer so OMNIPART faces never shuffle)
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
	TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth);

	phase = PHASE_SMAP;
	RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
	constexpr u32 kMaxShadowedLightsPerFrame = 24;
	u32 renderedShadows = 0;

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
	xrDX12::CDx12Backend::Instance().ResetScissor();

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
		if (!L || !ViewBase.testSphere_dirty(L->position, L->range))
			continue;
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
