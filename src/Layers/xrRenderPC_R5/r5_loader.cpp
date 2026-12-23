#include "stdafx.h"
#include "r5.h"
#include "r5_meshlet_culler.h"
#include "../xrRenderPC_R4/r4_shader_cache.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/FBasicVisual.h"
#include "../xrRender/FHierrarhyVisual.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRenderDX10/3DFluid/dx103DFluidVolume.h"
#include "../xrRenderDX12/dx12_buffer_utils.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../../xrEngine/fmesh.h"
#include "../../xrEngine/xrLevel.h"
#include "../../xrEngine/x_ray.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrCore/stream_reader.h"

#include <malloc.h>

#include "../../3rd party/meshoptimizer/meshoptimizer.h"
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>

// ============================================================================
// xrRenderPC_R5 — Native DX12 Level Loader (Sprint 13.2 + Meshoptimizer Tree IB)
// ============================================================================

namespace
{
	struct tree_ib_range
	{
		u32 vb_id, v_base, v_count;
		u32 ib_id, i_base, i_count;
		u32 pos_offset;
	};

	struct tree_vb_span
	{
		u32 vb_id, v_base, v_end, pos_offset;
	};

	xr_vector<tree_ib_range> tree_ranges;
	xr_vector<tree_vb_span> tree_spans;
	xr_vector<u32> tree_range_span;
	xr_vector<u8> tree_span_ok;
	xr_vector<Fvector> tree_positions;
	u32 tree_stat_cache = 0;
	u32 tree_stat_overdraw = 0;
	u32 tree_stat_skipped = 0;
	u32 tree_stat_dup = 0;
	u64 tree_stat_ticks = 0;

	bool tree_range_by_ib(const tree_ib_range& a, const tree_ib_range& b)
	{
		if (a.ib_id != b.ib_id) return a.ib_id < b.ib_id;
		return a.i_base < b.i_base;
	}

	bool tree_range_by_vb(const u32 a, const u32 b)
	{
		const tree_ib_range& ra = tree_ranges[a];
		const tree_ib_range& rb = tree_ranges[b];
		if (ra.vb_id != rb.vb_id) return ra.vb_id < rb.vb_id;
		return ra.v_base < rb.v_base;
	}

	void tree_ib_clear()
	{
		tree_ranges.clear_and_free();
		tree_spans.clear_and_free();
		tree_range_span.clear_and_free();
		tree_span_ok.clear_and_free();
		tree_positions.clear_and_free();
		tree_stat_cache = 0;
		tree_stat_overdraw = 0;
		tree_stat_skipped = 0;
		tree_stat_dup = 0;
		tree_stat_ticks = 0;
	}

	bool tree_decl_pos_is_float3(const D3DVERTEXELEMENT9* dcl)
	{
		for (u32 i = 0; i <= MAXD3DDECLLENGTH; ++i)
		{
			if (0xFF == dcl[i].Stream) break;
			if (D3DDECLUSAGE_POSITION == dcl[i].Usage && 0 == dcl[i].UsageIndex)
				return (D3DDECLTYPE_FLOAT3 == dcl[i].Type) && (0 == dcl[i].Offset);
		}
		return false;
	}

	void tree_ib_prescan(IReader* fs)
	{
		tree_ib_clear();

		CTimer t;
		t.Start();

		IReader* vis = fs->open_chunk(fsL_VISUALS);
		if (0 == vis) return;

		IReader* chunk = nullptr;
		u32 index = 0;
		while ((chunk = vis->open_chunk(index)) != nullptr)
		{
			ogf_header H = {};
			chunk->r_chunk_safe(OGF_HEADER, &H, sizeof(H));
			if (MT_TREE_ST == H.type && chunk->find_chunk(OGF_GCONTAINER))
			{
				tree_ib_range r;
				r.vb_id = chunk->r_u32();
				r.v_base = chunk->r_u32();
				r.v_count = chunk->r_u32();
				r.ib_id = chunk->r_u32();
				r.i_base = chunk->r_u32();
				r.i_count = chunk->r_u32();
				r.pos_offset = u32(-1);
				tree_ranges.push_back(r);
			}
			chunk->close();
			++index;
		}
		vis->close();

		std::sort(tree_ranges.begin(), tree_ranges.end(), tree_range_by_ib);
		tree_stat_ticks += t.GetElapsed_ticks();
	}

