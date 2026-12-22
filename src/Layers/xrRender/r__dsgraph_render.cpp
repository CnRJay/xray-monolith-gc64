#include "stdafx.h"
#include "r__dsgraph_bus_mask.h"

#include "../../xrEngine/render.h"
#include "../../xrEngine/irenderable.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../../xrEngine/CustomHUD.h"

#include "FBasicVisual.h"
#include "CHudInitializer.h"
#if RENDER == R_R5
#include "FVisual.h"
#include "../xrRenderPC_R5/r5_meshlet_culler.h"
#include "../xrRenderPC_R5/r5_console.h"
#endif

#include "fhierrarhyvisual.h"
#include "SkeletonCustom.h"
#include "SkeletonX.h"
#include "FSkinned.h"
#include "../../xrEngine/fmesh.h"
#include "flod.h"
#include "particlegroup.h"

#include "../../xrEngine/xr_object.h"

#include "../../Include/xrRender/ParticleCustom.h"

using namespace R_dsgraph;

extern float r_ssaDISCARD;
extern float r_ssaLOD_A; // lod-out threshold, the overlay counts main-view draws below it
extern float r_ssaDONTSORT;
extern float r_ssaHZBvsTEX;
extern float r_ssaGLOD_start, r_ssaGLOD_end;

ICF bool R4FullDetailRejectSpatial(ISpatial* spatial, bool normalPhase)
{
#if RENDER == R_R4 || RENDER == R_R5
	if (ps_r4_full_detail_distance_scale >= 1.f || !normalPhase || !spatial || !g_pGamePersistent ||
		!g_pGamePersistent->Environment().CurrentEnv)
		return false;

	const float farPlane = g_pGamePersistent->Environment().CurrentEnv->far_plane;
	const float fullDetailDistance = std::max(100.f, farPlane * ps_r4_full_detail_distance_scale);
	if (Device.vCameraPosition.distance_to_sqr(spatial->spatial.sphere.P) <=
		_sqr(fullDetailDistance + spatial->spatial.sphere.R))
		return false;

	if (spatial->spatial.type & STYPE_LIGHTSOURCE)
	{
		light* L = (light*)spatial->dcast_Light();
		if (L && L->flags.bHudMode)
			return false;
	}

	return true;
#else
	return false;
#endif
}

// pip svp stats overlay, tallies the cull skips only while the overlay is on
extern int ps_r__svp_stats;
extern u32 svp_stats_ssa_culled;
extern u32 svp_stats_cull_reject;
extern u32 svp_stats_lod_scale;
extern u32 svp_ledger_ssa_culled;
extern u32 svp_ledger_lod_scale;
extern u32 svp_stats_sort_calls;
extern u32 svp_stats_sort_packets;

ICF float calcLOD(float ssa/*fDistSq*/, float R)
{
	return _sqrt(clampr((ssa - r_ssaGLOD_end) / (r_ssaGLOD_start - r_ssaGLOD_end), 0.f, 1.f));
}

namespace
{
class CCustomFOVInitializer
{
	bool enabled;
	bool near_depth;
	Fmatrix saved_project;
	Fmatrix saved_full;

public:
	explicit CCustomFOVInitializer(float fov, bool adjust_depth = false)
		: enabled(fov != 0.f), near_depth(adjust_depth)
	{
		if (!enabled) return;
		const bool on_rt = CRenderThread::IsOnRenderThread();
		saved_project = RCache.get_xform_project();
		saved_full = on_rt ? Device.m_rt_view.mFullTransform : Device.mFullTransform;
		const float aspect = on_rt ? Device.m_rt_view.fASPECT : Device.fASPECT;
		const float far_p = Device.m_rt_env.valid ? Device.m_rt_env.far_plane : g_pGamePersistent->Environment().CurrentEnv->far_plane;
		Fmatrix project;
		project.build_projection(deg2rad(fov), aspect, R_VIEWPORT_NEAR, far_p);
		if (near_depth) RImplementation.rmNear();
		if (on_rt)
			Device.m_rt_view.mFullTransform.mul(project, Device.m_rt_view.mView);
		else
			Device.mFullTransform.mul(project, Device.mView);
		RCache.set_xform_project(project);
	}

	~CCustomFOVInitializer()
	{
		if (!enabled) return;
		if (near_depth) RImplementation.rmNormal();
		if (CRenderThread::IsOnRenderThread())
			Device.m_rt_view.mFullTransform = saved_full;
		else
			Device.mFullTransform = saved_full;
		RCache.set_xform_project(saved_project);
	}
};
}

// pip SVP LOD, scales the captured main-frustum ssa to the SVP's true pixel coverage,
// armed only for the SVP gbuffer pass
static float s_svp_ssa_scale = 1.f;
static bool s_svp_lod_on = false;
ICF float svp_ssa(float ssa) { return s_svp_lod_on ? ssa * s_svp_ssa_scale : ssa; }

// pip SVP small-object cull, skips items below an ssa threshold pre-scaled for the SVP
// coverage, 0 = off, armed only for the SVP gbuffer pass
static float s_svp_ssa_cull = 0.f;

// armed only around current frame objective HUD lists
static bool s_svp_objective_suppress_wpnfx = false;
static LPCSTR s_svp_objective_hud_bucket = nullptr;

static bool svp_exact_hud_pose_window()
{
#if RENDER == R_R4 || RENDER == R_R5
	extern bool svp_objective_hud_current();
	return svp_objective_hud_current() && Device.true_pip_on;
#else
	return false;
#endif
}

static bool svp_mode2_hud_window()
{
#if RENDER == R_R4 || RENDER == R_R5
	extern int scope_svp_enabled;
	auto& vp = Device.m_SecondViewport;
	return scope_svp_enabled >= 2 && Device.true_pip_on && vp.IsSVPFrame();
#else
	return false;
#endif
}

static bool svp_objective_hud_window()
{
#if RENDER == R_R4 || RENDER == R_R5
	auto& vp = Device.m_SecondViewport;
	const bool on_rt = CRenderThread::IsOnRenderThread();
	const u32 cam_frame = on_rt ? Device.m_rt_view.svp_camera_frame : vp.svp_camera_frame;
	const u32 cam_session = on_rt ? Device.m_rt_view.svp_camera_session : vp.svp_camera_session;
	const float front_use = on_rt ? Device.m_rt_view.svp_front_use_m : vp.svp_front_use_m;
	return svp_mode2_hud_window() && cam_frame == Device.GetRenderFrame()
		&& cam_session == Device.GetRenderSVPSession()
		&& front_use > EPS;
#else
	return false;
#endif
}

static bool svp_reject_hud_window()
{
	return svp_mode2_hud_window() && !svp_objective_hud_window();
}

// the weapon is faded out of the scope image, its glow, marks and heat go with it
static bool svp_gun_hidden_window()
{
#if RENDER == R_R4 || RENDER == R_R5
	return svp_mode2_hud_window() && RImplementation.Target->svp_gun_hidden();
#else
	return false;
#endif
}

static bool svp_gun_glow_hidden_window()
{
#if RENDER == R_R4 || RENDER == R_R5
	return svp_mode2_hud_window() && RImplementation.Target->svp_gun_glow_hidden();
#else
	return false;
#endif
}

// weapon glow stays inside the weapon's half of the see-through scope pixels
struct SSvpGunPatternPass
{
	bool on = false;
	SSvpGunPatternPass(bool wanted)
	{
#if RENDER == R_R4 || RENDER == R_R5
		on = wanted && svp_mode2_hud_window() && RImplementation.Target->svp_gun_blended();
		if (on)
			RImplementation.Target->svp_gun_pattern(false);
#endif
	}
	~SSvpGunPatternPass()
	{
#if RENDER == R_R4 || RENDER == R_R5
		if (on)
			RImplementation.Target->svp_gun_pattern(true);
#endif
	}
};

// laser beams and dots stay visible when the weapon is faded out
static bool s_svp_gun_lasers_only = false;

struct SSvpHudPosePass
{
#if RENDER == R_R4 || RENDER == R_R5
	bool frozen;
	bool history;
#endif
	SSvpHudPosePass(bool active, bool write_history)
	{
#if RENDER == R_R4 || RENDER == R_R5
		extern bool g_svp_hud_frozen_pass;
		extern bool g_svp_hud_history_write;
		frozen = g_svp_hud_frozen_pass;
		history = g_svp_hud_history_write;
		if (active)
		{
			g_svp_hud_frozen_pass = true;
			g_svp_hud_history_write = write_history;
		}
#endif
	}
	~SSvpHudPosePass()
	{
#if RENDER == R_R4 || RENDER == R_R5
		extern bool g_svp_hud_frozen_pass;
		extern bool g_svp_hud_history_write;
		g_svp_hud_frozen_pass = frozen;
		g_svp_hud_history_write = history;
#endif
	}
};

// pip lod for the SVP weapon drain, the inline lod helpers stay reachable from the drain's own TU
float CDSGraphManager::svp_drain_lod(float ssa, float R) { return calcLOD(svp_ssa(ssa), R); }

void CDSGraphManager::svp_set_lod_scale(float s)
{
	s_svp_ssa_scale = s;
	s_svp_lod_on = (s < 0.999f); // active only when it actually lowers detail
	if (s_svp_lod_on && ps_r__svp_stats) ++svp_stats_lod_scale; // overlay proof the lod scale armed this frame
	if (s_svp_lod_on) svp_ledger_lod_scale = 1; // ledger ever-armed latch
}

