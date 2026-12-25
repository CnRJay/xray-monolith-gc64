#include "stdafx.h"
#include "../xrRender/DetailManager.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "dx12_buffer_utils.h"
#include "dx12_device.h"
#include "dx12_backend.h"
#include "dx12_native_rhi.h"
#include "../xrRenderPC_R5/r5_gpu_grass_cull.h"
#include "../xrRenderPC_R5/r5_native_graphics.h"
#include "../../3rd party/meshoptimizer/meshoptimizer.h"

#include <immintrin.h>

// ============================================================================
// xrRenderDX12 — 32-Byte GPU-Instanced Grass + Compute Hi-Z Culling (R4 Parity)
// ============================================================================

extern float ps_r__Detail_l_aniso;
extern float ps_r__Detail_l_ambient;
extern bool  g_svp_defer_detail_clear;

namespace
{
	enum { DETAIL_INSTANCE_SRV_SLOT = 3 };

	static xr_vector<u32> s_detailVbBase;
	static xr_vector<u32> s_detailIbBase;
	static xr_vector<CDetailManager::InstanceHW> s_stagingInstances;
	static xr_vector<SGrassBucketMetaGPU> s_gpuGrassBuckets;
	static xr_vector<u32> s_gpuGrassBucketMap;
	static xr_vector<u32> s_gpuGrassLod1BucketMap;
	static xr_vector<u32> s_gpuGrassLod1DstBase;
	static bool s_gpuGrassForceLod1 = false;

	static u32 s_prevGrassFrame = u32(-1);
	static u32 s_hw_runs_filled_frame = u32(-1);
	static float s_prevGrassTime = 0.0f;
	static Fvector4 s_prevGrassDir1{ 0, 0, 0, 0 };
	static Fvector4 s_prevGrassDir2{ 0, 0, 0, 0 };

	constexpr int quant = 16384;
	constexpr int c_hdr = 10;
	constexpr int c_size = 4;

	static_assert(sizeof(CDetailManager::InstanceHW) == CDetailManager::hw_InstanceStride,
		"InstanceHW must match hw_InstanceStride");

	static short QC_dx12(float v)
	{
		int t = iFloor(v * float(quant));
		clamp(t, -32768, 32767);
		return static_cast<short>(t & 0xffff);
	}

	static float GoToValue_dx12(float& current, float go_to)
	{
		const float diff = _abs(current - go_to);
		const float dt = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.fTimeDelta : Device.fTimeDelta;
		if (diff - dt <= 0.0f)
		{
			current = go_to;
			return 0.0f;
		}
		return current < go_to ? dt : -dt;
	}
}

void CDetailManager::hw_Load()
{
	hw_Load_Geom();
	hw_Load_Shaders();
}

u32 CDetailManager::hw_Probe_Instance_Shaders()
{
	static shared_str strInstBase("dt_instance_base");

	for (u32 o = 0; o < objects.size(); ++o)
	{
		Shader* S = objects[o]->shader._get();
		if (!S)
			continue;

		for (u32 lod_id = 0; lod_id < 2; ++lod_id)
		{
			ShaderElement* E = S->E[lod_id]._get();
			if (!E)
				continue;

			for (u32 p = 0; p < E->passes.size(); ++p)
			{
				R_constant_table* T = E->passes[p]->constants._get();
				if (!T)
					return hw_probe_no_decode;

				R_constant* C = T->get(strInstBase);
				if (!C || 0 == (C->destination & RC_dest_vertex))
					return hw_probe_no_decode;

				if (T->dt_instance_size != u16(hw_InstanceStride))
					return hw_probe_bad_record;
			}
		}
	}
	return hw_probe_ok;
}