	void tree_ib_prepare_spans()
	{
		tree_spans.clear();
		tree_range_span.clear();
		tree_span_ok.clear();
		tree_positions.clear();
		if (tree_ranges.empty()) return;

		xr_vector<u32> order(tree_ranges.size());
		for (u32 i = 0; i < order.size(); ++i) order[i] = i;
		std::sort(order.begin(), order.end(), tree_range_by_vb);

		tree_range_span.assign(tree_ranges.size(), u32(-1));
		for (u32 k = 0; k < order.size(); ++k)
		{
			const u32 ri = order[k];
			const tree_ib_range& r = tree_ranges[ri];
			if (0 == r.v_count) continue;
			if (!tree_spans.empty() && tree_spans.back().vb_id == r.vb_id && r.v_base <= tree_spans.back().v_end)
			{
				if (r.v_base + r.v_count > tree_spans.back().v_end)
					tree_spans.back().v_end = r.v_base + r.v_count;
			}
			else
			{
				tree_vb_span s = { r.vb_id, r.v_base, r.v_base + r.v_count, 0 };
				tree_spans.push_back(s);
			}
			tree_range_span[ri] = u32(tree_spans.size() - 1);
		}

		u32 total = 0;
		for (u32 s = 0; s < tree_spans.size(); ++s)
		{
			tree_spans[s].pos_offset = total;
			total += tree_spans[s].v_end - tree_spans[s].v_base;
		}
		if (0 == total) return;
		tree_positions.resize(total);
		tree_span_ok.assign(tree_spans.size(), 0);
	}

	void tree_ib_capture_vb(u32 vb_id, const D3DVERTEXELEMENT9* dcl, const BYTE* pData, u32 v_count, u32 v_size, u32& span_cursor)
	{
		if (tree_spans.empty()) return;
		const bool pos_ok = tree_decl_pos_is_float3(dcl) && v_size >= sizeof(Fvector);
		while (span_cursor < tree_spans.size() && tree_spans[span_cursor].vb_id < vb_id) ++span_cursor;

		if (!pos_ok && span_cursor < tree_spans.size() && tree_spans[span_cursor].vb_id == vb_id)
			Msg("! [TREE-IB] vb %d position is not float3 at offset 0, its tree ranges are skipped", vb_id);

		while (span_cursor < tree_spans.size() && tree_spans[span_cursor].vb_id == vb_id)
		{
			const tree_vb_span& sp = tree_spans[span_cursor];
			if (pos_ok && sp.v_end <= v_count)
			{
				const u32 n = sp.v_end - sp.v_base;
				const BYTE* src = pData + sp.v_base * v_size;
				Fvector* dst = &tree_positions[sp.pos_offset];
				for (u32 v = 0; v < n; ++v) CopyMemory(&dst[v], src + v * v_size, sizeof(Fvector));
				tree_span_ok[span_cursor] = 1;
			}
			++span_cursor;
		}
	}

	void tree_ib_finalize_spans()
	{
		if (tree_spans.empty() || tree_positions.empty()) return;
		for (u32 ri = 0; ri < tree_ranges.size(); ++ri)
		{
			const u32 s = tree_range_span[ri];
			if (u32(-1) == s || 0 == tree_span_ok[s]) continue;
			tree_ranges[ri].pos_offset = tree_spans[s].pos_offset + (tree_ranges[ri].v_base - tree_spans[s].v_base);
		}
	}