// strength scales the LOD-out ssa, cov divides it back to a main-frustum ssa so the loop can test item.ssa
// directly. higher strength culls bigger items, lower cov (low mag) culls more (objects are tiny in the scope)
void CDSGraphManager::svp_set_ssa_cull(float strength, float cov)
{
	s_svp_ssa_cull = (strength > 0.f && cov > 1e-4f) ? (r_ssaGLOD_end * strength / cov) : 0.f;
}

template<typename T, bool Reverse, bool BusMask>
void CDSGraphManager::r_dsgraph_render_graph_sorted(R_dsgraph::mapDSGraphItems<T, Reverse>& graph, bool _clear)
{
    if (graph.empty())
        return;

    if constexpr (!BusMask)
        std::sort(graph.begin(), graph.end());

	for (auto& item : graph)
	{
		if (svp_cull_reject(item.pVisual, item.pMatrix)) { if (ps_r__svp_stats) ++svp_stats_cull_reject; continue; } // pip skip off-cone SVP geometry
		if (s_svp_ssa_cull > 0.f && !item.pMatrix && item.ssa < s_svp_ssa_cull) { if (ps_r__svp_stats) ++svp_stats_ssa_culled; if (!svp_ledger_ssa_culled) svp_ledger_ssa_culled = 1; continue; } // pip skip tiny STATIC clutter only (null matrix), never dynamic NPCs/items (matrix carriers)
		if (ps_r__svp_stats && !Device.m_SecondViewport.m_render_pass_is_svp && item.ssa < r_ssaLOD_A) ++svp_stats_tiny; // overlay count only, main view
		dxRender_Visual* V = item.pVisual;
		VERIFY(V && V->shader._get());
		if (s_svp_gun_lasers_only && !(V->dbg_shader.size() && strstr(*V->dbg_shader, "laser")))
			continue;
		if (Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp)
		{
			// Weapon muzzle flash / shell / smoke particles submit through CParticlesObject into
			// mapDynamicSorted (not mapHUDSorted), so suppress player HUD weapon FX unconditionally
			// on the SVP pass while keeping enemy NPC muzzle flashes (GetHudMode() == FALSE) visible.
			IParticleCustom* particle = V->dcast_ParticleCustom();
			if (particle && particle->GetHudMode() && particle->GetWeaponFX())
				continue;
		}
		if (s_svp_objective_suppress_wpnfx)
		{
			SSvpHudAdmission admission;
			svp_classify_objective_hud(V, item.pMatrix, item.hud_role, admission);
			extern int ps_r__svp_cop_diag;
			static u32 s_admission_diag_ms = 0;
			if (admission.candidate && ps_r__svp_cop_diag
				&& Device.dwTimeGlobal - s_admission_diag_ms > 3000)
			{
				s_admission_diag_ms = Device.dwTimeGlobal;
				auto texture = V->GetTexture();
				PipMsg("[SVP-ADMIT] %s queue=%s role=%u t=%.2f rad=%.1fcm R=%.1fcm reason=%s visual=%p root=%p lensVisual=%p lensRoot=%p %s",
					admission.reject ? "SUPPRESS" : "retain",
					s_svp_objective_hud_bucket ? s_svp_objective_hud_bucket : "sorted",
					item.hud_role,
					admission.objective > EPS ? admission.axial / admission.objective : 0.f,
					admission.radial * 100.f, admission.radius * 100.f, admission.reason,
					(void*)V, (void*)item.pMatrix,
					Device.m_SecondViewport.svp_lens_visual,
					Device.m_SecondViewport.svp_lens_root,
					texture ? texture->cName.c_str() : "?");
			}
			if (admission.reject)
				continue;
		}
		RCache.set_Element(item.pSE);
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		if constexpr (BusMask)
			bus_mask_apply(item.bus_tag);
#endif
		CCustomFOVInitializer projection(item.fov);
		RCache.set_xform_world(*svp_pose_of(item.pMatrix));
		RImplementation.apply_object(item.pObject);
		RImplementation.apply_lmaterial();
		//if (item.b_hud_mode)
		//{
		//	//new feature
		//}
		V->Render(calcLOD(svp_ssa(item.ssa), V->vis.sphere.R));
#if RENDER == R_R4 || RENDER == R_R5
		if (s_svp_objective_suppress_wpnfx)
		{
			extern void svp_objective_hud_note_draw(u8);
			svp_objective_hud_note_draw(item.hud_role);
		}
#endif
	}

	if (_clear)
		graph.clear();

	RCache.set_xform_world(Fidentity);
}

