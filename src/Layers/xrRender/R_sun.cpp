#include "stdafx.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/irenderable.h"
#include "FBasicVisual.h"

#include "R_sun_support.h"
#if RENDER == R_R4
#include "../xrRenderPC_R4/r4_volumetric_froxels.h"
#include "../xrRenderPC_R4/r4_native_graphics.h"
#include "../xrRenderPC_R4/r4_native_lighting.h"
#include "../xrRenderPC_R4/r4_meshlet_culler.h"
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#endif

constexpr float tweak_COP_initial_offs = 1200.f;

float OLES_SUN_LIMIT_27_01_07 = 100.f;

//////////////////////////////////////////////////////////////////////////
// tables to calculate view-frustum bounds in world space
// note: D3D uses [0..1] range for Z
static Fvector3 corners[8] = {
	{-1, -1, 0}, {-1, -1, +1},
	{-1, +1, +1}, {-1, +1, 0},
	{+1, +1, +1}, {+1, +1, 0},
	{+1, -1, +1}, {+1, -1, 0}
};
static int facetable[6][4] = {
	{6, 7, 5, 4}, {1, 0, 7, 6},
	{1, 2, 3, 0}, {3, 2, 4, 5},
	// near and far planes
	{0, 3, 5, 7}, {1, 6, 4, 2},
};

//////////////////////////////////////////////////////////////////////////
Fvector3 wform(Fmatrix& m, Fvector3 const& v)
{
	Fvector4 r;
	r.x = v.x * m._11 + v.y * m._21 + v.z * m._31 + m._41;
	r.y = v.x * m._12 + v.y * m._22 + v.z * m._32 + m._42;
	r.z = v.x * m._13 + v.y * m._23 + v.z * m._33 + m._43;
	r.w = v.x * m._14 + v.y * m._24 + v.z * m._34 + m._44;
	// VERIFY		(r.w>0.f);
	float invW = 1.0f / r.w;
	Fvector3 r3 = { r.x * invW, r.y * invW, r.z * invW };
	return r3;
}

void CRender::init_cacades()
{
	u32 cascade_count = 3;
	m_sun_cascades.resize(cascade_count);

	float fBias = -0.0000025f;
	//	float size = MAP_SIZE_START;
	m_sun_cascades[0].reset_chain = true;
	m_sun_cascades[0].size = ps_ssfx_shadow_cascades.x; //20
	m_sun_cascades[0].bias = m_sun_cascades[0].size * fBias;

	m_sun_cascades[1].size = ps_ssfx_shadow_cascades.y; //40
	m_sun_cascades[1].bias = m_sun_cascades[1].size * fBias;

	m_sun_cascades[2].size = ps_ssfx_shadow_cascades.z; //160
	m_sun_cascades[2].bias = m_sun_cascades[2].size * fBias;
#if RENDER == R_R4
	m_cascade2_cache.valid = false;
	m_far_vista_cache.valid = false;
#endif

	// 	for( u32 i = 0; i < cascade_count; ++i )
	// 	{
	// 		m_sun_cascades[i].size = size;
	// 		size *= MAP_GROW_FACTOR;
	// 	}
	/// 	m_sun_cascades[m_sun_cascades.size()-1].size = 80;
}

#if RENDER == R_R4
extern int ps_r4_sun_cascade_cache;
extern int ps_r4_parallel_cull;
static void sun_sub_begin(u32 s) { svp_stats_sun_sub_begin(s); }
static void sun_sub_end(u32 s) { svp_stats_sun_sub_end(s); }
#else
static void sun_sub_begin(u32) {}
static void sun_sub_end(u32) {}
#endif

#if defined(USE_DX10) || defined(USE_DX11)
static void smap_null_arm(bool on) { RCache.arm_smap_null_ps(on); }
#else
static void smap_null_arm(bool) {}
#endif

#if RENDER == R_R4
void CRender::shadowmap_sun_cascades()
{
	PIX_EVENT(SHADOWMAP_SUN_CASCADES);
}

void CRender::extract_sun_cascades()
{
	PROF_EVENT("Extract Sun Cascades", PROF_CAT(Visibility));

	m_rt_sun_need_shafts = Target->need_to_render_sunshafts();
	m_rt_sun_last_chain = m_sun_cascades.back().reset_chain;
	if (m_rt_sun_need_shafts)
		m_sun_cascades[m_sun_cascades.size() - 1].reset_chain = true;

	const u32 cascadeCount = (u32)m_sun_cascades.size();
	xr_vector<u32> activeCascades;
	activeCascades.reserve(cascadeCount);
	m_rt_sun_needs_render.assign(cascadeCount, 0);

	for (u32 i = 0; i < cascadeCount; ++i)
	{
		m_rt_sun_needs_render[i] = prepare_sun_cascade(i) ? 1 : 0;
		if (m_rt_sun_needs_render[i])
			activeCascades.push_back(i);
	}
	m_rt_sun_vista_needs_render = prepare_far_vista_cascade();
	if (m_rt_sun_vista_needs_render)
		m_far_vista_cascade.GMCascade.RGraph.clear();

	if (!activeCascades.empty() || m_rt_sun_vista_needs_render)
	{
		PROF_EVENT("Extract Cascades: Parallel Static Cull", PROF_CAT(Visibility));
		phase = PHASE_SMAP;
		const size_t totalTasks = activeCascades.size() + (m_rt_sun_vista_needs_render ? 1u : 0u);
		if (ps_r4_parallel_cull && !PortalTraverseDbg_Enabled() && totalTasks >= 2)
		{
			tbb::parallel_for(tbb::blocked_range<size_t>(0, totalTasks, 1),
				[this, &activeCascades](const tbb::blocked_range<size_t>& r)
				{
					for (size_t idx = r.begin(); idx < r.end(); ++idx)
					{
						sun::cascade& c = (idx < activeCascades.size())
							? m_sun_cascades[activeCascades[idx]]
							: m_far_vista_cascade;
						c.GMCascade.traverse(pOutdoorSector, c.cull_frustum, c.cull_COP, c.cull_xform);
						c.GMCascade.r_dsgraph_capture_static();
					}
				});
		}
		else
		{
			for (u32 ci : activeCascades)
			{
				sun::cascade& c = m_sun_cascades[ci];
				c.GMCascade.traverse(pOutdoorSector, c.cull_frustum, c.cull_COP, c.cull_xform);
				c.GMCascade.r_dsgraph_capture_static();
			}
			if (m_rt_sun_vista_needs_render)
			{
				m_far_vista_cascade.GMCascade.traverse(pOutdoorSector, m_far_vista_cascade.cull_frustum, m_far_vista_cascade.cull_COP, m_far_vista_cascade.cull_xform);
				m_far_vista_cascade.GMCascade.r_dsgraph_capture_static();
			}
		}

		// Capture dynamic shadow casters now while g_SpatialSpace and CObjects are quiescent.
		// (Far vista cascade 3 renders static world geometry only for near-zero overhead.)
		for (u32 ci : activeCascades)
		{
			m_sun_cascades[ci].GMCascade.r_dsgraph_capture_dynamic();
		}
	}
}