	void tree_ib_reorder(u32 ib_id, u16* data, u32 ib_count, u32& cursor)
	{
		while (cursor < tree_ranges.size() && tree_ranges[cursor].ib_id < ib_id)
		{
			++tree_stat_skipped;
			++cursor;
		}

		xr_vector<tree_ib_range> jobs;
		u32 prev_base = 0, prev_count = 0;
		bool have_prev = false;

		while (cursor < tree_ranges.size() && tree_ranges[cursor].ib_id == ib_id)
		{
			const tree_ib_range& r = tree_ranges[cursor++];
			if (have_prev && r.i_base == prev_base && r.i_count == prev_count)
			{
				++tree_stat_dup;
				continue;
			}
			if (have_prev && r.i_base < prev_base + prev_count)
			{
				Msg("! [TREE-IB] range overlap, skipped");
				++tree_stat_skipped;
				continue;
			}
			prev_base = r.i_base;
			prev_count = r.i_count;
			have_prev = true;

			if (u32(-1) == r.pos_offset || 0 == r.i_count || (r.i_count % 3) || 0 == r.v_count
				|| r.i_base + r.i_count > ib_count)
			{
				++tree_stat_skipped;
				continue;
			}
			jobs.push_back(r);
		}

		if (jobs.empty())
			return;

		xr_vector<u8> job_ok(jobs.size(), 0);
		auto runJob = [&](size_t ji)
		{
			const tree_ib_range& r = jobs[ji];
			xr_vector<u32> idx_a(r.i_count);
			xr_vector<u32> idx_b(r.i_count);
			u32 max_idx = 0;
			for (u32 k = 0; k < r.i_count; ++k)
			{
				const u32 v = data[r.i_base + k];
				idx_a[k] = v;
				if (v > max_idx) max_idx = v;
			}
			if (max_idx >= r.v_count)
				return;

			meshopt_optimizeVertexCache(&idx_b[0], &idx_a[0], r.i_count, r.v_count);
			meshopt_optimizeOverdraw(&idx_a[0], &idx_b[0], r.i_count, &tree_positions[r.pos_offset].x,
			                         r.v_count, sizeof(Fvector), 1.05f);

			for (u32 k = 0; k < r.i_count; ++k)
				data[r.i_base + k] = u16(idx_a[k]);
			job_ok[ji] = 1;
		};

		if (jobs.size() >= 4)
		{
			tbb::parallel_for(tbb::blocked_range<size_t>(0, jobs.size(), 4),
				[&](const tbb::blocked_range<size_t>& r)
				{
					for (size_t ji = r.begin(); ji < r.end(); ++ji)
						runJob(ji);
				});
		}
		else
		{
			for (size_t ji = 0; ji < jobs.size(); ++ji)
				runJob(ji);
		}

		for (size_t ji = 0; ji < jobs.size(); ++ji)
		{
			if (job_ok[ji])
			{
				++tree_stat_cache;
				++tree_stat_overdraw;
			}
			else
			{
				++tree_stat_skipped;
			}
		}
	}
}