template<bool BusMask>
void CDSGraphManager::r_dsgraph_render_graph(RenderQueueArray& queues, u32 _priority, bool _clear, bool static_geometry, u8 tree_filter)
{
	RCache.set_xform_world(Fidentity);

	for (u32 iPass = 0; iPass < SHADER_PASSES_MAX; ++iPass)
	{
		auto& queue = queues[_priority][iPass];
		if (queue.empty())
			continue;

		// 1. Sort by generated sort key to replicate previous fixed map behaviour
		// the memo skips a queue nothing appended to since its last sort, the counters tally real invocations only
		if constexpr (!BusMask)
		if (!ps_r__dsgraph_sort_memo || !queue.sorted)
		{
			if (ps_r__svp_stats)
			{
				++svp_stats_sort_calls;
				svp_stats_sort_packets += (u32)queue.size();
			}
			PROF_EVENT("r_dsgraph_sort", PROF_CAT(Rendering));
			if (queue.size() < 4096)
				std::sort(queue.begin(), queue.end());
			else
				xr_parallel_sort(queue.begin(), queue.end());
			queue.sorted = true;
		}

		// 2. Render
		PROF_EVENT("r_dsgraph_submit", PROF_CAT(Rendering));
		vs_type pVS = nullptr;

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		gs_type pGS = nullptr;
#endif

		ps_type pPS = nullptr;

#if defined(USE_DX11) || defined(USE_DX12)
		hs_type pHS = nullptr;
		ds_type pDS = nullptr;
#endif
		
		R_constant_table* pCS = nullptr;
		ID3DState* pState = nullptr;
		STextureList* pTextures = nullptr;

#if RENDER == R_R5
		// Upgrade #4: GPU-Driven Multi-Draw ExecuteIndirect G-Buffer Static Batching
		// Group equal-state static meshlet packets by (rm_geom, m_meshletVisualId) so consecutive
		// visual IDs coalesce into a single multi-draw ExecuteIndirect() call with ZERO shader/PSO changes!
		const bool allowGpuMultiDraw =
			static_geometry && !BusMask && ps_r4_meshlets && ps_r5_gpu_driven_gbuf &&
			(RImplementation.phase == CRender::PHASE_NORMAL || RImplementation.phase == CRender::PHASE_SMAP) &&
			!RCache.is_TessEnabled() && CMeshletManagerDX12::Instance().IsCullActive();
		if (allowGpuMultiDraw && queue.size() >= 2)
		{
			size_t runStart = 0;
			while (runStart < queue.size())
			{
				const auto& k0 = queue[runStart].sortKey;
				size_t runEnd = runStart + 1;
				while (runEnd < queue.size() && queue[runEnd].sortKey == k0)
					++runEnd;
				if (runEnd - runStart >= 2)
				{
					std::sort(queue.begin() + runStart, queue.begin() + runEnd,
						[](const R_dsgraph::RenderPacket& a, const R_dsgraph::RenderPacket& b)
						{
							const u32 ida = (a.item.pVisual && a.item.pVisual->Type == MT_NORMAL)
								? static_cast<const Fvisual*>(a.item.pVisual)->m_meshletVisualId : u32(-1);
							const u32 idb = (b.item.pVisual && b.item.pVisual->Type == MT_NORMAL)
								? static_cast<const Fvisual*>(b.item.pVisual)->m_meshletVisualId : u32(-1);
							return ida < idb;
						});
				}
				runStart = runEnd;
			}
		}
#endif

        for (size_t pktIdx = 0; pktIdx < queue.size(); ++pktIdx)
        {
            auto& packet = queue[pktIdx];
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
            u32 value = 0;
            if constexpr (BusMask)
            {
                value = bus_mask_value(packet.item.pObject, packet.item.bus_tag);
                if (!value)
                    continue;
            }
#endif
            if (tree_filter)
            {
                const bool is_tree = (packet.item.pVisual->Type == MT_TREE_ST || packet.item.pVisual->Type == MT_TREE_PM);
                if ((tree_filter == 1 && is_tree) || (tree_filter == 2 && !is_tree))
                    continue;
            }
            if (svp_cull_reject(packet.item.pVisual, packet.item.pMatrix)) { if (ps_r__svp_stats) ++svp_stats_cull_reject; continue; } // pip skip off-cone SVP geometry
            if (s_svp_ssa_cull > 0.f && !packet.item.pMatrix && packet.item.ssa < s_svp_ssa_cull) { if (ps_r__svp_stats) ++svp_stats_ssa_culled; if (!svp_ledger_ssa_culled) svp_ledger_ssa_culled = 1; continue; } // pip skip tiny STATIC clutter only (null matrix), never dynamic NPCs/items (matrix carriers)
            if (ps_r__svp_stats && !Device.m_SecondViewport.m_render_pass_is_svp && packet.item.ssa < r_ssaLOD_A) ++svp_stats_tiny; // overlay count only, main view

            if (packet.pState != pState)
            {
                pState = packet.pState;
                RCache.set_States(pState);
            }

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
            if (packet.pGS != pGS)
            {
                pGS = packet.pGS;
                RCache.set_GS(pGS);
            }
#endif

#if defined(USE_DX11) || defined(USE_DX12)
            if (packet.pHS != pHS)
            {
                pHS = packet.pHS;
                RCache.set_HS(pHS);
            }
            if (packet.pDS != pDS)
            {
                pDS = packet.pDS;
                RCache.set_DS(pDS);
            }
#endif

            // Compare low key stuff regardless, too high collision probability
            if (packet.pVS != pVS)
            {
                pVS = packet.pVS;
                RCache.set_VS(pVS);
            }

            if constexpr (!BusMask)
            {
                if (packet.pPS != pPS)
                {
                    pPS = packet.pPS;
                    RCache.set_PS(pPS);
                }
            }

            if (packet.pCS != pCS)
            {
                pCS = packet.pCS;
                RCache.set_Constants(pCS);
            }

            if (packet.pTextures != pTextures)
            {
                pTextures = packet.pTextures;
                RCache.set_Textures(pTextures);
                RImplementation.apply_lmaterial();
            }

			auto& item = packet.item;
			// Opaque custom-FOV geometry keeps all of its original material passes.
			CCustomFOVInitializer projection(item.fov, true);
			if (!static_geometry)
			{
				const CSkeletonX* skeleton = nullptr;
				if (item.pVisual->Type == MT_SKELETON_GEOMDEF_ST)
					skeleton = static_cast<CSkeletonX_ST*>(item.pVisual);
				else if (item.pVisual->Type == MT_SKELETON_GEOMDEF_PM)
					skeleton = static_cast<CSkeletonX_PM*>(item.pVisual);

				if (skeleton && skeleton->uses_single_bone_transform())
					RCache.xforms.set_W_base_for_single_bone(*item.pMatrix);
				else
					RCache.set_xform_world(*item.pMatrix);
				RImplementation.apply_object(item.pObject);
				RImplementation.apply_lmaterial();
			}

			float LOD = calcLOD(svp_ssa(item.ssa), item.pVisual->vis.sphere.R);
#if defined(USE_DX11) || defined(USE_DX12)
			RCache.LOD.set_LOD(LOD);
#endif
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
			if constexpr (BusMask)
				bus_mask_apply(value);
#endif
#if RENDER == R_R5
			if (allowGpuMultiDraw && item.fov == 0.f && item.pVisual->Type == MT_NORMAL)
			{
				auto& mm = CMeshletManagerDX12::Instance();
				Fvisual* fv0 = static_cast<Fvisual*>(item.pVisual);
				const bool hwShadowSkip = (RImplementation.phase == CRender::PHASE_SMAP && fv0->m_meshletHwShadow && mm.IsHwShadowActive());
				if (!hwShadowSkip && fv0->m_meshletVisualId != u32(-1))
				{
					u32 expectedNext = fv0->m_meshletVisualId + 1u;
					u32 totalVerts = fv0->vCount;
					size_t endIdx = pktIdx + 1;
					while (endIdx < queue.size())
					{
						const auto& np = queue[endIdx];
						if (np.pState != pState || np.pGS != pGS || np.pHS != pHS || np.pDS != pDS ||
							np.pVS != pVS || np.pPS != pPS || np.pCS != pCS || np.pTextures != pTextures)
							break;
						if (np.item.fov != 0.f || !np.item.pVisual || np.item.pVisual->Type != MT_NORMAL)
							break;
						if (tree_filter == 2)
							break;
						if (svp_cull_reject(np.item.pVisual, np.item.pMatrix))
							break;
						if (s_svp_ssa_cull > 0.f && !np.item.pMatrix && np.item.ssa < s_svp_ssa_cull)
							break;
						const Fvisual* fvN = static_cast<const Fvisual*>(np.item.pVisual);
						if (fvN->rm_geom._get() != fv0->rm_geom._get() || fvN->m_meshletVisualId != expectedNext)
							break;
						if (RImplementation.phase == CRender::PHASE_SMAP && fvN->m_meshletHwShadow && mm.IsHwShadowActive())
							break;
						totalVerts += fvN->vCount;
						++expectedNext;
						++endIdx;
					}
					const u32 runCount = static_cast<u32>(endIdx - pktIdx);
					if (runCount >= 2u)
					{
						RCache.set_Geometry(fv0->rm_geom);
						RCache.RenderIndexedIndirectMultiWithIB32(
							D3DPT_TRIANGLELIST,
							mm.GetCulledIBResource(),
							mm.GetCulledIBByteSize(),
							mm.GetIndirectArgsResource(),
							mm.GetVisualArgsByteOffset(fv0->m_meshletVisualId),
							runCount);
						RCache.stat.r.s_static.add(totalVerts);
						mm.RecordIndirectBatch(runCount);
						pktIdx = endIdx - 1;
						continue;
					}
				}
			}
#endif
			item.pVisual->Render(LOD);
		}

		if (_clear)
		{
			queue.clear();
			queue.sorted = false;
		}
	}
}

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
// tagged world draws redraw with the matrix values part 0 used
static xr_vector<Fmatrix> bus_world_xforms;
#endif

void CDSGraphManager::r_dsgraph_bus_keep_xforms()
{
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	bus_world_xforms.clear();
	u32 count = 0;
	for (u32 iPass = 0; iPass < SHADER_PASSES_MAX; ++iPass)
		for (auto& packet : RGraph.mapDynamicPasses[0][iPass])
			if (packet.item.bus_tag)
				++count;
	bus_world_xforms.reserve(count);
	for (u32 iPass = 0; iPass < SHADER_PASSES_MAX; ++iPass)
		for (auto& packet : RGraph.mapDynamicPasses[0][iPass])
			if (packet.item.bus_tag)
			{
				bus_world_xforms.push_back(*packet.item.pMatrix);
				packet.item.pMatrix = &bus_world_xforms.back();
			}
#endif
}

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
void CDSGraphManager::r_dsgraph_render_bus_mask(bool _clear)
{
	PROF_EVENT("r_dsgraph_render_bus_mask", PROF_CAT(Rendering));
	ID3DRenderTargetView* saved[4];
	const bool ids = RImplementation.Target->rt_bus_object_id;
	const u32 layer = bus_layer_bits;
	bus_mask_bind(saved);
	r_dsgraph_render_graph<true>(RGraph.mapDynamicPasses, 0, _clear && !ids && !layer, false);
	// the object ids draw in a second walk of the same items with the same depth test
	if (ids)
	{
		bus_mask_pass_begin(bus_pass_id, RImplementation.Target->rt_bus_object_id->pRT, 0);
		r_dsgraph_render_graph<true>(RGraph.mapDynamicPasses, 0, _clear && !layer, false);
	}
	// the layer bits draw again with no depth buffer, so walls hide nothing
	if (layer)
	{
		ID3DDepthStencilView* zb = RCache.get_ZB();
		bus_mask_pass_begin(bus_pass_layer, RImplementation.Target->rt_bus_mask_layer->pRT, layer);
		r_dsgraph_render_graph<true>(RGraph.mapDynamicPasses, 0, _clear, false);
		RCache.set_ZB(zb);
	}
	bus_mask_unbind(saved);
}

// a leaf with its per-object constants over the states the caller set, in its own field of view when it has one
template <typename Item>
static void bus_leaf_render(const Item& item)
{
	// queue draws take the near depth range, sorted ones keep the scene's
	CCustomFOVInitializer projection(item.fov, !item.pSE->flags.bStrictB2F);
	RCache.set_xform_world(*item.pMatrix);
	RImplementation.apply_object(item.pObject);
	RImplementation.apply_lmaterial();

	float LOD = calcLOD(item.ssa, item.pVisual->vis.sphere.R);
#if defined(USE_DX11) || defined(USE_DX12)
	RCache.LOD.set_LOD(LOD);
#endif
	item.pVisual->Render(LOD);
}

// one tagged forward draw into the bound mask target over states already set, a particle covers what it draws and a mesh copies its pass coverage
template <typename Item>
static void bus_forward_draw(const Item& item, u32 value)
{
	bool moved = false;
	if (item.pVisual->dcast_ParticleCustom())
		bus_mask_apply_particle(value, item.pSE->passes[0]._get());
	else
		moved = bus_mask_apply_mesh(value, item.pSE->passes[0]._get());
	bus_leaf_render(item);
	if (moved)
		bus_mask_slot0_restore();
}

// what a tagged item writes in the walk that runs, a particle its tag in the particle pass alone, a HUD particle or an additive mesh nothing
// a mesh keeps the bits of mesh_bits, the forward opt-in for kept items and every bit for hidden ones
template <typename Item>
static u32 bus_forward_value(const Item& item, u32 mesh_bits)
{
	if (!item.bus_tag)
		return 0;
	if (IParticleCustom* p = item.pVisual->dcast_ParticleCustom())
		return bus_mask_pass == bus_pass_particle && !p->GetHudMode() ? item.bus_tag : 0;
	const u32 tag = item.bus_tag & mesh_bits;
	if (!tag || bus_mask_pass == bus_pass_particle || !bus_mask_mesh_draws(item.pSE->passes[0]._get()))
		return 0;
	return bus_mask_value(item.pObject, tag);
}

// notes whether a tagged item is a mesh of the given bits or a world particle, HUD particles count as neither
template <typename Item>
static void bus_forward_kind(const Item& item, u32 mesh_bits, bool& meshes, bool& particles)
{
	if (!item.bus_tag)
		return;
	if (IParticleCustom* p = item.pVisual->dcast_ParticleCustom())
		particles |= !p->GetHudMode();
	else
		meshes |= !!(item.bus_tag & mesh_bits);
}