void CRender::render_sun_cascades_submit()
{
	PIX_EVENT(RENDER_SUN_CASCADES);

	TargetMain->SetActive();
	const u32 cascadeCount = (u32)m_sun_cascades.size();
	static const shared_str rtNameSmapDepth(r2_RT_smap_depth);

	for (u32 i = 0; i < cascadeCount; ++i)
	{
		const bool useFarCache = (ps_r4_sun_cascade_cache > 0) && (i == cascadeCount - 1) && TargetMain->rt_smap_depth_far;
		const bool needsRender = (i < m_rt_sun_needs_render.size()) && (m_rt_sun_needs_render[i] != 0);

		TargetMain->SetActive();
		if (needsRender)
		{
			phase = PHASE_SMAP;
			draw_sun_cascade_smap(i);
		}
		else if (useFarCache && Target->use_minmax_sm_this_frame())
		{
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
			PIX_EVENT(SE_SUN_NEAR_MINMAX_GENERATE);
			Target->create_minmax_SM();
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
		}

		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);

		if (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels)
		{
			auto smap = useFarCache ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
			const float zMin = (i == 0) ? 0.0f : m_sun_cascades[i - 1].size * 0.45f;
			const float zMax = (i == cascadeCount - 1) ? ps_r4_volumetric_range : m_sun_cascades[i].size * 0.45f;
			TargetMain->m_froxels->EvaluateSunCascade(i, smap->pTexture->get_SRView(),
				m_sun_cascades[i].xform, zMin, zMax, float(o.smapsize), m_sun_cascades[i].bias);
		}
		if (ps_r4_native_graphics && ps_r4_native_pcss && TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() && TargetMain->m_native_lighting && TargetMain->rt_Position)
		{
			auto smap = useFarCache ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
			const Fmatrix mTexelAdjust = {
				0.5f, 0.0f, 0.0f, 0.0f,
				0.0f, -0.5f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				0.5f, 0.5f, 0.0f, 1.0f
			};
			Fmatrix mShadowCur, mShadowPrev;
			mShadowCur.mul(mTexelAdjust, m_sun_cascades[i].xform);
			if (i > 0)
				mShadowPrev.mul(mTexelAdjust, m_sun_cascades[i - 1].xform);
			else
				mShadowPrev = mShadowCur;

			TargetMain->m_native_lighting->AccumulateSunCascadePCSS(
				TargetMain->m_native_gfx->GetRenderGraph(),
				i, smap->pTexture->get_SRView(), o.smapsize,
				mShadowCur, mShadowPrev, m_sun_cascades[i].bias, m_sun_cascades[i].size,
				TargetMain->rt_Position->pTexture->get_SRView(),
				TargetMain->m_native_gfx->GetSTBNBlueNoiseSrv(),
				TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight(),
				o.dx10_msaa != 0);
		}

		if (Device.true_pip_on && m_rt_svp && TargetSVP)
		{
			TargetSVP->SetActive();
			share_main_smaps();
			if (useFarCache)
				RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
			render_sun_cascade(i);
		}
		TargetMain->SetActive();
		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
		render_sun_cascade(i);

		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
	}

	// 4th Far Vista Sun Cascade (160m-480m static vista shadows, 8-frame cached)
	if (ps_r4_native_graphics && ps_r4_native_pcss && ps_r4_native_far_shadows &&
		TargetMain && TargetMain->rt_smap_depth_vista &&
		TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() &&
		TargetMain->m_native_lighting && TargetMain->rt_Position)
	{
		TargetMain->SetActive();
		if (m_rt_sun_vista_needs_render)
		{
			phase = PHASE_SMAP;
			draw_far_vista_cascade_smap();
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
				TargetMain->m_native_gfx->GetRenderGraph(),
				3u, TargetMain->rt_smap_depth_vista->pTexture->get_SRView(), 1024u,
				mShadowVista, mShadowPrev, m_far_vista_cascade.bias, m_far_vista_cascade.size,
				TargetMain->rt_Position->pTexture->get_SRView(),
				TargetMain->m_native_gfx->GetSTBNBlueNoiseSrv(),
				TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight(),
				o.dx10_msaa != 0);
		}
	}

	if (m_rt_sun_need_shafts)
		m_sun_cascades[m_sun_cascades.size() - 1].reset_chain = m_rt_sun_last_chain;
}