void CDetailManager::hw_Load_Geom()
{
	if (objects.empty())
		return;

	u32 maxVerts = 0;
	u32 maxIndices = 0;
	for (u32 o = 0; o < objects.size(); ++o)
	{
		CDetail& D = *objects[o];
		maxVerts = std::max(maxVerts, D.number_vertices);
		maxIndices = std::max(maxIndices, D.number_indices);
	}
	if (maxVerts == 0 || maxIndices == 0)
		return;

	hw_BatchSize = std::max(1u, std::min(61u, 65535u / maxVerts));

	// Latch instancing path for this level (1 mesh copy vs hw_BatchSize copies)
	hw_instancing = (ps_r__detail_instancing != 0);
	if (hw_instancing)
	{
		const u32 probe = hw_Probe_Instance_Shaders();
		if (probe == hw_probe_no_decode)
		{
			hw_instancing = false;
			Msg("! [DX12 DETAILS] instancing shaders missing, legacy path");
		}
		else if (probe == hw_probe_bad_record)
		{
			hw_instancing = false;
			Msg("! [DX12 DETAILS] instance record mismatch, legacy path");
		}
		if (!hw_instancing)
		{
			// Recompile detail shaders without instancing VS redirection so objects that had been
			// routed to dt_inst_* still render cleanly on the legacy path.
			extern bool g_dt_suppress_instancing_redirect;
			const bool prevSuppress = g_dt_suppress_instancing_redirect;
			g_dt_suppress_instancing_redirect = true;
			for (u32 o = 0; o < objects.size(); ++o)
			{
				if (objects[o] && objects[o]->shader_name.size())
					objects[o]->shader.create(objects[o]->shader_name.c_str(), objects[o]->texture_name.c_str());
			}
			g_dt_suppress_instancing_redirect = prevSuppress;
		}
	}
	hw_overflow_logged = false;
	hw_obj_smap_ok.clear();

	// Allocate DX12 instance buffer BEFORE building hw_VB/hw_IB so an OOM cleanly falls back
	// to batched legacy VB/IB and non-redirected shaders instead of leaving 1-copy geometry.
	if (hw_instancing)
	{
		const u32 grid = u32(iCeil(dm_slot_size / ps_r__Detail_density)) + 1;
		const u32 cells = grid * grid;
		double items_total = 0.0;
		u32 slots_used = 0;
		const u32 slot_count = dtSlots ? (dtH.size_x * dtH.size_z) : 0;
		for (u32 i = 0; i < slot_count; ++i)
		{
			DetailSlot& DS = dtSlots[i];
			double cover = 0.0;
			for (int p = 0; p < dm_obj_in_slot; ++p)
			{
				if (DS.r_id(p) == DetailSlot::ID_Empty) continue;
				const DetailPalette& pal = DS.palette[p];
				cover += double(pal.a0 + pal.a1 + pal.a2 + pal.a3) / 60.0;
			}
			if (cover <= 0.0) continue;
			items_total += cover * double(cells);
			++slots_used;
		}
		const double per_slot = slots_used ? (items_total / double(slots_used)) : 0.0;
		double want = ceil(1.15 * double(dm_cache_size) * 0.997 * per_slot);
		if (want < double(1 << 18)) want = double(1 << 18);
		if (want > double(1 << 20)) want = double(1 << 20);
		hw_instance_cap = u32(want);

		auto* buf = new xrDX12::CDx12NativeBuffer();
		if (buf->CreateStructured("R5_DetailInstanceBuf", hw_instance_cap, hw_InstanceStride, false))
		{
			hw_instanceBuf_dx12 = buf;
			s_stagingInstances.reserve(std::min(hw_instance_cap, 262144u));
			hw_frame_filled = u32(-1);
			Msg("* [DX12 DETAILS] InstanceBuf(%uK), stride(%u), cap(%u), slot_avg(%.1f), slots(%u), shaders(ok)",
				(hw_instance_cap * hw_InstanceStride) / 1024u, u32(hw_InstanceStride), hw_instance_cap, per_slot, slots_used);
		}
		else
		{
			delete buf;
			hw_instanceBuf_dx12 = nullptr;
			hw_instance_cap = 0;
			hw_instancing = false;
			Msg("! [DX12 DETAILS] Failed to allocate instance StructuredBuffer, falling back to legacy path");

			extern bool g_dt_suppress_instancing_redirect;
			const bool prevSuppress = g_dt_suppress_instancing_redirect;
			g_dt_suppress_instancing_redirect = true;
			for (u32 o = 0; o < objects.size(); ++o)
			{
				if (objects[o] && objects[o]->shader_name.size())
					objects[o]->shader.create(objects[o]->shader_name.c_str(), objects[o]->texture_name.c_str());
			}
			g_dt_suppress_instancing_redirect = prevSuppress;
		}
	}
	const u32 dwCopies = hw_instancing ? 1u : hw_BatchSize;

	u32 totalVerts = 0;
	u32 totalIndices = 0;
	for (u32 o = 0; o < objects.size(); ++o)
	{
		totalVerts += objects[o]->number_vertices * dwCopies;
		totalIndices += objects[o]->number_indices * dwCopies;
	}

	// Build auto-simplified LOD1 index ranges for heavy detail meshes (>= 24 tris) under instancing.
	// Reuses LOD0 vertices in hw_VB and appends LOD1 indices after all LOD0 indices in hw_IB.
	hw_obj_lod1.assign(objects.size(), DetailLod1{});
	xr_vector<xr_vector<u16>> lod1IndicesPerObj;
	u32 totalLod1Indices = 0;
	if (hw_instancing)
	{
		lod1IndicesPerObj.resize(objects.size());
		u32 lod1Count = 0;
		u32 lod0TrisTotal = 0;
		u32 lod1TrisTotal = 0;
		const float uvWeights[2] = { 0.5f, 0.5f };

		for (u32 o = 0; o < objects.size(); ++o)
		{
			const CDetail& D = *objects[o];
			if (D.number_indices < 72 || D.number_vertices < 12)
				continue;

			const u32 targetIdx = _max<u32>(36u, ((D.number_indices * 3u) / 10u / 3u) * 3u);
			xr_vector<u32> srcIdx(D.number_indices);
			for (u32 i = 0; i < D.number_indices; ++i)
				srcIdx[i] = D.indices[i];

			xr_vector<u32> dstIdx(D.number_indices);
			size_t simplified = meshopt_simplifyWithAttributes(
				dstIdx.data(),
				srcIdx.data(),
				D.number_indices,
				&D.vertices[0].P.x,
				D.number_vertices,
				sizeof(CDetail::fvfVertexIn),
				&D.vertices[0].u,
				sizeof(CDetail::fvfVertexIn),
				uvWeights,
				2,
				nullptr,
				targetIdx,
				0.08f,
				0,
				nullptr);

			if (simplified > (D.number_indices * 65u) / 100u)
			{
				xr_vector<u32> prunedIdx(D.number_indices);
				const size_t pruned = meshopt_simplifyWithAttributes(
					prunedIdx.data(),
					srcIdx.data(),
					D.number_indices,
					&D.vertices[0].P.x,
					D.number_vertices,
					sizeof(CDetail::fvfVertexIn),
					&D.vertices[0].u,
					sizeof(CDetail::fvfVertexIn),
					uvWeights,
					2,
					nullptr,
					targetIdx,
					0.12f,
					meshopt_SimplifyPrune,
					nullptr);
				if (pruned >= 9 && pruned < simplified)
				{
					dstIdx.swap(prunedIdx);
					simplified = pruned;
				}
			}

			if (simplified >= 9 && simplified <= (D.number_indices * 70u) / 100u)
			{
				xr_vector<u32> optIdx(simplified);
				meshopt_optimizeVertexCache(optIdx.data(), dstIdx.data(), simplified, D.number_vertices);

				lod1IndicesPerObj[o].resize(simplified);
				for (size_t i = 0; i < simplified; ++i)
					lod1IndicesPerObj[o][i] = u16(optIdx[i]);

				const u32 lod0Tris = D.number_indices / 3u;
				const float switchDist = (lod0Tris >= 150u)
					? clampr(16.f + D.bv_sphere.R * 8.f, 16.f, 26.f)
					: clampr(24.f + D.bv_sphere.R * 10.f, 24.f, 38.f);

				hw_obj_lod1[o].startIndex = totalIndices + totalLod1Indices;
				hw_obj_lod1[o].indexCount = u32(simplified);
				hw_obj_lod1[o].distSq = switchDist * switchDist;
				totalLod1Indices += u32(simplified);
				++lod1Count;
				lod0TrisTotal += lod0Tris;
				lod1TrisTotal += u32(simplified) / 3u;
			}
		}

		if (lod1Count > 0)
			Msg("* [DX12 DETAILS] Auto-LOD1: %u/%u heavy meshes simplified (%u -> %u tris total)",
			    lod1Count, u32(objects.size()), lod0TrisTotal, lod1TrisTotal);
	}

#pragma pack(push, 1)
	struct vertHW
	{
		float x, y, z;
		short u, v, t, mid;
	};
#pragma pack(pop)

	static D3DVERTEXELEMENT9 dwDecl[] =
	{
		{ 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 0, 12, D3DDECLTYPE_SHORT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		D3DDECL_END()
	};

	xr_vector<vertHW> verts(totalVerts);
	xr_vector<u16> indices(totalIndices + totalLod1Indices);

	s_detailVbBase.resize(objects.size());
	s_detailIbBase.resize(objects.size());

	u32 vOffset = 0;
	u32 iOffset = 0;
	for (u32 o = 0; o < objects.size(); ++o)
	{
		CDetail& D = *objects[o];
		s_detailVbBase[o] = vOffset;
		s_detailIbBase[o] = iOffset;

		const float heightSpan = std::max(D.bv_bb.max.y - D.bv_bb.min.y, 0.001f);
		for (u32 b = 0; b < dwCopies; ++b)
		{
			const short midVal = static_cast<short>(b * c_size);
			for (u32 v = 0; v < D.number_vertices; ++v)
			{
				vertHW& dst = verts[vOffset + b * D.number_vertices + v];
				const CDetail::fvfVertexIn& src = D.vertices[v];
				dst.x = src.P.x;
				dst.y = src.P.y;
				dst.z = src.P.z;
				dst.u = QC_dx12(src.u);
				dst.v = QC_dx12(src.v);
				dst.t = QC_dx12(src.P.y / heightSpan);
				dst.mid = midVal;
			}
			for (u32 idx = 0; idx < D.number_indices; ++idx)
			{
				indices[iOffset + b * D.number_indices + idx] = static_cast<u16>(D.indices[idx] + b * D.number_vertices);
			}
		}

		vOffset += D.number_vertices * dwCopies;
		iOffset += D.number_indices * dwCopies;
	}
	if (totalLod1Indices > 0)
	{
		for (u32 o = 0; o < objects.size(); ++o)
		{
			const xr_vector<u16>& lod1 = lod1IndicesPerObj[o];
			if (!lod1.empty())
			{
				CopyMemory(&indices[iOffset], lod1.data(), lod1.size() * sizeof(u16));
				iOffset += u32(lod1.size());
			}
		}
	}

	R_CHK(dx10BufferUtils::CreateVertexBuffer(&hw_VB, verts.data(), static_cast<UINT>(verts.size() * sizeof(vertHW))));
	R_CHK(dx10BufferUtils::CreateIndexBuffer(&hw_IB, indices.data(), static_cast<UINT>(indices.size() * sizeof(u16))));
	hw_Geom.create(dwDecl, hw_VB, hw_IB);

	if (hw_instancing)
	{
		hw_inst_base.assign(3 * objects.size(), 0);
		hw_inst_count.assign(3 * objects.size(), 0);
		hw_run_base.assign(3 * objects.size(), 0);
		hw_run_count.assign(3 * objects.size(), 0);
		hw_obj_smap_ok.assign(objects.size(), 0);
		{
			static shared_str strInstBase("dt_instance_base");
			for (u32 o = 0; o < objects.size(); ++o)
			{
				Shader* S = objects[o]->shader._get();
				ShaderElement* Esm = S ? S->E[2]._get() : nullptr;
				if (!Esm || Esm->passes.empty())
					continue;
				bool ok = true;
				for (u32 p = 0; p < Esm->passes.size(); ++p)
				{
					R_constant_table* T = Esm->passes[p]->constants._get();
					R_constant* C = T ? T->get(strInstBase) : nullptr;
					if (!T || !C || 0 == (C->destination & RC_dest_vertex) || T->dt_instance_size != u16(hw_InstanceStride))
					{
						ok = false;
						break;
					}
				}
				hw_obj_smap_ok[o] = ok ? 1 : 0;
			}
		}
		m_res_obj_radii.resize(objects.size());
		for (u32 o = 0; o < objects.size(); ++o)
			m_res_obj_radii[o] = objects[o]->bv_sphere.R;
	}
}

void CDetailManager::hw_Load_Shaders()
{
	// Shaders are already created per-object in CDetail::Load()
}

void CDetailManager::hw_Unload()
{
	hw_Geom.destroy();
	_RELEASE(hw_IB);
	_RELEASE(hw_VB);
	if (hw_instanceBuf_dx12)
	{
		auto* buf = static_cast<xrDX12::CDx12NativeBuffer*>(hw_instanceBuf_dx12);
		buf->Destroy();
		delete buf;
		hw_instanceBuf_dx12 = nullptr;
	}
	hw_inst_base.clear();
	hw_inst_count.clear();
	hw_obj_lod1.clear();
	hw_obj_smap_ok.clear();
	m_res_obj_radii.clear();
	m_gpu_resident_enabled = false;
	m_res_frame_active = false;
	m_gpu_cull_frame_active = false;
	gpu_PoolReset();
	CGpuGrassCuller::Instance().ResetResidentPool();
	m_gpu_pool_reset_pending = false;
	hw_run_base.clear();
	hw_run_count.clear();
	hw_run_slots.clear();
	hw_run_frustum = nullptr;
	hw_run_site = hw_run_site_none;
	hw_instance_cap = 0;
	hw_frame_filled = u32(-1);
	s_hw_runs_filled_frame = u32(-1);
	s_stagingInstances.clear();
}

void CDetailManager::hw_Fill_Instances()
{
	auto* instBuf = static_cast<xrDX12::CDx12NativeBuffer*>(hw_instanceBuf_dx12);
	if (!instBuf || !instBuf->IsValid())
		return;

	s_stagingInstances.clear();

	const u32 nObj = (u32)objects.size();
	u32 instTotal = 0;
	BOOL bOverflow = FALSE;
	const bool on_rt = CRenderThread::IsOnRenderThread();
	const float r_value = on_rt ? Device.m_rt_view.fTimeDelta : Device.fTimeDelta;
	const bool runs = (ps_r__sun_grass_runs || ps_r__sun_grass_cull || ps_r__svp_grass_cull);
	hw_run_slots.clear();
	if (!runs)
	{
		std::fill(hw_run_base.begin(), hw_run_base.end(), 0u);
		std::fill(hw_run_count.begin(), hw_run_count.end(), 0u);
	}

	for (u32 vid = 0; vid < 3; ++vid)
	{
		vis_list& list = m_visibles[vid];
		for (u32 O = 0; O < nObj; ++O)
		{
			hw_inst_base[vid * nObj + O] = instTotal;
			if (runs)
				hw_run_base[vid * nObj + O] = (u32)hw_run_slots.size();

			xr_vector<SlotItemVec*>& vis = list[O];
			for (auto _vI = vis.begin(), _vE = vis.end(); _vI != _vE; ++_vI)
			{
				SlotItemVec* items = *_vI;
				u32 slot_entry = u32(-1);
				if (runs && !items->empty())
				{
					SlotSphere sph;
					sph.center = items->front()->position;
					sph.radius = items->front()->radius;
					sph.inst_first = instTotal;
					sph.inst_count = 0;
					slot_entry = (u32)hw_run_slots.size();
					hw_run_slots.push_back(sph);
				}

				SlotItem** _iI = items->data();
				SlotItem** _iE = _iI + items->size();
				for (; _iI != _iE; ++_iI)
				{
					if (_iI + 2 < _iE)
						_mm_prefetch(reinterpret_cast<const char*>(_iI[2]), _MM_HINT_T0);

					SlotItem& Instance = **_iI;

					if (Instance.alpha != Instance.alpha_target)
					{
						const float diff = Instance.alpha_target - Instance.alpha;
						if (_abs(diff) <= r_value)
							Instance.alpha = Instance.alpha_target;
						else
							Instance.alpha += (diff > 0.f) ? r_value : -r_value;
						Instance.hw_packed.alpha = dm_unorm16(Instance.alpha);
					}

					if (Instance.alpha <= 0.f)
						break;

					if (instTotal >= hw_instance_cap)
					{
						bOverflow = TRUE;
						break;
					}

					s_stagingInstances.push_back(Instance.hw_packed);
					++instTotal;
				}

				if (slot_entry != u32(-1))
					hw_run_slots[slot_entry].inst_count = instTotal - hw_run_slots[slot_entry].inst_first;
				if (instTotal >= hw_instance_cap)
					break;
			}

			hw_inst_count[vid * nObj + O] = instTotal - hw_inst_base[vid * nObj + O];
			if (runs)
				hw_run_count[vid * nObj + O] = (u32)hw_run_slots.size() - hw_run_base[vid * nObj + O];

			if (!vis.empty())
				vis.clear_not_free();
		}
	}

	if (instTotal > 0)
	{
		auto& dev = xrDX12::CDx12Device::Instance();
		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		if (dev.IsFrameActive() && cmd)
		{
			instBuf->UploadData(cmd, dev.GetFrameIndex(), s_stagingInstances.data(),
				uint64_t(instTotal) * sizeof(InstanceHW));
			instBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		}
	}

	if (bOverflow && !hw_overflow_logged)
	{
		hw_overflow_logged = true;
		Msg("! [DX12 DETAILS] instance buffer overflow, cap(%u) - some grass dropped", hw_instance_cap);
	}

	hw_frame_filled = on_rt ? Device.m_rt_view.dwFrame : Device.dwFrame;
	s_hw_runs_filled_frame = runs ? hw_frame_filled : u32(-1);
}

void CDetailManager::hw_Run_Begin(const CFrustum* F, u32 cascade)
{
	if (!hw_instancing)
		return;
	VERIFY(hw_run_frustum == nullptr);
	hw_run_frustum = F;
	hw_run_site = hw_run_site_sun;
	hw_run_cascade = cascade;
	hw_run_tested = hw_run_kept = hw_run_runs = hw_run_max = 0;
	hw_run_dropped = hw_run_draws = 0;
}

void CDetailManager::hw_Run_Begin_Scope(Fmatrix& full_xform)
{
	if (!hw_instancing || !ps_r__svp_grass_cull)
		return;
	VERIFY(hw_run_frustum == nullptr);
	hw_run_frustum_own.CreateFromMatrix(full_xform, FRUSTUM_P_LRTB + FRUSTUM_P_FAR);
	hw_run_frustum = &hw_run_frustum_own;
	hw_run_site = hw_run_site_svp;
	hw_run_cascade = 0;
	hw_run_tested = hw_run_kept = hw_run_runs = hw_run_max = 0;
	hw_run_dropped = hw_run_draws = 0;
}

void CDetailManager::hw_Run_End()
{
	if (!hw_run_frustum)
		return;
	const u32 site = hw_run_site;
	const bool sun = (site == hw_run_site_sun) && (ps_r__sun_grass_runs || ps_r__sun_grass_cull);
	const bool svp = (site == hw_run_site_svp) && ps_r__svp_grass_cull;
	hw_run_frustum = nullptr;
	hw_run_site = hw_run_site_none;

	if (svp && hw_run_dropped)
		svp_ledger_grass_cull = 1;

	if (ps_r__svp_stats && svp)
	{
		svp_stats_grass_svp_slots += hw_run_tested;
		svp_stats_grass_svp_keep += hw_run_kept;
		svp_stats_grass_svp_runs += hw_run_runs;
		svp_stats_grass_svp_drop += hw_run_dropped;
		svp_stats_grass_svp_draws += hw_run_draws;
		if (hw_run_max > svp_stats_grass_svp_run_max)
			svp_stats_grass_svp_run_max = hw_run_max;
	}

	if (!sun)
		return;

	if (ps_r__svp_stats)
	{
		svp_stats_grass_slots += hw_run_tested;
		svp_stats_grass_keep += hw_run_kept;
		svp_stats_grass_runs += hw_run_runs;
		svp_stats_grass_drop += hw_run_dropped;
		svp_stats_grass_draws += hw_run_draws;
		if (hw_run_max > svp_stats_grass_run_max)
			svp_stats_grass_run_max = hw_run_max;
	}
}

void CDetailManager::hw_Render(light* L)
{
	if (!hw_Geom || objects.empty())
		return;

	PROF_EVENT("CDetailManager::hw_Render");
	const bool on_rt = CRenderThread::IsOnRenderThread();
	const u32 cur_frame = on_rt ? Device.m_rt_view.dwFrame : Device.dwFrame;
	const float time_global = on_rt ? Device.m_rt_view.fTimeGlobal : Device.fTimeGlobal;

	float fDelta = time_global - m_global_time_old;
	if (fDelta < 0.0f || fDelta > 1.0f) fDelta = 0.03f;
	m_global_time_old = time_global;

	m_time_rot_1 += (PI_MUL_2 * fDelta / std::max(swing_current.rot1, 0.01f));
	m_time_rot_2 += (PI_MUL_2 * fDelta / std::max(swing_current.rot2, 0.01f));
	m_time_pos += fDelta * swing_current.speed;

	Fvector4 dir1, dir2;
	dir1.set(_sin(m_time_rot_1), 0.0f, _cos(m_time_rot_1), 0.0f).normalize().mul(swing_current.amp1);
	dir2.set(_sin(m_time_rot_2), 0.0f, _cos(m_time_rot_2), 0.0f).normalize().mul(swing_current.amp2);

	auto* instBuf = static_cast<xrDX12::CDx12NativeBuffer*>(hw_instanceBuf_dx12);

	// Drain newly decompressed resident blocks and latch per-frame culling mode ONCE per frame
	// so live console cvar changes mid-frame under r__mt_decouple cannot desync multi-pass hw_Render.
	if (hw_instancing && instBuf && hw_frame_filled != cur_frame)
	{
		if (m_gpu_pool_reset_pending)
		{
			xrCriticalSectionGuard guard(&m_gpu_pool_lock);
			if (m_gpu_pool_reset_pending)
			{
				CGpuGrassCuller::Instance().ResetResidentPool();
				m_gpu_pool_reset_pending = false;
			}
		}

		bool resUploadsOk = true;
		if (m_res_snapshot_valid && !objects.empty())
		{
			gpu_PoolRetireUpTo(cur_frame);

			xr_vector<SResidentBlockUpload> uploads;
			u32 requiredBlocks = 0;
			{
				xrCriticalSectionGuard guard(&m_gpu_pool_lock);
				if (!m_gpu_pending_uploads.empty())
					uploads.swap(m_gpu_pending_uploads);
				requiredBlocks = m_gpu_pool_block_next;
			}
			if (!uploads.empty() || requiredBlocks > 0)
			{
				xr_vector<SResidentBlockUpload> failedUploads;
				resUploadsOk = CGpuGrassCuller::Instance().UploadResidentBlocks(
					uploads.data(), u32(uploads.size()), requiredBlocks, &failedUploads);
				if (!resUploadsOk && !failedUploads.empty())
				{
					xrCriticalSectionGuard guard(&m_gpu_pool_lock);
					if (!m_gpu_pool_reset_pending)
						m_gpu_pending_uploads.insert(m_gpu_pending_uploads.begin(), failedUploads.begin(), failedUploads.end());
				}
			}
		}

		m_res_frame_active = (m_res_snapshot_valid && resUploadsOk && !objects.empty());
		m_gpu_cull_frame_active = m_res_frame_active || (ps_r4_gpu_grass_cull && !objects.empty());
		Device.Statistic->RenderDUMP_DT_Count = 0;

		if (m_res_frame_active)
		{
			hw_frame_filled = cur_frame;
		}
		else if (!m_res_snapshot_valid)
		{
			hw_Fill_Instances();
		}
		else
		{
			hw_inst_count.assign(3u * objects.size(), 0u);
			hw_frame_filled = cur_frame;
		}
	}

	// GPU-driven DX12 Compute Frustum + Distance + Dither + Previous-Frame Hi-Z Grass Culling + Auto-LOD1
	s_gpuGrassForceLod1 = false;
	if (m_res_frame_active)
	{
		const u32 nObj = (u32)objects.size();
		const u32 totalSlots = 3u * nObj;
		s_gpuGrassBuckets.clear();
		s_gpuGrassBucketMap.assign(totalSlots, u32(-1));
		s_gpuGrassLod1BucketMap.assign(totalSlots, u32(-1));
		s_gpuGrassLod1DstBase.assign(totalSlots, 0u);
		hw_inst_base.assign(totalSlots, 0u);
		hw_inst_count.assign(totalSlots, 0u);

		if (!m_res_active_blocks.empty() && m_res_bucket_max_counts.size() == totalSlots && m_res_obj_radii.size() == nObj)
		{
			xr_vector<u32> objVOff(nObj, 0u);
			xr_vector<u32> objIOff(nObj, 0u);
			u32 vo = 0, io = 0;
			for (u32 O = 0; O < nObj; ++O)
			{
				objVOff[O] = vo;
				objIOff[O] = io;
				vo += objects[O]->number_vertices;
				io += objects[O]->number_indices;
			}

			const bool isSmap = (RImplementation.phase == CRender::PHASE_SMAP);
			const bool isSvp = Device.m_SecondViewport.IsSVPFrame();
			const bool enableLod1 = (ps_r4_gpu_grass_lod != 0) && (hw_obj_lod1.size() == nObj);
			const float svpDistMul = isSvp ? 4.0f : 1.0f;
			s_gpuGrassForceLod1 = enableLod1 && isSmap;
			const u32 vidStart = isSmap ? 1u : 0u;

			u32 dstCursor = 0;
			for (u32 vid = vidStart; vid < 3u; ++vid)
			{
				for (u32 O = 0; O < nObj; ++O)
				{
					const u32 slot = vid * nObj + O;
					const u32 maxCnt = m_res_bucket_max_counts[slot];
					if (maxCnt == 0)
						continue;

					const bool directLod1 = s_gpuGrassForceLod1 && hw_obj_lod1[O].indexCount > 0;
					SGrassBucketMetaGPU meta{};
					meta.srcBase = 0u;
					meta.srcCount = maxCnt;
					meta.dstBase = dstCursor;
					meta.indexCount = directLod1 ? hw_obj_lod1[O].indexCount : objects[O]->number_indices;
					meta.startIndex = directLod1 ? hw_obj_lod1[O].startIndex : objIOff[O];
					meta.baseVertex = objVOff[O];
					meta.lod1Bucket = u32(-1);
					meta.lod1DistSq = 0.0f;

					hw_inst_base[slot] = dstCursor;
					hw_inst_count[slot] = maxCnt;
					s_gpuGrassBucketMap[slot] = (u32)s_gpuGrassBuckets.size();
					s_gpuGrassBuckets.push_back(meta);
					dstCursor += maxCnt;
				}
			}

			const u32 primaryBucketCount = (u32)s_gpuGrassBuckets.size();
			if (enableLod1 && !s_gpuGrassForceLod1 && primaryBucketCount > 0)
			{
				for (u32 vid = vidStart; vid < 3u; ++vid)
				{
					for (u32 O = 0; O < nObj; ++O)
					{
						const DetailLod1& lod1 = hw_obj_lod1[O];
						if (lod1.indexCount == 0)
							continue;
						const u32 slot = vid * nObj + O;
						const u32 bIdx = s_gpuGrassBucketMap[slot];
						if (bIdx == u32(-1))
							continue;

						const u32 lod1Idx = (u32)s_gpuGrassBuckets.size();
						SGrassBucketMetaGPU lod1Meta{};
						lod1Meta.srcBase = u32(-1);
						lod1Meta.srcCount = s_gpuGrassBuckets[bIdx].srcCount;
						lod1Meta.dstBase = dstCursor;
						lod1Meta.indexCount = lod1.indexCount;
						lod1Meta.startIndex = lod1.startIndex;
						lod1Meta.baseVertex = s_gpuGrassBuckets[bIdx].baseVertex;
						lod1Meta.lod1Bucket = u32(-1);
						lod1Meta.lod1DistSq = 0.0f;

						s_gpuGrassBuckets[bIdx].lod1Bucket = lod1Idx;
						s_gpuGrassBuckets[bIdx].lod1DistSq = lod1.distSq * svpDistMul;
						s_gpuGrassLod1BucketMap[slot] = lod1Idx;
						s_gpuGrassLod1DstBase[slot] = dstCursor;
						dstCursor += lod1Meta.srcCount;
						s_gpuGrassBuckets.push_back(lod1Meta);
					}
				}
			}

			bool dispatched = false;
			if (primaryBucketCount > 0 && dstCursor > 0)
			{
				Fmatrix cullVP;
				cullVP.mul(RCache.get_xform_project(), RCache.get_xform_view());
				const Fvector& camPos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
				Fvector4 fadeParams;
				if (fade_distance <= -1.0f)
					fadeParams.set(2.f, 0.f, light_position.x, light_position.z);
				else
					fadeParams.set(1.f, fade_distance, 0.f, 0.f);

				Fvector4 ssaParams;
				ssaParams.set(m_res_ssa_discard, m_res_ssa_cheap, m_res_fade_start_ssa, m_res_ssa_discard_exp);

				const bool isMainGbuf = (RImplementation.phase == CRender::PHASE_NORMAL &&
					!isSvp && L == nullptr);
				CNativeGraphics* ng = (isMainGbuf && ps_r4_gpu_grass_hiz && ps_r4_native_graphics && RImplementation.Target)
					? RImplementation.Target->m_native_gfx : nullptr;
				const bool hasPrevHiZ = (ng != nullptr && ng->HasPrevHiZ());

				dispatched = CGpuGrassCuller::Instance().DispatchResident(
					m_res_active_blocks.data(),
					u32(m_res_active_blocks.size()),
					s_gpuGrassBucketMap.data(),
					nObj,
					m_res_obj_radii.data(),
					_max(hw_instance_cap, dstCursor),
					s_gpuGrassBuckets.data(),
					(u32)s_gpuGrassBuckets.size(),
					primaryBucketCount,
					cullVP,
					camPos,
					fadeParams,
					ssaParams,
					m_res_no_scale,
					hasPrevHiZ ? ng->GetHiZSrvBind() : xrDX12::NativePass::SSrvBind::Null(),
					hasPrevHiZ ? ng->GetPrevView() : Fidentity,
					hasPrevHiZ ? ng->GetPrevProj() : Fidentity,
					hasPrevHiZ ? ng->GetPrevViewProj() : Fidentity,
					hasPrevHiZ ? ng->GetWidth() : 0u,
					hasPrevHiZ ? ng->GetHeight() : 0u,
					hasPrevHiZ ? ng->GetHiZMipCount() : 0u,
					hasPrevHiZ,
					isMainGbuf && (ps_r4_dithered_lod != 0),
					s_gpuGrassForceLod1);
			}
			if (!dispatched)
				hw_inst_count.assign(totalSlots, 0u);
		}
	}
	else if (m_gpu_cull_frame_active && instBuf && instBuf->IsValid())
	{
		const u32 nObj = (u32)objects.size();
		const u32 totalSlots = 3u * nObj;
		s_gpuGrassBuckets.clear();
		s_gpuGrassBucketMap.assign(totalSlots, u32(-1));
		s_gpuGrassLod1BucketMap.assign(totalSlots, u32(-1));
		s_gpuGrassLod1DstBase.assign(totalSlots, 0u);

		xr_vector<u32> objVOff(nObj, 0u);
		xr_vector<u32> objIOff(nObj, 0u);
		u32 vo = 0, io = 0;
		for (u32 O = 0; O < nObj; ++O)
		{
			objVOff[O] = vo;
			objIOff[O] = io;
			vo += objects[O]->number_vertices;
			io += objects[O]->number_indices;
		}

		const bool isSmap = (RImplementation.phase == CRender::PHASE_SMAP);
		const bool isSvp = Device.m_SecondViewport.IsSVPFrame();
		const bool enableLod1 = (ps_r4_gpu_grass_lod != 0) && (hw_obj_lod1.size() == nObj);
		const float svpDistMul = isSvp ? 4.0f : 1.0f;
		s_gpuGrassForceLod1 = enableLod1 && isSmap;
		const u32 vidStart = isSmap ? 1u : 0u;

		u32 totalInstances = 0;
		for (u32 vid = vidStart; vid < 3u; ++vid)
		{
			for (u32 O = 0; O < nObj; ++O)
			{
				const u32 slot = vid * nObj + O;
				const u32 cnt = hw_inst_count[slot];
				if (cnt == 0)
					continue;
				const u32 base = hw_inst_base[slot];
				const u32 end = base + cnt;
				if (end > totalInstances)
					totalInstances = end;

				const bool directLod1 = s_gpuGrassForceLod1 && hw_obj_lod1[O].indexCount > 0;
				SGrassBucketMetaGPU meta{};
				meta.srcBase = base;
				meta.srcCount = cnt;
				meta.dstBase = base;
				meta.indexCount = directLod1 ? hw_obj_lod1[O].indexCount : objects[O]->number_indices;
				meta.startIndex = directLod1 ? hw_obj_lod1[O].startIndex : objIOff[O];
				meta.baseVertex = objVOff[O];
				meta.lod1Bucket = u32(-1);
				meta.lod1DistSq = 0.0f;
				s_gpuGrassBucketMap[slot] = (u32)s_gpuGrassBuckets.size();
				s_gpuGrassBuckets.push_back(meta);
			}
		}

		const u32 primaryBucketCount = (u32)s_gpuGrassBuckets.size();
		u32 dstCursor = totalInstances;

		if (enableLod1 && !s_gpuGrassForceLod1 && primaryBucketCount > 0)
		{
			for (u32 vid = vidStart; vid < 3u; ++vid)
			{
				for (u32 O = 0; O < nObj; ++O)
				{
					const DetailLod1& lod1 = hw_obj_lod1[O];
					if (lod1.indexCount == 0)
						continue;
					const u32 slot = vid * nObj + O;
					const u32 bIdx = s_gpuGrassBucketMap[slot];
					if (bIdx == u32(-1))
						continue;

					const u32 lod1Idx = (u32)s_gpuGrassBuckets.size();
					SGrassBucketMetaGPU lod1Meta{};
					lod1Meta.srcBase = u32(-1);
					lod1Meta.srcCount = s_gpuGrassBuckets[bIdx].srcCount;
					lod1Meta.dstBase = dstCursor;
					lod1Meta.indexCount = lod1.indexCount;
					lod1Meta.startIndex = lod1.startIndex;
					lod1Meta.baseVertex = s_gpuGrassBuckets[bIdx].baseVertex;
					lod1Meta.lod1Bucket = u32(-1);
					lod1Meta.lod1DistSq = 0.0f;

					s_gpuGrassBuckets[bIdx].lod1Bucket = lod1Idx;
					s_gpuGrassBuckets[bIdx].lod1DistSq = lod1.distSq * svpDistMul;
					s_gpuGrassLod1BucketMap[slot] = lod1Idx;
					s_gpuGrassLod1DstBase[slot] = dstCursor;
					dstCursor += lod1Meta.srcCount;
					s_gpuGrassBuckets.push_back(lod1Meta);
				}
			}
		}

		if (totalInstances > 0 && primaryBucketCount > 0)
		{
			Fmatrix cullVP;
			cullVP.mul(RCache.get_xform_project(), RCache.get_xform_view());
			const Fvector& camPos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
			Fvector4 fadeParams;
			if (fade_distance <= -1.0f)
				fadeParams.set(2.f, 0.f, light_position.x, light_position.z);
			else
				fadeParams.set(1.f, fade_distance, 0.f, 0.f);

			const bool isMainGbuf = (RImplementation.phase == CRender::PHASE_NORMAL &&
				!isSvp && L == nullptr);
			CNativeGraphics* ng = (isMainGbuf && ps_r4_gpu_grass_hiz && ps_r4_native_graphics && RImplementation.Target)
				? RImplementation.Target->m_native_gfx : nullptr;
			const bool hasPrevHiZ = (ng != nullptr && ng->HasPrevHiZ());

			CGpuGrassCuller::Instance().Dispatch(
				*instBuf,
				totalInstances,
				_max(hw_instance_cap, dstCursor),
				s_gpuGrassBuckets.data(),
				(u32)s_gpuGrassBuckets.size(),
				primaryBucketCount,
				cullVP,
				camPos,
				fadeParams,
				hasPrevHiZ ? ng->GetHiZSrvBind() : xrDX12::NativePass::SSrvBind::Null(),
				hasPrevHiZ ? ng->GetPrevView() : Fidentity,
				hasPrevHiZ ? ng->GetPrevProj() : Fidentity,
				hasPrevHiZ ? ng->GetPrevViewProj() : Fidentity,
				hasPrevHiZ ? ng->GetWidth() : 0u,
				hasPrevHiZ ? ng->GetHeight() : 0u,
				hasPrevHiZ ? ng->GetHiZMipCount() : 0u,
				hasPrevHiZ,
				isMainGbuf && (ps_r4_dithered_lod != 0),
				s_gpuGrassForceLod1);
		}
	}

	// Bind geometry AFTER compute dispatch (ResetRCacheAfterNativePass clears cached IA/VS/PS)
	RCache.set_CullMode(CULL_NONE);
	RCache.set_xform_world(Fidentity);
	RCache.set_Geometry(hw_Geom);

	const float scale = 1.0f / float(quant);
	Fvector4 consts{ scale, scale, ps_r__Detail_l_aniso, ps_r__Detail_l_ambient };
	Fvector4 wave, prev_wave;

	// Wave 0
	wave.set(1.0f / 5.0f, 1.0f / 7.0f, 1.0f / 3.0f, m_time_pos);
	prev_wave.set(1.0f / 5.0f, 1.0f / 7.0f, 1.0f / 3.0f, s_prevGrassTime);
	hw_Render_dump(consts, wave.div(PI_MUL_2), dir1, prev_wave.div(PI_MUL_2), s_prevGrassDir1, 1, 0, L);

	// Wave 1
	wave.set(1.0f / 3.0f, 1.0f / 7.0f, 1.0f / 5.0f, m_time_pos);
	prev_wave.set(1.0f / 3.0f, 1.0f / 7.0f, 1.0f / 5.0f, s_prevGrassTime);
	hw_Render_dump(consts, wave.div(PI_MUL_2), dir2, prev_wave.div(PI_MUL_2), s_prevGrassDir2, 2, 0, L);

	// Still
	consts.set(scale, scale, scale, 1.0f);
	hw_Render_dump(consts, wave.div(PI_MUL_2), dir2, prev_wave.div(PI_MUL_2), s_prevGrassDir2, 0, 1, L);

	if (s_prevGrassFrame != cur_frame)
	{
		s_prevGrassFrame = cur_frame;
		s_prevGrassTime = m_time_pos;
		s_prevGrassDir1.set(dir1);
		s_prevGrassDir2.set(dir2);
	}

	CGpuGrassCuller::Instance().EndPass();
	RCache.set_CullMode(CULL_CCW);
}

void CDetailManager::hw_Render_dump(const Fvector4& consts, const Fvector4& wave, const Fvector4& wind,
                                    const Fvector4& prev_wave, const Fvector4& prev_wind,
                                    u32 var_id, u32 lod_id, light* L)
{
	if (RImplementation.phase == CRender::PHASE_SMAP && var_id == 0)
		return;

	static shared_str strConsts("consts");
	static shared_str strWave("wave");
	static shared_str strDir2D("dir2D");
	static shared_str strArray("array");
	static shared_str strXForm("xform");
	static shared_str strWavePrev("wave_prev");
	static shared_str strDir2DPrev("dir2D_prev");
	static shared_str strPrevPos("benders_prevpos");
	static shared_str strPos("benders_pos");
	static shared_str strGrassSetup("benders_setup");
	static shared_str strExData("exdata");
	static shared_str strGrassAlign("grass_align");

	const bool on_rt = CRenderThread::IsOnRenderThread();
	const bool use_snap = Device.m_rt_env.valid;
	const Fvector& cam_pos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
	const Fmatrix& full_xform = on_rt ? Device.m_rt_view.mFullTransform : Device.mFullTransform;
	IGame_Persistent::grass_data& GData = g_pGamePersistent->grass_shader_data;
	Fvector4 player_pos{ 0, 0, 0, 0 };
	const int BendersQty = _min(16, static_cast<int>(ps_ssfx_grass_interactive.y) + 1);
	if (ps_ssfx_grass_interactive.x > 0)
		player_pos.set(cam_pos.x, cam_pos.y, cam_pos.z, -1.0f);

	// ------------------------------------------------------------------------
	// Fast Path: 32-Byte GPU-Instanced Grass (+ DX12 Compute Hi-Z Indirect)
	// ------------------------------------------------------------------------
	auto* instBuf = static_cast<xrDX12::CDx12NativeBuffer*>(hw_instanceBuf_dx12);
	if (hw_instancing && instBuf && instBuf->IsValid())
	{
		if (!RImplementation.GMBase.is_sector_visible(RImplementation.pOutdoorSector))
			return;

		if (RImplementation.phase == CRender::PHASE_SMAP && L)
		{
			if (!L->GMLight.is_sector_visible(RImplementation.pOutdoorSector))
				return;
		}

		static shared_str strFadeParams("dt_fade_params");
		static shared_str strInstBase("dt_instance_base");

		const u32 nObj = (u32)objects.size();
		const u32 rbase = var_id * nObj;

		u32 total = 0;
		for (u32 obj = 0; obj < nObj; ++obj)
			total += hw_inst_count[rbase + obj];
		if (total == 0)
			return;

		const bool sun_site = hw_run_frustum && hw_run_site == hw_run_site_sun && var_id != 0;
		const bool svp_site = hw_run_frustum && hw_run_site == hw_run_site_svp;
		const bool gpuCullActive = CGpuGrassCuller::Instance().IsActive();
		const bool runs_valid = (hw_frame_filled != u32(-1)) && (s_hw_runs_filled_frame == hw_frame_filled);
		const bool cull = !gpuCullActive && runs_valid && ((sun_site && ps_r__sun_grass_cull) || (svp_site && ps_r__svp_grass_cull));
		if (cull || (!gpuCullActive && runs_valid && sun_site && ps_r__sun_grass_runs))
		{
			for (u32 O = 0; O < nObj; ++O)
			{
				const u32 first = hw_run_base[rbase + O];
				const u32 last = first + hw_run_count[rbase + O];
				u32 run = 0;
				for (u32 s = first; s < last; ++s)
				{
					SlotSphere& sph = hw_run_slots[s];
					++hw_run_tested;
					if (hw_run_frustum->testSphere_dirty(sph.center, sph.radius))
					{
						++hw_run_kept;
						if (++run == 1)
							++hw_run_runs;
						if (run > hw_run_max)
							hw_run_max = run;
					}
					else
					{
						run = 0;
					}
				}
			}
		}

		Fvector4 fade_params;
		if (fade_distance <= -1.0f)
			fade_params.set(2.f, 0.f, light_position.x, light_position.z);
		else
			fade_params.set(1.f, fade_distance, 0.f, 0.f);

		const bool smap_element = (RImplementation.phase == CRender::PHASE_SMAP) && ps_r__grass_smap_element;
		auto pick_element = [&](u32 O) -> ShaderElement*
		{
			Shader* S = objects[O]->shader._get();
			if (!S)
				return nullptr;
			if (smap_element && O < hw_obj_smap_ok.size() && hw_obj_smap_ok[O])
			{
				ShaderElement* Esm = S->E[2]._get();
				if (Esm)
					return Esm;
			}
			return S->E[lod_id]._get();
		};

		u32 maxPasses = 1;
		for (u32 O = 0; O < nObj; ++O)
		{
			if (!hw_inst_count[rbase + O])
				continue;
			ShaderElement* E = pick_element(O);
			if (E)
				maxPasses = _max(maxPasses, (u32)E->passes.size());
		}

		const xrDX12::SDescriptorIndex activeSrv = gpuCullActive
			? CGpuGrassCuller::Instance().GetCulledSRV()
			: instBuf->GetSrv();

		for (u32 iPass = 0; iPass < maxPasses; ++iPass)
		{
			ShaderElement* curE = nullptr;
			u32 vOffset = 0;
			u32 iOffset = 0;
			for (u32 O = 0; O < nObj; ++O)
			{
				CDetail& Object = *objects[O];
				const u32 count = hw_inst_count[rbase + O];
				ShaderElement* E = pick_element(O);
				if (count && E && iPass < E->passes.size())
				{
					if (E != curE)
					{
						curE = E;
						RCache.set_Element(E, iPass);
						xrDX12::CDx12Backend::Instance().SetVsSRV(DETAIL_INSTANCE_SRV_SLOT, activeSrv);
						RImplementation.apply_lmaterial();

						RCache.set_c(strConsts, consts);
						RCache.set_c(strWave, wave);
						RCache.set_c(strDir2D, wind);
						RCache.set_c(strXForm, full_xform);
						RCache.set_c(strGrassAlign, ps_ssfx_terrain_grass_align);
						RCache.set_c(strWavePrev, prev_wave);
						RCache.set_c(strDir2DPrev, prev_wind);
						RCache.set_c(strFadeParams, fade_params);

						if (ps_ssfx_grass_interactive.y > 0)
						{
							RCache.set_c(strGrassSetup, ps_ssfx_int_grass_params_1);

							void* GrassData = nullptr;
							RCache.get_ConstantDirect(strPos, BendersQty * sizeof(Fvector4) * 2, &GrassData, nullptr, nullptr);
							if (Fvector4* c_grass = static_cast<Fvector4*>(GrassData))
							{
								c_grass[0].set(player_pos);
								c_grass[16].set(0.0f, -99.0f, 0.0f, 1.0f);
								for (int Bend = 1; Bend < BendersQty; ++Bend)
								{
									if (use_snap)
									{
										c_grass[Bend].set(Device.m_rt_env.grass_pos[Bend]);
										c_grass[Bend + 16].set(Device.m_rt_env.grass_dir[Bend]);
									}
									else
									{
										c_grass[Bend].set(GData.pos[Bend].x, GData.pos[Bend].y, GData.pos[Bend].z, GData.radius_curr[Bend]);
										c_grass[Bend + 16].set(GData.dir[Bend].x, GData.dir[Bend].y, GData.dir[Bend].z, GData.str[Bend]);
									}
								}
							}

							void* prevGrassData = nullptr;
							RCache.get_ConstantDirect(strPrevPos, BendersQty * sizeof(Fvector4) * 2, &prevGrassData, nullptr, nullptr);
							if (Fvector4* c_prev = static_cast<Fvector4*>(prevGrassData))
							{
								for (int Bend = 0; Bend < BendersQty; ++Bend)
								{
									if (use_snap)
									{
										c_prev[Bend].set(Device.m_rt_env.grass_prev_pos[Bend]);
										c_prev[Bend + 16].set(Device.m_rt_env.grass_prev_dir[Bend]);
									}
									else
									{
										c_prev[Bend].set(GData.prev_pos[Bend]);
										c_prev[Bend + 16].set(GData.prev_dir[Bend]);
									}
								}
							}
						}
					}

					Fvector4 inst_base;
					if (gpuCullActive)
					{
						const u32 bIdx = s_gpuGrassBucketMap[rbase + O];
						const u32 lod1Idx = s_gpuGrassLod1BucketMap[rbase + O];
						if (bIdx != u32(-1))
						{
							if (!(s_gpuGrassForceLod1 && lod1Idx != u32(-1)))
							{
								inst_base.set(float(hw_inst_base[rbase + O]), 0.f, 0.f, 0.f);
								RCache.set_c(strInstBase, inst_base);
								RCache.RenderInstancedIndirect(
									D3DPT_TRIANGLELIST,
									CGpuGrassCuller::Instance().GetIndirectArgsBuffer(),
									CGpuGrassCuller::Instance().GetBucketByteOffset(bIdx));
							}
							if (lod1Idx != u32(-1))
							{
								inst_base.set(float(s_gpuGrassLod1DstBase[rbase + O]), 0.f, 0.f, 0.f);
								RCache.set_c(strInstBase, inst_base);
								RCache.RenderInstancedIndirect(
									D3DPT_TRIANGLELIST,
									CGpuGrassCuller::Instance().GetIndirectArgsBuffer(),
									CGpuGrassCuller::Instance().GetBucketByteOffset(lod1Idx));
							}
							Device.Statistic->RenderDUMP_DT_Count += count;
							RCache.stat.r.s_details.add(count * Object.number_vertices);
						}
					}
					else if (cull)
					{
						const u32 first = hw_run_base[rbase + O];
						const u32 last = first + hw_run_count[rbase + O];
						u32 run_base = 0, run_end = 0, sent = 0;
						bool in_run = false;
						for (u32 s = first; s <= last; ++s)
						{
							SlotSphere* sph = (s < last) ? &hw_run_slots[s] : nullptr;
							if (sph && hw_run_frustum->testSphere_dirty(sph->center, sph->radius))
							{
								if (!in_run)
								{
									in_run = true;
									run_base = sph->inst_first;
								}
								run_end = sph->inst_first + sph->inst_count;
								continue;
							}
							if (!in_run)
								continue;
							in_run = false;
							const u32 n = run_end - run_base;
							if (!n)
								continue;
							inst_base.set(float(run_base), 0.f, 0.f, 0.f);
							RCache.set_c(strInstBase, inst_base);
							RCache.RenderInstanced(D3DPT_TRIANGLELIST, n, vOffset, 0, Object.number_vertices,
								iOffset, Object.number_indices / 3);
							Device.Statistic->RenderDUMP_DT_Count += n;
							RCache.stat.r.s_details.add(n * Object.number_vertices);
							sent += n;
							++hw_run_draws;
						}
						hw_run_dropped += count - sent;
					}
					else
					{
						inst_base.set(float(hw_inst_base[rbase + O]), 0.f, 0.f, 0.f);
						RCache.set_c(strInstBase, inst_base);
						RCache.RenderInstanced(D3DPT_TRIANGLELIST, count, vOffset, 0, Object.number_vertices,
							iOffset, Object.number_indices / 3);
						Device.Statistic->RenderDUMP_DT_Count += count;
						RCache.stat.r.s_details.add(count * Object.number_vertices);
					}
				}
				vOffset += Object.number_vertices;
				iOffset += Object.number_indices;
			}
		}
		return;
	}

	// ------------------------------------------------------------------------
	// Legacy Fallback Path (when r__detail_instancing 0 or custom mod shaders)
	// ------------------------------------------------------------------------
	Device.Statistic->RenderDUMP_DT_Count = 0;

	for (u32 O = 0; O < objects.size(); ++O)
	{
		CDetail& Object = *objects[O];
		xr_vector<SlotItemVec*>& vis = m_visibles[var_id][O];
		if (vis.empty() || !Object.shader || !Object.shader->E[lod_id])
			continue;

		for (u32 iPass = 0; iPass < Object.shader->E[lod_id]->passes.size(); ++iPass)
		{
			RCache.set_Element(Object.shader->E[lod_id], iPass);
			RImplementation.apply_lmaterial();

			RCache.set_c(strConsts, consts);
			RCache.set_c(strWave, wave);
			RCache.set_c(strDir2D, wind);
			RCache.set_c(strXForm, full_xform);
			RCache.set_c(strGrassAlign, ps_ssfx_terrain_grass_align);
			RCache.set_c(strWavePrev, prev_wave);
			RCache.set_c(strDir2DPrev, prev_wind);

			if (ps_ssfx_grass_interactive.y > 0)
			{
				RCache.set_c(strGrassSetup, ps_ssfx_int_grass_params_1);

				void* GrassData = nullptr;
				RCache.get_ConstantDirect(strPos, BendersQty * sizeof(Fvector4) * 2, &GrassData, nullptr, nullptr);
				if (Fvector4* c_grass = static_cast<Fvector4*>(GrassData))
				{
					c_grass[0].set(player_pos);
					c_grass[16].set(0.0f, -99.0f, 0.0f, 1.0f);
					for (int Bend = 1; Bend < BendersQty; ++Bend)
					{
						if (use_snap)
						{
							c_grass[Bend].set(Device.m_rt_env.grass_pos[Bend]);
							c_grass[Bend + 16].set(Device.m_rt_env.grass_dir[Bend]);
						}
						else
						{
							c_grass[Bend].set(GData.pos[Bend].x, GData.pos[Bend].y, GData.pos[Bend].z, GData.radius_curr[Bend]);
							c_grass[Bend + 16].set(GData.dir[Bend].x, GData.dir[Bend].y, GData.dir[Bend].z, GData.str[Bend]);
						}
					}
				}

				void* prevGrassData = nullptr;
				RCache.get_ConstantDirect(strPrevPos, BendersQty * sizeof(Fvector4) * 2, &prevGrassData, nullptr, nullptr);
				if (Fvector4* c_prev = static_cast<Fvector4*>(prevGrassData))
				{
					for (int Bend = 0; Bend < BendersQty; ++Bend)
					{
						if (use_snap)
						{
							c_prev[Bend].set(Device.m_rt_env.grass_prev_pos[Bend]);
							c_prev[Bend + 16].set(Device.m_rt_env.grass_prev_dir[Bend]);
						}
						else
						{
							c_prev[Bend].set(GData.prev_pos[Bend]);
							c_prev[Bend + 16].set(GData.prev_dir[Bend]);
						}
					}
				}
			}

			u32 effectiveBatchSize = hw_BatchSize;
			void* pVData = nullptr;
			RCache.get_ConstantDirect(strArray, effectiveBatchSize * sizeof(Fvector4) * 4, &pVData, nullptr, nullptr);
			if (!pVData)
			{
				R_constant* C = RCache.get_c(strArray);
				if (C && (C->destination & RC_dest_vertex))
				{
					const u32 cbIdx = (C->destination & RC_dest_vertex_cb_index_mask) >> RC_dest_vertex_cb_index_shift;
					if (cbIdx < CBackend::MaxCBuffers && RCache.m_aVertexConstants[cbIdx])
					{
						const u32 bufSize = RCache.m_aVertexConstants[cbIdx]->GetSize();
						if (static_cast<u32>(C->vs.index) < bufSize)
						{
							const u32 maxFit = (bufSize - static_cast<u32>(C->vs.index)) / (sizeof(Fvector4) * 4);
							const u32 clamped = _min(effectiveBatchSize, maxFit);
							if (clamped > 0)
							{
								RCache.get_ConstantDirect(strArray, clamped * sizeof(Fvector4) * 4, &pVData, nullptr, nullptr);
								if (pVData)
									effectiveBatchSize = clamped;
							}
						}
					}
				}
			}
			Fvector4* c_storage = static_cast<Fvector4*>(pVData);
			if (!c_storage)
				continue;

			void* pExtraData = nullptr;
			RCache.get_ConstantDirect(strExData, effectiveBatchSize * sizeof(Fvector4), &pExtraData, nullptr, nullptr);
			Fvector4* c_ExData = static_cast<Fvector4*>(pExtraData);

			u32 dwBatch = 0;
			for (auto* itemsPtr : vis)
			{
				if (!itemsPtr) continue;
				for (SlotItem* instancePtr : *itemsPtr)
				{
					if (!instancePtr) continue;
					SlotItem& Instance = *instancePtr;

					if (RImplementation.phase == CRender::PHASE_SMAP && L)
					{
						if (L->position.distance_to_sqr(Instance.position) >= _sqr(L->range))
							continue;
					}

					Instance.alpha += GoToValue_dx12(Instance.alpha, Instance.alpha_target);

					float fadeScale = 1.0f;
					if (fade_distance <= -1.0f)
						fadeScale *= 1.0f - Instance.position.distance_to_xz_sqr(light_position) * 0.005f;
					else if (Instance.distance > fade_distance)
						fadeScale *= 1.0f - _abs(Instance.distance - fade_distance) * 0.005f;

					if (fadeScale <= 0.0f || Instance.alpha <= 0.0f)
						break;

					const float s = Instance.scale_calculated * fadeScale;
					const Fmatrix& M = Instance.mRotY;
					const u32 base = dwBatch * 4;
					c_storage[base + 0].set(M._11 * s, M._21 * s, M._31 * s, M._41);
					c_storage[base + 1].set(M._12 * s, M._22 * s, M._32 * s, M._42);
					c_storage[base + 2].set(M._13 * s, M._23 * s, M._33 * s, M._43);
					c_storage[base + 3].set(Instance.c_sun, Instance.c_sun, Instance.c_sun, Instance.c_hemi);

					if (c_ExData)
						c_ExData[dwBatch].set(Instance.normal.x, Instance.normal.y, Instance.normal.z, Instance.alpha);

					++dwBatch;
					if (dwBatch >= effectiveBatchSize)
					{
						Device.Statistic->RenderDUMP_DT_Count += dwBatch;
						RCache.Render(D3DPT_TRIANGLELIST, s_detailVbBase[O], 0, Object.number_vertices * dwBatch,
							s_detailIbBase[O], (Object.number_indices * dwBatch) / 3);
						dwBatch = 0;

						pVData = nullptr;
						RCache.get_ConstantDirect(strArray, effectiveBatchSize * sizeof(Fvector4) * 4, &pVData, nullptr, nullptr);
						c_storage = static_cast<Fvector4*>(pVData);
						if (c_ExData)
						{
							pExtraData = nullptr;
							RCache.get_ConstantDirect(strExData, effectiveBatchSize * sizeof(Fvector4), &pExtraData, nullptr, nullptr);
							c_ExData = static_cast<Fvector4*>(pExtraData);
						}
						if (!c_storage) break;
					}
				}
				if (!c_storage) break;
			}
			if (dwBatch > 0)
			{
				Device.Statistic->RenderDUMP_DT_Count += dwBatch;
				RCache.Render(D3DPT_TRIANGLELIST, s_detailVbBase[O], 0, Object.number_vertices * dwBatch,
					s_detailIbBase[O], (Object.number_indices * dwBatch) / 3);
			}
		}

		if (ps_ssfx_grass_shadows.x <= 0 && !g_svp_defer_detail_clear)
		{
			if (!psDeviceFlags2.test(rsGrassShadow) || RImplementation.phase == CRender::PHASE_NORMAL)
				vis.clear_not_free();
		}
	}
}