// the kept queue 1 packets, the kept sorted items and the hidden list into the target the walk points at
template <typename Packets, typename Sorted, typename Hidden>
static void bus_forward_walk(Packets& packets, Sorted& sorted, Hidden& hidden)
{
	for (auto& packet : packets)
	{
		auto& item = packet.item;
		const u32 value = bus_forward_value(item, CDSGraphManager::bus_forward_bits);
		if (!value)
			continue;
		RCache.set_States(packet.pState);
		RCache.set_GS(packet.pGS);
#if defined(USE_DX11) || defined(USE_DX12)
		RCache.set_HS(packet.pHS);
		RCache.set_DS(packet.pDS);
#endif
		RCache.set_VS(packet.pVS);
		RCache.set_Constants(packet.pCS);
		RCache.set_Textures(packet.pTextures);
		bus_forward_draw(item, value);
	}
	auto elements = [](auto& list, u32 mesh_bits)
	{
		for (auto& item : list)
		{
			const u32 value = bus_forward_value(item, mesh_bits);
			if (!value)
				continue;
			RCache.set_Element(item.pSE);
			bus_forward_draw(item, value);
		}
	};
	elements(sorted, CDSGraphManager::bus_forward_bits);
	elements(hidden, 0u);
}

// the hidden leaves of this walk that write depth, with their own elements into the hidden depth and no colour target
template <typename Hidden>
static void bus_hidden_depth_pass(Hidden& list, ID3DRenderTargetView* rt)
{
	RCache.set_RT(nullptr, 0);
	RCache.set_ZB(RImplementation.Target->rt_bus_hidden_depth->pZRT);
	for (auto& item : list)
	{
		if (item.pVisual->dcast_ParticleCustom())
			continue;
		const SPass* pass = item.pSE->passes[0]._get();
		if (!bus_hidden_writes_depth(pass) || !bus_mask_value(item.pObject, item.bus_tag))
			continue;
		RCache.set_Element(item.pSE);
		bus_hidden_depth_apply();
		bus_leaf_render(item);
	}
	RCache.set_RT(rt, 0);
}

// the hidden leaves into the target the walk points at, over the bound hidden depth
// a leaf that writes depth draws where it is nearest, one that does not keeps its own depth test
template <typename Hidden>
static void bus_hidden_redraw(Hidden& list)
{
	for (auto& item : list)
	{
		if (item.pVisual->dcast_ParticleCustom())
			continue;
		const SPass* pass = item.pSE->passes[0]._get();
		const u32 value = bus_mask_mesh_draws(pass) ? bus_mask_value(item.pObject, item.bus_tag) : 0;
		if (!value)
			continue;
		RCache.set_Element(item.pSE);
		bool moved = false;
		if (bus_hidden_writes_depth(pass))
			bus_mask_apply(value);
		else
			moved = bus_mask_apply_mesh(value, pass);
		bus_leaf_render(item);
		if (moved)
			bus_mask_slot0_restore();
	}
}

// tagged queue 1 and sorted items keep their packets and a copy of their matrix, which their own draw then reads too
void CDSGraphManager::r_dsgraph_bus_keep_forward()
{
	bus_forward_packets.clear();
	bus_forward_sorted.clear();
	bus_forward_xforms.clear();
	u32 count = 0;
	for (auto& packet : RGraph.mapDynamicPasses[1][0])
		count += packet.item.bus_tag != 0;
	for (auto* sorted : { &RGraph.mapDynamicSorted.Sorted, &RGraph.mapCustomFOVSorted.Sorted })
		for (auto& item : *sorted)
			count += item.bus_tag != 0;
	if (!count)
		return;
	bus_forward_xforms.reserve(count);
	for (auto& packet : RGraph.mapDynamicPasses[1][0])
		if (packet.item.bus_tag)
		{
			bus_forward_xforms.push_back(*packet.item.pMatrix);
			packet.item.pMatrix = &bus_forward_xforms.back();
			bus_forward_packets.push_back(packet);
		}
	for (auto* sorted : { &RGraph.mapDynamicSorted.Sorted, &RGraph.mapCustomFOVSorted.Sorted })
		for (auto& item : *sorted)
			if (item.bus_tag)
			{
				bus_forward_xforms.push_back(*item.pMatrix);
				item.pMatrix = &bus_forward_xforms.back();
				bus_forward_sorted.push_back(item);
			}
}

// tagged forward, sorted and hidden items into the coverage targets and particles into their own target, after queue 1 and the sorted draw
void CDSGraphManager::r_dsgraph_render_bus_forward()
{
	PROF_EVENT("r_dsgraph_render_bus_forward", PROF_CAT(Rendering));
	CRenderTarget* T = RImplementation.Target;
	bool meshes = false;
	bool particles = false;
	for (auto& packet : bus_forward_packets)
		bus_forward_kind(packet.item, bus_forward_bits, meshes, particles);
	for (auto& item : bus_forward_sorted)
		bus_forward_kind(item, bus_forward_bits, meshes, particles);
	for (auto& item : bus_hidden)
		bus_forward_kind(item, ~0u, meshes, particles);
	particles = particles && T->rt_bus_particle_mask;
	meshes = meshes && T->rt_bus_cover_mask;
	const bool hidden = !bus_hidden.empty() && !bus_hidden_rects.empty() && T->rt_bus_hidden_depth;
	if (meshes || hidden || particles)
	{
		ID3DRenderTargetView* saved[4];
		bus_mask_bind(saved);
		ID3DDepthStencilView* zb = RCache.get_ZB();
		if (meshes || hidden)
		{
			bus_mask_pass_begin(bus_pass_tag, T->rt_bus_cover_mask->pRT, 0);
			bus_forward_walk(bus_forward_packets, bus_forward_sorted, bus_hidden);
			if (hidden)
			{
				bus_hidden_depth_resolve(bus_hidden_rects);
				bus_hidden_depth_pass(bus_hidden, T->rt_bus_cover_mask->pRT);
				bus_hidden_redraw(bus_hidden);
				RCache.set_ZB(zb);
			}
			if (T->rt_bus_cover_object_id)
			{
				bus_mask_pass_begin(bus_pass_id, T->rt_bus_cover_object_id->pRT, 0);
				bus_forward_walk(bus_forward_packets, bus_forward_sorted, bus_hidden);
				if (hidden)
				{
					RCache.set_ZB(T->rt_bus_hidden_depth->pZRT);
					bus_hidden_redraw(bus_hidden);
					RCache.set_ZB(zb);
				}
			}
			if (bus_layer_bits && T->rt_bus_cover_layer)
			{
				bus_mask_pass_begin(bus_pass_layer, T->rt_bus_cover_layer->pRT, bus_layer_bits);
				bus_forward_walk(bus_forward_packets, bus_forward_sorted, bus_hidden);
				// hidden leaves on the layer cover through walls, so their depth starts empty
				if (hidden)
				{
#if defined(USE_DX12)
					T->clear_dsv(T->rt_bus_hidden_depth->pZRT, D3D12_CLEAR_FLAG_DEPTH, 1.f, 0);
#else
					HW.pContext->ClearDepthStencilView(T->rt_bus_hidden_depth->pZRT, D3D_CLEAR_DEPTH, 1.f, 0);
#endif
					bus_hidden_depth_pass(bus_hidden, T->rt_bus_cover_layer->pRT);
					bus_hidden_redraw(bus_hidden);
				}
				RCache.set_ZB(zb);
			}
		}
		// particles draw their tags into their own target alone, so the mask keeps the objects behind them
		if (particles)
		{
			bus_mask_pass_begin(bus_pass_particle, T->rt_bus_particle_mask->pRT, 0);
			bus_forward_walk(bus_forward_packets, bus_forward_sorted, bus_hidden);
		}
		bus_mask_unbind(saved);
	}
	bus_hidden.clear();
	bus_hidden_rects.clear();
	bus_hidden_xforms.clear();
	bus_forward_packets.clear();
	bus_forward_sorted.clear();
	bus_forward_xforms.clear();
}