void CRender::render_sun_cascades()
{
	PIX_EVENT(RENDER_SUN_CASCADES);

	bool b_need_to_render_sunshafts = Target->need_to_render_sunshafts();
	bool last_cascade_chain_mode = m_sun_cascades.back().reset_chain;
	if (b_need_to_render_sunshafts)
		m_sun_cascades[m_sun_cascades.size() - 1].reset_chain = true;

	TargetMain->SetActive();

	const u32 cascadeCount = (u32)m_sun_cascades.size();
	xr_vector<u32> activeCascades;
	activeCascades.reserve(cascadeCount);
	xr_vector<u8> needsRender;
	needsRender.assign(cascadeCount, 0);

	for (u32 i = 0; i < cascadeCount; ++i)
	{
		needsRender[i] = prepare_sun_cascade(i) ? 1 : 0;
		if (needsRender[i])
			activeCascades.push_back(i);
	}
	const bool vistaNeedsRender = prepare_far_vista_cascade();
	if (vistaNeedsRender)
		m_far_vista_cascade.GMCascade.RGraph.clear();

	if (!activeCascades.empty() || vistaNeedsRender)
	{
		PROF_EVENT("Render Cascades: Parallel Static Cull", PROF_CAT(Visibility));
		phase = PHASE_SMAP;
		const size_t totalTasks = activeCascades.size() + (vistaNeedsRender ? 1u : 0u);
		if (ps_r4_parallel_cull && !PortalTraverseDbg_Enabled() && totalTasks >= 2)
		{
			tbb::parallel_for(tbb::blocked_range<size_t>(0, totalTasks, 1),
				[this, &activeCascades](const tbb::blocked_range<size_t>& r)
				{
					for (size_t idx = r.begin(); idx < r.end(); ++idx)
					{
						sun::cascade& c = (idx < activeCascades.size())
							? m_sun_cascades[activeCascades[idx]]
							: m_far_vista_cascade;
						c.GMCascade.traverse(pOutdoorSector, c.cull_frustum, c.cull_COP, c.cull_xform);
						c.GMCascade.r_dsgraph_capture_static();
					}
				});
		}
		else
		{
			for (u32 ci : activeCascades)
			{
				sun::cascade& c = m_sun_cascades[ci];
				c.GMCascade.traverse(pOutdoorSector, c.cull_frustum, c.cull_COP, c.cull_xform);
				c.GMCascade.r_dsgraph_capture_static();
			}
			if (vistaNeedsRender)
			{
				m_far_vista_cascade.GMCascade.traverse(pOutdoorSector, m_far_vista_cascade.cull_frustum, m_far_vista_cascade.cull_COP, m_far_vista_cascade.cull_xform);
				m_far_vista_cascade.GMCascade.r_dsgraph_capture_static();
			}
		}
	}

	static const shared_str rtNameSmapDepth(r2_RT_smap_depth);

	for (u32 i = 0; i < cascadeCount; ++i)
	{
		const bool useFarCache = (ps_r4_sun_cascade_cache > 0) && (i == cascadeCount - 1) && TargetMain->rt_smap_depth_far;

		TargetMain->SetActive();
		if (needsRender[i])
		{
			phase = PHASE_SMAP;
			m_sun_cascades[i].GMCascade.r_dsgraph_capture_dynamic();
			draw_sun_cascade_smap(i);
		}
		else if (useFarCache && Target->use_minmax_sm_this_frame())
		{
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
			PIX_EVENT(SE_SUN_NEAR_MINMAX_GENERATE);
			Target->create_minmax_SM();
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
		}

		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);

		if (ps_r4_native_graphics && ps_r4_volumetric_froxels && TargetMain->m_froxels)
		{
			auto smap = useFarCache ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
			const float zMin = (i == 0) ? 0.0f : m_sun_cascades[i - 1].size * 0.45f;
			const float zMax = (i == cascadeCount - 1) ? ps_r4_volumetric_range : m_sun_cascades[i].size * 0.45f;
			TargetMain->m_froxels->EvaluateSunCascade(i, smap->pTexture->get_SRView(),
				m_sun_cascades[i].xform, zMin, zMax, float(o.smapsize), m_sun_cascades[i].bias);
		}
		if (ps_r4_native_graphics && ps_r4_native_pcss && TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() && TargetMain->m_native_lighting && TargetMain->rt_Position)
		{
			auto smap = useFarCache ? TargetMain->rt_smap_depth_far : TargetMain->rt_smap_depth;
			const Fmatrix mTexelAdjust = {
				0.5f, 0.0f, 0.0f, 0.0f,
				0.0f, -0.5f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				0.5f, 0.5f, 0.0f, 1.0f
			};
			Fmatrix mShadowCur, mShadowPrev;
			mShadowCur.mul(mTexelAdjust, m_sun_cascades[i].xform);
			if (i > 0)
				mShadowPrev.mul(mTexelAdjust, m_sun_cascades[i - 1].xform);
			else
				mShadowPrev = mShadowCur;

			TargetMain->m_native_lighting->AccumulateSunCascadePCSS(
				TargetMain->m_native_gfx->GetRenderGraph(),
				i, smap->pTexture->get_SRView(), o.smapsize,
				mShadowCur, mShadowPrev, m_sun_cascades[i].bias, m_sun_cascades[i].size,
				TargetMain->rt_Position->pTexture->get_SRView(),
				TargetMain->m_native_gfx->GetSTBNBlueNoiseSrv(),
				TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight(),
				o.dx10_msaa != 0);
		}

		if (Device.true_pip_on && Device.IsRenderSVPActive() && TargetSVP)
		{
			TargetSVP->SetActive();
			share_main_smaps();
			if (useFarCache)
				RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
			render_sun_cascade(i);
		}
		TargetMain->SetActive();
		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
		render_sun_cascade(i);

		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
	}

	// 4th Far Vista Sun Cascade (160m-480m static vista shadows, 8-frame cached)
	if (ps_r4_native_graphics && ps_r4_native_pcss && ps_r4_native_far_shadows &&
		TargetMain && TargetMain->rt_smap_depth_vista &&
		TargetMain->m_native_gfx && TargetMain->m_native_gfx->HasHiZThisFrame() &&
		TargetMain->m_native_lighting && TargetMain->rt_Position)
	{
		TargetMain->SetActive();
		if (vistaNeedsRender)
		{
			phase = PHASE_SMAP;
			draw_far_vista_cascade_smap();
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
				TargetMain->m_native_gfx->GetRenderGraph(),
				3u, TargetMain->rt_smap_depth_vista->pTexture->get_SRView(), 1024u,
				mShadowVista, mShadowPrev, m_far_vista_cascade.bias, m_far_vista_cascade.size,
				TargetMain->rt_Position->pTexture->get_SRView(),
				TargetMain->m_native_gfx->GetSTBNBlueNoiseSrv(),
				TargetMain->m_native_gfx->GetWidth(), TargetMain->m_native_gfx->GetHeight(),
				o.dx10_msaa != 0);
		}
	}

	if (b_need_to_render_sunshafts)
		m_sun_cascades[m_sun_cascades.size() - 1].reset_chain = last_cascade_chain_mode;

	TargetMain->SetActive();
}