void CRender::level_Load(IReader* fs)
{
	R_ASSERT(0 != g_pGameLevel);
	R_ASSERT(!b_loaded);

	CTimer loadTotalTimer, stageTimer;
	loadTotalTimer.Start();
	u32 msShaders = 0, msBuffers = 0, msVisuals = 0, msMeshlets = 0, msDetails = 0;
	u32 msSectors = 0, msHom = 0, msLights = 0, msFlush = 0;

	pApp->LoadBegin();
	dxRenderDeviceRender::Instance().Resources->DeferredLoad(TRUE);
	IReader* chunk = nullptr;

	// 1. Level Shaders (parallel TBB pre-warm of previously seen permutations first)
	stageTimer.Start();
	CDX11ShaderCache::Instance().PrewarmManifest(ComputeShaderSettingsSignature());
	if (ps_r4_shader_cache && ps_r4_shader_prewarm && !r__shader_debug)
	{
		// Then the pipelines that use them, so they are not built at their first draw in game
		string2048 header, tipNum, tip;
		xr_strcpy(header, pApp->ls_header);
		xr_strcpy(tipNum, pApp->ls_tip_number);
		xr_strcpy(tip, pApp->ls_tip);
		pApp->LoadTitleInt("Building pipelines...", "", tip);
		pApp->LoadDraw();
		xrDX12::CDx12PsoCache::Instance().Prewarm(CDX11ShaderCache::Instance().CopyBytecodes());
		pApp->LoadTitleInt(header, tipNum, tip);
	}
	g_pGamePersistent->LoadTitle();
	{
		chunk = fs->open_chunk(fsL_SHADERS);
		R_ASSERT2(chunk, "Level doesn't builded correctly.");
		const u32 count = chunk->r_u32();
		Shaders.resize(count);
		for (u32 i = 0; i < count; ++i)
		{
			string512 n_sh, n_tlist;
			LPCSTR n = LPCSTR(chunk->pointer());
			chunk->skip_stringZ();
			if (0 == n[0]) continue;
			xr_strcpy(n_sh, n);
			LPSTR delim = strchr(n_sh, '/');
			if (!delim) continue;
			*delim = 0;
			xr_strcpy(n_tlist, delim + 1);
			Shaders[i] = dxRenderDeviceRender::Instance().Resources->Create(n_sh, n_tlist);
		}
		chunk->close();
	}
	msShaders = stageTimer.GetElapsed_ms();

	// 2. Components
	xr_delete(Wallmarks);
	xr_delete(Details);
	Wallmarks = xr_new<CWallmarksEngine>();
	Details = xr_new<CDetailManager>();

	if (!g_dedicated_server)
	{
		// Pre-scan MT_TREE_ST visual ranges before building shared IBs
		if (ps_r__tree_ib_reorder)
			tree_ib_prescan(fs);

		// 3. Static Level Geometry (VB, IB, SWI)
		stageTimer.Start();
		g_pGamePersistent->LoadTitle();
		{
			CStreamReader* geom = FS.rs_open("$level$", "level.geom");
			R_ASSERT2(geom, "level.geom");
			LoadBuffers(geom, FALSE);
			LoadSWIs(geom);
			FS.r_close(geom);
		}

		// Alternate / fast-path geometry
		{
			CStreamReader* geom = FS.rs_open("$level$", "level.geomx");
			if (geom)
			{
				LoadBuffers(geom, TRUE);
				FS.r_close(geom);
			}
		}
		msBuffers = stageTimer.GetElapsed_ms();

		// 4. Visuals
		stageTimer.Start();
		g_pGamePersistent->LoadTitle();
		chunk = fs->open_chunk(fsL_VISUALS);
		if (chunk)
		{
			LoadVisuals(chunk);
			chunk->close();
		}
		msVisuals = stageTimer.GetElapsed_ms();

		// Build static level DX12 Meshlets (SM 6.6 HW AS/MS + CS ExecuteIndirect)
		stageTimer.Start();
		CMeshletManagerDX12::Instance().BuildFromVisuals(Visuals, nVB, nIB);
		msMeshlets = stageTimer.GetElapsed_ms();

		// 5. Grass / Details
		stageTimer.Start();
		g_pGamePersistent->LoadTitle();
		Details->Load();
		msDetails = stageTimer.GetElapsed_ms();

		// Recreate per-level SSS24 water flowmap & terrain 4-layer height build shaders
		if (o.ssfx_water)
		{
			if (TargetMain)
			{
				TargetMain->s_ssfx_water.destroy();
				TargetMain->s_ssfx_water.create("ssfx_water");
			}
			if (TargetSVP)
			{
				TargetSVP->s_ssfx_water.destroy();
				TargetSVP->s_ssfx_water.create("ssfx_water");
			}
		}
		if (o.ssfx_ice)
		{
			if (TargetMain)
			{
				TargetMain->s_ssfx_ice.destroy();
				TargetMain->s_ssfx_ice.create("ssfx_ice");
			}
			if (TargetSVP)
			{
				TargetSVP->s_ssfx_ice.destroy();
				TargetSVP->s_ssfx_ice.create("ssfx_ice");
			}
		}

		if (o.ssfx_terrain && o.ssfx_terrain_build && MapTextures[0][0] && TargetMain && TargetMain->b_ssfx_terrain)
		{
			UpdateSSFXTerrain_Textures = true;
			TargetMain->s_ssfx_terrain.destroy();
			TargetMain->s_ssfx_terrain.create(TargetMain->b_ssfx_terrain, "ssfx_terrain_build");
		}
	}

	// 6. Sectors & Portals
	stageTimer.Start();
	g_pGamePersistent->LoadTitle();
	LoadSectors(fs);
	Load3DFluid();
	msSectors = stageTimer.GetElapsed_ms();

	// 7. HOM / Intel MOC Occlusion
	stageTimer.Start();
	HOM.Load();
	msHom = stageTimer.GetElapsed_ms();

	// 8. Lights
	stageTimer.Start();
	LoadLights(fs);
	msLights = stageTimer.GetElapsed_ms();

	stageTimer.Start();
	CDX11ShaderCache::Instance().FlushIfDirty();
	xrDX12::CDx12Device::Instance().FlushUploadBatch(false);
	xrDX12::CDx12PsoCache::Instance().SaveLibraryToDisk();
	msFlush = stageTimer.GetElapsed_ms();
	pApp->LoadEnd();
	b_loaded = TRUE;

	Msg("* [DX12 R5] Level loaded in %u ms (shaders=%u buffers=%u visuals=%u meshlets=%u details=%u sectors=%u hom=%u lights=%u flush=%u): %u visuals, %u sectors, %u portals, %u shaders",
		loadTotalTimer.GetElapsed_ms(), msShaders, msBuffers, msVisuals, msMeshlets, msDetails,
		msSectors, msHom, msLights, msFlush,
		u32(Visuals.size()), u32(Sectors.size()), u32(Portals.size()), u32(Shaders.size()));
}