// the tagged objects of the hidden bits the frame drew nowhere, into the hidden mask list far to near
void CDSGraphManager::r_dsgraph_add_bus_hidden()
{
	static xr_vector<IRenderable*> holders;
	static xr_vector<std::pair<float, CObject*>> found;
	static bool truncated = false;
	bus_hidden.clear();
	bus_hidden_rects.clear();
	bus_hidden_xforms.clear();
	bus_hidden_xforms.reserve(bus_hidden_max);
	ShaderBus::mask_holders(bus_hidden_bits, holders);
	found.clear();
	for (IRenderable* r : holders)
	{
		CObject* O = fast_dynamic_cast<CObject*>(r);
		ISpatial* S = r->SpatialComponent.get();
		dxRender_Visual* V = (dxRender_Visual*)r->renderable.visual;
		if (!O || !S || O->H_Parent() || !V || !S->spatial.node_ptr || V->vis.hom_frame == Device.dwFrame)
			continue;
		if (!(S->spatial.type & STYPE_RENDERABLE))
			S->spatial_updatesector();
		if (R4FullDetailRejectSpatial(S, true))
			continue;
		CSector* sector = (CSector*)S->spatial.sector;
		if (!sector || !is_sector_visible(sector))
			continue;
		bool seen = false;
		for (CFrustum& frustum : m_sector_frustums.find(sector)->val.first)
			if (frustum.testSphere_dirty(S->spatial.sphere.P, S->spatial.sphere.R))
			{
				seen = true;
				break;
			}
		if (!seen)
			continue;
		if (!(r->renderable.bus_mask & bus_hidden_bits & bus_layer_bits) && !RImplementation.HOM.visible(S->spatial.sphere))
			continue;
		found.emplace_back(Device.vCameraPosition.distance_to_sqr(S->spatial.sphere.P), O);
	}
	if (found.empty())
		return;

	std::sort(found.begin(), found.end(), [](const std::pair<float, CObject*>& a, const std::pair<float, CObject*>& b) { return a.first < b.first; });
	if (found.size() > bus_hidden_max)
	{
		if (!truncated)
			Msg("! [SHADER-BUS] more than %u hidden tagged objects in view, the farthest draw no mask", bus_hidden_max);
		truncated = true;
		found.resize(bus_hidden_max);
	}
	for (auto it = found.rbegin(); it != found.rend(); ++it)
	{
		CObject* O = it->second;
		dxRender_Visual* V = (dxRender_Visual*)O->renderable.visual;
		set_Object(O);
		val_busTag &= bus_hidden_bits;
		bus_hidden_xforms.push_back(O->renderable.xform);
		Fmatrix& xform = bus_hidden_xforms.back();
		const size_t listed = bus_hidden.size();
		bus_mask_only = true;
		add_Dynamic(O->renderable.visual, &xform);
		bus_mask_only = false;
		// the rectangle of the current pose, for an object whose insert listed a mesh leaf
		bool mesh = false;
		for (size_t i = listed; i < bus_hidden.size(); ++i)
			mesh |= !bus_hidden[i].pVisual->dcast_ParticleCustom();
		if (mesh)
		{
			Fbox3 box = bus_hidden_box(V);
			box.xform(xform);
			const Fvector4 rect = bus_hidden_rect(box);
			if (rect.x < rect.z && rect.y < rect.w)
				bus_hidden_rects.push_back(rect);
		}
		// stamped as drawn and made a crow, so the game updates it like a seen object at any range
		V->vis.hom_frame = Device.dwFrame;
		O->MakeMeCrow();
	}
	set_Object();
}
#endif

//////////////////////////////////////////////////////////////////////////
// HUD render
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
// the redraw draws with the matrix values the list's own draw used
static xr_vector<Fmatrix> bus_hud_xforms;
#endif

void CDSGraphManager::r_dsgraph_render_hud(bool _clear)
{
	PROF_EVENT("r_dsgraph_render_hud", PROF_CAT(Rendering));
	const bool mask = bus_mask_begin();
	CHudInitializer initializer(true);

	// Rendering
	RImplementation.rmNear();
	if (mask) r_dsgraph_render_hud_mask(RGraph.mapHUD, _clear);
	else r_dsgraph_render_graph_sorted(RGraph.mapHUD, _clear);
	if (mask) r_dsgraph_render_hud_mask(RGraph.mapCustomFOV, _clear);
	else r_dsgraph_render_graph_sorted(RGraph.mapCustomFOV, _clear);

	if (!RGraph.mapCamAttached.empty())
	{
		initializer.SetCamMode();
		if (mask) r_dsgraph_render_hud_mask(RGraph.mapCamAttached, _clear);
		else r_dsgraph_render_graph_sorted(RGraph.mapCamAttached, _clear);
	}
	RImplementation.rmNormal();

#if defined(USE_DX11) || defined(USE_DX12) // Redotix99: for 3D Shader Based Scopes — restore world depth inside the scope opening so grass/LODs pass Z-test
	if (scope_3D_fake_enabled && !(Device.true_pip_on && Device.IsRenderSVPActive())
		&& (!RGraph.mapScopeHUD.empty() || !RGraph.mapScopeCamAttached.empty()))
	{
		// models_scope_zwrite.ps outputs ONLY SV_Target3 and SV_Depth. Unbind G-buffer RTVs 0..2
		// while drawing it so D3D11 never writes undefined/NaN garbage into rt_Position, rt_Color,
		// and rt_Heat over sky/world pixels inside the scope footprint ("sky light show" when PIP is off).
		RCache.set_RT(NULL, 0);
		RCache.set_RT(NULL, 1);
		RCache.set_RT(NULL, 2);
		RCache.set_RT(RImplementation.Target->scope_opening_begin(), 3);

		initializer.SetHudMode();
		if (mask) r_dsgraph_render_hud_mask(RGraph.mapScopeHUD, _clear);
		else r_dsgraph_render_graph_sorted(RGraph.mapScopeHUD, _clear);
		if (!RGraph.mapScopeCamAttached.empty())
		{
			initializer.SetCamMode();
			r_dsgraph_render_graph_sorted(RGraph.mapScopeCamAttached, _clear);
			initializer.SetHudMode();
		}

		// Restore G-Buffer RTVs 0..3 and stencil write state (models_scope_zwrite sets cmp_func.equal ref=2)
		RCache.set_RT(RImplementation.Target->rt_Position->pRT, 0);
		RCache.set_RT(RImplementation.o.albedo_wo ? RImplementation.Target->rt_Accumulator->pRT : RImplementation.Target->rt_Color->pRT, 1);
		RCache.set_RT(RImplementation.Target->rt_Heat->pRT, 2);
		if (!RImplementation.o.ssfx_motionvectors)
			RCache.set_RT(NULL, 3);
		else
			RCache.set_RT(RImplementation.Target->rt_ssfx_motion_vectors->pRT, 3);

		RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
	}
	if (_clear)
	{
		RGraph.mapScopeHUD.clear();
		RGraph.mapScopeCamAttached.clear();
	}
#endif
}

void CDSGraphManager::r_dsgraph_render_hud_mask(R_dsgraph::mapDSGraphItems<float, false>& list, bool _clear)
{
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	bus_hud_xforms.clear();
	bus_hud_xforms.reserve(list.size());
	for (auto& item : list)
	{
		bus_hud_xforms.push_back(*item.pMatrix);
		item.pMatrix = &bus_hud_xforms.back();
	}
	r_dsgraph_render_graph_sorted(list, false);

	PROF_EVENT("r_dsgraph_render_hud_mask", PROF_CAT(Rendering));
	ID3DRenderTargetView* rt[4];
	bus_mask_bind(rt);
	r_dsgraph_render_graph_sorted<float, false, true>(list, _clear);
	bus_mask_unbind(rt);
#endif
}

void CDSGraphManager::r_dsgraph_render_hud_ui()
{
	PROF_EVENT("r_dsgraph_render_hud_ui", PROF_CAT(Rendering));
	CHudInitializer initializer(true);

	RImplementation.rmNear();
	g_hud->RenderActiveItemUI();
	RImplementation.rmNormal();
}

void CDSGraphManager::r_dsgraph_render_cam_ui()
{
	PROF_EVENT("r_dsgraph_render_cam_ui", PROF_CAT(Rendering));

	// Change projection
	CHudInitializer initializer(2);
	
	// Rendering
	RImplementation.rmNear();
	g_hud->RenderCamAttachedUI();
	RImplementation.rmNormal();
}

//////////////////////////////////////////////////////////////////////////
// strict-sorted render
void CDSGraphManager::r_dsgraph_render_sorted(bool render_hud)
{
	// combine order, only the last pass (main) clears the shared sorted/UI lists, else main loses them
	const bool clear_sorted = svp_clear_shared_list(true);
	r_dsgraph_render_ui(clear_sorted);
	{
		PROF_EVENT("r_dsgraph_render_sorted");
		r_dsgraph_render_graph_sorted(RGraph.mapStaticSorted.Sorted, clear_sorted);
		r_dsgraph_render_graph_sorted(RGraph.mapDynamicSorted.Sorted, clear_sorted);
		r_dsgraph_render_graph_sorted(RGraph.mapCustomFOVSorted.Sorted, clear_sorted);
	}

	if (render_hud)
		r_dsgraph_render_sorted_hud();

	// Camera Script Attachments
	if (RGraph.mapCamAttachedSorted.Sorted.size())
	{
		RImplementation.rmNear();
		// Change projection
		CHudInitializer initializer(2);

		// Rendering
		// combine order, main clears last so cam-attached overlays survive the scope pass
		r_dsgraph_render_graph_sorted(RGraph.mapCamAttachedSorted.Sorted, svp_clear_shared_list(true));
		RImplementation.rmNormal();
	}
}

void CDSGraphManager::r_dsgraph_capture_hud()
{
	if (g_hud)
	{
		g_hud->Render_Last(dcast_IPortalTraverser());
		set_Object();
	}
}

#if defined(USE_DX11) || defined(USE_DX12)
//////////////////////////////////////////////////////////////////////////
// strict-sorted render
void CDSGraphManager::r_dsgraph_render_ScopeSorted()  //  Redotix99: for 3D Shader Based Scopes
{
	// Change projection
	CHudInitializer initializer(true);

	// Rendering
	RImplementation.rmNear();
	r_dsgraph_render_graph_sorted(RGraph.mapScopeHUDSorted, true);
	if (!RGraph.mapScopeCamAttachedSorted.empty())
	{
		initializer.SetCamMode();
		r_dsgraph_render_graph_sorted(RGraph.mapScopeCamAttachedSorted, true);
	}
	RImplementation.rmNormal();
}
#endif

