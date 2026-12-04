#include "stdafx.h"
#include "../xrRender/DetailManager.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "dx12_buffer_utils.h"

// ============================================================================
// xrRenderDX12 — Hardware Detail/Grass Batch Renderer (Sprint 13.2)
// ============================================================================

extern float ps_r__Detail_l_aniso;
extern float ps_r__Detail_l_ambient;

static xr_vector<u32> s_detailVbBase;
static xr_vector<u32> s_detailIbBase;

static u32 s_prevGrassFrame = u32(-1);
static float s_prevGrassTime = 0.0f;
static Fvector4 s_prevGrassDir1{ 0, 0, 0, 0 };
static Fvector4 s_prevGrassDir2{ 0, 0, 0, 0 };

const int quant = 16384;
const int c_size = 4;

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

void CDetailManager::hw_Load()
{
	hw_Load_Geom();
	hw_Load_Shaders();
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

	u32 totalVerts = 0;
	u32 totalIndices = 0;
	for (u32 o = 0; o < objects.size(); ++o)
	{
		totalVerts += objects[o]->number_vertices * hw_BatchSize;
		totalIndices += objects[o]->number_indices * hw_BatchSize;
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
	xr_vector<u16> indices(totalIndices);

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
		for (u32 b = 0; b < hw_BatchSize; ++b)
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

		vOffset += D.number_vertices * hw_BatchSize;
		iOffset += D.number_indices * hw_BatchSize;
	}

	R_CHK(dx10BufferUtils::CreateVertexBuffer(&hw_VB, verts.data(), static_cast<UINT>(verts.size() * sizeof(vertHW))));
	R_CHK(dx10BufferUtils::CreateIndexBuffer(&hw_IB, indices.data(), static_cast<UINT>(indices.size() * sizeof(u16))));
	hw_Geom.create(dwDecl, hw_VB, hw_IB);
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
}

void CDetailManager::hw_Render(light* L)
{
	if (!hw_Geom || objects.empty())
		return;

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
	const Fvector& cam_pos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
	const Fmatrix& full_xform = on_rt ? Device.m_rt_view.mFullTransform : Device.mFullTransform;
	IGame_Persistent::grass_data& GData = g_pGamePersistent->grass_shader_data;
	Fvector4 player_pos{ 0, 0, 0, 0 };
	const int BendersQty = _min(16, static_cast<int>(ps_ssfx_grass_interactive.y) + 1);
	if (ps_ssfx_grass_interactive.x > 0)
		player_pos.set(cam_pos.x, cam_pos.y, cam_pos.z, -1.0f);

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
						c_grass[Bend].set(GData.pos[Bend].x, GData.pos[Bend].y, GData.pos[Bend].z, GData.radius_curr[Bend]);
						c_grass[Bend + 16].set(GData.dir[Bend].x, GData.dir[Bend].y, GData.dir[Bend].z, GData.str[Bend]);
					}
				}

				void* prevGrassData = nullptr;
				RCache.get_ConstantDirect(strPrevPos, BendersQty * sizeof(Fvector4) * 2, &prevGrassData, nullptr, nullptr);
				if (Fvector4* c_prev = static_cast<Fvector4*>(prevGrassData))
				{
					for (int Bend = 0; Bend < BendersQty; ++Bend)
					{
						c_prev[Bend].set(GData.prev_pos[Bend]);
						c_prev[Bend + 16].set(GData.prev_dir[Bend]);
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

		if (ps_ssfx_grass_shadows.x <= 0 && (!psDeviceFlags2.test(rsGrassShadow) || RImplementation.phase == CRender::PHASE_NORMAL))
			vis.clear_not_free();
	}
}