void CRender::level_Unload()
{
	if (0 == g_pGameLevel) return;
	if (!b_loaded) return;

	// Ensure decoupled Render Thread has completely finished RenderSubmit before tearing down
	// level Wallmarks/Details/Sectors/Visuals, then drain all GPU queues.
	Device.FlushRenderThread();
	extern xr_dedicated_task_group textures_load_tasks;
	textures_load_tasks.wait();
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	CMeshletManagerDX12::Instance().UnloadLevel();

	GMBase.clear();
	GMBaseSVP.clear();
	GMRainWet.clear();
	UpdateSSFXTerrain_Textures = false;
	ZeroMemory(MapTextures, sizeof(MapTextures));
	if (TargetMain)
		TargetMain->s_ssfx_terrain.destroy();
	for (sun::cascade& cascade : m_sun_cascades)
		cascade.GMCascade.clear();
	m_cascade1_cache.valid = false;
	m_cascade2_cache.valid = false;
	m_rain_smap_cache.valid = false;
	smap_cache_invalidate();

	HOM.Unload();

	if (Details)
		Details->Unload();

	// Sectors & Portals
	xr_delete(rmPortals);
	pLastSector = nullptr;
	pOutdoorSector = nullptr;
	vLastCameraPos.set(0, 0, 0);
	for (u32 i = 0; i < Sectors.size(); ++i) xr_delete(Sectors[i]);
	Sectors.clear();
	for (u32 i = 0; i < Portals.size(); ++i) xr_delete(Portals[i]);
	Portals.clear();

	// Lights
	Lights.Unload();

	// Visuals
	for (u32 i = 0; i < Visuals.size(); ++i)
	{
		Visuals[i]->Release();
		xr_delete(Visuals[i]);
	}
	Visuals.clear();

	// SWIs
	for (u32 i = 0; i < SWIs.size(); ++i) xr_free(SWIs[i].sw);
	SWIs.clear();

	// VB/IB
	for (u32 i = 0; i < nVB.size(); ++i) _RELEASE(nVB[i]);
	for (u32 i = 0; i < xVB.size(); ++i) _RELEASE(xVB[i]);
	nVB.clear();
	xVB.clear();
	for (u32 i = 0; i < nIB.size(); ++i) _RELEASE(nIB[i]);
	for (u32 i = 0; i < xIB.size(); ++i) _RELEASE(xIB[i]);
	nIB.clear();
	xIB.clear();
	nDC.clear();
	xDC.clear();

	// Components
	xr_delete(Details);
	xr_delete(Wallmarks);

	// Shaders
	Shaders.clear_and_free();

	const bool clearResources = psDeviceFlags2.test(rsClearAllResources);
	if (psDeviceFlags2.test(rsClearModels) || clearResources)
	{
		if (Models) Models->ClearPool(true);
		Visuals.clear_and_free();
		if (clearResources)
		{
			dxRenderDeviceRender::Instance().Resources->UnloadAllTexturesOnLevelUnload();
			dxRenderDeviceRender::Instance().ResourcesDestroyNecessaryTextures();
			dxRenderDeviceRender::Instance().Resources->Evict();
		}
	}

	xrDX12::CDx12TextureManager::Instance().UnloadLevelTextures();
	b_loaded = FALSE;
}