#if defined(USE_DX11) || defined(USE_DX12)
void CDSGraphManager::r_dsgraph_render_hud_after_upscaling()
{
	if (RGraph.mapHUDAfterUpscaling.empty())
		return;
	PROF_EVENT("r_dsgraph_render_hud_after_upscaling");
	CHudInitializer initializer(true);
	RImplementation.rmNear();
	r_dsgraph_render_graph_sorted(RGraph.mapHUDAfterUpscaling, true);
	RImplementation.rmNormal();
}
#endif

void CDSGraphManager::r_dsgraph_render_sorted_hud()
{
	PROF_EVENT("r_dsgraph_render_sorted_hud");
#if	RENDER==R_R4
	{
		// guard the seed CopyResource, it is a silent no-op + debug-layer spam when accum and generic0
		// formats mismatch (MSAA vs 1x, or HDR-off A8 vs A16F)
		auto* dst = (ID3DTexture2D*)RImplementation.Target->rt_Accumulator->pSurface;
		auto* src = (ID3DTexture2D*)RImplementation.Target->rt_Generic_0->pSurface;
		D3D_TEXTURE2D_DESC dd, sd;
		dst->GetDesc(&dd);
		src->GetDesc(&sd);
		if (dd.Format == sd.Format && dd.SampleDesc.Count == sd.SampleDesc.Count && dd.Width == sd.Width && dd.Height == sd.Height)
			HW.pContext->CopyResource(dst, src);
	}
#elif RENDER==R_R5
	RImplementation.Target->copy_rt(RImplementation.Target->rt_Accumulator, RImplementation.Target->rt_Generic_0);
#endif
	const bool clear_hud = svp_clear_shared_list(true);
	if (svp_reject_hud_window())
	{
		if (clear_hud)
			RGraph.mapHUDSorted.Sorted.clear();
		return;
	}
	const bool objective_hud = svp_objective_hud_window();
	const bool frozen_hud = svp_exact_hud_pose_window();
	CHudInitializer initializer(!objective_hud);
	SSvpHudPosePass pose(frozen_hud, true);
	if (objective_hud)
		RImplementation.rmNormal();
	else
		RImplementation.rmNear();
	// combine order, main clears last so hud-sorted overlays survive the scope pass
	s_svp_objective_suppress_wpnfx = objective_hud;
	s_svp_objective_hud_bucket = objective_hud ? "sorted" : nullptr;
	s_svp_gun_lasers_only = svp_gun_glow_hidden_window();
	r_dsgraph_render_graph_sorted(RGraph.mapHUDSorted.Sorted, clear_hud);
	s_svp_gun_lasers_only = false;
	s_svp_objective_suppress_wpnfx = false;
	s_svp_objective_hud_bucket = nullptr;
	RImplementation.rmNormal();
}

//////////////////////////////////////////////////////////////////////////
// strict-sorted render
void CDSGraphManager::r_dsgraph_render_emissive(bool clear, bool renderHUD)
{
	PROF_EVENT("r_dsgraph_render_emissive", PROF_CAT(Rendering));
#if	RENDER!=R_R1
	r_dsgraph_render_graph_sorted(RGraph.mapStaticSorted.Emissive, clear);
	r_dsgraph_render_graph_sorted(RGraph.mapDynamicSorted.Emissive, clear);
	r_dsgraph_render_graph_sorted(RGraph.mapCustomFOVSorted.Emissive, clear);
	if (svp_reject_hud_window() || svp_gun_hidden_window())
	{
		if (clear)
			RGraph.mapHUDSorted.Emissive.clear();
		return;
	}
	SSvpGunPatternPass pattern(!RGraph.mapHUDSorted.Emissive.empty() || (renderHUD && !RGraph.mapHUDSorted.Sorted.empty()));

#if RENDER == R_R4 || RENDER == R_R5
	// with PIP off the lens hides the weapon behind it, keep its glowing sights hidden there too
	const bool close_opening = RImplementation.Target->scope_opening_ready()
		&& (!RGraph.mapHUDSorted.Emissive.empty() || (renderHUD && !RGraph.mapHUDSorted.Sorted.empty()));
	if (close_opening)
		RImplementation.Target->scope_opening_depth(false);
#endif

	const bool objective_hud = svp_objective_hud_window();
	const bool frozen_hud = svp_exact_hud_pose_window();
	CHudInitializer initializer(!objective_hud);
	SSvpHudPosePass pose(frozen_hud, true);
	if (objective_hud)
		RImplementation.rmNormal();
	else
		RImplementation.rmNear();
	s_svp_objective_suppress_wpnfx = objective_hud;
	s_svp_objective_hud_bucket = objective_hud ? "emissive" : nullptr;
	r_dsgraph_render_graph_sorted(RGraph.mapHUDSorted.Emissive, clear);
	
	if (renderHUD)
	{
		s_svp_objective_hud_bucket = objective_hud ? "sorted" : nullptr;
		r_dsgraph_render_graph_sorted(RGraph.mapHUDSorted.Sorted, false);
	}
	s_svp_objective_suppress_wpnfx = false;
	s_svp_objective_hud_bucket = nullptr;

	RImplementation.rmNormal();
#if RENDER == R_R4 || RENDER == R_R5
	if (close_opening)
		RImplementation.Target->scope_opening_depth(true);
#endif
#endif
}

void CDSGraphManager::r_dsgraph_render_water_ssr()
{
#if defined(USE_DX11) || defined(USE_DX12)
	if (!RImplementation.Target->s_ssfx_water_ssr)
		return;
	PROF_EVENT("r_dsgraph_render_water_ssr", PROF_CAT(Rendering));
	std::sort(RGraph.mapWater.begin(), RGraph.mapWater.end());
	// docked once, the LPCSTR overload builds a shared_str per name per item
	static shared_str c_cam_pos = "cam_pos";
	static shared_str c_m_current = "m_current";
	static shared_str c_m_previous = "m_previous";
	for (auto& N : RGraph.mapWater)
	{
		dxRender_Visual* V = N.pVisual;
		VERIFY(V);

		RCache.set_Shader(RImplementation.Target->s_ssfx_water_ssr);

		RCache.set_xform_world(*N.pMatrix);
		RImplementation.apply_object(N.pObject);
		RImplementation.apply_lmaterial();

		RCache.set_c(c_cam_pos, RImplementation.Target->Position_previous.x, RImplementation.Target->Position_previous.y, RImplementation.Target->Position_previous.z, 0.0f);

		// Previous matrix data
		RCache.set_c(c_m_current, RImplementation.Target->Matrix_current);
		RCache.set_c(c_m_previous, RImplementation.Target->Matrix_previous);

		V->Render(calcLOD(N.ssa, V->vis.sphere.R));
	}
#endif
}

void CDSGraphManager::r_dsgraph_render_water(bool clearGraph)
{
	PROF_EVENT("r_dsgraph_render_water_ssr", PROF_CAT(Rendering));
    std::sort(RGraph.mapWater.begin(), RGraph.mapWater.end());
	// docked once, and the wind is frame constant so the whole setup is loop invariant
	static shared_str c_wind_setup = "wind_setup";
	const float WindDir = g_pGamePersistent->Environment().CurrentEnv->wind_direction;
	const float WindVel = g_pGamePersistent->Environment().CurrentEnv->wind_velocity;
    for (auto& N : RGraph.mapWater)
	{
		dxRender_Visual* V = N.pVisual;
		VERIFY(V);

#if defined(USE_DX11) || defined(USE_DX12)
		if (RImplementation.o.ssfx_water && RImplementation.Target->s_ssfx_water)
		{
			RCache.set_Shader(RImplementation.Target->s_ssfx_water);
		}
#endif

		RCache.set_xform_world(*N.pMatrix);
		RImplementation.apply_object(N.pObject);
		RImplementation.apply_lmaterial();

		// Wind settings
		RCache.set_c(c_wind_setup, WindDir, WindVel, 0, 0);

		V->Render(calcLOD(N.ssa, V->vis.sphere.R));
	}
	// pip keep the shared captured water list for the next viewport, only the final (main) pass clears
	// it, the SVP combine runs first and must not consume mapWater or the main loses its periphery water
	if (clearGraph)
		RGraph.mapWater.clear();
}

//////////////////////////////////////////////////////////////////////////
// strict-sorted render
void CDSGraphManager::r_dsgraph_render_wmarks()
{
	PROF_EVENT("r_dsgraph_render_wmarks", PROF_CAT(Rendering));
#if	RENDER!=R_R1
	// gbuffer order, main drains wmarks first so the last pass (SVP when scoped) clears
	const bool clear_wmark = svp_clear_shared_list(false);
	r_dsgraph_render_graph_sorted(RGraph.mapStaticSorted.Wmark, clear_wmark);
	r_dsgraph_render_graph_sorted(RGraph.mapDynamicSorted.Wmark, clear_wmark);
	if (svp_reject_hud_window() || svp_gun_hidden_window())
	{
		if (clear_wmark)
			RGraph.mapHUDSorted.Wmark.clear();
		return;
	}
	SSvpGunPatternPass pattern(!RGraph.mapHUDSorted.Wmark.empty());
	const bool objective_hud = svp_objective_hud_window();
	const bool frozen_hud = svp_exact_hud_pose_window();
	CHudInitializer initalizer(!objective_hud);
	SSvpHudPosePass pose(frozen_hud, true);
	if (objective_hud)
		RImplementation.rmNormal();
	else
		RImplementation.rmNear();
	s_svp_objective_suppress_wpnfx = objective_hud;
	s_svp_objective_hud_bucket = objective_hud ? "wmark" : nullptr;
	r_dsgraph_render_graph_sorted(RGraph.mapHUDSorted.Wmark, clear_wmark);
	s_svp_objective_suppress_wpnfx = false;
	s_svp_objective_hud_bucket = nullptr;
	RImplementation.rmNormal();
#endif
}

