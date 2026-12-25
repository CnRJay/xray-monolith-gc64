// DetailManager.cpp: implementation of the CDetailManager class.
//
//////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#pragma hdrstop

#include "../../xrCore/xrSIMD.h"
#include "DetailManager.h"
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include "cl_intersect.h"

#include "../../xrCore/profiler.h"

#ifdef _EDITOR
#	include "ESceneClassList.h"
#	include "Scene.h"
#	include "SceneObject.h"
#	include "igame_persistent.h"
#	include "environment.h"
#else
#	include "../../xrEngine/igame_persistent.h"
#	include "../../xrEngine/environment.h"
#   include <xmmintrin.h>
#endif


const float dbgOffset = 0.f;
const int dbgItems = 128;


ICF float dm_grass_instance_hash(float x, float z)
{
	s32 ix = iFloor(x * 137.f);
	s32 iz = iFloor(z * 137.f);
	u32 h = u32(ix) * 73856093u ^ u32(iz) * 19349663u;
	h ^= h >> 13;
	h *= 0x85ebca6bu;
	h ^= h >> 16;
	return float(h & 0xFFFFFFu) * (1.f / float(0x1000000));
}

//--------------------------------------------------- Decompression
static int magic4x4[4][4] =
{
	{0, 14, 3, 13},
	{11, 5, 8, 6},
	{12, 2, 15, 1},
	{7, 9, 4, 10}
};

void bwdithermap(int levels, int magic[16][16])
{
	/* Get size of each step */
	float N = 255.0f / (levels - 1);

	/*
	* Expand 4x4 dither pattern to 16x16.  4x4 leaves obvious patterning,
	* and doesn't give us full intensity range (only 17 sublevels).
	*
	* magicfact is (N - 1)/16 so that we get numbers in the matrix from 0 to
	* N - 1: mod N gives numbers in 0 to N - 1, don't ever want all
	* pixels incremented to the next level (this is reserved for the
	* pixel value with mod N == 0 at the next level).
	*/

	float magicfact = (N - 1) / 16;
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++)
			for (int k = 0; k < 4; k++)
				for (int l = 0; l < 4; l++)
					magic[4 * k + i][4 * l + j] =
						(int)(0.5 + magic4x4[i][j] * magicfact +
							(magic4x4[k][l] / 16.) * magicfact);
}

//--------------------------------------------------- Decompression

void CDetailManager::SSwingValue::lerp(const SSwingValue& A, const SSwingValue& B, float f)
{
	float fi = 1.f - f;
	amp1 = fi * A.amp1 + f * B.amp1;
	amp2 = fi * A.amp2 + f * B.amp2;
	rot1 = fi * A.rot1 + f * B.rot1;
	rot2 = fi * A.rot2 + f * B.rot2;
	speed = fi * A.speed + f * B.speed;
}

//---------------------------------------------------

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

CDetailManager::CDetailManager()
{
	dtFS = 0;
	dtSlots = 0;
	soft_Geom = 0;
	hw_Geom = 0;
	hw_BatchSize = 0;
	hw_VB = 0;
	hw_IB = 0;
#if defined(USE_DX11) || defined(USE_DX12)
#ifdef USE_DX11
	hw_instanceVB = 0;
	hw_instanceSRV = 0;
#endif
#ifdef USE_DX12
	hw_instanceBuf_dx12 = nullptr;
#endif
	hw_frame_filled = u32(-1);
	hw_instance_cap = 0;
	hw_instancing = false;
	hw_overflow_logged = false;
	hw_run_frustum = nullptr;
	hw_run_site = hw_run_site_none;
	hw_run_cascade = 0;
	hw_run_tested = hw_run_kept = hw_run_runs = hw_run_max = 0;
	hw_run_dropped = hw_run_draws = 0;
#endif
	m_time_rot_1 = 0;
	m_time_rot_2 = 0;
	m_time_pos = 0;
	m_global_time_old = 0;

    m_frame_calc = 0;
    m_frame_rendered.store(0, std::memory_order_relaxed);
    m_mt_calc_registration_tid = 0;
    m_mt_calc_registered = false;

#ifdef DETAIL_RADIUS
	// KD: variable detail radius
	dm_size = dm_current_size;
	dm_cache_line = dm_current_cache_line;
	dm_cache1_line = dm_current_cache1_line;
	dm_cache_size = dm_current_cache_size;
	dm_fade = dm_current_fade;
	ps_r__Detail_density = ps_current_detail_density;
	ps_r__Detail_height = ps_current_detail_height;
	cache_level1 = (CacheSlot1**)Memory.mem_alloc(dm_cache1_line * sizeof(CacheSlot1*)
#ifdef USE_MEMORY_MONITOR
        , "CDetailManager::cache_level1"
#endif
	);
	for (u32 i = 0; i < dm_cache1_line; ++i)
	{
		cache_level1[i] = (CacheSlot1*)Memory.mem_alloc(dm_cache1_line * sizeof(CacheSlot1)
#ifdef USE_MEMORY_MONITOR
            , "CDetailManager::cache_level1 " + i
#endif
		);
		for (u32 j = 0; j < dm_cache1_line; ++j)
			new(&(cache_level1[i][j])) CacheSlot1();
	}

	cache = (Slot***)Memory.mem_alloc(dm_cache_line * sizeof(Slot**)
#ifdef USE_MEMORY_MONITOR
        , "CDetailManager::cache"
#endif
	);
	for (u32 i = 0; i < dm_cache_line; ++i)
		cache[i] = (Slot**)Memory.mem_alloc(dm_cache_line * sizeof(Slot*)
#ifdef USE_MEMORY_MONITOR
        , "CDetailManager::cache " + i
#endif
		);

	cache_pool = (Slot *)Memory.mem_alloc(dm_cache_size * sizeof(Slot)
#ifdef USE_MEMORY_MONITOR
        , "CDetailManager::cache_pool"
#endif
	);
	for (u32 i = 0; i < dm_cache_size; ++i)
		new(&(cache_pool[i])) Slot();
	/*
	CacheSlot1 						cache_level1[dm_cache1_line][dm_cache1_line];
	Slot*							cache		[dm_cache_line][dm_cache_line];	// grid-cache itself
	Slot							cache_pool	[dm_cache_size];				// just memory for slots */
#endif
}

