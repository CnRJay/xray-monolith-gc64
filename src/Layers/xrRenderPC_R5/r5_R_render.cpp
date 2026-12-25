#include "stdafx.h"
#include "r5.h"
#include "r5_rendertarget.h"
#include "r5_native_graphics.h"
#include "r5_native_lighting.h"
#include "r5_volumetric_froxels.h"
#include "r5_native_wind.h"
#include "r5_upscaler.h"
#include "r5_texture_streamer.h"
#include "r5_meshlet_culler.h"
#include "r5_dxr.h"
#include "r5_console.h"
#include "../xrRenderPC_R4/svp_camera.h"
#include "../xrRenderPC_R4/svp_stats.h"
#include "../xrRender/soak_logger.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_gpu_timeline.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderDX10/3DFluid/dx103DFluidManager.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/dxEnvironmentRender.h"
#include "../xrRender/CHudInitializer.h"
#include "../xrRender/SkeletonCustom.h"
#include "../xrRender/FBasicVisual.h"
#include "../xrRender/R_sun_support.h"
#include "../../Include/xrRender/UIRender.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../../xrEngine/customhud.h"
#include "../../xrEngine/shader_bus.h"
#include "../../xrEngine/xr_object.h"
#include "../../xrParticles/ParticlesAsyncManager.h"

// Mirror 3DSS v5+ Shader Bus lanes into legacy C++ s3ds_param_* / markswitch_* globals
// so True PIP C++ logic stays in sync when 3DSS writes exclusively to bus_s3ds_* lanes.
static void SyncS3DSFromShaderBus()
{
	Fvector4 ready{};
	if (!ShaderBus::get("s3ds_ready", ready) || ready.x <= 0.5f)
		return;

	extern Fvector4 ps_s3ds_param_1;
	extern Fvector4 ps_s3ds_param_2;
	extern Fvector4 ps_s3ds_param_3;
	extern Fvector4 ps_s3ds_param_4;
	extern int ps_markswitch_current;
	extern int ps_markswitch_count;
	extern Fvector4 ps_markswitch_color;

	Fvector4 v{};
	if (ShaderBus::get("s3ds_optics", v))
		ps_s3ds_param_1 = v;

	Fvector4 lens{}, zoom{};
	const bool hasLens = ShaderBus::get("s3ds_lens", lens);
	const bool hasZoom = ShaderBus::get("s3ds_zoom", zoom);
	if (hasLens || hasZoom)
	{
		if (hasLens)
		{
			ps_s3ds_param_2.x = lens.x;
			ps_s3ds_param_2.y = lens.y;
			ps_s3ds_param_2.z = lens.z;
		}
		if (hasZoom)
		{
			float mas = zoom.y;
			clamp(mas, 0.f, 9.f);
			ps_s3ds_param_2.w = zoom.x + mas * 0.001f;
		}
	}

	if (ShaderBus::get("s3ds_image", v))
		ps_s3ds_param_3.set(floorf(v.x), floorf(v.y), v.z, v.w);

	if (ShaderBus::get("s3ds_lenscolor", v))
		ps_s3ds_param_4 = v;

	if (ShaderBus::get("s3ds_marks", v))
	{
		ps_markswitch_current = (int)floorf(v.x + 0.5f);
		ps_markswitch_count = (int)floorf(v.y + 0.5f);
	}

	if (ShaderBus::get("s3ds_mark", v))
		ps_markswitch_color = v;
}

#include <tbb/task_group.h>
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <algorithm>
#include <cmath>

// ============================================================================
// xrRenderPC_R5 — Main Deferred Render Loop, Sun Cascades, Lights & True PIP
// ============================================================================

extern float OLES_SUN_LIMIT_27_01_07;
extern int   ps_r4_parallel_cull;
extern int   ps_r4_sun_cascade_cache;
extern int   ps_r2_shadow_omnipart_vischeck;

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
	std::vector<CDxrManagerDX12::SDxrWorldLightGPU>  s_frameDxrRtLights;
	std::vector<CDxrManagerDX12::SDxrDynamicInstance> s_frameDxrDynInsts;

	CDxrManagerDX12::SDxrWorldLightGPU PackDxrWorldLight(const light* L, bool isSpot, bool isShadowed)
	{
		CDxrManagerDX12::SDxrWorldLightGPU g{};
		const float lod = const_cast<light*>(L)->get_LOD();
		const Fvector& lPos = L->rt_position();
		const Fcolor& lCol = L->rt_color();
		const float lRange = L->rt_range();
		const float lCone = L->rt_cone();
		g.posRange.set(lPos.x, lPos.y, lPos.z, lRange);
		g.colorType.set(lCol.r * lod, lCol.g * lod, lCol.b * lod, isSpot ? 1.0f : 0.0f);
		Fvector wDir = L->rt_direction();
		if (wDir.square_magnitude() > 1e-6f)
			wDir.normalize();
		else
			wDir.set(0.0f, -1.0f, 0.0f);
		const float outerCos = isSpot ? _cos(lCone * 0.5f) : -2.0f;
		const float innerCos = isSpot ? _cos(lCone * 0.35f) : -1.0f;
		const float srcRadius = isSpot ? 0.05f : 0.14f;
		g.dirCone.set(wDir.x, wDir.y, wDir.z, outerCos);
		g.extra.set(1.0f / _max(innerCos - outerCos, 0.01f), srcRadius, isShadowed ? 1.0f : 0.0f, 1.0f);
		return g;
	}

	void CollectDxrDynamicInstances_R5(const R_dsgraph::RenderQueueArray& dynPasses, const Fvector& camPos)
	{
		s_frameDxrDynInsts.clear();
		if (!ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_dynamic_tlas)
			return;

		constexpr float kMaxDynDistSq = 40.0f * 40.0f;
		constexpr float kMinPlayerDistSq = 0.55f * 0.55f;

		for (const auto& pkt : dynPasses[0][0])
		{
			const auto& item = pkt.item;
			CKinematics* skeleton = CDxrManagerDX12::SkeletonOf(item.pVisual);
			if (!skeleton || !item.pMatrix || item.b_hud_mode)
				continue;

			// Meshes of one skeleton share a shape. The same skeleton can be drawn in several places
			auto it = std::find_if(s_frameDxrDynInsts.begin(), s_frameDxrDynInsts.end(), [&](const CDxrManagerDX12::SDxrDynamicInstance& di)
			{
				return di.skeleton == skeleton && !std::memcmp(&di.xform, item.pMatrix, sizeof(Fmatrix));
			});
			if (it == s_frameDxrDynInsts.end())
			{
				Fvector center;
				item.pMatrix->transform_tiny(center, skeleton->vis.sphere.P);
				const float d2 = center.distance_to_sqr(camPos);
				if (d2 > kMaxDynDistSq || d2 < kMinPlayerDistSq || skeleton->vis.sphere.R < 0.05f ||
					s_frameDxrDynInsts.size() >= CDxrManagerDX12::kMaxDynInstances)
					continue;
				it = s_frameDxrDynInsts.insert(it, { *item.pMatrix, skeleton, d2, {} });
			}
			if (std::find(it->meshes.begin(), it->meshes.end(), item.pVisual) == it->meshes.end())
				it->meshes.push_back(item.pVisual);
		}
	}

	void DispatchNativeLightClusters_R5(const xr_vector<light*>& pts, const xr_vector<light*>& spots, const xr_vector<light*>& shadowed)
	{
		if (!ps_r4_native_graphics)
			return;
		auto* targetMain = RImplementation.TargetMain;
		if (!targetMain || !targetMain->m_native_gfx || !targetMain->m_native_gfx->HasHiZThisFrame())
			return;

		static xr_vector<SNativeClusterLightGPU> gpuLights;
		static std::vector<CDxrManagerDX12::SDxrWorldLightGPU> dxrWorldLights;
		gpuLights.clear();
		dxrWorldLights.clear();
		const Fmatrix& mView = Device.m_rt_view.mView;

		auto pushLight = [&](light* L, bool isSpot, bool isShadowed)
		{
			if (!L || !L->vis.visible || L->flags.bHudMode)
				return;
			const float lRange = L->rt_range();
			if (lRange <= 0.25f)
				return;
			const Fcolor& lCol = L->rt_color();
			const float maxC = _max(lCol.r, _max(lCol.g, lCol.b));
			if (maxC <= 0.005f)
				return;

			if (dxrWorldLights.size() < CDxrManagerDX12::kMaxWorldLights)
				dxrWorldLights.push_back(PackDxrWorldLight(L, isSpot, isShadowed));

			if (!ps_r4_clustered_lights || gpuLights.size() >= CNativeLighting::MAX_CLUSTER_LIGHTS)
				return;

			Fvector vPos, vDir;
			mView.transform_tiny(vPos, L->rt_position());
			mView.transform_dir(vDir, L->rt_direction());
			if (vDir.square_magnitude() > 1e-6f)
				vDir.normalize();
			else
				vDir.set(0.0f, 0.0f, 1.0f);

			SNativeClusterLightGPU g{};
			g.posRange.set(vPos.x, vPos.y, vPos.z, lRange);
			g.colorType.set(lCol.r, lCol.g, lCol.b, isSpot ? 1.0f : 0.0f);
			const float lCone = L->rt_cone();
			const float outerCos = isSpot ? _cos(lCone * 0.5f) : -2.0f;
			const float innerCos = isSpot ? _cos(lCone * 0.35f) : -1.0f;
			g.dirCone.set(vDir.x, vDir.y, vDir.z, outerCos);
			g.spotExtra.set(1.0f / _max(innerCos - outerCos, 0.01f), L->m_volumetric_intensity, 1.0f, isShadowed ? 1.0f : 0.0f);
			gpuLights.push_back(g);
		};

		for (light* L : pts) pushLight(L, false, false);
		for (light* L : spots) pushLight(L, true, false);
		static xr_vector<const void*> seenOmniParents;
		seenOmniParents.clear();
		for (light* L : shadowed)
		{
			if (!L) continue;
			if (L->flags.type == IRender_Light::OMNIPART)
			{
				const void* key = L->m_parent ? static_cast<const void*>(L->m_parent) : static_cast<const void*>(L);
				if (std::find(seenOmniParents.begin(), seenOmniParents.end(), key) != seenOmniParents.end())
					continue;
				seenOmniParents.push_back(key);
			}
			pushLight(L, L->flags.type == IRender_Light::SPOT, true);
		}

		if (ps_r5_dxr && CDxrManagerDX12::Instance().IsReady())
		{
			CDxrManagerDX12::Instance().UpdateWorldLights(
				dxrWorldLights.empty() ? nullptr : dxrWorldLights.data(),
				static_cast<u32>(dxrWorldLights.size()));
		}

		if (ps_r4_clustered_lights && targetMain->m_native_lighting && !gpuLights.empty())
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
	m_cascade1_cache.valid = false;
	m_cascade2_cache.valid = false;
}

void CRender::render_menu()
{
	if (TargetMain)
		TargetMain->SetActive();
	if (!Target)
		return;

	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable();

	// Fallback if menu distort shader or RTs are unavailable
	if (!Target->s_menu || !Target->rt_Generic_0 || !Target->rt_Generic_1)
	{
		xrDX12::CDx12Backend::Instance().SetBackBufferAsTarget();
		if (g_pGamePersistent)
			g_pGamePersistent->OnRenderPPUI_main();
		return;
	}

	// Pass 1: Main menu UI -> rt_scene_aa (display res) when scaled, else rt_Generic_0
	const bool scaledMenu = (TargetMain && TargetMain->IsScaled() && TargetMain->rt_scene_aa);
	static const shared_str s_rtNameGeneric0(r2_RT_generic0);
	static const shared_str s_rtNameSceneAA(r2_RT_scene_aa);
	ref_rt& menuColorRt = scaledMenu ? TargetMain->rt_scene_aa : Target->rt_Generic_0;
	if (!g_pGameLevel)
		Target->clear_rt_neutral(menuColorRt, 0.0f, 0.0f, 0.0f, 0.0f);
	if (scaledMenu)
	{
		TargetMain->SwitchToDisplayResolution();
		Target->u_setrt(TargetMain->rt_scene_aa, nullptr, nullptr, HW.secret_pBaseZB);
		if (g_pGamePersistent)
			g_pGamePersistent->OnRenderPPUI_main();
	}
	else
	{
		Target->u_setrt(Target->rt_Generic_0, nullptr, nullptr, Target->baseZB);
		if (g_pGamePersistent)
			g_pGamePersistent->OnRenderPPUI_main();
	}

	// Pass 2: Menu distortion overlay -> rt_Generic_1 (cleared to neutral 127/255)
	{
		ID3DDepthStencilView* distortZb = (scaledMenu && TargetMain->rt_scaledDepth)
			? TargetMain->rt_scaledDepth->pZRT : Target->baseZB;
		Target->u_setrt(Target->rt_Generic_1, nullptr, nullptr, distortZb);
		Target->clear_rt_neutral(Target->rt_Generic_1, 127.0f / 255.0f, 127.0f / 255.0f, 0.0f, 127.0f / 255.0f);
		if (g_pGamePersistent)
			g_pGamePersistent->OnRenderPPUI_PP();
	}

	// Pass 3: Composite menu + distortion onto swapchain backbuffer
	// Note: stock distort.s reads $user$generic0 while SSS 24 distort.s reads $user$scene_aa;
	// bind both aliases to the actual Pass 1 target so menu works identically across all shader packs and upscaler modes.
	const u32 dispW = (TargetMain && TargetMain->DisplayWidth > 0) ? TargetMain->DisplayWidth : Device.dwWidth;
	const u32 dispH = (TargetMain && TargetMain->DisplayHeight > 0) ? TargetMain->DisplayHeight : Device.dwHeight;
	if (scaledMenu)
	{
		TargetMain->SwitchToDisplayResolution();
		RCache.override_Texture(s_rtNameGeneric0, TargetMain->rt_scene_aa->pTexture);
		RCache.override_Texture(s_rtNameSceneAA, TargetMain->rt_scene_aa->pTexture);
	}
	else if (Target->rt_Generic_0 && Target->rt_Generic_0->pTexture)
	{
		RCache.override_Texture(s_rtNameGeneric0, Target->rt_Generic_0->pTexture);
		RCache.override_Texture(s_rtNameSceneAA, Target->rt_Generic_0->pTexture);
	}
	Target->u_setrt(dispW, dispH, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
	RCache.set_Shader(Target->s_menu);
	RCache.set_Geometry(Target->g_combine);

	u32 Offset = 0;
	const u32 C = color_rgba(255, 255, 255, 255);
	const float _w = float(dispW);
	const float _h = float(dispH);
	const float d_Z = EPS_S;
	const float d_W = 1.0f;
	const Fvector2 p0 = { 0.5f / _w, 0.5f / _h };
	const Fvector2 p1 = { (_w + 0.5f) / _w, (_h + 0.5f) / _h };

	FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, Target->g_combine->vb_stride, Offset));
	pv->set(EPS, float(_h + EPS), d_Z, d_W, C, p0.x, p1.y); ++pv;
	pv->set(EPS, EPS,             d_Z, d_W, C, p0.x, p0.y); ++pv;
	pv->set(float(_w + EPS), float(_h + EPS), d_Z, d_W, C, p1.x, p1.y); ++pv;
	pv->set(float(_w + EPS), EPS,             d_Z, d_W, C, p1.x, p0.y); ++pv;
	RCache.Vertex.Unlock(4, Target->g_combine->vb_stride);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	if (scaledMenu && TargetMain->rt_Generic_0 && TargetMain->rt_Generic_0->pTexture)
		RCache.override_Texture(s_rtNameGeneric0, TargetMain->rt_Generic_0->pTexture);
}