bool CRender::prepare_sun_cascade(u32 cascade_ind)
{
	Lights.sun_adapted = Lights.sun_cascades[cascade_ind];
	light* fuckingsun = (light*)Lights.sun_adapted._get();
	sun::cascade& cascade = m_sun_cascades[cascade_ind];

	const bool isFarCascade = (cascade_ind == m_sun_cascades.size() - 1);
	const bool useFarCache = isFarCascade && (ps_r4_sun_cascade_cache > 0) && TargetMain->rt_smap_depth_far;
	if (useFarCache && m_cascade2_cache.valid)
	{
		const u32 maxAge = (ps_r4_sun_cascade_cache == 1) ? 4u : (u32)ps_r4_sun_cascade_cache;
		const u32 age = Device.dwFrame - m_cascade2_cache.last_frame;
		const float camMoveSq = Device.vCameraPosition.distance_to_sqr(m_cascade2_cache.cam_pos);
		const float sunDot = fuckingsun->direction.dotproduct(m_cascade2_cache.sun_dir);
		if (age < maxAge && camMoveSq < 16.0f && sunDot > 0.99999f)
		{
			cascade.xform = m_cascade2_cache.xform;
			fuckingsun->X.D.combine = m_cascade2_cache.xform;
			return false;
		}
	}

	CFrustum& cull_frustum = cascade.cull_frustum;
	xr_vector<Fplane> cull_planes;
	Fvector3& cull_COP = cascade.cull_COP;
	Fmatrix& cull_xform = cascade.cull_xform;

	{
		PROF_EVENT("Render Cascade: Prepass", PROF_CAT(Rendering));

		Fmatrix ex_project, ex_full, ex_full_inverse;
		{
			ex_project = Device.mProject;
			ex_full.mul(ex_project, Device.mView);
			D3DXMatrixInverse((D3DXMATRIX*)&ex_full_inverse, 0, (D3DXMATRIX*)&ex_full);
		}

		{
			FPU::m64r();
			Fmatrix fullxform_inv = ex_full_inverse;

			cull_COP.mad(Device.vCameraPosition, fuckingsun->direction, -tweak_COP_initial_offs);

			Fmatrix mdir_View, mdir_Project;
			Fvector L_dir, L_up, L_right, L_pos;
			L_pos.set(fuckingsun->position);
			L_dir.set(fuckingsun->direction).normalize();
			L_right.set(1, 0, 0);
			if (_abs(L_right.dotproduct(L_dir)) > .99f) L_right.set(0, 0, 1);
			L_up.crossproduct(L_dir, L_right).normalize();
			L_right.crossproduct(L_up, L_dir).normalize();
			mdir_View.build_camera_dir(L_pos, L_dir, L_up);

#ifdef	_DEBUG
			typedef FixedConvexVolume<true> t_cuboid;
#else
			typedef FixedConvexVolume<false> t_cuboid;
#endif

			static t_cuboid light_cuboid;
			light_cuboid.view_frustum_rays.clear();
			{
				if (cascade_ind == 0 || cascade.reset_chain)
				{
					Fvector3 near_p, edge_vec;
					for (int p = 0; p < 4; p++)
					{
						near_p = wform(fullxform_inv, corners[facetable[4][p]]);
						edge_vec = wform(fullxform_inv, corners[facetable[5][p]]);
						edge_vec.sub(near_p);
						edge_vec.normalize();
						light_cuboid.view_frustum_rays.push_back(sun::ray(near_p, edge_vec));
					}
				}
				else
					light_cuboid.view_frustum_rays = cascade.rays;

				light_cuboid.view_ray.P = Device.vCameraPosition;
				light_cuboid.view_ray.D = Device.vCameraDirection;
				light_cuboid.light_ray.P = L_pos;
				light_cuboid.light_ray.D = L_dir;
			}

			Fplane light_top_plane;
			light_top_plane.build_unit_normal(L_pos, L_dir);
			float dist = light_top_plane.classify(Device.vCameraPosition);

			float map_size = cascade.size;
			D3DXMatrixOrthoOffCenterLH((D3DXMATRIX*)&mdir_Project, -map_size * 0.5f, map_size * 0.5f, -map_size * 0.5f,
				map_size * 0.5f, 0.1, dist + map_size);

			float view_dim = float(o.smapsize);
			Fmatrix m_viewport = {
				view_dim / 2.f, 0.0f, 0.0f, 0.0f,
				0.0f, -view_dim / 2.f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				view_dim / 2.f, view_dim / 2.f, 0.0f, 1.0f
			};
			Fmatrix m_viewport_inv;
			D3DXMatrixInverse((D3DXMATRIX*)&m_viewport_inv, 0, (D3DXMATRIX*)&m_viewport);

			cull_xform.mul(mdir_Project, mdir_View);
			Fmatrix cull_xform_inv;
			cull_xform_inv.invert(cull_xform);

			for (int p = 0; p < 8; p++)
				light_cuboid.light_cuboid_points[p] = wform(cull_xform_inv, corners[p]);

			for (int plane = 0; plane < 4; plane++)
				for (int pt = 0; pt < 4; pt++)
					light_cuboid.light_cuboid_polys[plane].points[pt] = facetable[plane][pt];

			Fvector lightXZshift;
			light_cuboid.compute_caster_model_fixed(cull_planes, lightXZshift, cascade.size, cascade.reset_chain);
			Fvector proj_view = Device.vCameraDirection;
			proj_view.y = 0;
			proj_view.normalize();

			if (cascade_ind < m_sun_cascades.size() - 1)
				m_sun_cascades[cascade_ind + 1].rays = light_cuboid.view_frustum_rays;

#ifdef _DEBUG
			static bool draw_debug = false;
			if (draw_debug && cascade_ind == 0)
				for (u32 it = 0; it < cull_planes.size(); it++)
					Target->dbg_addplane(cull_planes[it], it * 0xFFF);
#endif

			Fvector cam_shifted = L_pos;
			cam_shifted.add(lightXZshift);

			mdir_View.identity();
			mdir_View.build_camera_dir(cam_shifted, L_dir, L_up);
			cull_xform.identity();
			cull_xform.mul(mdir_Project, mdir_View);
			cull_xform_inv.invert(cull_xform);

			cull_frustum._clear();
			for (u32 p = 0; p < cull_planes.size(); p++)
				cull_frustum._add(cull_planes[p]);

			if (ps_r4_native_graphics && ps_r4_native_shadow_stab)
			{
				// True 1-texel world-space origin stabilization in light-clip space (eliminates 4-texel shadow crawl)
				const float halfSmap = float(o.smapsize) * 0.5f;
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
				const float align_aim_step_coef = 4.f;
				cam_proj.set(floorf(cam_proj.x / align_aim_step_coef) + align_aim_step_coef / 2,
					floorf(cam_proj.y / align_aim_step_coef) + align_aim_step_coef / 2,
					floorf(cam_proj.z / align_aim_step_coef) + align_aim_step_coef / 2);
				cam_proj.mul(align_aim_step_coef);
				Fvector cam_pixel = wform(cull_xform, cam_proj);
				cam_pixel = wform(m_viewport, cam_pixel);
				Fvector shift_proj = lightXZshift;
				cull_xform.transform_dir(shift_proj);
				m_viewport.transform_dir(shift_proj);

				const float align_granularity = 4.f;
				shift_proj.x = shift_proj.x > 0 ? align_granularity : -align_granularity;
				shift_proj.y = shift_proj.y > 0 ? align_granularity : -align_granularity;
				shift_proj.z = 0;

				cam_pixel.x = cam_pixel.x / align_granularity - floorf(cam_pixel.x / align_granularity);
				cam_pixel.y = cam_pixel.y / align_granularity - floorf(cam_pixel.y / align_granularity);
				cam_pixel.x *= align_granularity;
				cam_pixel.y *= align_granularity;
				cam_pixel.z = 0;

				cam_pixel.sub(shift_proj);

				m_viewport_inv.transform_dir(cam_pixel);
				cull_xform_inv.transform_dir(cam_pixel);
				Fvector diff = cam_pixel;
				static float sign_test = -1.f;
				diff.mul(sign_test);
				Fmatrix adjust;
				adjust.translate(diff);
				cull_xform.mulB_44(adjust);
			}

			cascade.xform = cull_xform;

			s32 limit = o.smapsize - 1;
			fuckingsun->X.D.minX = 0;
			fuckingsun->X.D.maxX = limit;
			fuckingsun->X.D.minY = 0;
			fuckingsun->X.D.maxY = limit;

			FPU::m24r();
		}
	}
	return true;
}