void CRender::LoadBuffers(CStreamReader* base_fs, BOOL _alternative)
{
	R_ASSERT2(base_fs, "Could not load geometry. File not found.");
	dxRenderDeviceRender::Instance().Resources->Evict();

	xr_vector<VertexDeclarator>& _DC = _alternative ? xDC : nDC;
	xr_vector<ID3DVertexBuffer*>& _VB = _alternative ? xVB : nVB;
	xr_vector<ID3DIndexBuffer*>& _IB = _alternative ? xIB : nIB;

	const bool tree_reorder = !_alternative && !tree_ranges.empty();
	if (!_alternative)
		CMeshletManagerDX12::Instance().BeginLevelCapture();
	CTimer tree_timer;
	u32 tree_span_cursor = 0;
	u32 tree_range_cursor = 0;
	if (tree_reorder)
	{
		tree_timer.Start();
		tree_ib_prepare_spans();
		tree_stat_ticks += tree_timer.GetElapsed_ticks();
	}

	// Vertex buffers
	{
		CStreamReader* fs = base_fs->open_chunk(fsL_VB);
		R_ASSERT2(fs, "Could not load geometry. File 'level.geom?' corrupted.");
		const u32 count = fs->r_u32();
		_DC.resize(count);
		_VB.resize(count);
		const u32 bufferSize = (MAXD3DDECLLENGTH + 1) * sizeof(D3DVERTEXELEMENT9);
		D3DVERTEXELEMENT9* dcl = static_cast<D3DVERTEXELEMENT9*>(_alloca(bufferSize));
		for (u32 i = 0; i < count; ++i)
		{
			fs->r(dcl, bufferSize);
			fs->advance(-static_cast<int>(bufferSize));

			const u32 dcl_len = D3DXGetDeclLength(dcl) + 1;
			_DC[i].resize(dcl_len);
			fs->r(_DC[i].begin(), dcl_len * sizeof(D3DVERTEXELEMENT9));

			const u32 vCount = fs->r_u32();
			const u32 vSize = D3DXGetDeclVertexSize(dcl, 0);
			Msg("* [DX12 Loading VB] %u verts, %u Kb", vCount, (vCount * vSize) / 1024);

			BYTE* pData = xr_alloc<BYTE>(vCount * vSize);
			fs->r(pData, vCount * vSize);
			if (!_alternative)
				CMeshletManagerDX12::Instance().CaptureVB(i, dcl, pData, vCount, vSize);
			if (tree_reorder)
			{
				tree_timer.Start();
				tree_ib_capture_vb(i, dcl, pData, vCount, vSize, tree_span_cursor);
				tree_stat_ticks += tree_timer.GetElapsed_ticks();
			}
			dx10BufferUtils::CreateVertexBuffer(&_VB[i], pData, vCount * vSize, true);
			xr_free(pData);
		}
		fs->close();
	}

	if (tree_reorder)
	{
		tree_timer.Start();
		tree_ib_finalize_spans();
		tree_stat_ticks += tree_timer.GetElapsed_ticks();
	}

	// Index buffers
	{
		CStreamReader* fs = base_fs->open_chunk(fsL_IB);
		R_ASSERT2(fs, "Could not load IB chunk.");
		const u32 count = fs->r_u32();
		_IB.resize(count);
		for (u32 i = 0; i < count; ++i)
		{
			const u32 iCount = fs->r_u32();
			Msg("* [DX12 Loading IB] %u indices, %u Kb", iCount, (iCount * 2) / 1024);

			BYTE* pData = xr_alloc<BYTE>(iCount * 2);
			fs->r(pData, iCount * 2);
			if (!_alternative)
				CMeshletManagerDX12::Instance().CaptureIB(i, reinterpret_cast<const u16*>(pData), iCount);
			if (tree_reorder)
			{
				tree_timer.Start();
				tree_ib_reorder(i, reinterpret_cast<u16*>(pData), iCount, tree_range_cursor);
				tree_stat_ticks += tree_timer.GetElapsed_ticks();
			}
			dx10BufferUtils::CreateIndexBuffer(&_IB[i], pData, iCount * 2, true);
			xr_free(pData);
		}
		fs->close();
	}

	if (tree_reorder)
	{
		tree_stat_skipped += u32(tree_ranges.size()) - tree_range_cursor;
		const u32 ms = u32(tree_stat_ticks * 1000ull / CPU::qpc_freq);
		Msg("* [DX12 TREE-IB] ranges %u cache %u overdraw %u dup %u skipped %u ms %u", u32(tree_ranges.size()),
			tree_stat_cache, tree_stat_overdraw, tree_stat_dup, tree_stat_skipped, ms);
	}
	if (!_alternative)
		tree_ib_clear();
}