void CRender::EnsureMainRenderScale()
{
	if (!TargetMain)
		return;

	const u32 dispW = std::max(xrDX12::CDx12Device::Instance().GetWidth(), 1u);
	const u32 dispH = std::max(xrDX12::CDx12Device::Instance().GetHeight(), 1u);
	if (dispW == 0 || dispH == 0)
		return;

	u32 renderW = dispW;
	u32 renderH = dispH;
	if (ps_r4_native_graphics && ps_r4_upscaler >= 2)
		CNativeUpscalerManager::Instance().ComputeOptimalRenderExtent(ps_r4_upscaler, ps_r4_upscaler_quality, dispW, dispH, renderW, renderH);

	float targetBias = ps_r__tf_Mipbias;
	const bool temporalAaActive = (ps_r4_native_graphics != 0) &&
		((ps_r4_upscaler >= 2) || (ps_r4_upscaler == 1 && ps_r4_native_taa != 0));
	if (ps_r4_upscaler_automipmap && temporalAaActive)
	{
		if (renderW < dispW)
		{
			const float ratio = float(renderW) / float(dispW);
			const float scaleBias = log2f(ratio);
			targetBias = clampr(_min(ps_r__tf_Mipbias + scaleBias, scaleBias - 0.5f), -3.0f, 0.0f);
		}
		else
		{
			targetBias = clampr(ps_r__tf_Mipbias - 0.5f, -3.0f, 0.0f);
		}
	}
	if (_abs(targetBias - xrDX12::CDx12SamplerCache::Instance().GetMipLODBias()) > 1e-3f)
	{
		if (Device.IsDecoupledRenderBusy())
			Device.FlushRenderThread();
		xrDX12::CDx12SamplerCache::Instance().SetMipLODBias(targetBias);
		m_lastAppliedMipBias = targetBias;
	}
	const u32 targetAniso = static_cast<u32>(std::clamp(ps_r__tf_Anisotropic, 1, 16));
	if (xrDX12::CDx12SamplerCache::Instance().GetMaxAnisotropy() != targetAniso)
	{
		if (Device.IsDecoupledRenderBusy())
			Device.FlushRenderThread();
		xrDX12::CDx12SamplerCache::Instance().SetMaxAnisotropy(targetAniso);
	}

	const u32 activeHdr10 = xrDX12::CDx12Device::Instance().IsHdr10Active() ? 1u : 0u;
	const bool hdr10Changed = (o.dx11_hdr10 != activeHdr10);
	if (hdr10Changed)
	{
		o.dx11_hdr10 = activeHdr10;
		Msg("* [HDR10 DX12] Output state changed -> %s; rebuilding render targets.",
			activeHdr10 ? "HDR10 (FP16 -> R10G10B10A2 PQ)" : "SDR (RGBA8)");
	}

	if (!hdr10Changed && TargetMain->Width == renderW && TargetMain->Height == renderH &&
		TargetMain->DisplayWidth == dispW && TargetMain->DisplayHeight == dispH)
		return;

	if (Device.IsDecoupledRenderBusy())
		Device.FlushRenderThread();
	xrDX12::CDx12Device::Instance().FlushAllQueues();

	if (!hdr10Changed)
	{
		Msg("* [UPSCALER DX12] Rebuilding main render target for dynamic scale: %ux%u -> display %ux%u (mode=%d quality=%d)",
			renderW, renderH, dispW, dispH, ps_r4_upscaler, ps_r4_upscaler_quality);
	}

	RCache.clear_TextureOverrides();
	RCache.Invalidate();
	CStreamlineManager::Instance().DisableFrameGeneration(true);
	CStreamlineManager::Instance().FreeViewportResources(0);
	CStreamlineManager::Instance().FreeViewportResources(1);
	CFsr3Manager::Instance().PreResize();
	CDxrManagerDX12::Instance().InvalidateHistory();

	if (hdr10Changed && TargetSVP)
	{
		if (Target == TargetSVP)
			Target = nullptr;
		xr_delete(TargetSVP);
	}
	if (Target == TargetMain)
		Target = nullptr;
	xr_delete(TargetMain);
	TargetMain = xr_new<CRenderTarget>(renderW, renderH, true);
	if (TargetSVP)
		TargetSVP->rt_smap_depth = TargetMain->rt_smap_depth;
	Target = TargetMain;
	TargetMain->SetActive(true);
	TargetMain->SwitchToDisplayResolution();
	FluidManager.SetScreenSize(renderW, renderH);
}