void CRender::draw_sun_cascade_smap(u32 cascade_ind)
{
	PROF_EVENT("Render Cascade: SMAP", PROF_CAT(Rendering));
	PIX_EVENT(SHADOWMAP_SUN_CASCADE);
	if (ps_r__svp_stats) ++svp_stats_shadow;

	Lights.sun_adapted = Lights.sun_cascades[cascade_ind];
	light* fuckingsun = (light*)Lights.sun_adapted._get();
	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	const bool useFarCache = (cascade_ind == m_sun_cascades.size() - 1) && (ps_r4_sun_cascade_cache > 0) && TargetMain->rt_smap_depth_far;

	auto smap = useFarCache ? TargetMain->rt_smap_depth_far : Target->rt_smap_depth;
	if (useFarCache)
	{
		SRVSManager.UnbindPSResource(smap->pTexture->get_SRView());
		SRVSManager.Apply();
	}
	Target->phase_smap_spot_clear(smap);

	{
		PROF_EVENT("Render Cascade: SMAP Finalize", PROF_CAT(Rendering));

		fuckingsun->X.D.combine = cascade.cull_xform;

		{
			bool bDeffered_Shadows = cascade.GMCascade.RGraph.mapStaticPasses[0][0].size() || cascade.GMCascade.RGraph.mapDynamicPasses[0][0].size();
			bool bForward_Shadows = cascade.GMCascade.RGraph.mapStaticPasses[1][0].size() || cascade.GMCascade.RGraph.mapDynamicPasses[1][0].size() || cascade.GMCascade.RGraph.mapStaticSorted.Sorted.size() || cascade.GMCascade.RGraph.mapDynamicSorted.Sorted.size();
			if (bDeffered_Shadows || bForward_Shadows)
			{
				PIX_EVENT(SE_SUN_SMAP);
				sun_sub_begin(SUN_SUB_SMAP);
				bool smapMeshlets = false;
				if (ps_r4_meshlets && CMeshletManager::Instance().IsReady() &&
					cascade.GMCascade.RGraph.mapStaticPasses[0][0].size() > 0)
				{
					// Ortho frustum-only meshlet culling (cone cull disabled: SE_SUN_FAR renders reversed CULL_CW back-faces)
					smapMeshlets = CMeshletManager::Instance().DispatchCull(
						HW.pContext, cascade.cull_xform, Fvector{ 0.f, 0.f, 0.f }, true, fuckingsun->direction,
						nullptr, Fidentity, Fidentity, Fidentity, 0, 0, 0, false, false);
				}
				Target->phase_smap_direct(fuckingsun, smap, SE_SUN_FAR);
				RCache.set_xform_world(Fidentity);
				RCache.set_xform_view(Fidentity);
				RCache.set_xform_project(fuckingsun->X.D.combine);
				smap_null_arm(true);
				cascade.GMCascade.r_dsgraph_render_graph(0);
				smap_null_arm(false);
				if (smapMeshlets)
					CMeshletManager::Instance().EndCullPass();
				sun_sub_end(SUN_SUB_SMAP);

				if (psDeviceFlags2.test(rsGrassShadow) && cascade_ind <= ps_ssfx_grass_shadows.x)
				{
					PIX_EVENT(SE_SUN_SMAP_GRASS);
					sun_sub_begin(SUN_SUB_GRASS);
					Details->fade_distance = dm_fade * dm_fade * ps_ssfx_grass_shadows.y;
					Details->Render();
					sun_sub_end(SUN_SUB_GRASS);
				}

				fuckingsun->X.D.transluent = FALSE;
				if (bForward_Shadows)
				{
					fuckingsun->X.D.transluent = TRUE;
					Target->phase_smap_direct_tsh(fuckingsun, SE_SUN_FAR);
					cascade.GMCascade.r_dsgraph_render_graph(1);
					cascade.GMCascade.r_dsgraph_render_sorted();
				}
			}
		}
	}

	if (useFarCache)
	{
		m_cascade2_cache.valid = true;
		m_cascade2_cache.last_frame = Device.m_rt_view.dwFrame;
		m_cascade2_cache.xform = cascade.xform;
		m_cascade2_cache.cam_pos = Device.m_rt_view.vCameraPosition;
		m_cascade2_cache.sun_dir = fuckingsun->direction;
	}

	if (Target->use_minmax_sm_this_frame())
	{
		static const shared_str rtNameSmapDepth(r2_RT_smap_depth);
		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth_far->pTexture);
		PIX_EVENT(SE_SUN_NEAR_MINMAX_GENERATE);
		Target->create_minmax_SM();
		if (useFarCache)
			RCache.override_Texture(rtNameSmapDepth, TargetMain->rt_smap_depth->pTexture);
	}

	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
}

bool CRender::prepare_far_vista_cascade()
{
	if (!ps_r4_native_graphics || !ps_r4_native_pcss || !ps_r4_native_far_shadows)
		return false;
	if (!TargetMain || !TargetMain->rt_smap_depth_vista || Lights.sun_cascades.empty() || !Lights.sun_cascades[0])
		return false;

	light* fuckingsun = (light*)Lights.sun_cascades[0]._get();
	const float sunLum = fuckingsun->color.r * 0.3f + fuckingsun->color.g * 0.59f + fuckingsun->color.b * 0.11f;
	if (sunLum < 0.015f)
		return false;
	Fvector L_dir;
	L_dir.set(fuckingsun->direction);
	if (L_dir.square_magnitude() < 1e-6f)
		return false;
	L_dir.normalize();

	const float vistaSize = clampr(ps_r4_native_far_shadows_dist, 200.f, 700.f);
	if (m_far_vista_cache.valid && _abs(m_far_vista_cascade.size - vistaSize) < 1.0f)
	{
		const u32 age = Device.dwFrame - m_far_vista_cache.last_frame;
		const float camMoveSq = Device.vCameraPosition.distance_to_sqr(m_far_vista_cache.cam_pos);
		const float sunDot = L_dir.dotproduct(m_far_vista_cache.sun_dir);
		// Cascade 3 renders static world geometry only (160m-480m), so refresh on movement (>25m),
		// meaningful sun-angle shift (>0.7 deg), or every 120 frames instead of hitching every 16 frames.
		if (age < 120u && camMoveSq < 625.0f && sunDot > 0.99992f)
		{
			m_far_vista_cascade.xform = m_far_vista_cache.xform;
			return false;
		}
	}

	m_far_vista_cascade.size = vistaSize;
	m_far_vista_cascade.bias = -0.00055f;

	// Shift vista box forward along camera horizontal view direction so ~75% of coverage sits ahead of the player
	Fvector horizDir = { Device.vCameraDirection.x, 0.0f, Device.vCameraDirection.z };
	if (horizDir.square_magnitude() > 1e-4f)
		horizDir.normalize();
	else
		horizDir.set(0.0f, 0.0f, 1.0f);

	Fvector center = Device.vCameraPosition;
	center.mad(horizDir, vistaSize * 0.24f);

	Fvector L_right = { 1.0f, 0.0f, 0.0f };
	if (_abs(L_right.dotproduct(L_dir)) > 0.99f)
		L_right.set(0.0f, 0.0f, 1.0f);
	Fvector L_up;
	L_up.crossproduct(L_dir, L_right).normalize();

	const float backDist = 900.0f;
	Fvector L_pos;
	L_pos.mad(center, L_dir, -backDist);

	Fmatrix mView, mProj, mVP;
	mView.build_camera_dir(L_pos, L_dir, L_up);
	D3DXMatrixOrthoOffCenterLH((D3DXMATRIX*)&mProj,
		-vistaSize * 0.5f, vistaSize * 0.5f,
		-vistaSize * 0.5f, vistaSize * 0.5f,
		1.0f, backDist * 2.0f);
	mVP.mul(mProj, mView);

	// 1-texel stabilization on the 1024x1024 vista shadow map
	const float halfSmap = 512.0f;
	Fvector shadowOrigin = { 0.0f, 0.0f, 0.0f };
	mVP.transform(shadowOrigin);
	shadowOrigin.x *= halfSmap;
	shadowOrigin.y *= halfSmap;
	const float offsetX = (floorf(shadowOrigin.x + 0.5f) - shadowOrigin.x) / halfSmap;
	const float offsetY = (floorf(shadowOrigin.y + 0.5f) - shadowOrigin.y) / halfSmap;
	Fmatrix texelSnap;
	texelSnap.translate(offsetX, offsetY, 0.0f);
	mVP.mulA_44(texelSnap);

	m_far_vista_cascade.cull_COP = L_pos;
	m_far_vista_cascade.cull_xform = mVP;
	m_far_vista_cascade.xform = mVP;
	m_far_vista_cascade.cull_frustum._clear();
	m_far_vista_cascade.cull_frustum.CreateFromMatrix(mVP, FRUSTUM_P_ALL);
	return true;
}