CDetailManager::~CDetailManager()
{
	if (dtFS)
	{
		FS.r_close(dtFS);
		dtFS = 0;
	}
#ifdef DETAIL_RADIUS
	for (u32 i = 0; i < dm_cache_size; ++i)
		cache_pool[i].~Slot();
	Memory.mem_free(cache_pool);

	for (u32 i = 0; i < dm_cache_line; ++i)
		Memory.mem_free(cache[i]);
	Memory.mem_free(cache);

	for (u32 i = 0; i < dm_cache1_line; ++i)
	{
		for (u32 j = 0; j < dm_cache1_line; ++j)
			cache_level1[i][j].~CacheSlot1();
		Memory.mem_free(cache_level1[i]);
	}
	Memory.mem_free(cache_level1);
#endif
}

/*
*/
#ifndef _EDITOR

/*
void dump	(CDetailManager::vis_list& lst)
{
	for (int i=0; i<lst.size(); i++)
	{
		Msg("%8x / %8x / %8x",	lst[i]._M_start, lst[i]._M_finish, lst[i]._M_end_of_storage._M_data);
	}
}
*/
void CDetailManager::Load()
{
	// Open file stream
	if (!FS.exist("$level$", "level.details"))
	{
		dtFS = NULL;
		return;
	}

	string_path fn;
	FS.update_path(fn, "$level$", "level.details");
	dtFS = FS.r_open(fn);

	// Header
	dtFS->r_chunk_safe(0, &dtH, sizeof(dtH));
	R_ASSERT(dtH.version == DETAIL_VERSION_3 || dtH.version == DETAIL_VERSION_4);
	u32 m_count = dtH.object_count;
	R_ASSERT(m_count <= (u32)dm_max_objects);

	// Models
	IReader* m_fs = dtFS->open_chunk(1);
	for (u32 m_id = 0; m_id < m_count; m_id++)
	{
		CDetail* dt = xr_new<CDetail>();
		IReader* S = m_fs->open_chunk(m_id);
		dt->Load(S);
		objects.push_back(dt);
		S->close();
	}
	m_fs->close();

	// Slots: copy into a heap-owned wide (v4) array, expanding v3 slots on the fly.
	u32 slot_count = dtH.size_x * dtH.size_z;
	dtSlots = xr_alloc<DetailSlot>(slot_count);
	IReader* m_slots = dtFS->open_chunk(2);
	if (dtH.version == DETAIL_VERSION_4)
	{
		R_ASSERT(m_slots->length() >= slot_count * sizeof(DetailSlot));
		memcpy(dtSlots, m_slots->pointer(), slot_count * sizeof(DetailSlot));
	}
	else // DETAIL_VERSION_3: 16-byte slots -> expand into 20-byte working slots
	{
		R_ASSERT(m_slots->length() >= slot_count * sizeof(DetailSlot_v3));
		const DetailSlot_v3* src = (const DetailSlot_v3*)m_slots->pointer();
		for (u32 i = 0; i < slot_count; ++i) expand_v3(dtSlots[i], src[i]);
	}
	m_slots->close();

	// Release details
	FS.r_close(dtFS);

	// Initialize 'vis' and 'cache'
	for (u32 i = 0; i < 3; ++i) m_visibles[i].resize(objects.size());
	cache_Initialize();

	// Make dither matrix
	bwdithermap(2, dither);

	// Hardware specific optimizations
	if (UseVS()) hw_Load();
	else soft_Load();

	// swing desc
	// normal
	swing_desc[0].amp1 = pSettings->r_float("details", "swing_normal_amp1");
	swing_desc[0].amp2 = pSettings->r_float("details", "swing_normal_amp2");
	swing_desc[0].rot1 = pSettings->r_float("details", "swing_normal_rot1");
	swing_desc[0].rot2 = pSettings->r_float("details", "swing_normal_rot2");
	swing_desc[0].speed = pSettings->r_float("details", "swing_normal_speed");
	// fast
	swing_desc[1].amp1 = pSettings->r_float("details", "swing_fast_amp1");
	swing_desc[1].amp2 = pSettings->r_float("details", "swing_fast_amp2");
	swing_desc[1].rot1 = pSettings->r_float("details", "swing_fast_rot1");
	swing_desc[1].rot2 = pSettings->r_float("details", "swing_fast_rot2");
	swing_desc[1].speed = pSettings->r_float("details", "swing_fast_speed");

	if (ps_r2_ls_flags.test(R2FLAG_EXP_MT_CALC))
	{
		// MT-details (@front)
		Device.seqParallelRender.push_back(xr_make_delegate(this, &CDetailManager::MT_CALC));
		m_mt_calc_registration_tid = GetCurrentThreadId(); // the thread that queues the worker call
		m_mt_calc_registered = true;
	}
	else
	{
		m_mt_calc_registered = false;
	}
}
#endif
void CDetailManager::Unload()
{
	auto I = std::find(Device.seqParallelRender.begin(), Device.seqParallelRender.end(), xr_make_delegate(this, &CDetailManager::MT_CALC));

	if (I != Device.seqParallelRender.end())
		Device.seqParallelRender.erase(I);
	m_mt_calc_registered = false;

	if (UseVS()) hw_Unload();
	else soft_Unload();

	for (DetailIt it = objects.begin(); it != objects.end(); it++)
	{
		(*it)->Unload();
		xr_delete(*it);
	}
	objects.clear();
	m_visibles[0].clear();
	m_visibles[1].clear();
	m_visibles[2].clear();
	FS.r_close(dtFS);
	dtFS = 0;
	xr_free(dtSlots); // heap-owned wide slot array (was a VFS alias pre-v4)
}

#ifndef _EDITOR
// Rebuild details with current values
void details_reload(CDetailManager*& D)
{
	if (!D) return;
	D->Unload();
	xr_delete(D);
	D = xr_new<CDetailManager>();
	D->Load();
	if (D->dtSlots)
		Msg("* details_reload: %u mesh(es), v%u", u32(D->objects.size()), u32(D->dtH.version));
	else
		Log("! details_reload: no level.details");
}
#endif

extern ECORE_API float r_ssaDISCARD;
extern float ps_r__ssaDISCARD_exp;
extern float ps_r__ssaDISCARD_fade_k;
extern int ps_r__mt_details;