//////////////////////////////////////////////////////////////////////////
// strict-sorted render
void CDSGraphManager::r_dsgraph_render_distort()
{
	PROF_EVENT("r_dsgraph_render_distort");
	// combine order, main clears distort last, else main loses distortion + the bDistort-gated screen filters
	const bool _clear = svp_clear_shared_list(true);
	// Rendering
	r_dsgraph_render_graph_sorted(RGraph.mapStaticSorted.Distort, _clear);
	r_dsgraph_render_graph_sorted(RGraph.mapDynamicSorted.Distort, _clear);
	r_dsgraph_render_graph_sorted(RGraph.mapCustomFOVSorted.Distort, _clear);
	// pip the muzzle heat billboard sits on the entrance pupil in the scope pass and warps the whole
	// image, world distortion above stays, the hud layer is skipped
	if (ps_r__svp_skip_hud_distort && Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp)
		return;
	if (svp_reject_hud_window() || svp_gun_hidden_window())
	{
		if (_clear)
			RGraph.mapHUDSorted.Distort.clear();
		return;
	}
	const bool objective_hud = svp_objective_hud_window();
	const bool frozen_hud = svp_exact_hud_pose_window();
	CHudInitializer initalizer(!objective_hud);
	SSvpHudPosePass pose(frozen_hud, true);
	if (objective_hud)
		RImplementation.rmNormal();
	else
		RImplementation.rmNear();
	s_svp_objective_suppress_wpnfx = objective_hud;
	s_svp_objective_hud_bucket = objective_hud ? "distort" : nullptr;
	r_dsgraph_render_graph_sorted(RGraph.mapHUDSorted.Distort, _clear);
	s_svp_objective_suppress_wpnfx = false;
	s_svp_objective_hud_bucket = nullptr;
	RImplementation.rmNormal();
}

#include"LightTrack.h"
void CDSGraphManager::r_dsgraph_capture_static()
{
	PROF_EVENT("r_dsgraph_capture_static", PROF_CAT(Visibility))
	const bool dbg_enabled = PortalTraverseDbg_Enabled();
	PortalTraverseDebugStats* dbg = dbg_enabled ? &PortalTraverseDbg_Get() : nullptr;
	const bool opt_bucket = PortalTraverseDbg_IsOptions(i_options);

	if (i_start)
	{
		// Traverse sector/portal structure
		if (psDeviceFlags.test(rsDrawStatic))
		{
			if (dbg)
			{
				const u32 sector_nodes = u32(m_sector_frustums.size());
				dbg->static_sector_nodes += sector_nodes;
				if (opt_bucket)
					dbg->static_sector_nodes_opt += sector_nodes;
				else
					dbg->static_sector_nodes_noopt += sector_nodes;
			}

			// Determine visibility for static geometry hierrarhy
			for (auto& pair : m_sector_frustums)
			{
				xr_vector<CFrustum>& frustums = pair.val.first;
				if (frustums.empty())
					continue;

				if (frustums.size() == 1)
				{
					if (dbg)
					{
						++dbg->static_frustum_nodes;
						++dbg->static_add_root_calls;
						if (opt_bucket)
						{
							++dbg->static_frustum_nodes_opt;
							++dbg->static_add_root_calls_opt;
						}
						else
						{
							++dbg->static_frustum_nodes_noopt;
							++dbg->static_add_root_calls_noopt;
						}
					}
					add_Static((IRenderVisual*)pair.key->root(), frustums.front(), frustums.front().getMask());
					continue;
				}

				xr_vector<u32> masks;
				masks.reserve(frustums.size());
				for (CFrustum& frustum_node : frustums)
					masks.push_back(frustum_node.getMask());

				if (dbg)
				{
					dbg->static_frustum_nodes += u32(frustums.size());
					++dbg->static_add_root_calls;
					if (opt_bucket)
					{
						dbg->static_frustum_nodes_opt += u32(frustums.size());
						++dbg->static_add_root_calls_opt;
					}
					else
					{
						dbg->static_frustum_nodes_noopt += u32(frustums.size());
						++dbg->static_add_root_calls_noopt;
					}
				}

				add_Static_MultiFrustum((IRenderVisual*)pair.key->root(), frustums, masks);
			}
		}
	}
}

void CDSGraphManager::r_dsgraph_capture_lights()
{
	PROF_EVENT("r_dsgraph_capture_lights", PROF_CAT(Visibility))
	g_SpatialSpaceLights->q_frustum
	(
		lstLights,
		ISpatial_DB::O_ORDERED,
		STYPE_LIGHTSOURCE,
		i_frustum
	);

#if	RENDER==R_R1
	std::sort(lstLights.begin(), lstLights.end(), [](const ISpatialShared& _1, const ISpatialShared& _2) noexcept
	{
		if (!_1.get() || !_2.get()) return false;

		return	_1->spatial.sphere.P.distance_to_sqr(Device.vCameraPosition_saved) < _2->spatial.sphere.P.distance_to_sqr(Device.vCameraPosition_saved);
	});
#endif

	for (ISpatialShared spatial : lstLights)
	{
		if (0 == spatial) continue;
		if (R4FullDetailRejectSpatial(spatial.get(), i_mask[CDSGraphManager::fl_normal])) continue;
		spatial->spatial_updatesector();
		CSector* sector = (CSector*)spatial->spatial.sector;
		if (0 == sector) continue;

		light* L_pre = (spatial->spatial.type & STYPE_LIGHTSOURCE) ? (light*)(spatial->dcast_Light()) : nullptr;
		const bool skip_light_hom = L_pre && (L_pre->flags.bHudMode
			|| spatial->spatial.sphere.P.distance_to_sqr(Device.vCameraPosition) < _sqr(spatial->spatial.sphere.R + 4.0f));
		if (!skip_light_hom && !RImplementation.HOM.visible(spatial->spatial.sphere)) continue;

		if ((spatial->spatial.type & STYPE_LIGHTSOURCE))
		{
			// lightsource
			if (light* L = (light*)(spatial->dcast_Light()))
			{
#if	RENDER==R_R1
				RImplementation.L_DB->add_light(L);
#else
				if (L->get_LOD() > ps_r2_shadow_lod_min && L->has_light_visible_from_sectors(*this))
				{
					RImplementation.Lights.add_light(L);
				}
#endif
			}
		}
	}
}

// true for a renderable holding a bit on the mask layer or an item with one, particles draw no layer
static bool bus_layer_holder(ISpatial* spatial)
{
	if (spatial->spatial.type & STYPE_PARTICLE)
		return false;
	IRenderable* renderable = spatial->dcast_Renderable();
	return renderable && ((renderable->renderable.bus_mask & CDSGraphManager::bus_layer_bits) || ShaderBus::layer_root(renderable));
}