void CRender::draw_far_vista_cascade_smap()
{
	if (!TargetMain || !TargetMain->rt_smap_depth_vista || Lights.sun_cascades.empty() || !Lights.sun_cascades[0])
		return;

	PROF_EVENT("Render Cascade 3: Far Vista SMAP", PROF_CAT(Rendering));
	PIX_EVENT(SHADOWMAP_SUN_VISTA_CASCADE);

	auto smap = TargetMain->rt_smap_depth_vista;
	SRVSManager.UnbindPSResource(smap->pTexture->get_SRView());
	SRVSManager.Apply();

	Target->phase_smap_spot_clear(smap);

	const bool hasStatic = m_far_vista_cascade.GMCascade.RGraph.mapStaticPasses[0][0].size() != 0;
	if (hasStatic)
	{
		bool vistaMeshlets = false;
		if (ps_r4_meshlets && CMeshletManager::Instance().IsReady())
		{
			vistaMeshlets = CMeshletManager::Instance().DispatchCull(
				HW.pContext, m_far_vista_cascade.cull_xform, Fvector{ 0.f, 0.f, 0.f }, true, Fvector{ 0.f, -1.f, 0.f },
				nullptr, Fidentity, Fidentity, Fidentity, 0, 0, 0, false, false);
		}
		Target->u_setrt(Target->rt_smap_surf, NULL, NULL, smap->pZRT);
		D3D_VIEWPORT vp = { 0.0f, 0.0f, 1024.0f, 1024.0f, 0.0f, 1.0f };
		HW.pContext->RSSetViewports(1, &vp);
		RCache.set_Stencil(FALSE);

		RCache.set_xform_world(Fidentity);
		RCache.set_xform_view(Fidentity);
		RCache.set_xform_project(m_far_vista_cascade.cull_xform);

		// Render static world geometry only with null pixel shader (zero dynamic/grass cost)
		smap_null_arm(true);
		m_far_vista_cascade.GMCascade.r_dsgraph_render_static(0, true);
		smap_null_arm(false);
		if (vistaMeshlets)
			CMeshletManager::Instance().EndCullPass();
	}
	m_far_vista_cascade.GMCascade.RGraph.clear();

	light* fuckingsun = (light*)Lights.sun_cascades[0]._get();
	Fvector L_dir;
	L_dir.set(fuckingsun->direction).normalize_safe();
	m_far_vista_cache.valid = true;
	m_far_vista_cache.last_frame = Device.m_rt_view.dwFrame;
	m_far_vista_cache.xform = m_far_vista_cascade.xform;
	m_far_vista_cache.cam_pos = Device.m_rt_view.vCameraPosition;
	m_far_vista_cache.sun_dir = L_dir;

	RImplementation.rmNormal();
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
}

void CRender::shadowmap_sun_cascade(u32 cascade_ind)
{
	if (!prepare_sun_cascade(cascade_ind))
		return;
	phase = PHASE_SMAP;
	sun::cascade& cascade = m_sun_cascades[cascade_ind];
	cascade.GMCascade.traverse(pOutdoorSector, cascade.cull_frustum, cascade.cull_COP, cascade.cull_xform);
	cascade.GMCascade.r_dsgraph_capture(false, true);
	draw_sun_cascade_smap(cascade_ind);
}

void CRender::render_sun_cascade(u32 cascade_ind)
{
	PROF_EVENT("Render Cascade: Accumulate", PROF_CAT(Rendering));
	PIX_EVENT(RENDER_SUN_CASCADE);

	Lights.sun_adapted = Lights.sun_cascades[cascade_ind];
	light* fuckingsun = (light*)Lights.sun_adapted._get();
	sun::cascade& cascade = m_sun_cascades[cascade_ind];

	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Fidentity);
	RCache.set_xform_project(fuckingsun->X.D.combine);

	{
		PIX_EVENT(SE_SUN_ACCUMULATE);
		Target->phase_accumulator();

		PIX_EVENT(SE_SUN_NEAR);

		if (cascade_ind == 0)
			Target->accum_direct_cascade(SE_SUN_NEAR, cascade.xform, cascade.xform, cascade.bias);
		else if (cascade_ind < m_sun_cascades.size() - 1)
			Target->accum_direct_cascade(SE_SUN_MIDDLE, cascade.xform, m_sun_cascades[cascade_ind - 1].xform, cascade.bias);
		else
			Target->accum_direct_cascade(SE_SUN_FAR, cascade.xform, m_sun_cascades[cascade_ind - 1].xform, cascade.bias);
	}

	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
}
#else
void CRender::render_sun_cascades()
{
	bool b_need_to_render_sunshafts = Target->need_to_render_sunshafts();
	bool last_cascade_chain_mode = m_sun_cascades.back().reset_chain;
	if (b_need_to_render_sunshafts)
		m_sun_cascades[m_sun_cascades.size() - 1].reset_chain = true;

	for (u32 i = 0; i < m_sun_cascades.size(); ++i)
	{
#if RENDER == R_R4
		// pip per-cascade gpu cost, read by the fps audit overlay
		extern void svp_stats_sun_cascade_begin(u32 idx);
		extern void svp_stats_sun_cascade_end(u32 idx);
		svp_stats_sun_cascade_begin(i);
		render_sun_cascade(i);
		svp_stats_sun_cascade_end(i);
#else
		render_sun_cascade(i);
#endif
	}

	if (b_need_to_render_sunshafts)
		m_sun_cascades[m_sun_cascades.size() - 1].reset_chain = last_cascade_chain_mode;
}