#if defined(USE_DX11) || defined(USE_DX12)
void CDetailManager::gpu_SyncResidentMode()
{
	const bool wantResident = (hw_instancing && ps_r4_gpu_grass_cull && ps_r4_gpu_grass_resident && !objects.empty());
	if (wantResident == m_gpu_resident_enabled)
		return;

	if (wantResident)
	{
		m_gpu_resident_enabled = true;
		for (u32 i = 0; i < dm_cache_size; ++i)
		{
			Slot& S = cache_pool[i];
			if (!S.empty && S.type == stReady && S.gpu_blocks.empty())
				gpu_SlotUploadDecompressed(S);
		}
	}
	else
	{
		m_gpu_resident_enabled = false;
		for (u32 i = 0; i < dm_cache_size; ++i)
		{
			Slot& S = cache_pool[i];
			S.gpu_blocks.clear_not_free();
			S.gpu_block_cnt.clear_not_free();
			ZeroMemory(S.gpu_part_counts, sizeof(S.gpu_part_counts));
			ZeroMemory(S.gpu_part_min_scale, sizeof(S.gpu_part_min_scale));
			ZeroMemory(S.gpu_part_max_scale, sizeof(S.gpu_part_max_scale));
			S.gpu_spawn_alpha = 0.f;
			S.frame = 0; // force immediate CPU r_items refresh when returning to non-resident mode
		}
		gpu_PoolReset();
	}
}

void CDetailManager::gpu_PoolReset()
{
	xrCriticalSectionGuard guard(&m_gpu_pool_lock);
	m_gpu_pool_block_next = 0;
	m_gpu_pool_overflow_logged = false;
	m_gpu_pool_reset_pending = true;
	m_gpu_free_blocks.clear();
	m_gpu_retired_blocks.clear();
	m_gpu_pending_uploads.clear();
	m_res_active_blocks.clear();
	m_res_bucket_max_counts.clear();
	m_res_snapshot_valid = false;
}

void CDetailManager::gpu_SlotFreeBlocks(Slot& S)
{
	ZeroMemory(S.gpu_part_counts, sizeof(S.gpu_part_counts));
	ZeroMemory(S.gpu_part_min_scale, sizeof(S.gpu_part_min_scale));
	ZeroMemory(S.gpu_part_max_scale, sizeof(S.gpu_part_max_scale));
	S.gpu_spawn_alpha = 0.f;
	S.gpu_block_cnt.clear_not_free();
	if (S.gpu_blocks.empty())
		return;

	const u32 retireFrame = RDEVICE.dwFrame + 2u;
	xrCriticalSectionGuard guard(&m_gpu_pool_lock);
	for (u32 blkId : S.gpu_blocks)
		m_gpu_retired_blocks.push_back({ blkId, retireFrame });
	S.gpu_blocks.clear_not_free();
}

void CDetailManager::gpu_PoolRetireUpTo(u32 completedFrame)
{
	xrCriticalSectionGuard guard(&m_gpu_pool_lock);
	if (m_gpu_retired_blocks.empty())
		return;

	size_t writeIdx = 0;
	for (size_t i = 0; i < m_gpu_retired_blocks.size(); ++i)
	{
		if (m_gpu_retired_blocks[i].retireFrame <= completedFrame)
			m_gpu_free_blocks.push_back(m_gpu_retired_blocks[i].poolBlockId);
		else
			m_gpu_retired_blocks[writeIdx++] = m_gpu_retired_blocks[i];
	}
	m_gpu_retired_blocks.resize(writeIdx);
}

void CDetailManager::gpu_SlotUploadDecompressed(Slot& S)
{
	ZeroMemory(S.gpu_part_counts, sizeof(S.gpu_part_counts));
	ZeroMemory(S.gpu_part_min_scale, sizeof(S.gpu_part_min_scale));
	ZeroMemory(S.gpu_part_max_scale, sizeof(S.gpu_part_max_scale));
	S.gpu_blocks.clear_not_free();
	S.gpu_block_cnt.clear_not_free();
	S.gpu_spawn_alpha = (RDEVICE.dwPrecacheFrame > 0) ? 1.f : 0.f;

	u32 totalItems = 0;
	for (u32 sp_id = 0; sp_id < dm_obj_in_slot; ++sp_id)
	{
		const SlotPart& sp = S.G[sp_id];
		if (sp.id == DetailSlot::ID_Empty || sp.id >= objects.size())
			continue;
		totalItems += u32(sp.items.size());
	}
	if (totalItems == 0)
		return;

	const u32 numBlocks = (totalItems + kResidentBlockSize - 1u) / kResidentBlockSize;
	xr_vector<SResidentBlockUpload> staged;
	staged.resize(numBlocks);

	u32 blkIdx = 0;
	u32 inBlk = 0;
	for (u32 sp_id = 0; sp_id < dm_obj_in_slot; ++sp_id)
	{
		const SlotPart& sp = S.G[sp_id];
		if (sp.id == DetailSlot::ID_Empty || sp.id >= objects.size())
			continue;

		const u32 objBits = sp.id & 0x3FFFu;
		const u32 itemCnt = u32(sp.items.size());
		float minS = flt_max;
		float maxS = 0.f;
		for (u32 itemIdx = 0; itemIdx < itemCnt; ++itemIdx)
		{
			const SlotItem& item = *sp.items[itemIdx];
			const u32 baseVis = item.vis_ID < 3u ? item.vis_ID : 0u;
			if (S.gpu_part_counts[sp_id][baseVis] < u16(-1))
				++S.gpu_part_counts[sp_id][baseVis];
			if (item.scale < minS) minS = item.scale;
			if (item.scale > maxS) maxS = item.scale;

			if (inBlk == kResidentBlockSize)
			{
				staged[blkIdx].count = kResidentBlockSize;
				++blkIdx;
				inBlk = 0;
			}

			SResidentBlockUpload& dst = staged[blkIdx];
			dst.instances[inBlk] = item.hw_packed;
			dst.instances[inBlk].scale = item.scale; // store exact decompressed base height; GPU applies distance alpha_i
			dst.instances[inBlk].alpha = 65535u;
			dst.meta[inBlk] = objBits | (baseVis << 14u) | ((itemIdx & 0xFFFFu) << 16u);
			++inBlk;
		}
		if (itemCnt > 0)
		{
			S.gpu_part_min_scale[sp_id] = (minS <= maxS) ? minS : 0.f;
			S.gpu_part_max_scale[sp_id] = maxS;
		}
	}
	if (inBlk > 0)
	{
		staged[blkIdx].count = inBlk;
		++blkIdx;
	}
	staged.resize(blkIdx);
	if (staged.empty())
		return;

	S.gpu_blocks.reserve(staged.size());
	S.gpu_block_cnt.reserve(staged.size());

	xrCriticalSectionGuard guard(&m_gpu_pool_lock);
	for (SResidentBlockUpload& blk : staged)
	{
		u32 poolId = u32(-1);
		if (!m_gpu_free_blocks.empty())
		{
			poolId = m_gpu_free_blocks.back();
			m_gpu_free_blocks.pop_back();
		}
		else if (m_gpu_pool_block_next < kMaxResidentBlocks)
		{
			poolId = m_gpu_pool_block_next++;
		}
		else
		{
			if (!m_gpu_pool_overflow_logged)
			{
				m_gpu_pool_overflow_logged = true;
				Msg("! [DETAILS] Resident GPU grass pool cap (%u blocks / %u instances) reached",
					u32(kMaxResidentBlocks), u32(kMaxResidentBlocks * kResidentBlockSize));
			}
			break;
		}
		blk.poolBlockId = poolId;
		S.gpu_blocks.push_back(poolId);
		S.gpu_block_cnt.push_back(u16(blk.count));
		m_gpu_pending_uploads.push_back(blk);
	}
}
#endif