void CRender::LoadVisuals(IReader* fs)
{
	IReader* chunk = nullptr;
	u32 index = 0;
	ogf_header H{};

	while ((chunk = fs->open_chunk(index)) != nullptr)
	{
		chunk->r_chunk_safe(OGF_HEADER, &H, sizeof(H));
		dxRender_Visual* V = Models->Instance_Create(H.type);
		V->Load(nullptr, chunk, 0);
		Visuals.push_back(V);

		chunk->close();
		++index;
	}
}

void CRender::LoadLights(IReader* fs)
{
	Lights.Load(fs);
	Lights.LoadHemi();
}

struct b_portal_r5
{
	u16 sector_front;
	u16 sector_back;
	svector<Fvector, 6> vertices;
};

void CRender::LoadSectors(IReader* fs)
{
	const u32 size = fs->find_chunk(fsL_PORTALS);
	R_ASSERT(0 == size % sizeof(b_portal_r5));
	const u32 count = size / sizeof(b_portal_r5);
	Portals.resize(count);
	for (u32 c = 0; c < count; ++c)
		Portals[c] = xr_new<CPortal>();

	IReader* S = fs->open_chunk(fsL_SECTORS);
	for (u32 i = 0; ; ++i)
	{
		IReader* P = S->open_chunk(i);
		if (!P) break;

		CSector* __S = xr_new<CSector>();
		__S->load(*P);
		Sectors.push_back(__S);

		P->close();
	}
	S->close();

	if (count)
	{
		CDB::Collector CL;
		fs->find_chunk(fsL_PORTALS);
		for (u32 i = 0; i < count; ++i)
		{
			b_portal_r5 P;
			fs->r(&P, sizeof(P));
			CPortal* __P = static_cast<CPortal*>(Portals[i]);
			__P->Setup(P.vertices.begin(), P.vertices.size(),
			           static_cast<CSector*>(getSector(P.sector_front)),
			           static_cast<CSector*>(getSector(P.sector_back)));
			for (u32 j = 2; j < P.vertices.size(); ++j)
				CL.add_face_packed_D(P.vertices[0], P.vertices[j - 1], P.vertices[j], u32(i));
		}
		if (CL.getTS() < 2)
		{
			Fvector v1{ -20000.f, -20000.f, -20000.f };
			Fvector v2{ -20001.f, -20001.f, -20001.f };
			Fvector v3{ -20002.f, -20002.f, -20002.f };
			CL.add_face_packed_D(v1, v2, v3, 0);
		}
		rmPortals = xr_new<CDB::MODEL>();
		rmPortals->build(CL.getV(), int(CL.getVS()), CL.getT(), int(CL.getTS()));
	}
	else
	{
		rmPortals = nullptr;
	}

	pLastSector = nullptr;

	CSector* largest_sector = nullptr;
	float largest_sector_vol = 0.0f;
	for (u32 s = 0; s < Sectors.size(); ++s)
	{
		CSector* sec = static_cast<CSector*>(Sectors[s]);
		dxRender_Visual* V = sec->root();
		const float vol = V ? V->vis.box.getvolume() : 0.0f;
		if (vol > largest_sector_vol)
		{
			largest_sector_vol = vol;
			largest_sector = sec;
		}
	}
	pOutdoorSector = largest_sector;
}