void CDSGraphManager::r_dsgraph_capture_dynamic(CObject* O)
{
	PROF_EVENT("r_dsgraph_capture_dynamic", PROF_CAT(Visibility))
	const bool dbg_enabled = PortalTraverseDbg_Enabled();
	PortalTraverseDebugStats* dbg = dbg_enabled ? &PortalTraverseDbg_Get() : nullptr;
	const bool opt_bucket = PortalTraverseDbg_IsOptions(i_options);

	if (i_start)
	{
		if (psDeviceFlags.test(rsDrawDynamic))
		{
			// Traverse object database
			g_SpatialSpace->q_frustum
			(
				lstRenderables,
				ISpatial_DB::O_ORDERED,
				i_doptions,
				i_frustum
			);
			if (dbg)
			{
				const u32 spatial_count = u32(lstRenderables.size());
				dbg->dynamic_spatials += spatial_count;
				if (opt_bucket)
					dbg->dynamic_spatials_opt += spatial_count;
				else
					dbg->dynamic_spatials_noopt += spatial_count;
			}
			set_Object();
#if	RENDER==R_R1
			if (i_mask[CDSGraphManager::fl_normal])//normal phase
			{
				std::sort(lstRenderables.begin(), lstRenderables.end(), [](const ISpatialShared& _1, const ISpatialShared& _2) noexcept
				{
					if (!_1.get() || !_2.get()) return false;

					return	_1->spatial.sphere.P.distance_to_sqr(Device.vCameraPosition_saved) < _2->spatial.sphere.P.distance_to_sqr(Device.vCameraPosition_saved);
				});

				if (ps_actor_shadow_flags.test(1))
					g_hud->Render_First(dcast_IPortalTraverser());

				r_dsgraph_capture_hud();
			}
#endif
			u32 uID_LTRACK = u32(-1);
			if (i_mask[CDSGraphManager::fl_normal])//normal phase
			{
				// update light-vis for current entity / actor
				if (CObject* O = g_pGameLevel->CurrentViewEntity())
				{
					if (!O->getDestroy())
					{
						if (CROS_impl* R = (CROS_impl*)O->ROS())
							R->update(O);
					}
				}

				RImplementation.uLastLTRACK++;
				if (!lstRenderables.empty())
				{
					uID_LTRACK = RImplementation.uLastLTRACK % lstRenderables.size();
#if	RENDER!=R_R1
					// update light-vis for selected entity
					// track lighting environment
					if (IRenderable* renderable = (IRenderable*)lstRenderables[uID_LTRACK]->dcast_Renderable())
					{
						if (CROS_impl* T = (CROS_impl*)renderable->renderable_ROS())
							T->update(renderable);
					}
#endif
				}

			}

			// Determine visibility for dynamic part of scene
			for (u32 o_it = 0; o_it < lstRenderables.size(); o_it++)
			{
				ISpatialShared spatial = lstRenderables[o_it];
				if (0 == spatial) continue;
				if (R4FullDetailRejectSpatial(spatial.get(), i_mask[CDSGraphManager::fl_normal])) continue;
				CSector* sector = (CSector*)spatial->spatial.sector;
				if (0 == sector) continue;

				// an object holding a layer bit, or holding an item with one, stays in the frame when occlusion hides it;
				// exempt near/medium-range particles (e.g. ground anomalies) so coarse MOC terrain tiles never pop them out
				const bool skip_particle_hom = (spatial->spatial.type & STYPE_PARTICLE)
					&& (spatial->spatial.sphere.P.distance_to_sqr(Device.vCameraPosition) < 60.f * 60.f);
				if (i_mask[CDSGraphManager::fl_normal] && !skip_particle_hom && !RImplementation.HOM.visible(spatial->spatial.sphere)
					&& !(CDSGraphManager::bus_layer_bits && bus_layer_holder(spatial.get())))
					continue;

#if	RENDER==R_R1
				if ((spatial->spatial.type & STYPE_GLOW))
				{
					if (CGlow* glow = spatial->dcast_CGlow())
					{
						// It may be an glow
						RImplementation.L_Glows->add(glow);
					}
					continue;
				}
#endif

//				if ((spatial->spatial.type & STYPE_LIGHTSOURCE))
//				{
//					// lightsource
//					if (light* L = (light*)(spatial->dcast_Light()))
//					{
//#if	RENDER==R_R1
//						RImplementation.L_DB->add_light(L);
//#else
//						if (L->get_LOD() > EPS_L && L->has_light_visible_from_sectors(PT))
//						{
//							RImplementation.Lights.add_light(L);
//						}
//#endif
//					}
//					continue;
//				}

				if(!(spatial->spatial.type & STYPE_RENDERABLE) && !(spatial->spatial.type & STYPE_PARTICLE) && !(spatial->spatial.type & STYPE_RENDERABLESHADOW))
					continue;
				sector_frustums_t::TNode* snode = nullptr;
				if (!is_sector_visible(sector, &snode))
					continue;
				if (!snode) // i_start is visible without a lookup, everything else came back with its node
					snode = m_sector_frustums.find(sector);

				for (CFrustum& frustum : snode->val.first)
				{
					if (dbg)
					{
						++dbg->dynamic_frustum_tests;
						if (opt_bucket)
							++dbg->dynamic_frustum_tests_opt;
						else
							++dbg->dynamic_frustum_tests_noopt;
					}

					if (frustum.testSphere_dirty(spatial->spatial.sphere.P, spatial->spatial.sphere.R))
					{
						if (dbg)
						{
							++dbg->dynamic_frustum_hits;
							if (opt_bucket)
								++dbg->dynamic_frustum_hits_opt;
							else
								++dbg->dynamic_frustum_hits_noopt;
						}

						// renderable
						IRenderable* renderable = spatial->dcast_Renderable();
						if (0 == renderable) break;

						if (O && O->dcast_Renderable() == renderable) break;

						// Rendering
#if	RENDER==R_R1
						if (i_mask[CDSGraphManager::fl_normal] && o_it == uID_LTRACK && renderable->renderable_ROS())
						{
							// track lighting environment
							if(CROS_impl* T = (CROS_impl*)renderable->renderable_ROS())
								T->update(renderable);
						}
#endif
						const bool bind = !(spatial->spatial.type & STYPE_PARTICLE) || renderable->renderable.bus_values || (renderable->renderable.bus_mask & bus_live_bits)
							|| (ShaderBus::tint_lane && ShaderBus::tint_lane->bound_forced);
						if (i_mask[CDSGraphManager::fl_normal] && bind)
							set_Object(renderable);

						renderable->renderable_Render(dcast_IPortalTraverser());
						if (dbg)
						{
							++dbg->dynamic_rendered;
							if (opt_bucket)
								++dbg->dynamic_rendered_opt;
							else
								++dbg->dynamic_rendered_noopt;
						}

						if (i_mask[CDSGraphManager::fl_normal] && bind)
							set_Object();
						break;
					}
				}
			}
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
			// tagged objects the frame drew nowhere join the forward mask draw, in the main capture
			if (i_mask[CDSGraphManager::fl_normal] && bus_hidden_bits)
				r_dsgraph_add_bus_hidden();
#endif
		}
	}
}

void CDSGraphManager::r_dsgraph_capture(bool lights, bool dynamic, CObject* O)
{
	PROF_EVENT("r_dsgraph_capture", PROF_CAT(Visibility))
	r_dsgraph_capture_static();

	if(lights)
		r_dsgraph_capture_lights();

	if (dynamic)
		r_dsgraph_capture_dynamic(O);
}

void CDSGraphManager::r_dsgraph_capture_ui_3d(SUI3DIconBatch& out, const Fmatrix& view, const Fmatrix& project)
{
    out.clear();
    out.mapUI3D.swap(RGraph.mapUI3D);
    out.mapUI3DEmissive.swap(RGraph.mapUI3DEmissive);
    out.mapUI3DSorted.swap(RGraph.mapUI3DSorted);
    out.owned_transforms.splice(out.owned_transforms.end(), owned_transforms);
    out.view = view;
    out.project = project;
}

static void render_ui_3d_graphs(
    decltype(R_dsgraph::DynamicSceneRgraph::mapUI3D)& mapUI3D,
    decltype(R_dsgraph::DynamicSceneRgraph::mapUI3DEmissive)& mapUI3DEmissive,
    decltype(R_dsgraph::DynamicSceneRgraph::mapUI3DSorted)& mapUI3DSorted,
    xr_list<Fmatrix>& owned_transforms,
    const Fmatrix& view,
    const Fmatrix& project)
{
    const Fmatrix saved_world = RCache.get_xform_world();
    const Fmatrix saved_view = RCache.get_xform_view();
    const Fmatrix saved_project = RCache.get_xform_project();
    const bool on_rt = CRenderThread::IsOnRenderThread();
    Fmatrix& full_ref = on_rt ? Device.m_rt_view.mFullTransform : Device.mFullTransform;
    const Fmatrix saved_full = full_ref;
    full_ref.mul(project, view);
    RCache.set_xform_view(view);
    RCache.set_xform_project(project);
    auto render_icons = [&](auto& graph, bool material_shader = false)
    {
        std::sort(graph.begin(), graph.end());
        for (auto& item : graph)
        {
            dxRender_Visual* visual = item.pVisual;
            VERIFY(visual && visual->shader._get());
            if (material_shader)
            {
                // DX11/DX12 sorted icons use main's selected mesh material and distance-based LOD.
                RCache.set_Element(item.pSE);
                RCache.set_xform_world(*item.pMatrix);
                RImplementation.apply_object(item.pObject);
                RImplementation.apply_lmaterial();
                visual->Render(calcLOD(item.sortKey, visual->vis.sphere.R));
                continue;
            }
            R_ASSERT(visual->skinning >= -1 && visual->skinning <= 4);
            RCache.set_Shader(RImplementation.Target->s_ui_icons[visual->skinning + 1]);
            RCache.set_Textures(visual->shader->E[0]->passes[0]->T);
            RCache.set_xform_world(*item.pMatrix);
#if RENDER == R_R4 || RENDER == R_R5
            RImplementation.apply_object(nullptr);
            RImplementation.apply_lmaterial();
#endif
            visual->Render(0.f);
        }
        graph.clear();
    };
    render_icons(mapUI3D);
#if RENDER != R_R1
    render_icons(mapUI3DEmissive);
#endif
#if RENDER == R_R4 || RENDER == R_R5
    render_icons(mapUI3DSorted, true);
#else
    render_icons(mapUI3DSorted);
#endif
    owned_transforms.clear();
    full_ref = saved_full;
    RCache.set_xform_world(saved_world);
    RCache.set_xform_view(saved_view);
    RCache.set_xform_project(saved_project);
}

void CDSGraphManager::r_dsgraph_render_ui_3d()
{
    render_ui_3d_graphs(RGraph.mapUI3D, RGraph.mapUI3DEmissive, RGraph.mapUI3DSorted,
        owned_transforms, Device.mView, Device.mProject3DIcons);
}

void CDSGraphManager::r_dsgraph_render_ui_3d_batch(SUI3DIconBatch& batch)
{
    render_ui_3d_graphs(batch.mapUI3D, batch.mapUI3DEmissive, batch.mapUI3DSorted,
        batch.owned_transforms, batch.view, batch.project);
}

void CDSGraphManager::r_dsgraph_render_ui(bool _clear)
{
	// Capture may run on workers; UI drawing touches RCache and runs here on the render thread.
	for (IRenderable* object : renderable_ui)
		object->renderable_RenderUI();
	if (_clear)
		renderable_ui.clear();
}

template void CDSGraphManager::r_dsgraph_render_graph<false>(RenderQueueArray&, u32, bool, bool, u8);
#if defined(USE_DX10) || defined(USE_DX11)
template void CDSGraphManager::r_dsgraph_render_graph<true>(RenderQueueArray&, u32, bool, bool, u8);
#endif