void CDetailManager::UpdateVisibleM()
{
#ifndef _EDITOR
	// Ensure HOM rasterization is finished before worker threads read HOM.visible().
	RImplementation.HOM.MT_RENDER();
#endif

	Fvector EYE = RDEVICE.vCameraPosition_saved;

	CFrustum View;
	View.CreateFromMatrix(RDEVICE.mFullTransform_saved, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);

	bool bSVP = false;
	CFrustum ViewSVP;
	float svp_ssa_boost = 1.0f;
#if RENDER == R_R4 || RENDER == R_R5
	if (RDEVICE.true_pip_on && RDEVICE.m_SecondViewport.IsSVPActive() && RDEVICE.mProject_saved._22 > EPS)
	{
		// When UpdateVisibleM() runs on PreRenderPostTransformsThread concurrently with
		// ExtractFrame()->svpCamera(), Device.matrices[1] is actively written on Main Thread.
		// Read our prior-frame cached SVP matrices (snapshotted on Render() before FlushRenderThread())
		// on the worker thread to avoid torn matrix reads.
		const bool on_worker = (m_mt_calc_registered && GetCurrentThreadId() != m_mt_calc_registration_tid);
		const Fmatrix& svp_proj = on_worker ? m_svp_proj_cached : RDEVICE.matrices[1].mProject;
		const Fmatrix& svp_view = on_worker ? m_svp_view_cached : RDEVICE.matrices[1].mView;
		if (svp_proj._22 > EPS)
		{
			Fmatrix mSVP;
			mSVP.mul(svp_proj, svp_view);
			ViewSVP.CreateFromMatrix(mSVP, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
			const float mag = clampr(svp_proj._22 / RDEVICE.mProject_saved._22, 1.0f, 8.0f);
			svp_ssa_boost = mag * mag;
			bSVP = true;
		}
	}
	else if (!RDEVICE.true_pip_on && scope_3D_fake_enabled && g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants &&
		g_pGamePersistent->m_pGShaderConstants->hud_params.x > 0.5f && ps_shader_scope_params.x > 1.05f)
	{
		// Legacy 3DSS (r__svpscope 0) digitally magnifies the center of the main view without
		// narrowing the main camera frustum. Boost grass SSA inside the center scope cone so
		// mid/far grass inside legacy 3DSS scopes isn't culled out by r__ssa_discard.
		const float mag = clampr(ps_shader_scope_params.x, 1.0f, 8.0f);
		Fmatrix mZoomProj = RDEVICE.mProject_saved;
		mZoomProj._11 *= mag;
		mZoomProj._22 *= mag;
		Fmatrix mSVP;
		mSVP.mul(mZoomProj, RDEVICE.mView_saved);
		ViewSVP.CreateFromMatrix(mSVP, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
		svp_ssa_boost = mag * mag;
		bSVP = true;
	}
#endif

	const float fade_limit = dm_fade * dm_fade;
	const float fade_start = 1.f;
	const float fade_range = fade_limit - fade_start;
	const float r_ssaCHEAP = 16 * r_ssaDISCARD;
	const float fade_start_ssa = r_ssaDISCARD * ps_r__ssaDISCARD_fade_k;
	const u32 curFrame = RDEVICE.dwFrame;
	const bool fastUpdate = !!ps_r2_ls_flags_ext.test(R2FLAGEXT_FAST_DETAILS_UPDATE);
	const bool noScale = !!psDeviceFlags2.test(rsNoScale);
	const u32 dwCC = dm_cache1_count * dm_cache1_count;
#if RENDER == R_R4 || RENDER == R_R5
	// Keep nearby shadow-casting grass slots around the camera even outside the main frustum/HOM
	// so panning left/right does not drop grass shadows off the screen; CGpuGrassCuller still
	// frustum-culls off-screen instances on the GPU during the main G-Buffer pass.
	float shadowCasterRadius = 0.f;
	if (hw_instancing && ps_r4_gpu_grass_cull && psDeviceFlags2.test(rsGrassShadow) && ps_ssfx_grass_shadows.x >= 0.f)
	{
		const float grassShadowRange = dm_fade * _sqrt(_max(ps_ssfx_grass_shadows.y, 0.f));
		shadowCasterRadius = _min(grassShadowRange, 32.f);
	}
#endif

	// Extract frustum planes once for 8-wide AVX2 batch culling across CacheSlot1 sub-slots
	_plane_simd viewPlanes[FRUSTUM_MAXPLANES];
	const u32 viewPlaneCount = u32(View.p_count);
	for (u32 p = 0; p < viewPlaneCount; ++p)
		viewPlanes[p] = { View.planes[p].n.x, View.planes[p].n.y, View.planes[p].n.z, View.planes[p].d };
	_plane_simd svpPlanes[FRUSTUM_MAXPLANES];
	const u32 svpPlaneCount = bSVP ? u32(ViewSVP.p_count) : 0u;
	for (u32 p = 0; p < svpPlaneCount; ++p)
		svpPlanes[p] = { ViewSVP.planes[p].n.x, ViewSVP.planes[p].n.y, ViewSVP.planes[p].n.z, ViewSVP.planes[p].d };

	if (m_row_visibles.size() != dm_cache1_line)
		m_row_visibles.resize(dm_cache1_line);
	for (u32 i = 0; i < dm_cache1_line; ++i)
		m_row_visibles[i].clear_not_free();

	RDEVICE.Statistic->RenderDUMP_DT_VIS.Begin();

#if defined(USE_DX11) || defined(USE_DX12)
	const bool useResidentPath = m_gpu_resident_enabled;
	if (useResidentPath)
	{
		const u32 nObj = u32(objects.size());
		const u32 totalSlots = 3u * nObj;
		const float fadeDt = clampr(RDEVICE.fTimeDelta, 0.f, 0.1f);
		if (m_row_active_blocks.size() != dm_cache1_line)
			m_row_active_blocks.resize(dm_cache1_line);
		if (m_row_bucket_counts.size() != dm_cache1_line)
			m_row_bucket_counts.resize(dm_cache1_line);
		for (u32 i = 0; i < dm_cache1_line; ++i)
		{
			m_row_active_blocks[i].clear_not_free();
			m_row_bucket_counts[i].assign(totalSlots, 0u);
		}

		auto process_row_resident = [&](u32 _mz)
		{
			auto& rowBlocks = m_row_active_blocks[_mz];
			auto& rowCounts = m_row_bucket_counts[_mz];
			for (u32 _mx = 0; _mx < dm_cache1_line; _mx++)
			{
				CacheSlot1& MS = cache_level1[_mz][_mx];
				if (MS.empty)
					continue;

				u32 mask = 0xff;
				u32 res = View.testSphere(MS.vis.sphere.P, MS.vis.sphere.R, mask);
				u32 mask_svp = 0xff;
				u32 res_svp = bSVP ? ViewSVP.testSphere(MS.vis.sphere.P, MS.vis.sphere.R, mask_svp) : fcvNone;
				bool inShadowRing = false;
				if (shadowCasterRadius > 0.f && fcvNone == res && fcvNone == res_svp)
				{
					const float rSum = shadowCasterRadius + MS.vis.sphere.R;
					inShadowRing = (EYE.distance_to_sqr(MS.vis.sphere.P) <= rSum * rSum);
				}
				if (fcvNone == res && fcvNone == res_svp && !inShadowRing)
					continue;

				constexpr u32 MAX_BATCH = 64;
				alignas(32) float sx[MAX_BATCH], sy[MAX_BATCH], sz[MAX_BATCH], sr[MAX_BATCH], distSqArr[MAX_BATCH];
				u8 visMain[MAX_BATCH], visSvp[MAX_BATCH];
				Slot* activeSlots[MAX_BATCH];
				u32 nActive = 0;
				const u32 batchLim = _min(dwCC, MAX_BATCH);
				for (u32 _i = 0; _i < batchLim; ++_i)
				{
					Slot* PS = *MS.slots[_i];
					if (!PS->empty && !PS->gpu_blocks.empty())
					{
						activeSlots[nActive] = PS;
						sx[nActive] = PS->vis.sphere.P.x;
						sy[nActive] = PS->vis.sphere.P.y;
						sz[nActive] = PS->vis.sphere.P.z;
						sr[nActive] = PS->vis.sphere.R;
						++nActive;
					}
				}
				if (nActive == 0)
					continue;

				xrSIMD::Dispatch.ComputeDistSq(sx, sy, sz, nActive, EYE.x, EYE.y, EYE.z, distSqArr);
				if (fcvPartial == res)
					xrSIMD::Dispatch.FrustumCullSpheres(sx, sy, sz, sr, nActive, viewPlanes, viewPlaneCount, visMain);
				if (bSVP && fcvPartial == res_svp)
					xrSIMD::Dispatch.FrustumCullSpheres(sx, sy, sz, sr, nActive, svpPlanes, svpPlaneCount, visSvp);

				for (u32 _i = 0; _i < nActive; _i++)
				{
					Slot* PS = activeSlots[_i];
					Slot& S = *PS;

					const u32 slot_res = (fcvPartial == res) ? u32(visMain[_i]) : res;
					const u32 slot_res_svp = (bSVP && fcvPartial == res_svp) ? u32(visSvp[_i]) : res_svp;
					bool slotShadowRing = false;
					if (shadowCasterRadius > 0.f)
					{
						const float rSum = shadowCasterRadius + sr[_i];
						slotShadowRing = (distSqArr[_i] <= rSum * rSum);
					}
					if (fcvNone == slot_res && fcvNone == slot_res_svp && !slotShadowRing)
						continue;

#ifndef _EDITOR
					{
						extern int ps_r__svp_stats;
						extern u32 svp_stats_hom_tested;
						extern u32 svp_stats_hom_rejected;
						if (ps_r__svp_stats) _InterlockedIncrement(reinterpret_cast<volatile long*>(&svp_stats_hom_tested));
						if (!RImplementation.HOM.visible(S.vis) && !slotShadowRing)
						{
							if (ps_r__svp_stats) _InterlockedIncrement(reinterpret_cast<volatile long*>(&svp_stats_hom_rejected));
							continue;
						}
					}
#endif
					const float dist_sq = distSqArr[_i];
					if (dist_sq > fade_limit)
					{
						S.hidden = true;
						S.gpu_spawn_alpha = 0.f;
						continue;
					}
					if (S.hidden)
					{
						S.gpu_spawn_alpha = 0.f;
						S.hidden = false;
					}
					if (S.gpu_spawn_alpha < 1.f)
						S.gpu_spawn_alpha = _min(1.f, S.gpu_spawn_alpha + fadeDt);

					const float alpha = (dist_sq < fade_start) ? 0.f : (dist_sq - fade_start) / fade_range;
					const float alpha_i = noScale ? 1.f : clampr(1.f - alpha, 0.f, 1.f);
					const float ssaScale = (bSVP && fcvNone != slot_res_svp) ? svp_ssa_boost : 1.f;
					const float dist_sq_rcp = 1.f / _max(dist_sq, 1e-4f);

					float keepP = 1.f;
					{
						const float knee = ps_r__Detail_density_knee;
						const float dist_frac = _sqrt(dist_sq) / dm_fade;
						if (dist_frac >= 1.f)
							keepP = 0.f;
						else if (dist_frac > knee && knee < 1.f)
						{
							const float t = (dist_frac - knee) / (1.f - knee);
							keepP = powf(1.f - t, ps_r__Detail_density_curve);
						}
					}
					if (keepP <= 0.f)
						continue;

					// O(4) per-slot bucket upper-bound accumulation (zero SlotItem iteration!)
					bool anyPartVisible = false;
					for (u32 sp_id = 0; sp_id < dm_obj_in_slot; ++sp_id)
					{
						const u32 objId = S.G[sp_id].id;
						if (objId == DetailSlot::ID_Empty || objId >= nObj)
							continue;
						const u32 c0 = S.gpu_part_counts[sp_id][0];
						const u32 c1 = S.gpu_part_counts[sp_id][1];
						const u32 c2 = S.gpu_part_counts[sp_id][2];
						const u32 cAll = c0 + c1 + c2;
						if (cAll == 0)
							continue;

						const CDetail* Dobj = objects[objId];
						const float R = Dobj->bv_sphere.R;
						const float Rq_drcp = R * R * dist_sq_rcp * ssaScale;
						const float maxScale = S.gpu_part_max_scale[sp_id] * alpha_i * 1.001f;
						const float minScale = S.gpu_part_min_scale[sp_id] * alpha_i * 0.999f;
						const float maxSsa = noScale ? maxScale : (maxScale * maxScale * Rq_drcp);
						if (maxSsa < r_ssaDISCARD)
							continue;

						anyPartVisible = true;
						const float minSsa = noScale ? minScale : (minScale * minScale * Rq_drcp);
						if (maxSsa <= r_ssaCHEAP)
						{
							rowCounts[objId] += cAll;
						}
						else if (minSsa > r_ssaCHEAP)
						{
							rowCounts[objId] += c0;
							rowCounts[nObj + objId] += c1;
							rowCounts[2u * nObj + objId] += c2;
						}
						else
						{
							rowCounts[objId] += cAll;
							rowCounts[nObj + objId] += c1;
							rowCounts[2u * nObj + objId] += c2;
						}
					}

					if (!anyPartVisible)
						continue;

					const u32 slot_hash = GetFvectorHash(S.vis.sphere.P);
					const size_t nBlocks = S.gpu_blocks.size();
					for (size_t bi = 0; bi < nBlocks; ++bi)
					{
						SResidentActiveBlock blk{};
						blk.poolBlockId = S.gpu_blocks[bi];
						blk.count = S.gpu_block_cnt[bi];
						blk.slotHash = slot_hash;
						blk.slotDistSq = dist_sq;
						blk.spawnAlpha = S.gpu_spawn_alpha;
						blk.ssaScale = ssaScale;
						blk.keepP = keepP;
						blk.alphaInv = alpha_i;
						rowBlocks.push_back(blk);
					}
				}
			}
		};

		if (ps_r__mt_details && dm_cache1_line >= 8)
		{
			tbb::parallel_for(tbb::blocked_range<u32>(0, dm_cache1_line, 2),
				[&](const tbb::blocked_range<u32>& r)
				{
					for (u32 _mz = r.begin(); _mz < r.end(); ++_mz)
						process_row_resident(_mz);
				});
		}
		else
		{
			for (u32 _mz = 0; _mz < dm_cache1_line; ++_mz)
				process_row_resident(_mz);
		}

		m_res_active_blocks.clear_not_free();
		m_res_bucket_max_counts.assign(totalSlots, 0u);
		size_t totalActiveBlocks = 0;
		for (u32 _mz = 0; _mz < dm_cache1_line; ++_mz)
			totalActiveBlocks += m_row_active_blocks[_mz].size();
		m_res_active_blocks.reserve(totalActiveBlocks);

		for (u32 _mz = 0; _mz < dm_cache1_line; ++_mz)
		{
			const auto& rb = m_row_active_blocks[_mz];
			m_res_active_blocks.insert(m_res_active_blocks.end(), rb.begin(), rb.end());
			const auto& rc = m_row_bucket_counts[_mz];
			for (u32 s = 0; s < totalSlots; ++s)
				m_res_bucket_max_counts[s] += rc[s];
		}

		if (m_res_active_blocks.size() > 1)
		{
			std::sort(m_res_active_blocks.begin(), m_res_active_blocks.end(),
				[](const SResidentActiveBlock& a, const SResidentActiveBlock& b)
				{
					return a.slotDistSq < b.slotDistSq;
				});
		}

		m_res_no_scale = noScale;
		m_res_ssa_discard = r_ssaDISCARD;
		m_res_ssa_cheap = r_ssaCHEAP;
		m_res_fade_start_ssa = fade_start_ssa;
		m_res_ssa_discard_exp = ps_r__ssaDISCARD_exp;
		m_res_snapshot_valid = true;

		RDEVICE.Statistic->RenderDUMP_DT_VIS.End();
		return;
	}
	m_res_snapshot_valid = false;
#endif

	auto process_row = [&](u32 _mz)
	{
		auto& rowOut = m_row_visibles[_mz];
		for (u32 _mx = 0; _mx < dm_cache1_line; _mx++)
		{
			CacheSlot1& MS = cache_level1[_mz][_mx];
			if (MS.empty)
				continue;

			u32 mask = 0xff;
			u32 res = View.testSphere(MS.vis.sphere.P, MS.vis.sphere.R, mask);
			u32 mask_svp = 0xff;
			u32 res_svp = bSVP ? ViewSVP.testSphere(MS.vis.sphere.P, MS.vis.sphere.R, mask_svp) : fcvNone;
#if RENDER == R_R4 || RENDER == R_R5
			bool inShadowRing = false;
			if (shadowCasterRadius > 0.f && fcvNone == res && fcvNone == res_svp)
			{
				const float rSum = shadowCasterRadius + MS.vis.sphere.R;
				inShadowRing = (EYE.distance_to_sqr(MS.vis.sphere.P) <= rSum * rSum);
			}
			if (fcvNone == res && fcvNone == res_svp && !inShadowRing)
				continue;
#else
			if (fcvNone == res && fcvNone == res_svp)
				continue;
#endif

			// Pack non-empty sub-slots into SoA arrays for 8-wide AVX2 frustum + squared-distance evaluation
			constexpr u32 MAX_BATCH = 64;
			alignas(32) float sx[MAX_BATCH], sy[MAX_BATCH], sz[MAX_BATCH], sr[MAX_BATCH], distSqArr[MAX_BATCH];
			u8 visMain[MAX_BATCH], visSvp[MAX_BATCH];
			Slot* activeSlots[MAX_BATCH];
			u32 nActive = 0;
			const u32 batchLim = _min(dwCC, MAX_BATCH);
			for (u32 _i = 0; _i < batchLim; ++_i)
			{
				Slot* PS = *MS.slots[_i];
				if (!PS->empty)
				{
					activeSlots[nActive] = PS;
					sx[nActive] = PS->vis.sphere.P.x;
					sy[nActive] = PS->vis.sphere.P.y;
					sz[nActive] = PS->vis.sphere.P.z;
					sr[nActive] = PS->vis.sphere.R;
					++nActive;
				}
			}
			if (nActive == 0)
				continue;

			xrSIMD::Dispatch.ComputeDistSq(sx, sy, sz, nActive, EYE.x, EYE.y, EYE.z, distSqArr);
			if (fcvPartial == res)
				xrSIMD::Dispatch.FrustumCullSpheres(sx, sy, sz, sr, nActive, viewPlanes, viewPlaneCount, visMain);
			if (bSVP && fcvPartial == res_svp)
				xrSIMD::Dispatch.FrustumCullSpheres(sx, sy, sz, sr, nActive, svpPlanes, svpPlaneCount, visSvp);

			for (u32 _i = 0; _i < nActive; _i++)
			{
				Slot* PS = activeSlots[_i];
				Slot& S = *PS;

				const u32 slot_res = (fcvPartial == res) ? u32(visMain[_i]) : res;
				const u32 slot_res_svp = (bSVP && fcvPartial == res_svp) ? u32(visSvp[_i]) : res_svp;
#if RENDER == R_R4 || RENDER == R_R5
				bool slotShadowRing = false;
				if (shadowCasterRadius > 0.f)
				{
					const float rSum = shadowCasterRadius + sr[_i];
					slotShadowRing = (distSqArr[_i] <= rSum * rSum);
				}
				if (fcvNone == slot_res && fcvNone == slot_res_svp && !slotShadowRing)
					continue;
#else
				if (fcvNone == slot_res && fcvNone == slot_res_svp)
					continue;
#endif
#ifndef _EDITOR
				{
					extern int ps_r__svp_stats;
					extern u32 svp_stats_hom_tested;
					extern u32 svp_stats_hom_rejected;
					if (ps_r__svp_stats) _InterlockedIncrement(reinterpret_cast<volatile long*>(&svp_stats_hom_tested));
					if (!RImplementation.HOM.visible(S.vis)
#if RENDER == R_R4 || RENDER == R_R5
						&& !slotShadowRing
#endif
					)
					{
						if (ps_r__svp_stats) _InterlockedIncrement(reinterpret_cast<volatile long*>(&svp_stats_hom_rejected));
						continue;
					}
				}
#endif
				if (curFrame > S.frame)
				{
					float dist_sq = distSqArr[_i];
					if (dist_sq > fade_limit)
					{
						S.hidden = true;
						continue;
					}
					float alpha = (dist_sq < fade_start) ? 0.f : (dist_sq - fade_start) / fade_range;
					float alpha_i = 1.f - alpha;
					float dist_sq_rcp = 1.f / dist_sq;
					u32 slot_hash = GetFvectorHash(S.vis.sphere.P);

					float keepP = 1.f;
					{
						float knee = ps_r__Detail_density_knee;
						float dist_frac = _sqrt(dist_sq) / dm_fade;
						if (dist_frac >= 1.f)
							keepP = 0.f;
						else if (dist_frac > knee && knee < 1.f)
						{
							float t = (dist_frac - knee) / (1.f - knee);
							keepP = powf(1.f - t, ps_r__Detail_density_curve);
						}
					}

					if (fastUpdate || ps_r2_ls_flags_ext.test(R2FLAGEXT_FAST_DETAILS_UPDATE))
						S.frame = curFrame + 1;
					else
						S.frame = curFrame + 15u + ((slot_hash >> 16) & 15u);

					for (int sp_id = 0; sp_id < dm_obj_in_slot; sp_id++)
					{
						SlotPart& sp = S.G[sp_id];
						if (sp.id == DetailSlot::ID_Empty) continue;

						sp.r_items[0].clear_not_free();
						sp.r_items[1].clear_not_free();
						sp.r_items[2].clear_not_free();

						float R = objects[sp.id]->bv_sphere.R;
						float Rq_drcp = R * R * dist_sq_rcp;
						if (bSVP && fcvNone != slot_res_svp)
							Rq_drcp *= svp_ssa_boost;

						SlotItem** siIT = &(*sp.items.begin());
						SlotItem** siEND = &(*sp.items.end());
						for (; siIT != siEND; siIT++)
						{
							SlotItem& Item = *(*siIT);
							float scale = noScale ? Item.scale : (Item.scale * alpha_i);
							float ssa = noScale ? scale : scale * scale * Rq_drcp;
							if (ssa < r_ssaDISCARD)
							{
								Item.alpha_target = 0;
								continue;
							}

							if (ssa < fade_start_ssa)
							{
								float survival_chance = (ssa - r_ssaDISCARD) / (fade_start_ssa - r_ssaDISCARD);
								u32 item_index = (u32)(siIT - &(*sp.items.begin()));
								u32 blade_hash = slot_hash ^ (item_index * 0x9E3779B9u);
								constexpr float hash_to_float = 1.0f / 4294967296.0f;
								float val = blade_hash * hash_to_float;
								if (val > _powf(survival_chance, ps_r__ssaDISCARD_exp))
								{
									Item.alpha_target = 0;
									continue;
								}
							}

							// drop this instance when its stable hash exceeds the slot keep probability
							if (keepP < 1.f && dm_grass_instance_hash(Item.mRotY.c.x, Item.mRotY.c.z) > keepP)
							{
								Item.alpha_target = 0;
								continue;
							}
							u32 vis_id = 0;
							if (ssa > r_ssaCHEAP) vis_id = Item.vis_ID;

							Item.scale_calculated = scale;
#if defined(USE_DX11) || defined(USE_DX12)
							Item.hw_packed.scale = scale;
#endif

							sp.r_items[vis_id].push_back(*siIT);

							if (S.hidden)
							{
								Item.alpha = 0;
#if defined(USE_DX11) || defined(USE_DX12)
								Item.hw_packed.alpha = 0;
#endif
								S.hidden = false;
							}
							Item.alpha_target = 1;
							Item.distance = dist_sq;
							Item.position = S.vis.sphere.P;
#if defined(USE_DX11) || defined(USE_DX12)
							Item.radius = S.vis.sphere.R;
#endif
						}
					}
				}
				for (int sp_id = 0; sp_id < dm_obj_in_slot; sp_id++)
				{
					SlotPart& sp = S.G[sp_id];
					if (sp.id == DetailSlot::ID_Empty) continue;
					if (!sp.r_items[0].empty())
						rowOut.push_back({ 0, (u16)sp.id, &sp.r_items[0] });
					if (!sp.r_items[1].empty())
						rowOut.push_back({ 1, (u16)sp.id, &sp.r_items[1] });
					if (!sp.r_items[2].empty())
						rowOut.push_back({ 2, (u16)sp.id, &sp.r_items[2] });
				}
			}
		}
	};

	if (ps_r__mt_details && dm_cache1_line >= 8)
	{
		tbb::parallel_for(tbb::blocked_range<u32>(0, dm_cache1_line, 2),
			[&](const tbb::blocked_range<u32>& r)
			{
				for (u32 _mz = r.begin(); _mz < r.end(); ++_mz)
					process_row(_mz);
			});
	}
	else
	{
		for (u32 _mz = 0; _mz < dm_cache1_line; ++_mz)
			process_row(_mz);
	}

	for (u32 vid = 0; vid < 3; ++vid)
	{
		vis_list& list = m_visibles[vid];
		for (u32 O = 0; O < list.size(); O++)
			list[O].clear_not_free();
	}

	for (u32 _mz = 0; _mz < dm_cache1_line; ++_mz)
	{
		for (const DetailVisEntry& e : m_row_visibles[_mz])
			m_visibles[e.vis_id][e.obj_id].push_back(e.items);
	}

	// Sort each object's visible slot parts front to back so near grass rasterizes first
	for (u32 vid = 0; vid < 3; ++vid)
	{
		vis_list& list = m_visibles[vid];
		for (u32 O = 0; O < list.size(); O++)
		{
			xr_vector<SlotItemVec*>& vis = list[O];
			if (vis.size() > 1)
				std::sort(vis.begin(), vis.end(), [](const SlotItemVec* a, const SlotItemVec* b)
				{
					return a->front()->distance < b->front()->distance;
				});
		}
	}

	RDEVICE.Statistic->RenderDUMP_DT_VIS.End();
}

void CDetailManager::Render()
{
	PROF_EVENT("Render details", PROF_CAT(Rendering));

#ifndef _EDITOR
	if (0 == dtSlots) return;
	if (!psDeviceFlags.is(rsDetails)) return;
#endif

	// Always ensure per-frame detail visibility/cache are prepared before drawing.
	// When running on the decoupled Render Thread, MT_CALC() already completed during the safe sync window.
	const bool on_rt = CRenderThread::IsOnRenderThread();
	if (!on_rt)
		MT_CALC();

	RDEVICE.Statistic->RenderDUMP_DT_Render.Begin();
	if (on_rt && RDEVICE.m_rt_env.valid)
		RDEVICE.m_rt_env.blender_mode.w = 1.0f;
	else
		g_pGamePersistent->m_pGShaderConstants->m_blender_mode.w = 1.0f;

#ifndef _EDITOR
	float factor = RDEVICE.m_rt_env.valid ? RDEVICE.m_rt_env.wind_strength_factor : g_pGamePersistent->Environment().wind_strength_factor;
#else
	float factor			= 0.3f;
#endif
	swing_current.lerp(swing_desc[0], swing_desc[1], factor);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_xform_world(Fidentity);
	if (UseVS()) hw_Render();
	else soft_Render();
	RCache.set_CullMode(CULL_CCW);

	if (on_rt && RDEVICE.m_rt_env.valid)
		RDEVICE.m_rt_env.blender_mode.w = 0.0f;
	else
		g_pGamePersistent->m_pGShaderConstants->m_blender_mode.w = 0.0f;
	
	RDEVICE.Statistic->RenderDUMP_DT_Render.End();
#if RENDER == R_R4 || RENDER == R_R5
	m_svp_view_cached = on_rt ? RDEVICE.m_rt_view.matrices[1].mView : RDEVICE.matrices[1].mView;
	m_svp_proj_cached = on_rt ? RDEVICE.m_rt_view.matrices[1].mProject : RDEVICE.matrices[1].mProject;
#endif
	m_frame_rendered.store(on_rt ? RDEVICE.m_rt_view.dwFrame : RDEVICE.dwFrame, std::memory_order_release);
}

void __stdcall CDetailManager::MT_CALC()
{
	PROF_EVENT("MT_CALC details", PROF_CAT(Visibility));

#ifndef _EDITOR
	if (0 == RImplementation.Details) return; // possibly deleted
	if (0 == dtSlots) return;
	if (!psDeviceFlags.is(rsDetails)) return;
#endif

	xrCriticalSectionGuard guard(m_mt_calc_guard);
	const u32 current_frame = RDEVICE.dwFrame;
	const u32 frame_calc = m_frame_calc;

	if (frame_calc != current_frame)
	{
		PROF_EVENT("details_cache_update", PROF_CAT(Visibility));
		extern int ps_r__svp_stats;
		extern u32 svp_stats_detail_main_thread;
		if (ps_r__svp_stats && GetCurrentThreadId() == m_mt_calc_registration_tid)
			++svp_stats_detail_main_thread;
		Fvector EYE = RDEVICE.vCameraPosition_saved;

		int s_x = iFloor(EYE.x / dm_slot_size + .5f);
		int s_z = iFloor(EYE.z / dm_slot_size + .5f);

		RDEVICE.Statistic->RenderDUMP_DT_Cache.Begin();
#if defined(USE_DX11) || defined(USE_DX12)
		gpu_SyncResidentMode();
#endif
		cache_Update(s_x, s_z, EYE, dm_max_decompress);
		RDEVICE.Statistic->RenderDUMP_DT_Cache.End();

		UpdateVisibleM();
		m_frame_calc = current_frame;
	}
}

void CDetailManager::details_clear()
{
    PROF_EVENT("details_clear", PROF_CAT(Rendering));

	// Disable fade, next render will be scene
	fade_distance = 99999;

	for (u32 x = 0; x < 3; x++)
	{
		vis_list& list = m_visibles[x];

		for (u32 O = 0; O < objects.size(); O++)
		{
			CDetail& Object = *objects[O];
			xr_vector<SlotItemVec*>& vis = list[O];
			if (!vis.empty())
			{
				vis.clear_not_free();
			}
		}
	}
}