void CRender::LoadSWIs(CStreamReader* base_fs)
{
	if (!base_fs->find_chunk(fsL_SWIS))
		return;

	CStreamReader* fs = base_fs->open_chunk(fsL_SWIS);
	const u32 item_count = fs->r_u32();

	for (auto& swi : SWIs)
		xr_free(swi.sw);
	SWIs.clear_not_free();

	SWIs.resize(item_count);
	for (u32 c = 0; c < item_count; ++c)
	{
		FSlideWindowItem& swi = SWIs[c];
		swi.reserved[0] = fs->r_u32();
		swi.reserved[1] = fs->r_u32();
		swi.reserved[2] = fs->r_u32();
		swi.reserved[3] = fs->r_u32();
		swi.count = fs->r_u32();
		swi.sw = xr_alloc<FSlideWindow>(swi.count);
		fs->r(swi.sw, sizeof(FSlideWindow) * swi.count);
	}
	fs->close();
}

void CRender::Load3DFluid()
{
	if (!RImplementation.o.volumetricfog)
		return;

	string_path fn_game;
	if (FS.exist(fn_game, "$level$", "level.fog_vol"))
	{
		IReader* F = FS.r_open(fn_game);
		u16 version = F->r_u16();

		if (version == 3)
		{
			u32 cnt = F->r_u32();
			for (u32 i = 0; i < cnt; ++i)
			{
				dx103DFluidVolume* pVolume = xr_new<dx103DFluidVolume>();
				pVolume->Load("", F, 0);

				CSector* pSector = (CSector*)detectSector(pVolume->getVisData().sphere.P);
				VERIFY(pSector);

				dxRender_Visual* pRoot = pSector->root();
				VERIFY(pRoot);
				VERIFY(pRoot->getType() == MT_HIERRARHY);

				((FHierrarhyVisual*)pRoot)->children.push_back(pVolume);
			}
		}

		FS.r_close(F);
	}
}