void CRender::render_sun_cascade(u32 cascade_ind)
{
	PROF_EVENT("Render Cascade", PROF_CAT(Rendering));
	if (ps_r__svp_stats) ++svp_stats_shadow;
	light* fuckingsun = (light*)Lights.sun_adapted._get();
	sun::cascade& cascade = m_sun_cascades[cascade_ind];

	CFrustum& cull_frustum = cascade.cull_frustum;
	xr_vector<Fplane> cull_planes;
	Fvector3& cull_COP = cascade.cull_COP;
	Fmatrix& cull_xform = cascade.cull_xform;

	{
		PROF_EVENT("Render Cascade: Prepass", PROF_CAT(Rendering));

		// calculate view-frustum bounds in world space
		Fmatrix ex_project, ex_full, ex_full_inverse;
		{
			ex_project = Device.mProject;
			ex_full.mul(ex_project, Device.mView);
			D3DXMatrixInverse((D3DXMATRIX*)&ex_full_inverse, 0, (D3DXMATRIX*)&ex_full);
		}

		// Compute volume(s) - something like a frustum for infinite directional light
		// Also compute virtual light position and sector it is inside
		{
			FPU::m64r();
			// Lets begin from base frustum
			Fmatrix fullxform_inv = ex_full_inverse;
			//******************************* Need to be placed after cuboid built **************************

			// COP - 100 km away
			cull_COP.mad(Device.vCameraPosition, fuckingsun->direction, -tweak_COP_initial_offs);			

			// Create approximate ortho-xform
			// view: auto find 'up' and 'right' vectors
			Fmatrix mdir_View, mdir_Project;
			Fvector L_dir, L_up, L_right, L_pos;
			L_pos.set(fuckingsun->position);
			L_dir.set(fuckingsun->direction).normalize();
			L_right.set(1, 0, 0);
			if (_abs(L_right.dotproduct(L_dir)) > .99f) L_right.set(0, 0, 1);
			L_up.crossproduct(L_dir, L_right).normalize();
			L_right.crossproduct(L_up, L_dir).normalize();
			mdir_View.build_camera_dir(L_pos, L_dir, L_up);


			//////////////////////////////////////////////////////////////////////////
	#ifdef	_DEBUG
			typedef FixedConvexVolume<true> t_cuboid;
	#else
			typedef FixedConvexVolume<false> t_cuboid;
	#endif

			static t_cuboid light_cuboid;
			light_cuboid.view_frustum_rays.clear();
			{
				// Initialize the first cascade rays, then each cascade will initialize rays for next one.
				if (cascade_ind == 0 || cascade.reset_chain)
				{
					Fvector3 near_p, edge_vec;
					for (int p = 0; p < 4; p++)
					{
						// 					Fvector asd = Device.vCameraDirection;
						// 					asd.mul(-2);
						// 					asd.add(Device.vCameraPosition);
						// 					near_p		= Device.vCameraPosition;//wform		(fullxform_inv,asd); //
						near_p = wform(fullxform_inv, corners[facetable[4][p]]);

						edge_vec = wform(fullxform_inv, corners[facetable[5][p]]);
						edge_vec.sub(near_p);
						edge_vec.normalize();

						light_cuboid.view_frustum_rays.push_back(sun::ray(near_p, edge_vec));
					}
				}
				else
					light_cuboid.view_frustum_rays = cascade.rays;

				light_cuboid.view_ray.P = Device.vCameraPosition;
				light_cuboid.view_ray.D = Device.vCameraDirection;
				light_cuboid.light_ray.P = L_pos;
				light_cuboid.light_ray.D = L_dir;
			}

			// THIS NEED TO BE A CONSTATNT
			Fplane light_top_plane;
			light_top_plane.build_unit_normal(L_pos, L_dir);
			float dist = light_top_plane.classify(Device.vCameraPosition);

			float map_size = cascade.size;
			D3DXMatrixOrthoOffCenterLH((D3DXMATRIX*)&mdir_Project, -map_size * 0.5f, map_size * 0.5f, -map_size * 0.5f,
																map_size * 0.5f, 0.1, dist + map_size);

			// build viewport xform
			float view_dim = float(o.smapsize);
			Fmatrix m_viewport = {
				view_dim / 2.f, 0.0f, 0.0f, 0.0f,
				0.0f, -view_dim / 2.f, 0.0f, 0.0f,
				0.0f, 0.0f, 1.0f, 0.0f,
				view_dim / 2.f, view_dim / 2.f, 0.0f, 1.0f
			};
			Fmatrix m_viewport_inv;
			D3DXMatrixInverse((D3DXMATRIX*)&m_viewport_inv, 0, (D3DXMATRIX*)&m_viewport);

			// snap view-position to pixel
			cull_xform.mul(mdir_Project, mdir_View);
			Fmatrix cull_xform_inv;
			cull_xform_inv.invert(cull_xform);


			//		light_cuboid.light_cuboid_points.reserve		(9);
			for (int p = 0; p < 8; p++)
				light_cuboid.light_cuboid_points[p] = wform(cull_xform_inv, corners[p]);

			// only side planes
			for (int plane = 0; plane < 4; plane++)
			{
				for (int pt = 0; pt < 4; pt++)
					light_cuboid.light_cuboid_polys[plane].points[pt] = facetable[plane][pt];
			}


			Fvector lightXZshift;
			light_cuboid.compute_caster_model_fixed(cull_planes, lightXZshift, cascade.size, cascade.reset_chain);
			Fvector proj_view = Device.vCameraDirection;
			proj_view.y = 0;
			proj_view.normalize();
			//			lightXZshift.mad(proj_view, 20);

			// Initialize rays for the next cascade
			if (cascade_ind < m_sun_cascades.size() - 1)
				m_sun_cascades[cascade_ind + 1].rays = light_cuboid.view_frustum_rays;

#ifdef _DEBUG
			static bool draw_debug = false;
			if (draw_debug && cascade_ind == 0)
				for (u32 it = 0; it < cull_planes.size(); it++)
					Target->dbg_addplane(cull_planes[it], it * 0xFFF);
#endif

			Fvector cam_shifted = L_pos;
			cam_shifted.add(lightXZshift);

			// rebuild the view transform with the shift.
			mdir_View.identity();
			mdir_View.build_camera_dir(cam_shifted, L_dir, L_up);
			cull_xform.identity();
			cull_xform.mul(mdir_Project, mdir_View);
			cull_xform_inv.invert(cull_xform);


			// Create frustum for query
			cull_frustum._clear();
			for (u32 p = 0; p < cull_planes.size(); p++)
				cull_frustum._add(cull_planes[p]);

			{
				Fvector cam_proj = Device.vCameraPosition;
				const float align_aim_step_coef = 4.f;
				cam_proj.set(floorf(cam_proj.x / align_aim_step_coef) + align_aim_step_coef / 2,
										floorf(cam_proj.y / align_aim_step_coef) + align_aim_step_coef / 2,
										floorf(cam_proj.z / align_aim_step_coef) + align_aim_step_coef / 2);
				cam_proj.mul(align_aim_step_coef);
				Fvector cam_pixel = wform(cull_xform, cam_proj);
				cam_pixel = wform(m_viewport, cam_pixel);
				Fvector shift_proj = lightXZshift;
				cull_xform.transform_dir(shift_proj);
				m_viewport.transform_dir(shift_proj);

				const float align_granularity = 4.f;
				shift_proj.x = shift_proj.x > 0 ? align_granularity : -align_granularity;
				shift_proj.y = shift_proj.y > 0 ? align_granularity : -align_granularity;
				shift_proj.z = 0;

				cam_pixel.x = cam_pixel.x / align_granularity - floorf(cam_pixel.x / align_granularity);
				cam_pixel.y = cam_pixel.y / align_granularity - floorf(cam_pixel.y / align_granularity);
				cam_pixel.x *= align_granularity;
				cam_pixel.y *= align_granularity;
				cam_pixel.z = 0;

				cam_pixel.sub(shift_proj);

				m_viewport_inv.transform_dir(cam_pixel);
				cull_xform_inv.transform_dir(cam_pixel);
				Fvector diff = cam_pixel;
				static float sign_test = -1.f;
				diff.mul(sign_test);
				Fmatrix adjust;
				adjust.translate(diff);
				cull_xform.mulB_44(adjust);
			}

			cascade.xform = cull_xform;

			s32 limit = o.smapsize - 1;
			fuckingsun->X.D.minX = 0;
			fuckingsun->X.D.maxX = limit;
			fuckingsun->X.D.minY = 0;
			fuckingsun->X.D.maxY = limit;

			// full-xform
			FPU::m24r();
		}
	}

	// Begin SMAP-render
    {
        PROF_EVENT("Render Cascade: SMAP traverse", PROF_CAT(Rendering));
        phase = PHASE_SMAP;
        // pip cpu cost of this cascade's traverse plus capture, read by the fps audit overlay
        const bool timed = ps_r__svp_stats != 0 && cascade_ind < 3;
        CTimer capture_timer;
        if (timed) capture_timer.Start();
        cascade.GMCascade.traverse(pOutdoorSector, cascade.cull_frustum, cascade.cull_COP, cascade.cull_xform);
        cascade.GMCascade.r_dsgraph_capture(false, true);
        if (timed) svp_stats_capture_cascade_ms[cascade_ind] = capture_timer.GetElapsed_ms_f();
        // cascade graphs never draw lods so this list only ever grows
        if (ps_r__svp_stats >= 2 && (Device.dwFrame & 255) == 0)
            Msg("[SUN-LOD] c%u lod %u", cascade_ind, (u32)cascade.GMCascade.RGraph.mapLOD.size());
    }

    // Finalize & Cleanup
    {
        PROF_EVENT("Render Cascade: SMAP Finalize", PROF_CAT(Rendering));

        fuckingsun->X.D.combine = cull_xform;

        // Render shadow-map
        //. !!! We should clip based on shrinked frustum (again)
        {
            bool bDeffered_Shadows = cascade.GMCascade.RGraph.mapStaticPasses[0][0].size() || cascade.GMCascade.RGraph.mapDynamicPasses[0][0].size();
            bool bForward_Shadows = cascade.GMCascade.RGraph.mapStaticPasses[1][0].size() || cascade.GMCascade.RGraph.mapDynamicPasses[1][0].size() || cascade.GMCascade.RGraph.mapStaticSorted.Sorted.size() || cascade.GMCascade.RGraph.mapDynamicSorted.Sorted.size();
            if (bDeffered_Shadows || bForward_Shadows)
            {
#if defined(USE_DX10) || defined(USE_DX11)
                PIX_EVENT(SE_SUN_SMAP);
#endif
                sun_sub_begin(SUN_SUB_SMAP);
#if RENDER == R_R4
                bool smapMeshlets = false;
                if (ps_r4_meshlets && CMeshletManager::Instance().IsReady() &&
                    cascade.GMCascade.RGraph.mapStaticPasses[0][0].size() > 0)
                {
                    smapMeshlets = CMeshletManager::Instance().DispatchCull(
                        HW.pContext, fuckingsun->X.D.combine, Fvector{ 0.f, 0.f, 0.f }, true, fuckingsun->direction,
                        nullptr, Fidentity, Fidentity, Fidentity, 0, 0, 0, false, false);
                }
#endif
                Target->phase_smap_direct(fuckingsun, SE_SUN_FAR);
                RCache.set_xform_world(Fidentity);
                RCache.set_xform_view(Fidentity);
                RCache.set_xform_project(fuckingsun->X.D.combine);
                smap_null_arm(ps_r__smap_null_ps != 0);
                cascade.GMCascade.r_dsgraph_render_graph(0);
                smap_null_arm(false);
#if RENDER == R_R4
                if (smapMeshlets)
                    CMeshletManager::Instance().EndCullPass();
#endif
                sun_sub_end(SUN_SUB_SMAP);

                if (psDeviceFlags2.test(rsGrassShadow) && cascade_ind <= ps_ssfx_grass_shadows.x)
                {
#if defined(USE_DX10) || defined(USE_DX11)
                    PIX_EVENT(SE_SUN_SMAP_GRASS);
#endif
                    sun_sub_begin(SUN_SUB_GRASS);
                    Details->fade_distance = dm_fade * dm_fade * ps_ssfx_grass_shadows.y;
#ifdef USE_DX11
                    Details->hw_Run_Begin(&cascade.cull_frustum, cascade_ind);
#endif
                    Details->Render();
#ifdef USE_DX11
                    Details->hw_Run_End();
#endif
                    sun_sub_end(SUN_SUB_GRASS);
                }

                fuckingsun->X.D.transluent = FALSE;
                if (bForward_Shadows)
                {
                    fuckingsun->X.D.transluent = TRUE;
                    Target->phase_smap_direct_tsh(fuckingsun, SE_SUN_FAR);
                    cascade.GMCascade.r_dsgraph_render_graph(1);			// normal level, secondary priority
                    cascade.GMCascade.r_dsgraph_render_sorted();			// strict-sorted geoms
                }
            }
        }

        // End SMAP-render
    }	

	// Accumulate
	PROF_EVENT("Render Cascade: Accumulate", PROF_CAT(Rendering));
	Target->phase_accumulator();

#if defined(USE_DX10) || defined(USE_DX11)
	bool need_minmax_sm = Target->use_minmax_sm_this_frame();
	if (ps_r__sun_minmax_lean)
	{
		const u32 last = m_sun_cascades.size() - 1;
		// both terms read the same source of truth the two minmax consumers read
		need_minmax_sm = (cascade_ind == 0)
			? Target->use_minmax_sm_this_frame()
			: (cascade_ind == last && RImplementation.o.advancedpp
				&& (ps_sunshafts_mode == R2SS_VOLUMETRIC || ps_sunshafts_mode == R2SS_COMBINE_SUNSHAFTS)
				&& Target->use_minmax_sm_this_frame());
	}
	if (need_minmax_sm)
	{
		sun_sub_begin(SUN_SUB_MINMAX);
#if defined(USE_DX10) || defined(USE_DX11)
		PIX_EVENT(SE_SUN_NEAR_MINMAX_GENERATE);
#endif
		Target->create_minmax_SM();
		sun_sub_end(SUN_SUB_MINMAX);
	}
#endif

#if defined(USE_DX10) || defined(USE_DX11)
	PIX_EVENT(SE_SUN_NEAR);
#endif

	sun_sub_begin(SUN_SUB_ACCUM);
	if (cascade_ind == 0)
		Target->accum_direct_cascade(SE_SUN_NEAR, cascade.xform, cascade.xform,
		                             cascade.bias);
	else if (cascade_ind < m_sun_cascades.size() - 1)
		Target->accum_direct_cascade(SE_SUN_MIDDLE, cascade.xform,
		                             m_sun_cascades[cascade_ind - 1].xform, cascade.bias);
	else
		Target->accum_direct_cascade(SE_SUN_FAR, cascade.xform,
		                             m_sun_cascades[cascade_ind - 1].xform, cascade.bias);
	sun_sub_end(SUN_SUB_ACCUM);

	// pip shared-shadow, the cascade smap was just built on the main atlas, re-accumulate it into the
	// SVP (the hook re-points the atlas at the main maps so this reads them, no second smap render),
	// the minmax SM above is generation and is skipped, the SVP reads the shared minmax
	sun_sub_begin(SUN_SUB_SVP);
	if (Device.m_SecondViewport.dual_accum)
	{
		auto svp_accum = [&]
		{
			Target->phase_accumulator();
			if (cascade_ind == 0)
				Target->accum_direct_cascade(SE_SUN_NEAR, cascade.xform, cascade.xform,
				                             cascade.bias);
			else if (cascade_ind < m_sun_cascades.size() - 1)
				Target->accum_direct_cascade(SE_SUN_MIDDLE, cascade.xform,
				                             m_sun_cascades[cascade_ind - 1].xform, cascade.bias);
			else
				Target->accum_direct_cascade(SE_SUN_FAR, cascade.xform,
				                             m_sun_cascades[cascade_ind - 1].xform, cascade.bias);
		};
		Device.m_SecondViewport.dual_accum(svp_accum);
	}
	sun_sub_end(SUN_SUB_SVP);

	// Restore XForms
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
}
#endif