void CRender::ExtractFrame()
{
	PROF_EVENT("CRender::ExtractFrame", PROF_CAT(Visibility));

	EnsureMainRenderScale();
	CDxrManagerDX12::Instance().EnsureLevelAS(); // r5_dxr can be switched on mid-level
	if (!ps_r4_native_graphics || !ps_r5_dxr)
		CDxrManagerDX12::Instance().ReleaseSizeResources();
	if (!ps_r4_native_graphics || !ps_r5_dlss_rr)
		CDxrManagerDX12::Instance().ReleaseGuideResources();

	if (TargetMain)
		TargetMain->SnapshotPostprocess();
	else if (Target)
		Target->SnapshotPostprocess();
	if (TargetSVP)
		TargetSVP->SnapshotPostprocess();

	m_rt_extracted = false;
	m_rt_skip_scene = false;
	m_rt_menu_pp = false;
	m_rt_bSUN = FALSE;
	m_rt_svp = false;
	m_rt_rain = false;

	// Safe quiescent window: drain any deferred light/visual deletions from prior frame
	{
		xr_list<light*> pending_lights;
		{
			xrCriticalSectionGuard guard(&v_all_lights_dque_lock);
			pending_lights.swap(v_all_lights_dque);
		}
		for (light* L : pending_lights)
			xr_delete(L);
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
		UpdateSSFXTerrain_Textures = true;
		for (light* L : v_all_lights)
			if (L) L->m_moving_frames = 0;
		m_bFirstFrameAfterReset = false;
		m_rt_skip_scene = true;
		m_rt_extracted = true;
		return;
	}

	Calculate();

	// Lock optic config for this frame
	extern void svp_flush_rt_published();
	svp_flush_rt_published();
	Device.m_SecondViewport.LatchOpticConfig(Device.dwFrame, Device.m_SecondViewport.GetSVPSession());

	o.distortion = FALSE;
	light* sunLight = static_cast<light*>(Lights.sun_adapted._get());
	const BOOL bSUN = sunLight && ps_r2_ls_flags.test(R2FLAG_SUN) &&
		(u_diffuse2s(sunLight->color.r, sunLight->color.g, sunLight->color.b) > EPS) && !o.sunstatic;

	// Freeze bone palettes, object lighting/ShaderBus snapshots, and sync sky textures before Render Thread takes over
	g_rt_bone_arena.begin_frame(Device.dwFrame);
	g_rt_object_arena.begin_frame();
	if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv && g_pGamePersistent->Environment().m_pRender)
	{
		dxEnvironmentRender& envRen = *static_cast<dxEnvironmentRender*>(&*g_pGamePersistent->Environment().m_pRender);
		envRen.SyncSkyTextures(g_pGamePersistent->Environment());
	}

	// Frustum + Overlap Sun Cascade static culling & Rain Wet-Surface static culling with HOM + Main Scene Extraction
	ViewBase.CreateFromMatrix(Device.mFullTransform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	m_rt_rain = (ps_r2_ls_flags.test(R3FLAG_DYN_WET_SURF) && is_raining());
	const bool parallelShadowExtract = (ps_r4_parallel_cull != 0 && !PortalTraverseDbg_Enabled());
	tbb::task_group shadow_extract_tasks;
	if (parallelShadowExtract)
	{
		if (bSUN)
			shadow_extract_tasks.run([this]() { extract_sun_cascades_static(); });
		if (m_rt_rain)
			shadow_extract_tasks.run([this]() { extract_rain_smap(); });
	}
	else if (bSUN)
	{
		extract_sun_cascades_static();
	}
	HOM.MT_RENDER();

	if (Details && psDeviceFlags.is(rsDetails) && !Details->IsMTCalcRegistered())
		Details->MT_CALC();

	// Traverse sectors & capture main render graph (parallel static + dynamic)
	CDSGraphManager::bus_live_bits = ShaderBus::mask_live_bits(&CDSGraphManager::bus_layer_bits, &CDSGraphManager::bus_hidden_bits, &CDSGraphManager::bus_forward_bits);
	GMBase.bus_mask_on = CDSGraphManager::bus_live_bits && TargetMain && TargetMain->rt_bus_mask && !Device.m_SecondViewport.IsSVPFrame();
	if (!GMBase.bus_mask_on || !TargetMain->rt_bus_mask_layer)
		CDSGraphManager::bus_layer_bits = 0;
	if (!GMBase.bus_mask_on || !TargetMain->rt_bus_cover_mask)
	{
		CDSGraphManager::bus_hidden_bits = 0;
		CDSGraphManager::bus_forward_bits = 0;
	}
	SyncS3DSFromShaderBus();

	phase = PHASE_NORMAL;
	GMBase.traverse(pLastSector, ViewBase, Device.vCameraPosition, Device.mFullTransform);
	// Ensure async particle simulation has finished updating vis.box / g_SpatialSpace
	// before dynamic capture queries g_SpatialSpace and reads particle bounding spheres.
	CParticlesAsync::Wait();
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
	if ((svp && !s_prev_svp) || disc_swap)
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

	if (scope_svp_enabled && !Device.m_SecondViewport.svp_alt_sight && g_pGamePersistent &&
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

	// Capture scene lights & pre-extract shadowed light frustum/graphs on Main Thread (zero CObject reads on RT).
	// GPU OCCQ queries are deferred until Render Thread finishes PART-0 depth fill and binds phase_occq().
	LP_normal.clear();
	LP_pending.clear();
	m_rt_occq_lights.clear();
	m_rt_defer_occq = true;
	GMBase.r_dsgraph_capture_lights();
	m_rt_defer_occq = false;

	auto collectOccq = [this](const xr_vector<light*>& list)
	{
		for (light* L : list)
		{
			if (!L)
				continue;
			if (L->m_parent && !ps_r2_shadow_omnipart_vischeck)
			{
				if (L->m_parent->omnipart[0] == L)
					m_rt_occq_lights.push_back(L->m_parent);
			}
			else
			{
				m_rt_occq_lights.push_back(L);
			}
		}
	};
	// Merge LP_pending into LP_normal before visibility filtering & multi-batch shadow packing (matches R4)
	if (!LP_pending.v_shadowed.empty())
	{
		LP_normal.v_shadowed.insert(LP_normal.v_shadowed.end(), LP_pending.v_shadowed.begin(), LP_pending.v_shadowed.end());
		LP_pending.v_shadowed.clear();
	}
	if (!LP_pending.v_point.empty())
	{
		LP_normal.v_point.insert(LP_normal.v_point.end(), LP_pending.v_point.begin(), LP_pending.v_point.end());
		LP_pending.v_point.clear();
	}
	if (!LP_pending.v_spot.empty())
	{
		LP_normal.v_spot.insert(LP_normal.v_spot.end(), LP_pending.v_spot.begin(), LP_pending.v_spot.end());
		LP_pending.v_spot.clear();
	}

	collectOccq(LP_normal.v_shadowed);
	collectOccq(LP_normal.v_point);
	collectOccq(LP_normal.v_spot);

	if (parallelShadowExtract)
		shadow_extract_tasks.wait();
	else if (m_rt_rain)
		extract_rain_smap();

	if (bSUN)
		extract_sun_cascades_dynamic();

	extract_lights_shadowmaps(LP_normal);

	// Snapshot frozen Frame N light state for the decoupled Render Thread so Frame N+1 FrameMove()
	// mutations (e.g. HUD detector LEDs, glowsticks, moving torches) never race with RT lighting.
	const u32 snap_frame = Device.dwFrame;
	for (light* L : LP_normal.v_point)
		if (L) L->capture_rt_snapshot(snap_frame);
	for (light* L : LP_normal.v_spot)
		if (L) L->capture_rt_snapshot(snap_frame);
	for (light* L : LP_normal.v_shadowed)
		if (L) L->capture_rt_snapshot(snap_frame);
	for (light* L : m_rt_occq_lights)
		if (L && L->rt_snap.frame != snap_frame)
			L->capture_rt_snapshot(snap_frame);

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
	EndDecoupledFrame();
}

void CRender::RenderSubmit()
{
	rmNormal();

	if (!m_rt_extracted)
		return;

	if (m_rt_menu_pp)
	{
		render_menu();
		return;
	}

	if (m_rt_skip_scene || !TargetMain)
	{
		if (TargetMain)
		{
			TargetMain->SwitchToDisplayResolution();
			const u32 dispW = (TargetMain->DisplayWidth > 0) ? TargetMain->DisplayWidth : Device.dwWidth;
			const u32 dispH = (TargetMain->DisplayHeight > 0) ? TargetMain->DisplayHeight : Device.dwHeight;
			TargetMain->u_setrt(dispW, dispH, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
			RCache.ApplyRTandZB();
		}
		else
		{
			xrDX12::CDx12Backend::Instance().SetBackBufferAsTarget();
		}
		return;
	}

	const bool svp = m_rt_svp;
	const BOOL bSUN = m_rt_bSUN;
	light* sunLight = static_cast<light*>(Lights.sun_adapted._get());

	auto& dxDev = xrDX12::CDx12Device::Instance();
	PIX_CONTEXT(dxDev.GetCommandList());
	PIX_EVENT(CRender_Render);
	dxDev.WriteGpuTimestamp(TS_FrameBegin);
	// Detect camera teleports / same-map fast travel BEFORE G-buffer Hi-Z culling and texture streaming:
	// - >25m jump invalidates stale prev-frame Hi-Z (meshlets/grass), DXR, and DLSS/FSR/TAA history.
	// - >100m jump proactively trims far-side streamed textures so 8 GB GPUs never spill into WDDM paging.
	{
		static Fvector s_lastR5CamPos = { 0.f, 0.f, 0.f };
		static bool s_hasLastR5CamPos = false;
		const Fvector& curCamPos = Device.m_rt_view.vCameraPosition;
		const float jumpDistSq = s_hasLastR5CamPos ? s_lastR5CamPos.distance_to_sqr(curCamPos) : 0.0f;
		s_lastR5CamPos = curCamPos;
		s_hasLastR5CamPos = true;
		if (jumpDistSq > 625.0f)
		{
			if (TargetMain && TargetMain->m_native_gfx)
				TargetMain->m_native_gfx->InvalidateHistory(true);
			CDxrManagerDX12::Instance().InvalidateHistory();
			if (jumpDistSq > 10000.0f)
				CTextureStreamerDX12::Instance().NotifyCameraTeleport(Device.m_rt_view.dwFrame);
		}
	}
	xrDX12::CDx12TextureManager::Instance().ReleaseIdleSkies();
	CTextureStreamerDX12::Instance().Update(Device.m_rt_view.dwFrame);
	svp_stats::frame_begin();
	svp_stats::section_begin(svp_stats::SEC_FRAME);

	// 1. Main Viewport G-Buffer Pass
	TargetMain->SetActive(true);
	TargetMain->phase_bus(ShaderBus::stage_frame);
	svp_stats::section_begin(svp_stats::SEC_MAIN_GBUFFER);
	renderGBuffer(!svp, true);
	svp_stats::section_end(svp_stats::SEC_MAIN_GBUFFER);
	dxDev.WriteGpuTimestamp(TS_GBuf1End);

	// 3. Optional True PIP SVP G-Buffer Replay
	if (svp && TargetSVP)
	{
		TargetSVP->SetActive(true);
		svp_stats::section_begin(svp_stats::SEC_SVP_GBUFFER);
		renderGBuffer(true, true);
		TargetMain->svp_objective_hud_report();
		if (ps_r__svp_corner_mask && !o.dx10_msaa)
			TargetSVP->stamp_svp_corner_mask();
		svp_stats::section_end(svp_stats::SEC_SVP_GBUFFER);
		TargetMain->SetActive(true);
	}

	// 4. Deferred Lighting (Sun Shadow Cascades + Dynamic Lights)
	Device.m_SecondViewport.dual_accum = nullptr;
	if (svp && TargetSVP)
	{
		Device.m_SecondViewport.dual_accum = [this](const std::function<void()>& accum)
		{
			TargetSVP->SetActive(true);
			svp_stats::note_svp_blend();
			svp_stats::section_begin(svp_stats::SEC_SVP_LIGHTS);
			Device.m_SecondViewport.force_svp_sss = (ps_r__svp_sss_sun != 0);
			accum();
			Device.m_SecondViewport.force_svp_sss = false;
			svp_stats::section_end(svp_stats::SEC_SVP_LIGHTS);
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
		PIX_EVENT(DEFER_SUN);
		svp_stats::note_sun();
		svp_stats::section_begin(svp_stats::SEC_MAIN_LIGHTS);
		render_sun_cascades();

		// Standalone Hi-Z / DXR 1.1 Contact Shadow apply onto direct sun accumulator when no shader pass reads rt_ssfx_sss
		if (ps_r4_native_graphics && !o.ssfx_sss)
		{
			if (CDxrManagerDX12::Instance().HasShadowsThisFrame() &&
				TargetMain->m_native_gfx && TargetMain->rt_Accumulator && TargetMain->rt_Accumulator->pSurface)
			{
				TargetMain->m_native_gfx->ApplyExternalContactShadowToAccumulator(
					TargetMain->rt_Accumulator->pSurface->renderTarget,
					CDxrManagerDX12::Instance().GetShadowSrvBind(),
					TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
			}
			else if (ps_r4_native_contact_shadows && TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasContactShadowsThisFrame() &&
				TargetMain->rt_Accumulator && TargetMain->rt_Accumulator->pSurface)
			{
				TargetMain->m_native_gfx->ApplyContactShadowsToAccumulator(
					TargetMain->rt_Accumulator->pSurface->renderTarget,
					TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight());
			}
			if (ps_r4_native_contact_shadows && svp && TargetSVP && TargetSVP->m_native_gfx && TargetSVP->m_native_gfx->HasContactShadowsThisFrame() &&
				TargetSVP->rt_Accumulator && TargetSVP->rt_Accumulator->pSurface)
			{
				TargetSVP->m_native_gfx->ApplyContactShadowsToAccumulator(
					TargetSVP->rt_Accumulator->pSurface->renderTarget,
					TargetSVP->m_native_gfx->GetWidth(), TargetSVP->m_native_gfx->GetHeight());
			}
		}
		svp_stats::section_end(svp_stats::SEC_MAIN_LIGHTS);
	}

	// Emissive geometry writes directly to accumulator (SVP replay first so main can clear)
	if (svp && TargetSVP && ps_r__svp_emissive)
	{
		TargetSVP->SetActive(true);
		svp_stats::section_begin(svp_stats::SEC_SVP_EMISSIVE);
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
		svp_stats::section_end(svp_stats::SEC_SVP_EMISSIVE);
		TargetMain->SetActive(true);
	}

	{
		PIX_EVENT(DEFER_SELF_ILLUM);
		TargetMain->phase_accumulator();
		svp_stats::section_begin(svp_stats::SEC_MAIN_EMISSIVE);
		RCache.set_xform_view(Device.m_rt_view.mView);
		RCache.set_xform_project(Device.m_rt_view.mProject);
		RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0xff, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
		RCache.set_CullMode(CULL_CCW);
		RCache.set_ColorWriteEnable();
		const bool bloomEmissive = TargetMain->rt_ssfx_bloom_emissive &&
			(o.ssfx_bloom || (ps_r4_native_graphics && ps_r4_native_bloom));
		GMBase.r_dsgraph_render_emissive(!bloomEmissive);
		if (bloomEmissive)
		{
			// Draw it again on its own so bloom can make lamps and signs glow (matches R4)
			TargetMain->clear_rt_neutral(TargetMain->rt_ssfx_bloom_emissive, 0.0f, 0.0f, 0.0f, 0.0f);
			TargetMain->u_setrt(TargetMain->rt_ssfx_bloom_emissive, nullptr, nullptr, TargetMain->baseZB);
			GMBase.r_dsgraph_render_emissive(true, ps_r__ssfx_bloom_hud != 0);
		}
		svp_stats::section_end(svp_stats::SEC_MAIN_EMISSIVE);
	}
	dxDev.WriteGpuTimestamp(TS_SunEnd);

	// Capture frame light counts before render_lights clears the packages
	const u32 dbgLP = u32(LP_normal.v_point.size() + LP_pending.v_point.size());
	const u32 dbgLS = u32(LP_normal.v_spot.size() + LP_pending.v_spot.size());
	const u32 dbgLSh = u32(LP_normal.v_shadowed.size() + LP_pending.v_shadowed.size());
	svp_stats::note_main_lights(dbgLP + dbgLS + dbgLSh, dbgLSh);

	// Dynamic lights + Clustered Grid + Ray-Traced Dynamic Soft Shadows + SHARC Update + Froxel lights
	s_frameClusterPts.clear();
	s_frameClusterSpots.clear();
	s_frameClusterShadowed.clear();
	s_frameDxrRtLights.clear();
	svp_stats::section_begin(svp_stats::SEC_MAIN_LIGHTS);
	{
		PIX_EVENT(DEFER_LIGHT_PREEXTRACTED);
		render_lights(LP_normal);
		render_lights(LP_pending);
		DispatchNativeLightClusters_R5(s_frameClusterPts, s_frameClusterSpots, s_frameClusterShadowed);
	}

	// Dispatch hardware Ray-Traced Dynamic Light soft shadows + SHARC world radiance cache update
	if (ps_r4_native_graphics && ps_r5_dxr && TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() &&
		CDxrManagerDX12::Instance().IsReady() &&
		TargetMain->rt_Position && TargetMain->rt_Position->pSurface &&
		TargetMain->rt_Color && TargetMain->rt_Color->pSurface &&
		TargetMain->rt_Accumulator && TargetMain->rt_Accumulator->pSurface &&
		TargetMain->rt_ssfx_motion_vectors && TargetMain->rt_ssfx_motion_vectors->pSurface)
	{
		auto* posRt   = TargetMain->rt_Position->pSurface->renderTarget;
		auto* colRt   = TargetMain->rt_Color->pSurface->renderTarget;
		auto* accRt   = TargetMain->rt_Accumulator->pSurface->renderTarget;
		auto* mvRt    = TargetMain->rt_ssfx_motion_vectors->pSurface->renderTarget;
		auto* stbnTex = TargetMain->m_native_gfx->GetSTBNTex();
		const auto& vc = TargetMain->m_native_gfx->GetViewContext();
		const bool dlssRRActive = (ps_r4_upscaler == 2 && ps_r5_dlss_rr > 0 &&
			CStreamlineManager::Instance().IsDlssRRSupported());

		if (!s_frameDxrRtLights.empty())
		{
			const Fmatrix prevVP = TargetMain->m_native_gfx->GetPrevViewProj();
			const bool prevValid = TargetMain->m_native_gfx->HasPrevHiZ();
			auto shadowLights = [&](CRenderTarget* T, const SR5ViewContext& view)
			{
				if (!T || !T->rt_dxr_lights || !T->rt_dxr_lights->pSurface || !T->rt_dxr_lights->pSurface->renderTarget)
					return;
				CDxrManagerDX12::Instance().DispatchRayTracedDynamicLights(
					T->rt_Position->pSurface->renderTarget, T->rt_dxr_lights->pSurface->renderTarget,
					T->rt_ssfx_motion_vectors->pSurface->renderTarget, T->rt_Accumulator->pSurface->renderTarget, stbnTex,
					s_frameDxrRtLights.data(), static_cast<u32>(s_frameDxrRtLights.size()),
					view, prevVP, prevValid, dlssRRActive, T->Width, T->Height);
				T->clear_rt_neutral(T->rt_dxr_lights, 0.0f, 0.0f, 0.0f, 0.0f);
			};
			shadowLights(TargetMain, vc);
			if (Device.m_SecondViewport.dual_accum)
			{
				SR5ViewContext scopeView = vc;
				scopeView.mInvView.invert(Device.m_rt_view.matrices[1].mView);
				scopeView.mProj = Device.m_rt_view.matrices[1].mProject;
				scopeView.isSVP = true;
				shadowLights(TargetSVP, scopeView);
			}
		}
		if (ps_r5_dxr_reflections || ps_r5_dxr_gi)
		{
			TargetMain->SyncLiveEnvmapsForDxr();
			CDxrManagerDX12::Instance().DispatchSharcUpdate(
				posRt, colRt, accRt, mvRt, stbnTex, vc, TargetMain->Width, TargetMain->Height);
		}
	}
	svp_stats::section_end(svp_stats::SEC_MAIN_LIGHTS);
	s_frameClusterPts.clear();
	s_frameClusterSpots.clear();
	s_frameClusterShadowed.clear();
	s_frameDxrRtLights.clear();
	Device.m_SecondViewport.dual_accum = nullptr;
	dxDev.WriteGpuTimestamp(TS_DynLEnd);

	// Solve 3D Froxel Volumetric Fog & Lighting once on TargetMain BEFORE SVP combine.
	// When Froxels also runs on AsyncCompute, it naturally chains FIFO behind Async Wind on the
	// same AsyncCompute queue, avoiding a redundant Direct<->Async sync and empty barrier-only submit!
	const bool native_froxels_active = (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels);
	if (dxDev.HasPendingAsyncCompute() && !(native_froxels_active && ps_r5_async_compute != 0))
	{
		dxDev.SyncDirectAfterAsyncCompute();
		RCache.MarkRTDirty();
	}

	if (native_froxels_active)
	{
		const auto windSrv = (TargetMain->m_native_wind && TargetMain->m_native_wind->IsReady())
			? TargetMain->m_native_wind->GetWindFieldSrvBind()
			: xrDX12::NativePass::SSrvBind::Null();
		const Fvector4 windOrigin = (TargetMain->m_native_wind && TargetMain->m_native_wind->IsReady())
			? TargetMain->m_native_wind->GetFieldOriginParams()
			: Fvector4{ 0.f, 0.f, 128.f, 0.f };
		TargetMain->m_froxels->DispatchVolumePasses(windSrv, windOrigin, ps_r5_async_compute != 0);
		RCache.MarkRTDirty();
	}
	else if (o.ssfx_volumetric)
	{
		if (svp && TargetSVP && !ps_r__svp_skip_volumetric)
		{
			TargetSVP->SetActive(true);
			TargetSVP->phase_ssfx_volumetric_blur();
			TargetMain->SetActive(true);
		}
		TargetMain->phase_ssfx_volumetric_blur();
	}

	// 5. True PIP SVP Combine + Capture + Hybrid Reflex -> TargetSVP->rt_secondVP
	if (svp && TargetSVP)
	{
		TargetSVP->SetActive(true);
		svp_stats::section_begin(svp_stats::SEC_SVP_COMBINE);
		PIX_EVENT(COMBINE_SVP);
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
				const bool on_rt = CRenderThread::IsOnRenderThread();
				Device.m_SecondViewport.svp_reflex_capture_epoch = on_rt
					? Device.m_rt_view.svp_optic_epoch : Device.m_SecondViewport.svp_optic_epoch;
				Device.m_SecondViewport.svp_reflex_capture_session = Device.GetRenderSVPSession();
			}
		}
		svp_stats::section_end(svp_stats::SEC_SVP_COMBINE);
		TargetMain->SetActive(true);
	}

	// 6. Main Combine + Sky + Forward + True PIP Reticle + Tonemap -> Swapchain Backbuffer
	TargetMain->SetActive(true);
	svp_stats::section_begin(svp_stats::SEC_MAIN_COMBINE);
	phase = PHASE_NORMAL;
	TargetMain->phase_combine();
	TargetMain->phase_scope_debug();
	svp_stats::section_end(svp_stats::SEC_MAIN_COMBINE);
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

	// Restore backbuffer binding for 2D UI/Console/ImGui (keep RCache + CDx12Backend in sync)
	if (TargetMain)
	{
		const u32 dispW = (TargetMain->DisplayWidth > 0) ? TargetMain->DisplayWidth : Device.dwWidth;
		const u32 dispH = (TargetMain->DisplayHeight > 0) ? TargetMain->DisplayHeight : Device.dwHeight;
		TargetMain->u_setrt(dispW, dispH, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
		RCache.ApplyRTandZB();
	}
	else
	{
		xrDX12::CDx12Backend::Instance().SetBackBufferAsTarget();
	}
	svp_stats::section_end(svp_stats::SEC_FRAME);
	svp_stats::frame_end(svp);
	svp_stats::draw_overlay();

	// Periodic zero-stall GPU pass timing summary (averaged over completed frames)
	{
		static double s_acc[9]{};
		static double s_rt[8]{};
		static u32 s_samples = 0;
		static u32 s_frameCounter = 0;
		double dTot = 0, dG0 = 0, dG1 = 0, dSun = 0, dDyn = 0, dC1 = 0, dFwd = 0, dBlm = 0, dC2 = 0;
		const bool hasGpuTs =
			dxDev.GetLastGpuTimestampMs(TS_FrameBegin, TS_Comb2End, dTot) &&
			dxDev.GetLastGpuTimestampMs(TS_FrameBegin, TS_GBuf0End, dG0) &&
			dxDev.GetLastGpuTimestampMs(TS_GBuf0End,   TS_GBuf1End, dG1) &&
			dxDev.GetLastGpuTimestampMs(TS_GBuf1End,   TS_SunEnd,   dSun) &&
			dxDev.GetLastGpuTimestampMs(TS_SunEnd,     TS_DynLEnd,  dDyn) &&
			dxDev.GetLastGpuTimestampMs(TS_DynLEnd,    TS_Comb1End, dC1) &&
			dxDev.GetLastGpuTimestampMs(TS_Comb1End,   TS_FwdEnd,   dFwd) &&
			dxDev.GetLastGpuTimestampMs(TS_FwdEnd,     TS_BloomEnd, dBlm) &&
			dxDev.GetLastGpuTimestampMs(TS_BloomEnd,   TS_Comb2End, dC2);
		if (hasGpuTs)
		{
			s_acc[0] += dTot; s_acc[1] += dG0; s_acc[2] += dG1; s_acc[3] += dSun;
			s_acc[4] += dDyn; s_acc[5] += dC1; s_acc[6] += dFwd; s_acc[7] += dBlm; s_acc[8] += dC2;
			// A pass that did not run counts as zero
			using DXR = CDxrManagerDX12;
			auto dxrMs = [&](u32 from, u32 to) { double ms = 0; dxDev.GetLastGpuTimestampMs(from, to, ms); return ms; };
			const double rt0 = dxrMs(DXR::TS_DxrScene, DXR::TS_DxrScene + 1);
			const double rt1 = dxrMs(DXR::TS_DxrSun, DXR::TS_DxrSun + 1);
			const double rt2 = dxrMs(DXR::TS_DxrLights, DXR::TS_DxrLights + 1) + dxrMs(DXR::TS_DxrLightsScope, DXR::TS_DxrLightsScope + 1);
			const double rt3 = dxrMs(DXR::TS_DxrRefl, DXR::TS_DxrRefl + 1);
			const double rt4 = dxrMs(DXR::TS_DxrAo, DXR::TS_DxrAo + 1);
			const double rt5 = dxrMs(DXR::TS_DxrGi, DXR::TS_DxrGi + 1);
			const double rt6 = dxrMs(DXR::TS_DxrCache, DXR::TS_DxrCache + 1);
			double rt7 = 0.0;
			for (u32 t : { DXR::TS_DxrSun, DXR::TS_DxrLights, DXR::TS_DxrLightsScope, DXR::TS_DxrRefl, DXR::TS_DxrAo, DXR::TS_DxrGi })
				rt7 += dxrMs(t + 1, t + 2);
			s_rt[0] += rt0; s_rt[1] += rt1; s_rt[2] += rt2; s_rt[3] += rt3;
			s_rt[4] += rt4; s_rt[5] += rt5; s_rt[6] += rt6; s_rt[7] += rt7;
			++s_samples;

			if (ps_r__gpu_timeline)
			{
				const auto& be = xrDX12::CDx12Backend::Instance();
				uint64_t vramUsed = 0, vramBudget = 0, upBytes = 0;
				uint32_t upOverflow = 0;
				dxDev.QueryVramBudget(vramUsed, vramBudget);
				xrDX12::CDx12Allocator::Instance().GetFrameUploadUsage(dxDev.GetFrameIndex(), upBytes, upOverflow);

				gpu_timeline::SFrameTimingSample ts{};
				ts.frame           = Device.m_rt_view.dwFrame;
				ts.hasGpuTiming    = true;
				ts.totalMs         = dTot;
				ts.gbuf0Ms         = dG0;
				ts.gbuf1Ms         = dG1;
				ts.sunMs           = dSun;
				ts.dynLMs          = dDyn;
				ts.comb1Ms         = dC1;
				ts.fwdMs           = dFwd;
				ts.bloomMs         = dBlm;
				ts.comb2Ms         = dC2;
				ts.rtSceneMs       = rt0;
				ts.rtSunMs         = rt1;
				ts.rtLightsMs      = rt2;
				ts.rtReflMs        = rt3;
				ts.rtAoMs          = rt4;
				ts.rtGiMs          = rt5;
				ts.rtCacheMs       = rt6;
				ts.rtDenoiseMs     = rt7;
				ts.rtThreadMs      = Device.m_render_thread.GetLastRenderMs();
				ts.rtWaitMs        = Device.m_render_thread.GetLastWaitMs();
				ts.drawCalls       = be.GetFrameDrawCalls();
				ts.primitives      = be.GetFramePrimitives();
				ts.pointLights     = dbgLP;
				ts.spotLights      = dbgLS;
				ts.shadowLights    = dbgLSh;
				ts.vramUsedBytes   = vramUsed;
				ts.vramBudgetBytes = vramBudget;
				ts.uploadMB        = double(upBytes) / (1024.0 * 1024.0);
				ts.uploadOverflow  = upOverflow;
				gpu_timeline::record_frame(ts);
			}
		}
		if (ps_r__soak_log)
		{
			const auto& be = xrDX12::CDx12Backend::Instance();
			uint64_t upBytes = 0;
			uint32_t upOverflow = 0;
			xrDX12::CDx12Allocator::Instance().GetFrameUploadUsage(dxDev.GetFrameIndex(), upBytes, upOverflow);

			SSoakFrameSample ss{};
			ss.apiTag       = "dx12";
			ss.frame        = Device.m_rt_view.dwFrame;
			ss.svpActive    = svp;
			ss.camPos       = Device.m_rt_view.vCameraPosition;
			ss.rtMs         = Device.m_render_thread.GetLastRenderMs();
			ss.rtWaitMs     = Device.m_render_thread.GetLastWaitMs();
			ss.hasGpuTiming = hasGpuTs;
			ss.gpuTotMs     = dTot;
			ss.gbuf0Ms      = dG0;
			ss.gbuf1Ms      = dG1;
			ss.sunMs        = dSun;
			ss.dynlMs       = dDyn;
			ss.comb1Ms      = dC1;
			ss.fwdMs        = dFwd;
			ss.bloomMs      = dBlm;
			ss.comb2Ms      = dC2;
			ss.draws        = be.GetFrameDrawCalls();
			ss.prims        = be.GetFramePrimitives();
			ss.lightsSh     = dbgLSh;
			ss.uploadMB     = double(upBytes) / (1024.0 * 1024.0);
			ss.uploadOv     = upOverflow;
			CSoakLogger::Instance().RecordFrame(ss, [&](SSoakFrameSample& out)
			{
				uint64_t vramUsed = 0, vramBudget = 0;
				dxDev.QueryVramBudget(vramUsed, vramBudget);
				u32 texTracked = 0, texPromoted = 0, texCopyUploads = 0;
				u64 texResBytes = 0, texSavedBytes = 0;
				CTextureStreamerDX12::Instance().GetTelemetry(texTracked, texPromoted, texCopyUploads, texResBytes, texSavedBytes);
				out.vramUsedMB   = vramUsed >> 20;
				out.vramBudgetMB = vramBudget >> 20;
				out.srvDescCount = dxDev.GetSrvUavHeap().GetAllocatedCount();
				out.smpTblCount  = be.GetSamplerTableCount();
				out.texTracked   = texTracked;
				out.texFull      = texPromoted;
				out.texResMB     = double(texResBytes) / (1024.0 * 1024.0);
			});
		}
		else
		{
			CSoakLogger::Instance().Stop();
		}
		++s_frameCounter;
		const u32 interval = (dxDev.IsDebugLayerEnabled() || ps_r__gpu_timeline > 0) ? 120u : 300u;
		if (s_samples > 0 && (s_frameCounter == 90u || (s_frameCounter % interval) == 0u))
		{
			const double inv = 1.0 / double(s_samples);
			const auto& be = xrDX12::CDx12Backend::Instance();
			uint64_t vramUsed = 0, vramBudget = 0, upBytes = 0;
			uint32_t upOverflow = 0;
			uint64_t liveBytes = 0, heapBytes = 0;
			dxDev.QueryVramBudget(vramUsed, vramBudget);
			xrDX12::CDx12Allocator::Instance().GetOwnUsage(liveBytes, heapBytes);
			xrDX12::CDx12Allocator::Instance().GetFrameUploadUsage(dxDev.GetFrameIndex(), upBytes, upOverflow);
			Msg("* [DX12 GPU] total=%.2fms | GBuf0=%.2f GBuf1=%.2f Sun=%.2f DynL=%.2f Comb1=%.2f Fwd=%.2f Bloom=%.2f Comb2=%.2f | draws=%u prims=%u lights=(p=%u,s=%u,sh=%u) vram=%llu/%lluMB (heaps=%llu live=%llu) up=%.1fMB(ov=%u) | RT scene=%.2f sun=%.2f lights=%.2f refl=%.2f ao=%.2f gi=%.2f cache=%.2f denoise=%.2f",
				s_acc[0] * inv, s_acc[1] * inv, s_acc[2] * inv, s_acc[3] * inv, s_acc[4] * inv,
				s_acc[5] * inv, s_acc[6] * inv, s_acc[7] * inv, s_acc[8] * inv,
				be.GetFrameDrawCalls(), be.GetFramePrimitives(), dbgLP, dbgLS, dbgLSh,
				static_cast<unsigned long long>(vramUsed >> 20),
				static_cast<unsigned long long>(vramBudget >> 20),
				static_cast<unsigned long long>(heapBytes >> 20),
				static_cast<unsigned long long>(liveBytes >> 20),
				double(upBytes) / (1024.0 * 1024.0), upOverflow,
				s_rt[0] * inv, s_rt[1] * inv, s_rt[2] * inv, s_rt[3] * inv,
				s_rt[4] * inv, s_rt[5] * inv, s_rt[6] * inv, s_rt[7] * inv);
			for (double& v : s_acc) v = 0.0;
			for (double& v : s_rt) v = 0.0;
			s_samples = 0;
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

	// Clear motion vectors and render sky rotational motion vectors (100% parity with R4)
	if (RImplementation.o.ssfx_motionvectors && Target->rt_ssfx_motion_vectors)
	{
		Target->u_setrt(Target->Width, Target->Height, nullptr, nullptr, Target->rt_ssfx_motion_vectors->pRT, nullptr);
		Target->clear_rt_neutral(Target->rt_ssfx_motion_vectors, 0.0f, 0.0f, 0.0f, 0.0f);
		RCache.set_Stencil(FALSE);
		if (g_pGamePersistent)
			g_pGamePersistent->Environment().RenderSky(true);
		RCache.Index.Flush();
		RCache.Vertex.Flush();
		RCache.set_xform_world(Fidentity);
	}

	{
		PIX_EVENT(DEFER_PART0_SPLIT);
		// Part 0: Opaque static + dynamic level geometry (priority 0 only; priority 1 is forward alpha/particles!)
		if (!svp_pass && ps_r4_meshlets && CMeshletManagerDX12::Instance().IsReady())
		{
			auto* ng = Target->m_native_gfx;
			const bool hasPrevHiZ = (ng && ng->HasPrevHiZ() && ps_r4_meshlets_hiz != 0);
			const auto prevHiZBind = hasPrevHiZ ? ng->GetHiZSrvBind() : xrDX12::NativePass::SSrvBind::Null();

			// Tier 2: CS Meshlet Cluster Culler + ExecuteIndirect for ModCompat G-Buffer pixel shaders
			CMeshletManagerDX12::Instance().DispatchCull(
				Device.m_rt_view.mFullTransform,
				Device.m_rt_view.vCameraPosition,
				false,
				Fvector{ 0.f, -1.f, 0.f },
				prevHiZBind,
				hasPrevHiZ ? ng->GetPrevView() : Fidentity,
				hasPrevHiZ ? ng->GetPrevProj() : Fidentity,
				hasPrevHiZ ? ng->GetPrevViewProj() : Fidentity,
				hasPrevHiZ ? ng->GetWidth() : 0u,
				hasPrevHiZ ? ng->GetHeight() : 0u,
				hasPrevHiZ ? ng->GetHiZMipCount() : 0u,
				hasPrevHiZ,
				ps_r4_meshlets_cone != 0);
		}
		Target->phase_scene_begin();
		GMBase.r_dsgraph_render_static(0, clearGraph);
		CMeshletManagerDX12::Instance().EndCullPass();
		const bool busMaskRuns = (Target == TargetMain) && GMBase.bus_mask_runs();
		if (busMaskRuns)
			GMBase.r_dsgraph_bus_keep_xforms();
		if (!svp_pass && ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_dynamic_tlas)
			CollectDxrDynamicInstances_R5(GMBase.RGraph.mapDynamicPasses, Device.m_rt_view.vCameraPosition);
		GMBase.r_dsgraph_render_dynamic(0, clearGraph && !busMaskRuns);
		// SSS ice replaces the water and is opaque, it goes in the gbuffer and reads copies of the scene below it
		if (o.ssfx_ice && !GMBase.RGraph.mapWater.empty())
		{
			static const shared_str rtNameTemp(r2_RT_ssfx_temp);
			ref_rt& sceneColor = (o.dx11_hdr10 && Target->rt_Generic_2) ? Target->rt_Generic_2 : Target->rt_ssfx_temp;
			Target->copy_rt(sceneColor, Target->rt_Color);
			Target->copy_rt(Target->rt_ssfx_accum, Target->rt_Position);
			RCache.override_Texture(rtNameTemp, sceneColor->pTexture);
			RCache.set_xform_world_prev(Fidentity);
			GMBase.r_dsgraph_render_water(clearGraph);
			RCache.override_Texture(rtNameTemp, Target->rt_ssfx_temp->pTexture);
		}
		Target->disable_aniso();
	}

	// Legacy 3DSS (r__svpscope 0) depth snapshot for scope Z-write restoration
	if (scope_3D_fake_enabled && Target == TargetMain &&
		!(Device.true_pip_on && Device.IsRenderSVPActive()) &&
		Target->rt_tempzb && Target->rt_tempzb->pSurface && Target->rt_tempzb->pSurface->renderTarget)
	{
		PIX_EVENT(DEFER_SCOPE_ZB_COPY);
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
				dev.TransitionTexture(cmd, srcDepth, xrDX12::EResourceState::DepthWrite, xrDX12::EResourceState::CopySrc, true);
				dstRt->TransitionTo(cmd, xrDX12::EResourceState::CopyDst);
				dev.FlushBarriers(cmd);
				cmd->CopyResource(dstRt->GetResource(), srcDepth);
				dev.TransitionTexture(cmd, srcDepth, xrDX12::EResourceState::CopySrc, xrDX12::EResourceState::DepthWrite, true);
				dstRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourcePS);
				dev.FlushBarriers(cmd);
			}
		}
	}

	// Light visibility capture (main view only; run deferred GPU OCCQ after PART-0 depth fill)
	if (Target == TargetMain)
	{
		PIX_EVENT(DEFER_TEST_LIGHT_VIS);
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(TS_GBuf0End);
		RCache.set_xform_view(Device.m_rt_view.mView);
		RCache.set_xform_project(Device.m_rt_view.mProject);
		Target->phase_occq();
		if (!preExtracted)
		{
			LP_normal.clear();
			LP_pending.clear();
			GMBase.r_dsgraph_capture_lights();
		}
		else
		{
			for (light* L : m_rt_occq_lights)
			{
				if (L)
					L->vis_prepare();
			}
		}
	}

	const bool dxrReadyHere = (!svp_pass && ps_r4_native_graphics && ps_r5_dxr && CDxrManagerDX12::Instance().IsReady());
	const bool nativeGtaoHere = (ps_r4_native_graphics && ps_r4_native_gtao && Target->m_native_gfx) || (dxrReadyHere && ps_r5_dxr_ao);
	const bool nativeContactHere = (ps_r4_native_graphics && ps_r4_native_contact_shadows && Target->m_native_gfx) || (dxrReadyHere && ps_r5_dxr_shadows);
	const bool need_ssfx_special_pos = (o.ssfx_special_pos && Target->s_ssfx_special_pos && Target->rt_ssfx_pos_special)
		&& ((!nativeGtaoHere && o.ssfx_ao && ps_ssfx_ao.y > 0.0f)
			|| (!nativeContactHere && o.ssfx_sss && (ps_ssfx_sss_quality.z > 0.0f || ps_ssfx_sss_quality.w > 0.0f)));

	{
		PIX_EVENT(DEFER_PART1_SPLIT);
		// Part 1: LODs + Grass + Pre-HUD SpecialPos Snapshot + HUD (player hands, weapons, backpack, optics)
		Target->phase_scene_begin();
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

		// SSS24: Snapshot world+grass depth/position (pre-HUD) into rt_Accumulator for phase_ssfx_special_pos()
		if (need_ssfx_special_pos && Target->rt_Position && Target->rt_Accumulator)
			Target->copy_rt(Target->rt_Accumulator, Target->rt_Position);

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

			if (!preExtracted && scope_svp_enabled && !Device.m_SecondViewport.svp_alt_sight && g_pGamePersistent &&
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
				Target->svp_gun_fade_begin();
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
				Target->svp_gun_fade_end();
				RCache.set_xform_project(svp_mat.mProject);
			}
			else
			{
				GMBase.RGraph.mapHUD.clear();
			}
		}

		if (Target == TargetMain && GMBase.bus_mask_runs())
			GMBase.r_dsgraph_render_bus_mask(clearGraph);

		Target->phase_scene_end();
	}

	if (svp_cull)
		CDSGraphManager::svp_cull_end();
	if (svp_pass)
	{
		CDSGraphManager::svp_set_lod_scale(1.f);
		CDSGraphManager::svp_set_ssa_cull(0.f, 1.f);
	}

	if (Wallmarks)
	{
		PIX_EVENT(DEFER_WALLMARKS);
		Target->phase_wallmarks();
		Wallmarks->Render();
	}

	// SSS24: Build packed No-HUD depth + MatID buffer when an active consumer needs it
	if (need_ssfx_special_pos)
		Target->phase_ssfx_special_pos();

	// SSS24: Bake 4-layer terrain height map into mipmapped $user$ssfx_terrain_h once per level/reset
	if (!svp_pass && o.ssfx_terrain && o.ssfx_terrain_build &&
		UpdateSSFXTerrain_Textures && Target->s_ssfx_terrain && Target->rt_ssfx_terrain_height)
	{
		if (Target->phase_ssfx_build_terrain())
			UpdateSSFXTerrain_Textures = false;
	}

	// Deferred dynamic wet surfaces (rain occlusion SMAP + normal/gloss patching)
	if (ps_r2_ls_flags.test(R3FLAG_DYN_WET_SURF) && m_rt_rain)
	{
		PIX_EVENT(DEFER_RAIN);
		if (Target == TargetMain)
			shadowmap_rain_submit();
		render_rain();
	}

	Target->phase_bus(ShaderBus::stage_gbuffer);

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

	// Native DX12 Tier 0: HUD Mask Stamp + Hi-Z Depth Pyramid + Async Wind + DXR 1.1 / Contact Shadows + MT Sampler Feedback
	const bool allow_contact_vp = (!svp_pass || ps_r__svp_sss_sun != 0);
	bool native_contact_handled = false;
	if (!svp_pass)
		CDxrManagerDX12::Instance().ResetFrameFlags();

	if (ps_r4_native_graphics && Target->m_native_gfx && Target->rt_Position && Target->rt_Position->pSurface)
	{
		auto& dxDev = xrDX12::CDx12Device::Instance();
		auto* posRt = Target->rt_Position->pSurface->renderTarget;
		auto* mvRt = (Target->rt_ssfx_motion_vectors && Target->rt_ssfx_motion_vectors->pSurface)
			? Target->rt_ssfx_motion_vectors->pSurface->renderTarget : nullptr;

		if (!svp_pass && mvRt && Target->baseZB)
			Target->m_native_gfx->StampHudMask(mvRt, Target->baseZB, Target->Width, Target->Height);

		Target->m_native_gfx->BuildHiZPyramid(posRt, mvRt, Target->Width, Target->Height, svp_pass);

		// Expanded Async Compute: run 256x256 GPU Wind Field on Async Compute Queue overlapping Sun Cascades + Dynamic Lights
		// XeGTAO only needs the G-buffer, so it joins it there.
		bool windDone = false;
		auto* stbnTex = Target->m_native_gfx->GetSTBNTex();
		if (!svp_pass && ps_r5_async_ao_gi && mvRt && stbnTex && stbnTex->IsValid() &&
			ps_r4_native_gtao && !(ps_r5_dxr && ps_r5_dxr_ao) &&
			Target->m_native_gfx->HasHiZThisFrame() && dxDev.IsAsyncComputeAvailable() && !dxDev.HasPendingAsyncCompute())
		{
			ID3D12GraphicsCommandList* directCmd = dxDev.GetCommandList();
			const auto& vc = Target->m_native_gfx->GetViewContext();
			const bool asyncWind = Target->m_native_wind && Target->m_native_wind->IsReady();
			const bool enhancedBarriers = dxDev.IsEnhancedBarriersActive();
			const xrDX12::EResourceState rtSrvState = enhancedBarriers
				? xrDX12::EResourceState::ShaderResourceAll
				: xrDX12::EResourceState::ShaderResourceCS;
			const D3D12_RESOURCE_STATES texSrvState = enhancedBarriers
				? (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
				: D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			posRt->TransitionTo(directCmd, rtSrvState);
			mvRt->TransitionTo(directCmd, rtSrvState);
			stbnTex->TransitionTo(directCmd, texSrvState);
			Target->m_native_gfx->PrepareAsyncGTAO(directCmd);
			if (asyncWind)
				Target->m_native_wind->TransitionToCommon(directCmd);

			if (ID3D12GraphicsCommandList* asyncCmd = dxDev.BeginAsyncComputeFromDirect())
			{
				PIX_CONTEXT(asyncCmd, ::Optick::GPU_QUEUE_COMPUTE);
				if (asyncWind)
				{
					Target->m_native_wind->Update(vc, false, asyncCmd);
					Target->m_native_wind->TransitionToCommon(asyncCmd);
					windDone = true;
				}
				Target->m_native_gfx->DispatchGTAO(posRt, mvRt, false, asyncCmd);
				Target->m_asyncAoGiFence = dxDev.EndAsyncCompute();
				RCache.MarkRTDirty();
			}
		}

		if (!windDone && !svp_pass && Target->m_native_wind && Target->m_native_gfx->HasHiZThisFrame())
			Target->m_native_wind->Update(Target->m_native_gfx->GetViewContext(), ps_r5_async_compute != 0);

		const bool sunActive = ps_r2_ls_flags.test(R2FLAG_SUN) && Lights.sun_adapted != nullptr;
		const bool anyDxrWanted = (!svp_pass && ps_r5_dxr && Target->m_native_gfx->HasHiZThisFrame() &&
			CDxrManagerDX12::Instance().IsReady());
		bool dxrPrepared = false;
		if (anyDxrWanted)
		{
			dxrPrepared = CDxrManagerDX12::Instance().PrepareFrame(Target->Width, Target->Height, Device.m_rt_view.dwFrame);
			if (dxrPrepared)
			{
				CDxrManagerDX12::Instance().CheckCameraCut(Target->m_native_gfx->GetViewContext().vCameraPos);
				CDxrManagerDX12::Instance().UpdateDynamicTLAS(s_frameDxrDynInsts, Device.m_rt_view.dwFrame);
			}
		}
		const bool wantDxrShadows = (dxrPrepared && allow_contact_vp && sunActive && ps_r5_dxr_shadows);
		const bool wantDxrAo = (dxrPrepared && ps_r5_dxr_ao);
		// Skip night screen-space contact shadows when DXR dynamic light shadows handle dynamic lights
		const bool skipNightContactForDxr = (!sunActive && dxrPrepared && ps_r5_dxr_dyn_lights);
		const Fmatrix prevVP = Target->m_native_gfx->GetPrevViewProj();
		const bool prevValid = Target->m_native_gfx->HasPrevHiZ();
		const bool dlssRRActive = (ps_r4_upscaler == 2 && ps_r5_dlss_rr > 0 &&
			CStreamlineManager::Instance().IsDlssRRSupported());

		// Multi-Threaded DX12 Command List Recording: record independent DXR AO pass
		// concurrently on a TBB worker command list while the main thread records DXR Sun Shadows / Contact Shadows!
		const bool useMtWorkers = (!svp_pass && dxDev.IsMtCmdListAvailable() && wantDxrAo);
		if (useMtWorkers)
		{
			// Pre-transition shared read-only inputs on Main thread so workers never mutate tracked state concurrently
			ID3D12GraphicsCommandList* mainCmd = dxDev.GetCommandList();
			if (mainCmd)
			{
				posRt->TransitionTo(mainCmd, xrDX12::EResourceState::ShaderResourceAll);
				if (mvRt && mvRt->IsValid())
					mvRt->TransitionTo(mainCmd, xrDX12::EResourceState::ShaderResourceAll);
				if (auto* stbn = Target->m_native_gfx->GetSTBNTex(); stbn && stbn->IsValid())
					stbn->TransitionTo(mainCmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
				dxDev.FlushBarriers(mainCmd);
			}

			const uint32_t workerSlot = 0;
			ID3D12GraphicsCommandList* workerCmd = dxDev.BeginWorkerCommandList(workerSlot);

			tbb::task_group mtCmdTasks;
			if (workerCmd)
			{
				auto* stbn = Target->m_native_gfx->GetSTBNTex();
				const SR5ViewContext vc = Target->m_native_gfx->GetViewContext();
				mtCmdTasks.run([posRt, mvRt, stbn, vc, prevVP, prevValid, dlssRRActive, w = Target->Width, h = Target->Height, workerCmd, workerSlot]()
				{
					CDxrManagerDX12::Instance().DispatchRayTracedAO(posRt, mvRt, stbn, vc, prevVP, prevValid, dlssRRActive, w, h, workerCmd);
					xrDX12::CDx12Device::Instance().EndWorkerCommandList(workerSlot);
				});
			}

			// Main thread concurrently records DXR RT Sun Shadows OR Hi-Z Contact Shadows on m_directCmdList
			if (wantDxrShadows)
			{
				xrDX12::NativePass::SSrvBind contactBind = xrDX12::NativePass::SSrvBind::Null();
				if (ps_r4_native_contact_shadows && Target->m_native_gfx->HasHiZThisFrame())
				{
					Target->m_native_gfx->DispatchContactShadows(posRt, mvRt, sunActive, svp_pass);
					if (Target->m_native_gfx->HasContactShadowsThisFrame())
						contactBind = Target->m_native_gfx->GetContactShadowSrvBind();
				}
				if (CDxrManagerDX12::Instance().DispatchRayTracedShadows(
					posRt, mvRt, Target->m_native_gfx->GetSTBNTex(),
					Target->m_native_gfx->GetViewContext(), prevVP, prevValid, dlssRRActive,
					Target->Width, Target->Height, contactBind))
				{
					native_contact_handled = true;
				}
			}
			else if (!skipNightContactForDxr && ps_r4_native_contact_shadows && allow_contact_vp && Target->m_native_gfx->HasHiZThisFrame())
			{
				Target->m_native_gfx->DispatchContactShadows(posRt, mvRt, sunActive, svp_pass);
				if (Target->m_native_gfx->HasContactShadowsThisFrame())
					native_contact_handled = true;
			}

			mtCmdTasks.wait();
			if (workerCmd)
				dxDev.SubmitWorkerCommandLists(&workerSlot, 1);
		}
		else
		{
			if (wantDxrAo)
			{
				CDxrManagerDX12::Instance().DispatchRayTracedAO(
					posRt, mvRt, Target->m_native_gfx->GetSTBNTex(),
					Target->m_native_gfx->GetViewContext(), prevVP, prevValid, dlssRRActive, Target->Width, Target->Height);
			}
			if (wantDxrShadows)
			{
				xrDX12::NativePass::SSrvBind contactBind = xrDX12::NativePass::SSrvBind::Null();
				if (ps_r4_native_contact_shadows && Target->m_native_gfx->HasHiZThisFrame())
				{
					Target->m_native_gfx->DispatchContactShadows(posRt, mvRt, sunActive, svp_pass);
					if (Target->m_native_gfx->HasContactShadowsThisFrame())
						contactBind = Target->m_native_gfx->GetContactShadowSrvBind();
				}
				if (CDxrManagerDX12::Instance().DispatchRayTracedShadows(
					posRt, mvRt, Target->m_native_gfx->GetSTBNTex(),
					Target->m_native_gfx->GetViewContext(), prevVP, prevValid, dlssRRActive,
					Target->Width, Target->Height, contactBind))
				{
					native_contact_handled = true;
				}
			}
			else if (!skipNightContactForDxr && ps_r4_native_contact_shadows && allow_contact_vp && Target->m_native_gfx->HasHiZThisFrame())
			{
				Target->m_native_gfx->DispatchContactShadows(posRt, mvRt, sunActive, svp_pass);
				if (Target->m_native_gfx->HasContactShadowsThisFrame())
					native_contact_handled = true;
			}
		}

		// Export DXR RT Sun Shadows OR Hi-Z Contact Shadows to rt_ssfx_sss (strict mutual exclusion!)
		if (native_contact_handled && o.ssfx_sss && Target->rt_ssfx_sss && Target->rt_ssfx_sss->pSurface)
		{
			if (CDxrManagerDX12::Instance().HasShadowsThisFrame() && !svp_pass)
			{
				Target->m_native_gfx->ExportExternalContactShadow(
					Target->rt_ssfx_sss->pSurface->renderTarget,
					CDxrManagerDX12::Instance().GetShadowSrvBind(),
					Target->Width, Target->Height);
			}
			else if (Target->m_native_gfx->HasContactShadowsThisFrame())
			{
				Target->m_native_gfx->ExportContactShadows(
					Target->rt_ssfx_sss->pSurface->renderTarget, Target->Width, Target->Height);
			}
		}
	}

	// Legacy screen-space shadows fallback (strict mutual exclusion with Native Contact Shadows)
	if (o.ssfx_sss && allow_contact_vp && Target->s_ssfx_sss)
	{
		static bool sss_rendered = false;
		static bool sss_extended_rendered = false;

		if (!native_contact_handled)
		{
			if (ps_ssfx_sss_quality.z > 0.0f)
			{
				Target->phase_ssfx_sss();
				sss_rendered = true;
			}
			else if (sss_rendered)
			{
				sss_rendered = false;
				Target->clear_rt_neutral(Target->rt_ssfx_sss, 1.0f, 1.0f, 1.0f, 1.0f);
			}
		}

		if (!native_contact_handled && ps_ssfx_sss_quality.w > 0.0f && Target->s_ssfx_sss_ext)
		{
			Target->phase_ssfx_sss_ext(LP_normal);
			Target->m_ssfx_sss_ext_valid = true;
			sss_extended_rendered = true;
		}
		else if (sss_extended_rendered)
		{
			sss_extended_rendered = false;
			Target->m_ssfx_sss_ext_valid = false;
			Target->clear_rt_neutral(Target->rt_ssfx_sss_tmp, 1.0f, 1.0f, 1.0f, 1.0f);
		}
	}
}

void CRender::render_forward()
{
	PIX_EVENT(Forward_rendering);
	phase = PHASE_NORMAL;
	RImplementation.o.distortion = RImplementation.o.distortion_enabled;
	const bool fwd_clear = svp_clear_shared_list(true);

	// Priority-1 alpha/particles (campfire flames, smoke, glass) + strict-sorted + Rain + HUD
	// (Water is rendered just before forward pass inside phase_combine via Native PBR Water or fallback;
	//  3DSS / True PIP scopes & reflex sights are composited in phase_3DSSReticle inside phase_combine)
	const bool svpFwdCull = (Target == TargetSVP && ps_r__svp_cull != 0);
	if (svpFwdCull)
	{
		const auto& svp_mat = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.matrices[1] : Device.matrices[1];
		Fmatrix svp_full;
		svp_full.mul(svp_mat.mProject, svp_mat.mView);
		CDSGraphManager::svp_cull_begin(svp_full, true);
	}
	GMBase.r_dsgraph_render_static(1, fwd_clear);
	const bool busFwd = (Target == TargetMain) && GMBase.bus_mask_runs();
	if (busFwd)
		GMBase.r_dsgraph_bus_keep_forward();
	GMBase.r_dsgraph_render_dynamic(1, fwd_clear);
	GMBase.fade_render(fwd_clear);
	GMBase.r_dsgraph_render_sorted(false);
	if (svpFwdCull)
		CDSGraphManager::svp_cull_end();
	if (busFwd)
		GMBase.r_dsgraph_render_bus_forward();

	// Rain & weather effects are rendered before forward in phase_combine (matches R4 & SSS rain refraction)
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
// 3-Cascade Directional Sun Shadows (Exact R4 FixedConvexVolume Parity)
// ----------------------------------------------------------------------------
namespace
{
	constexpr float kSunCopInitialOffs = 1200.0f;

	static const Fvector3 kSunFrustumCorners[8] = {
		{ -1, -1, 0 }, { -1, -1, +1 },
		{ -1, +1, +1 }, { -1, +1, 0 },
		{ +1, +1, +1 }, { +1, +1, 0 },
		{ +1, -1, +1 }, { +1, -1, 0 }
	};
	static const int kSunFrustumFaces[6][4] = {
		{ 6, 7, 5, 4 }, { 1, 0, 7, 6 },
		{ 1, 2, 3, 0 }, { 3, 2, 4, 5 },
		{ 0, 3, 5, 7 }, { 1, 6, 4, 2 },
	};

	inline Fvector3 WformSun(const Fmatrix& m, const Fvector3& v)
	{
		Fvector4 r;
		r.x = v.x * m._11 + v.y * m._21 + v.z * m._31 + m._41;
		r.y = v.x * m._12 + v.y * m._22 + v.z * m._32 + m._42;
		r.z = v.x * m._13 + v.y * m._23 + v.z * m._33 + m._43;
		r.w = v.x * m._14 + v.y * m._24 + v.z * m._34 + m._44;
		const float invW = (_abs(r.w) > EPS_S) ? (1.0f / r.w) : 1.0f;
		return Fvector3{ r.x * invW, r.y * invW, r.z * invW };
	}

	inline void BuildOrthoOffCenterLH(Fmatrix& out, float l, float r, float b, float t, float zn, float zf)
	{
		out.identity();
		out._11 = 2.0f / (r - l);
		out._22 = 2.0f / (t - b);
		out._33 = 1.0f / (zf - zn);
		out._41 = (l + r) / (l - r);
		out._42 = (t + b) / (b - t);
		out._43 = zn / (zn - zf);
		out._44 = 1.0f;
	}

	bool IsOmnipartFaceInFrustumR5(const light* L, const CFrustum& main_frustum, const CFrustum* svp_frustum)
	{
		Fvector face_center;
		float face_radius;
		const bool has_volumetric =
			(ps_r4_native_graphics && ps_r4_volumetric_froxels) ||
			(RImplementation.o.advancedpp && ps_r2_ls_flags.is(R2FLAG_VOLUMETRIC_LIGHTS) &&
				(L->flags.bVolumetric || ps_ssfx_volumetric.x > 0.f));
		if (has_volumetric)
		{
			const float far_distance = L->range + EPS_S;
			const float half_depth = far_distance * 0.5f;
			const float p11 = _max(_abs(L->X.S.project._11), 0.1f);
			const float p22 = _max(_abs(L->X.S.project._22), 0.1f);
			const float half_width = far_distance / p11;
			const float half_height = far_distance / p22;
			face_center.mad(L->position, L->direction, half_depth);
			face_radius = _sqrt(_sqr(half_width) + _sqr(half_height) + _sqr(half_depth));
		}
		else
		{
			face_center.mad(L->position, L->direction, L->range * 0.5f);
			face_radius = L->range;
		}
		const float r_pad = face_radius * 1.01f + EPS_S;
		if (main_frustum.testSphere_dirty(face_center, r_pad))
			return true;
		if (svp_frustum && svp_frustum->testSphere_dirty(face_center, r_pad))
			return true;
		return false;
	}

	bool CheckGrassShadowR5(light* L, const CFrustum& VB)
	{
		// r2_lights_details turns them on below the top quality too
		if (ps_ssfx_grass_shadows.x < (ps_r2_ls_flags.test(R2FLAG_LIGHTS_DETAILS) ? 1 : 3) || !psDeviceFlags2.test(rsGrassShadow))
			return false;
		if (L->vis.distance > ps_ssfx_grass_shadows.z)
			return false;
		u32 mask = 0xff;
		CFrustum frust = VB;
		return frust.testSphere(L->position, L->range * 0.6f, mask) != fcvNone;
	}

	bool LightHasDecorObjectR5(const light* L)
	{
		for (int f = 0; f < 6; ++f)
		{
			if (L->decor_object[f] && !L->decor_object[f]->getDestroy())
				return true;
		}
		return false;
	}
}

// The middle and far cascades keep their own depth maps so they can be reused between redraws
CRender::CascadeCache* CRender::sun_cascade_cache(u32 cascade_ind)
{
	if (ps_r4_sun_cascade_cache <= 0 || cascade_ind == 0 || !TargetMain)
		return nullptr;
	if (cascade_ind == m_sun_cascades.size() - 1)
		return TargetMain->rt_smap_depth_far ? &m_cascade2_cache : nullptr;
	return (cascade_ind == 1 && TargetMain->rt_smap_depth_mid) ? &m_cascade1_cache : nullptr;
}

ref_rt& CRender::sun_cascade_smap(u32 cascade_ind)
{
	if (!sun_cascade_cache(cascade_ind))
		return TargetMain->rt_smap_depth;
	return (cascade_ind == m_sun_cascades.size() - 1) ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth_mid;
}

shared_str sun_caster_watch::name_of(CObject* object)
{
	return object ? object->cName() : shared_str("unnamed object");
}

void CRender::note_sun_casters(u32 cascade_ind)
{
	if (cascade_ind != 1 || !sun_cascade_cache(cascade_ind))
		return;

	const sun::cascade& cascade = m_sun_cascades[cascade_ind];
	m_cascade1_cache.casters_still = m_sun_casters.update(cascade.GMCascade.lstRenderables, ViewBase,
		m_sun_cascades[0].size * 0.4f, cascade.size, float(o.smapsize));
}

void CRender::extract_sun_cascades_static()
{
	PROF_EVENT("Extract Sun Cascades (Static)", PROF_CAT(Visibility));
	if (m_sun_cascades.empty())
		init_cacades();

	// Keep cascade sizes and biases dynamically synced with runtime ps_ssfx_shadow_cascades (GAMMA scripts update this after boot)
	if (m_sun_cascades.size() >= 3)
	{
		const float s0 = _max(ps_ssfx_shadow_cascades.x, 8.0f);
		const float s1 = _max(ps_ssfx_shadow_cascades.y, 20.0f);
		const float s2 = _max(ps_ssfx_shadow_cascades.z, 60.0f);
		if (_abs(m_sun_cascades[0].size - s0) > EPS || _abs(m_sun_cascades[1].size - s1) > EPS || _abs(m_sun_cascades[2].size - s2) > EPS)
		{
			const float fBias = -0.0000025f;
			m_sun_cascades[0].size = s0; m_sun_cascades[0].bias = s0 * fBias;
			m_sun_cascades[1].size = s1; m_sun_cascades[1].bias = s1 * fBias;
			m_sun_cascades[2].size = s2; m_sun_cascades[2].bias = s2 * fBias;
			m_cascade1_cache.valid = false;
			m_cascade2_cache.valid = false;
		}
	}

	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	const u32 cascadeCount = static_cast<u32>(m_sun_cascades.size());
	m_rt_sun_needs_render.assign(cascadeCount, 0);
	m_rt_sun_skipped_cascades.assign(cascadeCount, 0);
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	xr_vector<u32> activeCascades;
	activeCascades.reserve(cascadeCount);

	// Phase 2 Real-RT Sun: when hardware RT Sun replaces near/mid shadow cascades on Main View,
	// skip CPU static+dynamic culling of cascades 0 & 1 and keep only the cached far cascade for Froxel shafts.
	const bool svpActiveNow = Device.true_pip_on && Device.m_SecondViewport.IsSVPActive();
	const bool rtSunOnlyFar = (ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_shadows && ps_r5_dxr_sun_replace &&
		o.ssfx_sss && CDxrManagerDX12::Instance().IsReady() && !svpActiveNow);
	const bool needFarForFroxels = (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels != nullptr);

	// 1. Sequential chained FixedConvexVolume cascade setup (cascade[i+1].rays depends on cascade[i])
	for (u32 i = 0; i < cascadeCount; ++i)
	{
		if (prepare_sun_cascade(i))
		{
			if (rtSunOnlyFar && (i + 1u < cascadeCount || !needFarForFroxels))
			{
				m_sun_cascades[i].GMCascade.clear();
				m_rt_sun_skipped_cascades[i] = 1;
				if (CascadeCache* cache = sun_cascade_cache(i))
				{
					cache->valid = false;
					cache->reused = false;
				}
				continue;
			}
			m_rt_sun_needs_render[i] = 1;
			activeCascades.push_back(i);
		}
	}

	// 2. Parallel TBB static shadow caster traversal + capture (uses per-graph i_mask[fl_normal] == false, no global phase mutation)
	if (!activeCascades.empty())
	{
		CSector* rootSec = pOutdoorSector ? pOutdoorSector : pLastSector;

		if (ps_r4_parallel_cull && !PortalTraverseDbg_Enabled() && activeCascades.size() >= 2)
		{
			tbb::parallel_for(tbb::blocked_range<size_t>(0, activeCascades.size(), 1),
				[this, &activeCascades, rootSec](const tbb::blocked_range<size_t>& r)
				{
					for (size_t idx = r.begin(); idx < r.end(); ++idx)
					{
						sun::cascade& c = m_sun_cascades[activeCascades[idx]];
						c.GMCascade.clear();
						c.GMCascade.traverse(rootSec, c.cull_frustum, c.cull_COP, c.cull_xform);
						c.GMCascade.r_dsgraph_capture_static();
					}
				});
		}
		else
		{
			for (u32 ci : activeCascades)
			{
				sun::cascade& c = m_sun_cascades[ci];
				c.GMCascade.clear();
				c.GMCascade.traverse(rootSec, c.cull_frustum, c.cull_COP, c.cull_xform);
				c.GMCascade.r_dsgraph_capture_static();
			}
		}
	}
}

void CRender::extract_sun_cascades_dynamic()
{
	PROF_EVENT("Extract Sun Cascades (Dynamic)", PROF_CAT(Visibility));
	const u32 saved_phase = phase;
	phase = PHASE_SMAP;
	const u32 cascadeCount = static_cast<u32>(m_sun_cascades.size());
	for (u32 ci = 0; ci < cascadeCount; ++ci)
	{
		if (ci < m_rt_sun_needs_render.size() && m_rt_sun_needs_render[ci])
		{
			m_sun_cascades[ci].GMCascade.r_dsgraph_capture_dynamic();
			note_sun_casters(ci);
		}
	}
	phase = saved_phase;
}

void CRender::extract_sun_cascades()
{
	extract_sun_cascades_static();
	extract_sun_cascades_dynamic();
}

bool CRender::prepare_sun_cascade(u32 cascade_ind)
{
	if (cascade_ind >= m_sun_cascades.size())
		return false;

	// Use local pointer instead of mutating shared Lights.sun_adapted during parallel extraction
	light* fuckingsun = static_cast<light*>((cascade_ind < Lights.sun_cascades.size()
		? Lights.sun_cascades[cascade_ind] : Lights.sun_adapted)._get());
	if (!fuckingsun)
		return false;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	CascadeCache* cache = sun_cascade_cache(cascade_ind);
	if (cache)
		cache->reused = false;
	if (cache && cache->valid)
	{
		const bool isFarCascade = (cascade_ind == m_sun_cascades.size() - 1);
		u32 maxAge = (ps_r4_sun_cascade_cache == 1) ? 4u : u32(ps_r4_sun_cascade_cache);
		float maxMoveSq = 16.0f;
		float minDirDot = -1.0f;
		if (!isFarCascade)
		{
			// Every other frame at most, and only while the view and the casters hold still enough
			maxAge = cache->casters_still ? 2u : 0u;
			maxMoveSq = 0.25f;
			minDirDot = 0.99985f; // 1 degree
		}
		else if (maxAge == 4u && m_cascade1_cache.reused)
			maxAge = 3u; // redraw a frame early if the middle one is skipped now, so they do not land together

		const u32 age = Device.dwFrame - cache->last_frame;
		const float camMoveSq = Device.vCameraPosition.distance_to_sqr(cache->cam_pos);
		const float dirDot = Device.vCameraDirection.dotproduct(cache->cam_dir);
		const float sunDot = fuckingsun->direction.dotproduct(cache->sun_dir);
		const bool viewStill = camMoveSq < maxMoveSq && dirDot >= minDirDot && sunDot > 0.99999f;
		const bool reuse = age < maxAge && viewStill;
		if (!isFarCascade)
			m_sun_casters.report(reuse, cache->casters_still, viewStill);
		if (reuse)
		{
			cache->reused = true;
			cascade.xform = cache->xform;
			cascade.cull_xform = cache->xform;
			fuckingsun->X.D.combine = cache->xform;
			m_rt_sun_cascade_reused[cascade_ind] = true;
			return false;
		}
	}

	m_rt_sun_cascade_reused[cascade_ind] = false;

	CFrustum& cull_frustum = cascade.cull_frustum;
	xr_vector<Fplane> cull_planes;
	Fvector3& cull_COP = cascade.cull_COP;
	Fmatrix& cull_xform = cascade.cull_xform;

	Fmatrix ex_full, ex_full_inverse;
	ex_full.mul(Device.mProject, Device.mView);
	D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&ex_full_inverse), nullptr, reinterpret_cast<const D3DXMATRIX*>(&ex_full));

	{
		FPU::m64r();

		cull_COP.mad(Device.vCameraPosition, fuckingsun->direction, -kSunCopInitialOffs);

		Fmatrix mdir_View, mdir_Project;
		Fvector L_dir, L_up, L_right, L_pos;
		L_pos.set(fuckingsun->position);
		L_dir.set(fuckingsun->direction).normalize();
		L_right.set(1.0f, 0.0f, 0.0f);
		if (_abs(L_right.dotproduct(L_dir)) > 0.99f)
			L_right.set(0.0f, 0.0f, 1.0f);
		L_up.crossproduct(L_dir, L_right).normalize();
		L_right.crossproduct(L_up, L_dir).normalize();
		mdir_View.build_camera_dir(L_pos, L_dir, L_up);

		typedef FixedConvexVolume<false> t_cuboid;
		static t_cuboid light_cuboid;
		light_cuboid.view_frustum_rays.clear();
		if (cascade_ind == 0 || cascade.reset_chain)
		{
			for (int p = 0; p < 4; ++p)
			{
				Fvector3 near_p = WformSun(ex_full_inverse, kSunFrustumCorners[kSunFrustumFaces[4][p]]);
				Fvector3 edge_vec = WformSun(ex_full_inverse, kSunFrustumCorners[kSunFrustumFaces[5][p]]);
				edge_vec.sub(near_p);
				edge_vec.normalize();
				light_cuboid.view_frustum_rays.push_back(sun::ray(near_p, edge_vec));
			}
		}
		else
		{
			light_cuboid.view_frustum_rays = cascade.rays;
		}

		light_cuboid.view_ray.P = Device.vCameraPosition;
		light_cuboid.view_ray.D = Device.vCameraDirection;
		light_cuboid.light_ray.P = L_pos;
		light_cuboid.light_ray.D = L_dir;

		Fplane light_top_plane;
		light_top_plane.build_unit_normal(L_pos, L_dir);
		const float dist = light_top_plane.classify(Device.vCameraPosition);

		const float map_size = cascade.size;
		BuildOrthoOffCenterLH(mdir_Project, -map_size * 0.5f, map_size * 0.5f, -map_size * 0.5f, map_size * 0.5f,
			0.1f, _max(dist + map_size, 10.0f));

		const float view_dim = float(o.smapsize ? o.smapsize : 2048u);
		Fmatrix m_viewport = {
			view_dim * 0.5f, 0.0f,             0.0f, 0.0f,
			0.0f,           -view_dim * 0.5f,  0.0f, 0.0f,
			0.0f,            0.0f,             1.0f, 0.0f,
			view_dim * 0.5f, view_dim * 0.5f,  0.0f, 1.0f
		};
		Fmatrix m_viewport_inv;
		m_viewport_inv.invert(m_viewport);

		cull_xform.mul(mdir_Project, mdir_View);
		Fmatrix cull_xform_inv;
		cull_xform_inv.invert(cull_xform);

		for (int p = 0; p < 8; ++p)
			light_cuboid.light_cuboid_points[p] = WformSun(cull_xform_inv, kSunFrustumCorners[p]);

		for (int plane = 0; plane < 4; ++plane)
			for (int pt = 0; pt < 4; ++pt)
				light_cuboid.light_cuboid_polys[plane].points[pt] = kSunFrustumFaces[plane][pt];

		Fvector lightXZshift;
		light_cuboid.compute_caster_model_fixed(cull_planes, lightXZshift, cascade.size, cascade.reset_chain);

		if (cascade_ind < m_sun_cascades.size() - 1)
			m_sun_cascades[cascade_ind + 1].rays = light_cuboid.view_frustum_rays;

		Fvector cam_shifted = L_pos;
		cam_shifted.add(lightXZshift);

		mdir_View.identity();
		mdir_View.build_camera_dir(cam_shifted, L_dir, L_up);
		cull_xform.identity();
		cull_xform.mul(mdir_Project, mdir_View);
		cull_xform_inv.invert(cull_xform);

		cull_frustum._clear();
		for (u32 p = 0; p < cull_planes.size(); ++p)
			cull_frustum._add(cull_planes[p]);

		if (ps_r4_native_graphics && ps_r4_native_shadow_stab)
		{
			// Exact 1-texel world-space origin stabilization in light-clip space (matches R4 R_sun.cpp)
			const float halfSmap = view_dim * 0.5f;
			Fvector shadowOrigin = { 0.0f, 0.0f, 0.0f };
			cull_xform.transform(shadowOrigin);
			shadowOrigin.x *= halfSmap;
			shadowOrigin.y *= halfSmap;

			const float roundX = floorf(shadowOrigin.x + 0.5f);
			const float roundY = floorf(shadowOrigin.y + 0.5f);
			const float offsetX = (roundX - shadowOrigin.x) / halfSmap;
			const float offsetY = (roundY - shadowOrigin.y) / halfSmap;

			Fmatrix texelSnap;
			texelSnap.translate(offsetX, offsetY, 0.0f);
			cull_xform.mulA_44(texelSnap);
		}
		else
		{
			Fvector cam_proj = Device.vCameraPosition;
			const float align_aim_step_coef = 4.0f;
			cam_proj.set(floorf(cam_proj.x / align_aim_step_coef) + align_aim_step_coef * 0.5f,
				floorf(cam_proj.y / align_aim_step_coef) + align_aim_step_coef * 0.5f,
				floorf(cam_proj.z / align_aim_step_coef) + align_aim_step_coef * 0.5f);
			cam_proj.mul(align_aim_step_coef);
			Fvector cam_pixel = WformSun(cull_xform, cam_proj);
			cam_pixel = WformSun(m_viewport, cam_pixel);
			Fvector shift_proj = lightXZshift;
			cull_xform.transform_dir(shift_proj);
			m_viewport.transform_dir(shift_proj);

			const float align_granularity = 4.0f;
			shift_proj.x = shift_proj.x > 0.0f ? align_granularity : -align_granularity;
			shift_proj.y = shift_proj.y > 0.0f ? align_granularity : -align_granularity;
			shift_proj.z = 0.0f;

			cam_pixel.x = (cam_pixel.x / align_granularity - floorf(cam_pixel.x / align_granularity)) * align_granularity;
			cam_pixel.y = (cam_pixel.y / align_granularity - floorf(cam_pixel.y / align_granularity)) * align_granularity;
			cam_pixel.z = 0.0f;
			cam_pixel.sub(shift_proj);

			m_viewport_inv.transform_dir(cam_pixel);
			cull_xform_inv.transform_dir(cam_pixel);
			Fvector diff = cam_pixel;
			diff.mul(-1.0f);
			Fmatrix adjust;
			adjust.translate(diff);
			cull_xform.mulB_44(adjust);
		}

		cascade.xform = cull_xform;
		m_rt_sun_light_view[cascade_ind] = Fidentity;
		m_rt_sun_light_proj[cascade_ind] = cull_xform;

		const s32 limit = s32(o.smapsize) - 1;
		fuckingsun->X.D.minX = 0;
		fuckingsun->X.D.maxX = limit;
		fuckingsun->X.D.minY = 0;
		fuckingsun->X.D.maxY = limit;
		fuckingsun->X.D.combine = cull_xform;

		if (cache)
		{
			cache->valid = true;
			cache->last_frame = Device.dwFrame;
			cache->xform = cull_xform;
			cache->cam_pos = Device.vCameraPosition;
			cache->cam_dir = Device.vCameraDirection;
			cache->sun_dir = L_dir;
		}

		FPU::m24r();
	}
	return true;
}

void CRender::draw_sun_cascade_smap(u32 cascade_ind)
{
	PIX_EVENT(SE_SUN_SMAP);
	if (cascade_ind < Lights.sun_cascades.size())
		Lights.sun_adapted = Lights.sun_cascades[cascade_ind];
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || cascade_ind >= m_sun_cascades.size())
		return;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const u32 subPhase = (cascade_ind == 0) ? SE_SUN_NEAR : (cascade_ind == 1 ? SE_SUN_MIDDLE : SE_SUN_FAR);

	fuckingsun->X.D.combine = cascade.xform;
	fuckingsun->X.D.minX = 0;
	fuckingsun->X.D.maxX = s32(o.smapsize) - 1;
	fuckingsun->X.D.minY = 0;
	fuckingsun->X.D.maxY = s32(o.smapsize) - 1;
	fuckingsun->X.D.transluent = FALSE;

	if (m_rt_sun_cascade_reused[cascade_ind])
		return;

	phase = PHASE_SMAP;
	ref_rt& smapTarget = sun_cascade_smap(cascade_ind);
	xrDX12::CDx12Backend::Instance().ResetScissor();
	TargetMain->phase_smap_spot_clear(smapTarget);
	TargetMain->phase_smap_direct(fuckingsun, smapTarget, subPhase);

	const bool hasDeferredShadows = !cascade.GMCascade.RGraph.mapStaticPasses[0][0].empty() ||
		!cascade.GMCascade.RGraph.mapDynamicPasses[0][0].empty();
	if (hasDeferredShadows)
	{
		auto* smapRtPtr = (smapTarget && smapTarget->pSurface) ? smapTarget->pSurface->renderTarget : nullptr;
		if (ps_r4_meshlets && CMeshletManagerDX12::Instance().IsReady() && !cascade.GMCascade.RGraph.mapStaticPasses[0][0].empty())
		{
			// Ortho frustum-only meshlet culling (cone cull disabled for shadow maps to match R4 R_sun.cpp)
			const bool hwOk = CMeshletManagerDX12::Instance().DispatchShadowMeshShaders(
				smapRtPtr, cascade.xform, Device.m_rt_view.vCameraPosition, fuckingsun->direction, false);
			if (!hwOk)
			{
				CMeshletManagerDX12::Instance().DispatchCull(
					cascade.xform, Device.m_rt_view.vCameraPosition, true, fuckingsun->direction,
					xrDX12::NativePass::SSrvBind::Null(), Fidentity, Fidentity, Fidentity, 0u, 0u, 0u,
					false, false);
			}
			TargetMain->phase_smap_direct(fuckingsun, smapTarget, subPhase);
		}
		RCache.set_CullMode(CULL_CCW);
		RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(Fidentity);
		RCache.set_xform_project(fuckingsun->X.D.combine);
		cascade.GMCascade.r_dsgraph_render_static(0, true);
		CMeshletManagerDX12::Instance().EndCullPass();
		cascade.GMCascade.r_dsgraph_render_dynamic(0, true);
		RCache.arm_smap_null_ps(false);

		// Grass shadows into sun cascades (matches R4 R_sun.cpp)
		if (Details && Details->dtSlots && psDeviceFlags2.test(rsGrassShadow) && cascade_ind <= ps_ssfx_grass_shadows.x)
		{
			Details->fade_distance = dm_fade * dm_fade * ps_ssfx_grass_shadows.y;
			Details->hw_Run_Begin(&cascade.cull_frustum, cascade_ind);
			Details->Render();
			Details->hw_Run_End();
		}
	}
}

void CRender::render_sun_cascades()
{
	if (m_sun_cascades.empty())
		init_cacades();

	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	// Phase 2 Real-RT Sun: replace near/mid shadow maps completely with hardware RT Sun (rt_ssfx_sss)
	// so there is ZERO double-darkening, ZERO cascade seams, and ZERO near/mid SMAP rasterization cost.
	// Falls back cleanly when ADS'd through True PIP scope (where accum_sun_far ignores rt_ssfx_sss).
	const bool rtSunReplacesCascades = (ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_shadows && ps_r5_dxr_sun_replace &&
		o.ssfx_sss && CDxrManagerDX12::Instance().HasShadowsThisFrame() && !Device.m_SecondViewport.dual_accum);

	if (rtSunReplacesCascades)
	{
		const u32 farIdx = static_cast<u32>(m_sun_cascades.size()) - 1u;
		sun::cascade& farCascade = m_sun_cascades[farIdx];

		// Keep only the cached far cascade for Froxel volumetric sun shafts (never bound to accum_direct_cascade)
		if (ps_r4_volumetric_froxels && TargetMain->m_froxels)
		{
			draw_sun_cascade_smap(farIdx);
			ref_rt& farSmap = sun_cascade_smap(farIdx);
			auto* smapRt = (farSmap && farSmap->pSurface) ? farSmap->pSurface->renderTarget : nullptr;
			if (smapRt)
			{
				TargetMain->m_froxels->EvaluateSunCascade(
					farIdx, smapRt, farCascade.xform, 0.0f, ps_r4_volumetric_range, float(o.smapsize), farCascade.bias);
			}
		}

		// Clear rt_smap_depth to 1.0 (unoccluded) so accum_direct_cascade(SE_SUN_FAR) uses RT Sun (rt_ssfx_sss)
		// as the 100% sole sun shadow source while preserving exact mod BRDF + live moving cloud shadows!
		phase = PHASE_NORMAL;
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(Device.m_rt_view.mView);
		RCache.set_xform_project(Device.m_rt_view.mProject);
		TargetMain->SetActive();
		TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth);
		if (farIdx < Lights.sun_cascades.size())
			Lights.sun_adapted = Lights.sun_cascades[farIdx];
		TargetMain->accum_direct_cascade(SE_SUN_FAR, farCascade.xform, farCascade.xform, farCascade.bias);
	}
	else
	{
		// If extract_sun_cascades_static() skipped a cascade anticipating RT sun, but RT sun fell back
		// on this frame (e.g. DispatchRayTracedShadows failed), populate its static casters synchronously
		// so rasterized sun shadows never silently vanish for the frame.
		CSector* rootSec = pOutdoorSector ? pOutdoorSector : pLastSector;
		for (u32 i = 0; i < m_sun_cascades.size(); ++i)
		{
			if (i < m_rt_sun_skipped_cascades.size() && m_rt_sun_skipped_cascades[i] && rootSec)
			{
				sun::cascade& c = m_sun_cascades[i];
				c.GMCascade.clear();
				c.GMCascade.traverse(rootSec, c.cull_frustum, c.cull_COP, c.cull_xform);
				c.GMCascade.r_dsgraph_capture_static();
				m_rt_sun_skipped_cascades[i] = 0;
			}
			render_sun_cascade(i);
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
	if (cascade_ind < Lights.sun_cascades.size())
		Lights.sun_adapted = Lights.sun_cascades[cascade_ind];
	light* fuckingsun = static_cast<light*>(Lights.sun_adapted._get());
	if (!fuckingsun || cascade_ind >= m_sun_cascades.size())
		return;

	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const u32 subPhase = (cascade_ind == 0) ? SE_SUN_NEAR : (cascade_ind == 1 ? SE_SUN_MIDDLE : SE_SUN_FAR);
	const bool useCacheRt = (sun_cascade_cache(cascade_ind) != nullptr);
	ref_rt& smapTarget = sun_cascade_smap(cascade_ind);

	draw_sun_cascade_smap(cascade_ind);

	// Restore camera matrices and evaluate Native Froxels + PCSS for this cascade, then accumulate sun cascade
	phase = PHASE_NORMAL;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);

	{
		auto* smapRt = (smapTarget && smapTarget->pSurface) ? smapTarget->pSurface->renderTarget : nullptr;
		if (smapRt && ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels)
		{
			const float zMin = (cascade_ind == 0) ? 0.0f : m_sun_cascades[cascade_ind - 1].size * 0.45f;
			const float zMax = (cascade_ind == m_sun_cascades.size() - 1) ? ps_r4_volumetric_range : cascade.size * 0.45f;
			TargetMain->m_froxels->EvaluateSunCascade(cascade_ind, smapRt, cascade.xform, zMin, zMax, float(o.smapsize), cascade.bias);
		}
	}

	Fmatrix xformPrev = (cascade_ind > 0) ? m_sun_cascades[cascade_ind - 1].xform : cascade.xform;
	auto doAccum = [&]()
	{
		if (useCacheRt && smapTarget->pTexture)
			RCache.override_Texture(r2_RT_smap_depth, smapTarget->pTexture);
		Target->accum_direct_cascade(subPhase, cascade.xform, xformPrev, cascade.bias);
		if (useCacheRt && TargetMain->rt_smap_depth && TargetMain->rt_smap_depth->pTexture)
			RCache.override_Texture(r2_RT_smap_depth, TargetMain->rt_smap_depth->pTexture);
	};

	TargetMain->SetActive();
	doAccum();
	if (Device.m_SecondViewport.dual_accum)
		Device.m_SecondViewport.dual_accum(doAccum);
}

void CRender::render_smap_direct(Fmatrix& /*mCombined*/) {}

void CRender::shadowmap_sun_cascades() {}
void CRender::shadowmap_sun_cascade(u32 /*cascade_ind*/) {}

// ----------------------------------------------------------------------------
// Dynamic Lights (Multi-Batch Shadow Atlases + OCCQ + Exact Sector Parity)
// ----------------------------------------------------------------------------
void CRender::extract_lights_shadowmaps(light_Package& LP)
{
	// 1. Visibility & OCCQ filtering (matches R4 lights_render.cpp: culls behind-wall lights before shadow packing)
	CFrustum svp_frustum;
	const CFrustum* p_svp_frustum = nullptr;
	if (Device.m_SecondViewport.IsSVPActive())
	{
		Fmatrix svp_full;
		svp_full.mul(Device.matrices[1].mProject, Device.matrices[1].mView);
		svp_frustum.CreateFromMatrix(svp_full, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
		p_svp_frustum = &svp_frustum;
	}

	const bool allow_omnipart_cull = !ps_r2_ls_flags.test(R2FLAG_GI);
	if (!ps_r2_shadow_omnipart_vischeck)
	{
		// Update each omnipart parent once before per-face filtering (independent of face order in LP.v_shadowed)
		for (light* L : LP.v_shadowed)
		{
			if (L && L->m_parent && L->m_parent->omnipart[0] == L)
			{
				L->m_parent->vis_update();
				for (int f = 0; f < 6; ++f)
				{
					L->m_parent->omnipart[f]->vis.pending = L->m_parent->vis.pending;
					L->m_parent->omnipart[f]->vis.visible = L->m_parent->vis.visible;
				}
			}
		}
	}

	LP.v_shadowed.erase(std::remove_if(LP.v_shadowed.begin(), LP.v_shadowed.end(),
		[this, allow_omnipart_cull, p_svp_frustum](light* L)
		{
			if (!L)
				return true;
			if (!L->m_parent || ps_r2_shadow_omnipart_vischeck)
				L->vis_update();

			if (!L->vis.visible)
				return true;

			if (!ViewBase.testSphere_dirty(L->position, L->range) &&
				!(p_svp_frustum && p_svp_frustum->testSphere_dirty(L->position, L->range)))
			{
				return true;
			}

			L->xform_calc();
			if (allow_omnipart_cull && L->flags.type == IRender_Light::OMNIPART &&
				!IsOmnipartFaceInFrustumR5(L, ViewBase, p_svp_frustum))
			{
				return true;
			}

			L->optimize_smap_size();
			return false;
		}), LP.v_shadowed.end());

	for (light* L : LP.v_point)
	{
		if (!L) continue;
		L->vis_update();
		if (L->vis.visible && (ViewBase.testSphere_dirty(L->position, L->range) ||
			(p_svp_frustum && p_svp_frustum->testSphere_dirty(L->position, L->range))))
		{
			L->xform_calc();
		}
		else
		{
			L->vis.visible = false;
		}
	}
	for (light* L : LP.v_spot)
	{
		if (!L) continue;
		L->vis_update();
		if (L->vis.visible && (ViewBase.testSphere_dirty(L->position, L->range) ||
			(p_svp_frustum && p_svp_frustum->testSphere_dirty(L->position, L->range))))
		{
			L->xform_calc();
		}
		else
		{
			L->vis.visible = false;
		}
	}

	if (LP.v_shadowed.empty() || !TargetMain || !TargetMain->rt_smap_depth)
		return;

	// 2. Multi-batch shadow atlas packing (ZERO 24-light cap, ZERO unshadowed wall-bleed fallback!)
	static xr_vector<light*> refactored;
	refactored.clear();
	xr_vector<light*>& source = LP.v_shadowed;
	const u32 total = static_cast<u32>(source.size());
	for (u16 smap_ID = 0; refactored.size() != total && !source.empty(); ++smap_ID)
	{
		LP_smap_pool.initialize(o.smapsize);
		std::sort(source.begin(), source.end(), [](const light* a, const light* b) { return a->X.S.size > b->X.S.size; });
		const size_t beforeCount = source.size();
		source.erase(std::remove_if(source.begin(), source.end(), [this, smap_ID](light* L)
		{
			SMAP_Rect R;
			if (LP_smap_pool.push(R, L->X.S.size))
			{
				L->X.S.posX = R.min.x;
				L->X.S.posY = R.min.y;
				L->vis.smap_ID = smap_ID;
				refactored.push_back(L);
				return true;
			}
			return false;
		}), source.end());
		if (source.size() == beforeCount)
			break; // Safety against oversized light preventing progress
	}
	std::reverse(refactored.begin(), refactored.end());
	LP.v_shadowed.swap(refactored);

	// 3. Parallel TBB static shadow caster culling from each light's actual spatial sector
	//    (stationary lights with m_moving_frames >= 32 reuse their cached static shadow draw list, matching R4)
	const u32 savedPhase = phase;
	phase = PHASE_SMAP;
	static xr_vector<light*> staticCullLights;
	staticCullLights.clear();
	staticCullLights.reserve(LP.v_shadowed.size());
	for (light* L : LP.v_shadowed)
	{
		if (L && !LightHasDecorObjectR5(L) && L->m_moving_frames < 32u && !smap_cache_reusable(L, Device.vCameraPosition))
			staticCullLights.push_back(L);
	}

	auto cullStaticLight = [this](light* L)
	{
		L->GMLight.RGraph.clear_static<false>();
		CSector* startSec = (L->SpatialComponent && L->SpatialComponent->spatial.sector)
			? static_cast<CSector*>(L->SpatialComponent->spatial.sector)
			: (pLastSector ? pLastSector : pOutdoorSector);
		L->GMLight.traverse(startSec, L->X.S.frustum, L->position, L->X.S.combine);
		L->GMLight.r_dsgraph_capture_static();
		L->m_moving_frames++;
	};

	if (ps_r4_parallel_cull && !PortalTraverseDbg_Enabled() && staticCullLights.size() >= 2)
	{
		tbb::parallel_for(tbb::blocked_range<size_t>(0, staticCullLights.size(), 1),
			[&cullStaticLight](const tbb::blocked_range<size_t>& r)
			{
				for (size_t i = r.begin(); i < r.end(); ++i)
					cullStaticLight(staticCullLights[i]);
			});
	}
	else
	{
		for (light* L : staticCullLights)
			cullStaticLight(L);
	}

	// 4. Dynamic shadow caster capture (respecting decor_object and ignore_object so lamps don't self-shadow)
	for (light* L : LP.v_shadowed)
	{
		if (!L) continue;
		if (LightHasDecorObjectR5(L))
		{
			L->GMLight.clear();
			for (int f = 0; f < 6; ++f)
			{
				if (L->decor_object[f] && !L->decor_object[f]->getDestroy())
					L->decor_object[f]->renderable_Render(&L->GMLight);
			}
		}
		else
		{
			L->GMLight.r_dsgraph_capture_dynamic(L->ignore_object);
		}
	}

	phase = savedPhase;
}

void CRender::smap_cache_release_locked(light* L)
{
	if (!L)
		return;
	light::_smap_cache& C = L->smap_cache;
	for (u32 y = 0; y < C.cells; ++y)
		for (u32 x = 0; x < C.cells; ++x)
			m_smapCacheOwner[C.cell + y * SMAP_CACHE_GRID + x] = nullptr;
	C.cells = 0;
	C.valid = false;
	C.static_casters = false;
	C.has_trees = false;
}

void CRender::smap_cache_release(light* L)
{
	m_smapCacheLock.Enter();
	smap_cache_release_locked(L);
	m_smapCacheLock.Leave();
}

void CRender::smap_cache_invalidate()
{
	m_smapCacheLock.Enter();
	for (light* owner : m_smapCacheOwner)
	{
		if (owner)
			owner->smap_cache.valid = false;
	}
	m_smapCacheLock.Leave();
}

bool CRender::smap_cache_acquire(light* L, u32 cur_frame)
{
	m_smapCacheLock.Enter();
	light::_smap_cache& C = L->smap_cache;
	if (C.size != L->X.S.size || memcmp(&C.combine, &L->X.S.combine, sizeof(Fmatrix)) != 0)
	{
		// Moving or resizing face: draw normally this frame so we never thrash the cache page.
		C.size = L->X.S.size;
		C.combine = L->X.S.combine;
		C.valid = false;
		C.uncacheable = false;
		m_smapCacheLock.Leave();
		return false;
	}
	if (C.uncacheable || L->get_hud_mode())
	{
		smap_cache_release_locked(L);
		m_smapCacheLock.Leave();
		return false;
	}

	const u32 rows = o.smapsize / SMAP_CACHE_CELL;
	const u32 columns = 2 * rows;
	const u32 cells = (L->X.S.size + SMAP_CACHE_CELL - 1) / SMAP_CACHE_CELL;
	if (cells == 0 || cells > rows || columns > SMAP_CACHE_GRID)
	{
		smap_cache_release_locked(L);
		m_smapCacheLock.Leave();
		return false;
	}

	if (C.cells != cells)
	{
		smap_cache_release_locked(L);

		// Prefer free cells, then the least-recently-used block whose owners haven't been used
		// in this or the previous frame (prevents same-frame ping-pong eviction under saturation).
		u32 best = u32(-1);
		u32 best_age = u32(-1);
		for (u32 y = 0; best_age && y + cells <= rows; ++y)
		{
			for (u32 x = 0; best_age && x + cells <= columns; ++x)
			{
				u32 youngest = 0;
				bool usable = true;
				for (u32 cy = y; usable && cy < y + cells; ++cy)
				{
					for (u32 cx = x; cx < x + cells; ++cx)
					{
						const light* owner = m_smapCacheOwner[cy * SMAP_CACHE_GRID + cx];
						if (!owner)
							continue;
						if (owner->smap_cache.used_frame + 1 >= cur_frame)
						{
							usable = false;
							break;
						}
						youngest = _max(youngest, owner->smap_cache.used_frame + 1);
					}
				}
				if (usable && youngest < best_age)
				{
					best = y * SMAP_CACHE_GRID + x;
					best_age = youngest;
				}
			}
		}
		if (best == u32(-1))
		{
			m_smapCacheLock.Leave();
			return false;
		}

		for (u32 y = 0; y < cells; ++y)
		{
			for (u32 x = 0; x < cells; ++x)
			{
				light*& owner = m_smapCacheOwner[best + y * SMAP_CACHE_GRID + x];
				if (owner)
					smap_cache_release_locked(owner);
				owner = L;
			}
		}
		C.cell = u16(best);
		C.cells = u8(cells);
		C.x = u16((best % SMAP_CACHE_GRID) * SMAP_CACHE_CELL);
		C.y = u16((best / SMAP_CACHE_GRID) * SMAP_CACHE_CELL);
	}
	C.used_frame = cur_frame;
	m_smapCacheLock.Leave();
	return true;
}

bool CRender::smap_cache_reusable(light* L, const Fvector& cam_pos)
{
	if (!ps_r4_static_shadow_cache || !L || L->m_moving_frames == 0 || L->get_hud_mode())
		return false;
	if (!TargetMain || !TargetMain->rt_smap_cache._get() || !TargetMain->rt_smap_cache->pZRT)
		return false;
	const light::_smap_cache& C = L->smap_cache;
	if (!C.valid || C.uncacheable)
		return false;
	if (C.size != L->X.S.size || memcmp(&C.combine, &L->X.S.combine, sizeof(Fmatrix)) != 0)
		return false;
	if (C.cells != (L->X.S.size + SMAP_CACHE_CELL - 1) / SMAP_CACHE_CELL)
		return false;
	const float camera_distance = cam_pos.distance_to(L->position);
	return _abs(camera_distance - C.camera_distance) <= 0.15f * _max(C.camera_distance, 1.f);
}

static bool LightHasDynamicOpaqueCastersR5(const light* L)
{
	for (u32 iPass = 0; iPass < SHADER_PASSES_MAX; ++iPass)
	{
		if (!L->GMLight.RGraph.mapDynamicPasses[0][iPass].empty())
			return true;
	}
	return false;
}

void CRender::render_light_shadowmap_r5(light* L, bool decorative_light, bool wantGrassShadow, const Fvector& cam_pos, u32 cur_frame)
{
	PIX_EVENT(RENDER_SHADOWS);
	const bool shadow_cache = ps_r4_static_shadow_cache && !decorative_light &&
		TargetMain && TargetMain->rt_smap_cache._get() && TargetMain->rt_smap_cache->pZRT;

	bool use_cached_static = false;
	if (shadow_cache && smap_cache_acquire(L, cur_frame))
	{
		light::_smap_cache& C = L->smap_cache;
		const float camera_distance = cam_pos.distance_to(L->position);
		const bool need_bake = !C.valid || (_abs(camera_distance - C.camera_distance) > 0.15f * _max(C.camera_distance, 1.f));
		if (need_bake)
		{
			bool has_static_non_trees = false;
			bool has_trees = false;
			bool has_volatile = false;
			for (u32 iPass = 0; iPass < SHADER_PASSES_MAX && !has_volatile; ++iPass)
			{
				for (const auto& packet : L->GMLight.RGraph.mapStaticPasses[0][iPass])
				{
					const u32 type = packet.item.pVisual->Type;
					if (type == MT_TREE_ST || type == MT_TREE_PM)
						has_trees = true;
					else if (type == MT_SKELETON_GEOMDEF_ST || type == MT_SKELETON_GEOMDEF_PM)
					{
						has_volatile = true;
						break;
					}
					else
						has_static_non_trees = true;
				}
			}
			if (has_volatile)
			{
				C.uncacheable = true;
				smap_cache_release(L);
			}
			else
			{
				if (has_static_non_trees)
				{
					TargetMain->phase_smap_cache(L);
					RCache.set_xform_world(Fidentity);
					RCache.set_xform_view(L->rt_s_view());
					RCache.set_xform_project(L->rt_s_project());
					L->GMLight.r_dsgraph_render_static(0, false, 1); // non-tree static opaque casters only
				}
				C.static_casters = has_static_non_trees;
				C.has_trees = has_trees;
				C.camera_distance = camera_distance;
				C.valid = true;
				use_cached_static = true;
			}
		}
		else
		{
			use_cached_static = true;
		}
	}

	TargetMain->phase_smap_spot(L);
	if (use_cached_static)
	{
		const light::_smap_cache& C = L->smap_cache;
		if (C.static_casters)
			TargetMain->smap_cache_blit(L);

		const bool has_dyn = LightHasDynamicOpaqueCastersR5(L);
		if (C.has_trees || has_dyn || wantGrassShadow)
		{
			RCache.set_xform_world(Fidentity);
			RCache.set_xform_view(L->rt_s_view());
			RCache.set_xform_project(L->rt_s_project());
			if (C.has_trees)
				L->GMLight.r_dsgraph_render_static(0, false, 2); // swaying trees overlaid every frame
			if (has_dyn)
				L->GMLight.r_dsgraph_render_dynamic(0, true);
			if (wantGrassShadow)
			{
				Details->fade_distance = -1.0f;
				Details->light_position.set(L->rt_position());
				Details->hw_Render(L);
			}
		}
	}
	else
	{
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(L->rt_s_view());
		RCache.set_xform_project(L->rt_s_project());
		L->GMLight.r_dsgraph_render_static(0, false);
		L->GMLight.r_dsgraph_render_dynamic(0, true);
		if (wantGrassShadow)
		{
			Details->fade_distance = -1.0f;
			Details->light_position.set(L->rt_position());
			Details->hw_Render(L);
		}
	}
	L->X.S.transluent = FALSE;
}

void CRender::render_lights_shadowmaps(light_Package& /*LP*/) {}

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

		for (light* L : LP.v_point)    if (L && L->vis.visible) s_frameClusterPts.push_back(L);
		for (light* L : LP.v_spot)     if (L && L->vis.visible) s_frameClusterSpots.push_back(L);
		for (light* L : LP.v_shadowed) if (L && L->vis.visible) s_frameClusterShadowed.push_back(L);
	}

	// 0. Lights with ray traced shadows skip their shadow map. They are shaded into dedicated rt_dxr_lights
	// (avoiding rt_Generic_2 collision with legacy volumetric cones), then DispatchRayTracedDynamicLights
	// shadows them and adds them to the accumulator.
	static xr_vector<light*> rtLights;
	rtLights.clear();
	if (!LP.v_shadowed.empty() && ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_dyn_lights &&
		TargetMain && TargetMain->m_native_gfx &&
		TargetMain->m_native_gfx->HasHiZThisFrame() && CDxrManagerDX12::Instance().IsReady() &&
		TargetMain->EnsureDxrLightsRt() && (!Device.m_SecondViewport.dual_accum || (TargetSVP && TargetSVP->EnsureDxrLightsRt())))
	{
		static xr_vector<const void*> rtHandledParents;
		static xr_vector<light*> froxelRtPts, froxelRtSpots;
		rtHandledParents.clear();
		froxelRtPts.clear();
		froxelRtSpots.clear();

		const bool wasEmptyBeforeFilter = s_frameDxrRtLights.empty();

		std::copy_if(LP.v_shadowed.begin(), LP.v_shadowed.end(), std::back_inserter(rtLights),
			[](light* L) -> bool
			{
				if (!L || !L->vis.visible || L->flags.bHudMode || LightHasDecorObjectR5(L))
					return false;
				if (L->flags.type == IRender_Light::OMNIPART)
				{
					const void* key = L->m_parent ? static_cast<const void*>(L->m_parent) : static_cast<const void*>(L);
					if (std::find(rtHandledParents.begin(), rtHandledParents.end(), key) != rtHandledParents.end())
						return true; // Parent campfire/lamp already captured as a single spherical RT light!
					if (s_frameDxrRtLights.size() >= CDxrManagerDX12::kMaxRtDynLights)
						return false;
					rtHandledParents.push_back(key);
					s_frameDxrRtLights.push_back(PackDxrWorldLight(L, false, true));
					froxelRtPts.push_back(L);
					return true;
				}
				if (L->flags.type == IRender_Light::SPOT)
				{
					if (s_frameDxrRtLights.size() >= CDxrManagerDX12::kMaxRtDynLights)
						return false;
					s_frameDxrRtLights.push_back(PackDxrWorldLight(L, true, true));
					froxelRtSpots.push_back(L);
					return true;
				}
				return false;
			});

		if (wasEmptyBeforeFilter && !rtLights.empty())
		{
			TargetMain->clear_rt_neutral(TargetMain->rt_dxr_lights, 0.0f, 0.0f, 0.0f, 0.0f);
			if (Device.m_SecondViewport.dual_accum && TargetSVP && TargetSVP->rt_dxr_lights)
				TargetSVP->clear_rt_neutral(TargetSVP->rt_dxr_lights, 0.0f, 0.0f, 0.0f, 0.0f);
		}

		if (ps_r4_volumetric_froxels && TargetMain->m_froxels && (!froxelRtPts.empty() || !froxelRtSpots.empty()))
			TargetMain->m_froxels->CollectDynamicLights(froxelRtPts, froxelRtSpots);
	}

	// 1. Shadowed dynamic lights (multi-batch atlas: every visible shadowed light gets a real shadow map)
	if (!LP.v_shadowed.empty() && TargetMain && TargetMain->rt_smap_depth)
	{
		PIX_EVENT(SHADOWED_LIGHTS);
		const u32 cur_frame = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame;
		const Fvector cam_pos = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;

		static xr_vector<light*> batchLights, batchRtLights;
		while (!LP.v_shadowed.empty())
		{
			batchLights.clear();
			batchRtLights.clear();
			const u16 sid = LP.v_shadowed.back()->vis.smap_ID;

			TargetMain->SetActive();
			TargetMain->phase_smap_spot_clear(TargetMain->rt_smap_depth);
			phase = PHASE_SMAP;
			RCache.arm_smap_null_ps(ps_r__smap_null_ps != 0);

			while (!LP.v_shadowed.empty() && LP.v_shadowed.back()->vis.smap_ID == sid)
			{
				light* L = LP.v_shadowed.back();
				LP.v_shadowed.pop_back();
				if (!L || L->X.S.size == 0)
					continue;
				if (std::find(rtLights.begin(), rtLights.end(), L) != rtLights.end())
				{
					batchRtLights.push_back(L); // Its part of the cleared atlas stays empty, so it shades unshadowed
					continue;
				}

				const bool hasCasters =
					!L->GMLight.RGraph.mapStaticPasses[0][0].empty() ||
					!L->GMLight.RGraph.mapDynamicPasses[0][0].empty() ||
					!L->GMLight.RGraph.mapStaticPasses[1][0].empty() ||
					!L->GMLight.RGraph.mapDynamicPasses[1][0].empty() ||
					!L->GMLight.RGraph.mapStaticSorted.Sorted.empty() ||
					!L->GMLight.RGraph.mapDynamicSorted.Sorted.empty() ||
					(L->smap_cache.valid && L->smap_cache.static_casters);

				if (hasCasters)
				{
					const bool decorative_light = LightHasDecorObjectR5(L);
					const bool wantGrassShadow =
						Details && Details->dtSlots && CheckGrassShadowR5(L, ViewBase) && L->flags.bShadow && !decorative_light;
					render_light_shadowmap_r5(L, decorative_light, wantGrassShadow, cam_pos, cur_frame);
					batchLights.push_back(L);
				}
				else
				{
					// Even if no casters fell in this light's frustum, keep it lit (empty depth = unoccluded in atlas)
					batchLights.push_back(L);
				}
			}

			RCache.arm_smap_null_ps(false);
			xrDX12::CDx12Backend::Instance().ResetScissor();
			phase = PHASE_NORMAL;
			RCache.set_xform_world(Fidentity);
			RCache.set_xform_view(Device.m_rt_view.mView);
			RCache.set_xform_project(Device.m_rt_view.mProject);

			if (!batchLights.empty())
			{
				PIX_EVENT(SPOT_LIGHTS_ACCUM_SH);
				if (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels &&
					TargetMain->rt_smap_depth->pSurface && TargetMain->rt_smap_depth->pSurface->renderTarget)
				{
					TargetMain->m_froxels->AccumulateShadowedSpots(batchLights, TargetMain->rt_smap_depth->pSurface->renderTarget);
				}

				for (light* L : batchLights)
				{
					auto doLight = [&]()
					{
						Target->accum_spot(L);
						render_indirect(L);
						if (!(ps_r4_native_graphics && ps_r4_volumetric_froxels) &&
							(L->flags.bVolumetric || ps_ssfx_volumetric.x > 0.f) &&
							RImplementation.o.advancedpp && ps_r2_ls_flags.is(R2FLAG_VOLUMETRIC_LIGHTS))
						{
							PIX_EVENT(ACCUM_VOLUMETRIC);
							const float w = float(Target->Width);
							const float h = float(Target->Height);
							Target->accum_volumetric(L);
							if (RImplementation.o.ssfx_volumetric)
								Target->set_viewport_size(HW.pContext, w, h);
						}
					};
					TargetMain->SetActive();
					doLight();
					if (Device.m_SecondViewport.dual_accum)
						Device.m_SecondViewport.dual_accum(doLight);
				}
			}
			for (light* L : batchRtLights)
			{
				auto doLight = [&]()
				{
					if (!Target->rt_dxr_lights)
						return;
					std::swap(Target->rt_Accumulator, Target->rt_dxr_lights);
					Target->accum_spot(L);
					std::swap(Target->rt_Accumulator, Target->rt_dxr_lights);
				};
				TargetMain->SetActive();
				doLight();
				if (Device.m_SecondViewport.dual_accum)
					Device.m_SecondViewport.dual_accum(doLight);
			}
		}
		LP.v_shadowed.clear();
	}

	// 2. Unshadowed point lights
	for (light* L : LP.v_point)
	{
		if (!L || !L->vis.visible)
			continue;
		PIX_EVENT(POINT_LIGHTS_ACCUM_UNSH);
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
		if (!L || !L->vis.visible)
			continue;
		PIX_EVENT(SPOT_LIGHTS_ACCUM_UNSH);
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
	if (!ps_r2_ls_flags.test(R2FLAG_GI) || !L || !Target)
		return;

	xr_vector<light_indirect>& Lvec = L->indirect;
	if (Lvec.empty())
		return;

	light LIGEN;
	LIGEN.set_type(IRender_Light::REFLECTED);
	LIGEN.set_shadow(false);
	LIGEN.set_cone(PI_DIV_2 * 2.f);

	const float LE = L->color.intensity();
	for (u32 it = 0; it < Lvec.size(); ++it)
	{
		light_indirect& LI = Lvec[it];
		const float LIE = LE * LI.E;
		if (LIE < ps_r2_GI_clip)
			continue;

		Fvector T;
		T.set(L->color.r, L->color.g, L->color.b).mul(LI.E);
		LIGEN.set_color(T.x, T.y, T.z);

		Fvector L_up{ 0, 1, 0 }, L_right;
		if (_abs(L_up.dotproduct(LI.D)) > .99f)
			L_up.set(0, 0, 1);
		L_right.crossproduct(L_up, LI.D).normalize();
		LIGEN.SpatialComponent->spatial.sector = LI.S;
		LIGEN.set_position(LI.P);
		LIGEN.set_rotation(LI.D, L_right);

		const float Emax = LIE;
		const float Emin = 1.f / 255.f;
		const float x = (Emax - Emin) / Emin;
		if (x < 0.1f)
			continue;
		LIGEN.set_range(x);

		Target->accum_reflected(&LIGEN);
	}
}

// ----------------------------------------------------------------------------
// Deferred Dynamic Wet Surfaces (Rain Occlusion SMAP + Normal/Gloss Patching)
// ----------------------------------------------------------------------------
bool CRender::is_raining()
{
	if (!g_pGamePersistent || !g_pGamePersistent->Environment().CurrentEnv)
		return false;
	float fRainFactor = 0.0f;
	if (ps_ssfx_gloss_method == 0)
		fRainFactor = Device.m_rt_env.valid ? Device.m_rt_env.rain_density : g_pGamePersistent->Environment().CurrentEnv->rain_density;
	else
		fRainFactor = Device.m_rt_env.valid ? Device.m_rt_env.wetness_factor : g_pGamePersistent->Environment().wetness_factor;
	return fRainFactor >= EPS_L;
}

void CRender::extract_rain_smap()
{
	if (!is_raining() || !Lights.rain_light || !pOutdoorSector)
	{
		m_rt_rain_needs_smap = false;
		return;
	}

	auto wformLocal = [](const Fmatrix& m, const Fvector3& v) -> Fvector3
	{
		Fvector4 r;
		r.x = v.x * m._11 + v.y * m._21 + v.z * m._31 + m._41;
		r.y = v.x * m._12 + v.y * m._22 + v.z * m._32 + m._42;
		r.z = v.x * m._13 + v.y * m._23 + v.z * m._33 + m._43;
		r.w = v.x * m._14 + v.y * m._24 + v.z * m._34 + m._44;
		const float invW = (_abs(r.w) > EPS_S) ? (1.0f / r.w) : 1.0f;
		return Fvector3().set(r.x * invW, r.y * invW, r.z * invW);
	};
	auto buildOrthoOffCenterLH = [](Fmatrix& out, float l, float r, float b, float t, float zn, float zf)
	{
		out.identity();
		out._11 = 2.0f / (r - l);
		out._22 = 2.0f / (t - b);
		out._33 = 1.0f / (zf - zn);
		out._41 = (l + r) / (l - r);
		out._42 = (t + b) / (b - t);
		out._43 = zn / (zn - zf);
		out._44 = 1.0f;
	};

	const float tweak_rain_COP_initial_offs = 1200.f;
	const float tweak_rain_ortho_xform_initial_offs = 1000.f;
	const float source_offset = 10000.f;
	const float fRainFar = ps_r3_dyn_wet_surf_far;
	const s32 limit = _min(s32(o.smapsize), ps_r3_dyn_wet_surf_sm_res);

	light& RainLight = *Lights.rain_light;
	RainLight.direction.set(0.0f, -1.0f, 0.0f);
	RainLight.X.D.minX = 0;
	RainLight.X.D.maxX = limit;
	RainLight.X.D.minY = 0;
	RainLight.X.D.maxY = limit;

	// Static roof wetness shadowmap is camera-centered 360 deg with a 4m margin, so turning
	// the camera or moving < 3m horizontally reuses TargetMain->rt_smap_rain with zero CPU/GPU cost.
	const bool hasDedicated = (TargetMain && TargetMain->rt_smap_rain);
	if (hasDedicated && m_rain_smap_cache.valid)
	{
		const float dx = Device.vCameraPosition.x - m_rain_smap_cache.pos.x;
		const float dz = Device.vCameraPosition.z - m_rain_smap_cache.pos.z;
		const float dy = _abs(Device.vCameraPosition.y - m_rain_smap_cache.pos.y);
		if ((dx * dx + dz * dz) < 9.0f && dy < 8.0f &&
			_abs(m_rain_smap_cache.rain_far - fRainFar) < 0.01f &&
			m_rain_smap_cache.limit == limit)
		{
			RainLight.position.set(m_rain_smap_cache.pos.x, m_rain_smap_cache.pos.y + source_offset,
				m_rain_smap_cache.pos.z);
			RainLight.X.D.combine = m_rain_smap_cache.combine;
			m_rt_rain_needs_smap = false;
			return;
		}
	}

	RainLight.position.set(Device.vCameraPosition.x, Device.vCameraPosition.y + source_offset, Device.vCameraPosition.z);

	{
		FPU::m64r();

		// Top-down ortho view centered on the camera
		Fmatrix mdir_View, mdir_Project;
		Fvector L_dir, L_up, L_right, L_pos;
		L_pos.set(RainLight.position);
		L_dir.set(RainLight.direction).normalize();
		L_right.set(1, 0, 0);
		if (_abs(L_right.dotproduct(L_dir)) > 0.99f) L_right.set(0, 0, 1);
		L_up.crossproduct(L_dir, L_right).normalize();
		L_right.crossproduct(L_up, L_dir).normalize();
		mdir_View.build_camera_dir(L_pos, L_dir, L_up);

		// 360-degree extent around camera + 4m cache margin so small moves stay fully inside the map
		const float halfExtent = _max(1.0f, fRainFar) + 4.0f;
		buildOrthoOffCenterLH(mdir_Project,
			-halfExtent, +halfExtent,
			-halfExtent, +halfExtent,
			source_offset - tweak_rain_ortho_xform_initial_offs,
			source_offset + tweak_rain_ortho_xform_initial_offs);
		rainwet_cull_xform.mul(mdir_Project, mdir_View);

		const float view_dim = float(limit);
		const float fTexelOffs = 0.5f / float(o.smapsize);
		Fmatrix m_viewport = {
			view_dim / 2.f, 0.0f, 0.0f, 0.0f,
			0.0f, -view_dim / 2.f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f,
			view_dim / 2.f + fTexelOffs, view_dim / 2.f + fTexelOffs, 0.0f, 1.0f
		};
		Fmatrix m_viewport_inv;
		m_viewport_inv.invert(m_viewport);

		const Fvector cam_proj = wformLocal(rainwet_cull_xform, Fvector().set(0, 0, 0));
		Fvector cam_pixel = wformLocal(m_viewport, cam_proj);
		cam_pixel.x = floorf(cam_pixel.x);
		cam_pixel.y = floorf(cam_pixel.y);
		const Fvector cam_snapped = wformLocal(m_viewport_inv, cam_pixel);
		Fvector diff;
		diff.sub(cam_snapped, cam_proj);
		Fmatrix adjust;
		adjust.translate(diff);
		rainwet_cull_xform.mulA_44(adjust);

		FPU::m24r();
	}

	// COP above camera, frustum matches exact snapped ortho shadow volume
	rainwet_cull_COP.mad(Device.vCameraPosition, RainLight.direction, -tweak_rain_COP_initial_offs);
	rainwet_cull_frustum.CreateFromMatrix(rainwet_cull_xform, FRUSTUM_P_ALL);

	// Begin SMAP-render (uses per-graph i_mask[fl_normal] == false, no global phase mutation)
	GMRainWet.traverse(pOutdoorSector, rainwet_cull_frustum, rainwet_cull_COP, rainwet_cull_xform);
	GMRainWet.r_dsgraph_capture_static();
	RainLight.X.D.combine = rainwet_cull_xform;
	m_rain_smap_cache.pos = Device.vCameraPosition;
	m_rain_smap_cache.rain_far = fRainFar;
	m_rain_smap_cache.limit = limit;
	m_rain_smap_cache.combine = rainwet_cull_xform;
	m_rain_smap_cache.valid = false;
	m_rt_rain_needs_smap = true;
}

void CRender::shadowmap_rain_submit()
{
	if (!Lights.rain_light || !TargetMain)
		return;
	const bool useDedicated = (TargetMain->rt_smap_rain != nullptr);
	ref_rt& smap = useDedicated ? TargetMain->rt_smap_rain : TargetMain->rt_smap_depth;
	if (!smap)
		return;
	if (useDedicated && !m_rt_rain_needs_smap && m_rain_smap_cache.valid)
		return;

	PIX_EVENT(RENDER_RAIN_SMAP);
	light& RainLight = *Lights.rain_light;
	// Clear depth so leftovers never read as a roof and keep the ground dry
	TargetMain->phase_smap_spot_clear(smap);
	const bool bHasGeom = !GMRainWet.RGraph.mapStaticPasses[0][0].empty() ||
		!GMRainWet.RGraph.mapDynamicPasses[0][0].empty() ||
		!GMRainWet.RGraph.mapStaticPasses[1][0].empty() ||
		!GMRainWet.RGraph.mapDynamicPasses[1][0].empty();
	if (bHasGeom)
	{
		phase = PHASE_SMAP;
		TargetMain->phase_smap_direct(&RainLight, smap, SE_SUN_RAIN_SMAP);
		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(Fidentity);
		RCache.set_xform_project(RainLight.X.D.combine);
		GMRainWet.r_dsgraph_render_graph(0);
		phase = PHASE_NORMAL;
	}
	else
	{
		GMRainWet.clear();
	}

	if (useDedicated)
		m_rain_smap_cache.valid = true;
	m_rt_rain_needs_smap = false;
}

void CRender::render_rain()
{
	if (!is_raining() || !Lights.rain_light || !Target)
		return;
	light& RainLight = *Lights.rain_light;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);

	static const shared_str rtNameSmapDepth(r2_RT_smap_depth);
	const bool useDedicated = (TargetMain && TargetMain->rt_smap_rain && TargetMain->rt_smap_depth);
	if (useDedicated)
		RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_rain->pTexture);

	Target->phase_rain();
	Target->draw_rain(RainLight);

	if (useDedicated)
		RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
}
