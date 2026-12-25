#include "stdafx.h"
#include "r5_rendertarget.h"
#include "r5.h"
#include "../../xrEngine/shader_bus.h"

void bus_readback_capture(u32 source, ID3DBaseTexture* res);
#include "r5_native_graphics.h"
#include "r5_native_lighting.h"
#include "r5_native_world_gi.h"
#include "r5_volumetric_froxels.h"
#include "r5_dxr.h"
#include "r5_upscaler.h"
#include "r5_console.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_state.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderDX12/dx12_buffer_utils.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/dxEnvironmentRender.h"
#include "../xrRender/du_sphere.h"
#include "../xrRender/du_sphere_part.h"
#include "../xrRender/du_cone.h"
#include "../xrRender/CHudInitializer.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../../xrEngine/svp_gameplay_cvars.h"
#include "../xrRenderPC_R4/svp_optics.h"

#include <cmath>
#include <memory>
#include <random>

// ============================================================================
// xrRenderPC_R5 — Native DX12 Deferred Render Target Phases (Sprint 13.2)
// ============================================================================

extern float OLES_SUN_LIMIT_27_01_07;
extern Fvector4 ps_r2_mask_control;
extern float ps_r2_tnmp_a, ps_r2_tnmp_b, ps_r2_tnmp_c, ps_r2_tnmp_d, ps_r2_tnmp_e, ps_r2_tnmp_f, ps_r2_tnmp_w;
extern float ps_r2_tnmp_exposure, ps_r2_tnmp_gamma, ps_r2_tnmp_onoff;

static const Fvector3 s_sunCorners[8] = {
	{ -1, -1, 0.7f }, { -1, -1, +1.0f },
	{ -1, +1, +1.0f }, { -1, +1, 0.7f },
	{ +1, +1, +1.0f }, { +1, +1, 0.7f },
	{ +1, -1, +1.0f }, { +1, -1, 0.7f }
};

static const u16 s_sunFaceTable[16][3] = {
	{ 3, 2, 1 }, { 3, 1, 0 },
	{ 7, 6, 5 }, { 5, 6, 4 },
	{ 3, 5, 2 }, { 4, 2, 5 },
	{ 1, 6, 7 }, { 7, 0, 1 },
	{ 5, 3, 0 }, { 7, 5, 0 },
	{ 1, 4, 6 }, { 2, 4, 1 },
	{ 0, 0, 0 }, { 0, 0, 0 },
	{ 0, 0, 0 }, { 0, 0, 0 }
};

namespace
{
	inline u32 GetActiveFrameW()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwWidth : Device.dwWidth;
	}
	inline u32 GetActiveFrameH()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwHeight : Device.dwHeight;
	}
	inline const Fmatrix& GetActiveView()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.mView : Device.mView;
	}
	inline const Fmatrix& GetActiveInvView()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.mInvView : Device.mInvView;
	}
	inline const Fmatrix& GetActiveProject()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.mProject : Device.mProject;
	}
	inline const Fmatrix& GetActiveFullTransform()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.mFullTransform : Device.mFullTransform;
	}
	inline const Fvector& GetActiveCamPos()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
	}
	inline const Fvector& GetActiveCamDir()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.vCameraDirection : Device.vCameraDirection;
	}
	inline float GetActiveFov()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.fFOV : Device.fFOV;
	}
	inline float GetActiveTimeDelta()
	{
		return CRenderThread::IsOnRenderThread() ? Device.m_rt_view.fTimeDelta : Device.fTimeDelta;
	}
}

// ----------------------------------------------------------------------------
// Procedural LUT & Jitter Texture Generation ($user$material, $user$jitter_*)
// ----------------------------------------------------------------------------
void CRenderTarget::build_textures()
{
	if (!DEV)
		return;

	// 1. 3D Material LUT (64 x 64 x 4 R8G8_UNORM)
	{
		std::vector<u16> matData(TEX_material_LdotN * TEX_material_LdotH * TEX_material_Count);
		const u32 rowPitch = TEX_material_LdotN * 2u;
		const u32 slicePitch = TEX_material_LdotH * rowPitch;

		for (u32 slice = 0; slice < TEX_material_Count; ++slice)
		{
			for (u32 y = 0; y < TEX_material_LdotH; ++y)
			{
				for (u32 x = 0; x < TEX_material_LdotN; ++x)
				{
					const float ld = float(x) / float(TEX_material_LdotN - 1);
					float ls = float(y) / float(TEX_material_LdotH - 1) + EPS_S;
					ls *= powf(ld, 1.0f / 32.0f);
					float fd = 0.0f, fs = 0.0f;

					switch (slice)
					{
					case 0: // OrenNayar
						fd = powf(ld, 0.75f);
						fs = powf(ls, 16.0f) * 0.5f;
						break;
					case 1: // Blinn
						fd = powf(ld, 0.90f);
						fs = powf(ls, 24.0f);
						break;
					case 2: // Phong
						fd = ld;
						fs = powf(ls * 1.01f, 128.0f);
						break;
					case 3: // Metal
					{
						const float s0 = _abs(1.0f - _abs(0.05f * _sin(33.0f * ld) + ld - ls));
						const float s1 = _abs(1.0f - _abs(0.05f * _cos(33.0f * ld * ls) + ld - ls));
						const float s2 = _abs(1.0f - _abs(ld - ls));
						fd = ld;
						fs = powf(_max(_max(s0, s1), s2), 24.0f) * powf(ld, 1.0f / 7.0f);
						break;
					}
					default:
						break;
					}

					s32 _d = clampr(iFloor(fd * 255.5f), 0, 255);
					s32 _s = clampr(iFloor(fs * 255.5f), 0, 255);
					if (y == (TEX_material_LdotH - 1) && x == (TEX_material_LdotN - 1))
					{
						_d = 255;
						_s = 255;
					}
					matData[slice * TEX_material_LdotH * TEX_material_LdotN + y * TEX_material_LdotN + x] = u16(_s * 256 + _d);
				}
			}
		}

		auto tex3D = std::make_shared<xrDX12::CDx12Texture>();
		if (tex3D->CreateFromRaw3D(TEX_material_LdotN, TEX_material_LdotH, TEX_material_Count,
			DXGI_FORMAT_R8G8_UNORM, matData.data(), rowPitch, slicePitch, L"r2_material_3D"))
		{
			auto* handle = xrDX12::SDx12ResourceHandle::FromTexture(tex3D);
			t_material = DEV->_CreateTexture(r2_material);
			t_material->surface_set(handle);
			_RELEASE(handle);
		}
	}

	// 2. Jitter Noise Tables ($user$jitter_0..3 + $user$jitter_mipped)
	{
		std::mt19937 rng(0x1337BEEFu);
		std::uniform_int_distribution<int> dist(-127, 127);

		for (int it = 0; it < TEX_jitter_count; ++it)
		{
			std::vector<u32> noiseData(TEX_jitter * TEX_jitter);
			for (u32 i = 0; i < TEX_jitter * TEX_jitter; ++i)
			{
				const u8 x = static_cast<u8>(static_cast<s8>(dist(rng)));
				const u8 y = static_cast<u8>(static_cast<s8>(dist(rng)));
				const u8 z = static_cast<u8>(static_cast<s8>(dist(rng)));
				const u8 w = static_cast<u8>(static_cast<s8>(dist(rng)));
				noiseData[i] = u32(x) | (u32(y) << 8) | (u32(z) << 16) | (u32(w) << 24);
			}

			auto texNoise = std::make_shared<xrDX12::CDx12Texture>();
			if (texNoise->CreateFromRaw2D(TEX_jitter, TEX_jitter, DXGI_FORMAT_R8G8B8A8_SNORM,
				noiseData.data(), TEX_jitter * 4u, L"r2_jitter"))
			{
				string256 name;
				xr_sprintf(name, "%s%d", r2_jitter, it);
				auto* handle = xrDX12::SDx12ResourceHandle::FromTexture(texNoise);
				t_noise[it] = DEV->_CreateTexture(name);
				t_noise[it]->surface_set(handle);

				if (it == 0)
				{
					t_noise_mipped = DEV->_CreateTexture(r2_jitter_mipped);
					t_noise_mipped->surface_set(handle);
				}
				_RELEASE(handle);
			}
		}
	}
}

// ----------------------------------------------------------------------------
// Light Volume Geometry Creation (Sphere, Hemisphere, Cone)
// ----------------------------------------------------------------------------
void CRenderTarget::accum_point_geom_create()
{
	R_CHK(dx10BufferUtils::CreateVertexBuffer(&g_accum_point_vb, du_sphere_vertices, DU_SPHERE_NUMVERTEX * 3 * sizeof(float)));
	R_CHK(dx10BufferUtils::CreateIndexBuffer(&g_accum_point_ib, du_sphere_faces, DU_SPHERE_NUMFACES * 3 * sizeof(u16)));
	g_accum_point.create(D3DFVF_XYZ, g_accum_point_vb, g_accum_point_ib);
}

void CRenderTarget::accum_point_geom_destroy()
{
	g_accum_point.destroy();
	_RELEASE(g_accum_point_ib);
	_RELEASE(g_accum_point_vb);
}

void CRenderTarget::accum_omnip_geom_create()
{
	R_CHK(dx10BufferUtils::CreateVertexBuffer(&g_accum_omnip_vb, du_sphere_part_vertices, DU_SPHERE_PART_NUMVERTEX * 3 * sizeof(float)));
	R_CHK(dx10BufferUtils::CreateIndexBuffer(&g_accum_omnip_ib, du_sphere_part_faces, DU_SPHERE_PART_NUMFACES * 3 * sizeof(u16)));
	g_accum_omnipart.create(D3DFVF_XYZ, g_accum_omnip_vb, g_accum_omnip_ib);
}

void CRenderTarget::accum_omnip_geom_destroy()
{
	g_accum_omnipart.destroy();
	_RELEASE(g_accum_omnip_ib);
	_RELEASE(g_accum_omnip_vb);
}

void CRenderTarget::accum_spot_geom_create()
{
	R_CHK(dx10BufferUtils::CreateVertexBuffer(&g_accum_spot_vb, du_cone_vertices, DU_CONE_NUMVERTEX * 3 * sizeof(float)));
	R_CHK(dx10BufferUtils::CreateIndexBuffer(&g_accum_spot_ib, du_cone_faces, DU_CONE_NUMFACES * 3 * sizeof(u16)));
	g_accum_spot.create(D3DFVF_XYZ, g_accum_spot_vb, g_accum_spot_ib);
}

void CRenderTarget::accum_spot_geom_destroy()
{
	g_accum_spot.destroy();
	_RELEASE(g_accum_spot_ib);
	_RELEASE(g_accum_spot_vb);
}

void CRenderTarget::accum_volumetric_geom_create()
{
	struct SVolSlice { Fvector m_Vert[4]; };

	SVolSlice slices[VOLUMETRIC_SLICES];
	float t = 0.0f;
	const float dt = 1.0f / float(VOLUMETRIC_SLICES - 1);
	for (int i = 0; i < VOLUMETRIC_SLICES; ++i)
	{
		slices[i].m_Vert[0] = Fvector().set(0.f, 0.f, t);
		slices[i].m_Vert[1] = Fvector().set(0.f, 1.f, t);
		slices[i].m_Vert[2] = Fvector().set(1.f, 0.f, t);
		slices[i].m_Vert[3] = Fvector().set(1.f, 1.f, t);
		t += dt;
	}
	R_CHK(dx10BufferUtils::CreateVertexBuffer(&g_accum_volumetric_vb, slices, sizeof(slices)));

	u16 indices[VOLUMETRIC_SLICES * 6];
	u16* pInd = indices;
	for (u16 i = 0; i < VOLUMETRIC_SLICES; ++i, pInd += 6)
	{
		const u16 base = i * 4;
		pInd[0] = base;
		pInd[1] = base + 1;
		pInd[2] = base + 2;
		pInd[3] = base + 2;
		pInd[4] = base + 1;
		pInd[5] = base + 3;
	}
	R_CHK(dx10BufferUtils::CreateIndexBuffer(&g_accum_volumetric_ib, indices, sizeof(indices)));
	g_accum_volumetric.create(D3DFVF_XYZ, g_accum_volumetric_vb, g_accum_volumetric_ib);
}

void CRenderTarget::accum_volumetric_geom_destroy()
{
	g_accum_volumetric.destroy();
	_RELEASE(g_accum_volumetric_ib);
	_RELEASE(g_accum_volumetric_vb);
}

void CRenderTarget::draw_volume(light* L)
{
	if (!L) return;
	switch (L->flags.type)
	{
	case IRender_Light::REFLECTED:
	case IRender_Light::POINT:
		RCache.set_Geometry(g_accum_point);
		RCache.Render(D3DPT_TRIANGLELIST, 0, 0, DU_SPHERE_NUMVERTEX, 0, DU_SPHERE_NUMFACES);
		break;
	case IRender_Light::SPOT:
		RCache.set_Geometry(g_accum_spot);
		RCache.Render(D3DPT_TRIANGLELIST, 0, 0, DU_CONE_NUMVERTEX, 0, DU_CONE_NUMFACES);
		break;
	case IRender_Light::OMNIPART:
		RCache.set_Geometry(g_accum_omnipart);
		RCache.Render(D3DPT_TRIANGLELIST, 0, 0, DU_SPHERE_PART_NUMVERTEX, 0, DU_SPHERE_PART_NUMFACES);
		break;
	default:
		break;
	}
}

void CRenderTarget::draw_occq_volume(light* L)
{
	// Match R4: use conservative spatial bounding sphere for all light types in occlusion queries
	const Fsphere& sp = L->rt_sphere();
	Fmatrix xform;
	xform.scale(sp.R, sp.R, sp.R);
	xform.c = sp.P;
	RCache.set_xform_world(xform);
	RCache.set_Geometry(g_accum_point);
	RCache.Render(D3DPT_TRIANGLELIST, 0, 0, DU_SPHERE_NUMVERTEX, 0, DU_SPHERE_NUMFACES);
}

// ----------------------------------------------------------------------------
// G-Buffer Scene Phases
// ----------------------------------------------------------------------------
void CRenderTarget::phase_scene_prepare()
{
	PIX_EVENT(phase_scene_prepare);
	ensure_neutral_rts_cleared();

	u_setrt(Width, Height, rt_Position ? rt_Position->pRT : nullptr, nullptr, nullptr, baseZB);

	clear_rt_neutral(rt_Position, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Color, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Heat, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_motion_vectors, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_dsv(baseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	// True PIP SVP circular early-Z corner mask (leaves stencil=0 outside r=0.55).
	// Skip on non-square targets, digital/flat-screen optics (RT_SCREEN=6, RT_FLAT_SCREEN=8), or
	// active thermal displays whose image fills the entire rectangular panel including the corners.
	extern Fvector4 ps_s3ds_param_3;
	const int svp_rtype = (int)ps_s3ds_param_3.y;
	const bool svp_is_panel = (Width != Height) ||
		(svp_rtype == 6) || (svp_rtype == 8) || svp_thermal_overlay_active();
	if (!isMain && Device.true_pip_on && Device.m_SecondViewport.IsSVPFrame() && !svp_is_panel && s_occq && s_occq->E[3])
	{
		constexpr int kSegsPerCorner = 8;
		constexpr int kTris = 4 * kSegsPerCorner;
		constexpr u32 kVerts = kTris * 3;
		const float w = float(Width);
		const float h = float(Height);
		const float cx = w * 0.5f;
		const float cy = h * 0.5f;
		const float rx = w * 0.55f;
		const float ry = h * 0.55f;

		const float corners[4][2] = { { w, h }, { 0.0f, h }, { 0.0f, 0.0f }, { w, 0.0f } };
		const float startAngles[4] = { 0.0f, PI_DIV_2, PI, PI + PI_DIV_2 };

		u32 Offset = 0;
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(kVerts, g_combine->vb_stride, Offset));
		for (int q = 0; q < 4; ++q)
		{
			const float cornerX = corners[q][0];
			const float cornerY = corners[q][1];
			const float a0 = startAngles[q];
			for (int s = 0; s < kSegsPerCorner; ++s)
			{
				const float t0 = a0 + (PI_DIV_2 * float(s)) / float(kSegsPerCorner);
				const float t1 = a0 + (PI_DIV_2 * float(s + 1)) / float(kSegsPerCorner);
				pv->set(cornerX, cornerY, 0.0f, 1.0f, 0, 0.0f, 0.0f); ++pv;
				pv->set(cx + cosf(t0) * rx, cy + sinf(t0) * ry, 0.0f, 1.0f, 0, 0.0f, 0.0f); ++pv;
				pv->set(cx + cosf(t1) * rx, cy + sinf(t1) * ry, 0.0f, 1.0f, 0, 0.0f, 0.0f); ++pv;
			}
		}
		RCache.Vertex.Unlock(kVerts, g_combine->vb_stride);

		RCache.set_Element(s_occq->E[3]);
		RCache.set_ZFunc(D3DCMP_ALWAYS);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, kTris);
		RCache.set_ZFunc(D3DCMP_LESSEQUAL);
		RCache.set_ColorWriteEnable();
	}

	m_bHasActiveVolumetric = false;
	m_bHasActiveVolumetric_spot = false;
}

void CRenderTarget::phase_scene_begin()
{
	PIX_EVENT(phase_scene_begin);
	u_setrt(rt_Position, rt_Color, rt_Heat, rt_ssfx_motion_vectors, baseZB);

	// Stencil - write 0x01 at all rendered geometry pixels
	RCache.set_Stencil(TRUE, D3DCMP_ALWAYS, 0x01, 0xff, 0x7f,
		D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable();
}

void CRenderTarget::phase_scene_end()
{
	RCache.set_RT(nullptr, 3);
}

void CRenderTarget::phase_occq()
{
	u_setrt(Width, Height, nullptr, nullptr, nullptr, baseZB);
	RCache.set_Shader(s_occq);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ZFunc(D3DCMP_LESSEQUAL);
	RCache.set_Stencil(FALSE); // Count all depth-passing fragments (matches R4 phase_occq)
	RCache.set_ColorWriteEnable(FALSE);
}

void CRenderTarget::phase_wallmarks()
{
	u_setrt(rt_Color, nullptr, nullptr, baseZB);
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
}

// ----------------------------------------------------------------------------
// Shadow Map Phases (Sun Cascades + Dynamic Spot Atlas)
// ----------------------------------------------------------------------------
void CRenderTarget::phase_smap_direct(light* L, u32 sub_phase)
{
	phase_smap_direct(L, rt_smap_depth, sub_phase);
}

void CRenderTarget::phase_smap_direct(light* L, ref_rt& smap, u32 sub_phase)
{
	if (!smap) return;
	u_setrt(smap->dwWidth, smap->dwHeight, nullptr, nullptr, nullptr, smap->pZRT);
	if (sub_phase == SE_SUN_RAIN_SMAP && L)
	{
		xrDX12::CDx12Backend::Instance().SetViewport(
			float(L->X.D.minX), float(L->X.D.minY),
			float(L->X.D.maxX - L->X.D.minX), float(L->X.D.maxY - L->X.D.minY),
			0.0f, 1.0f);
	}
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable(FALSE);
}

void CRenderTarget::phase_smap_direct_tsh(light* /*L*/, u32 /*sub_phase*/) {}

void CRenderTarget::phase_smap_spot_clear()
{
	phase_smap_spot_clear(rt_smap_depth);
}

void CRenderTarget::phase_smap_spot_clear(ref_rt& smap)
{
	if (smap && smap->pZRT)
		clear_dsv(smap->pZRT, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
}

void CRenderTarget::phase_smap_spot(light* L)
{
	if (!rt_smap_depth || !L) return;
	u_setrt(rt_smap_depth->dwWidth, rt_smap_depth->dwHeight, nullptr, nullptr, nullptr, rt_smap_depth->pZRT);
	SRVSManager.SetPSResource(0, nullptr);
	xrDX12::CDx12Backend::Instance().SetViewport(
		float(L->X.S.posX), float(L->X.S.posY),
		float(L->X.S.size), float(L->X.S.size),
		0.0f, 1.0f);
	xrDX12::CDx12Backend::Instance().SetScissor(
		int(L->X.S.posX), int(L->X.S.posY),
		int(L->X.S.posX + L->X.S.size), int(L->X.S.posY + L->X.S.size));
	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable(FALSE);
}

void CRenderTarget::phase_smap_spot_tsh(light* /*L*/) {}

void CRenderTarget::phase_smap_cache(light* L)
{
	if (!rt_smap_cache || !rt_smap_cache->pZRT || !rt_smap_cache->pSurface || !rt_smap_cache->pSurface->renderTarget || !L)
		return;
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.IsFrameActive() ? dev.GetCommandList() : nullptr;
	if (!cmd)
		return;

	auto* cacheRt = rt_smap_cache->pSurface->renderTarget;
	const LONG x0 = std::min<LONG>(LONG(L->smap_cache.x), LONG(cacheRt->GetWidth()));
	const LONG y0 = std::min<LONG>(LONG(L->smap_cache.y), LONG(cacheRt->GetHeight()));
	const LONG x1 = std::min<LONG>(LONG(L->smap_cache.x + L->X.S.size), LONG(cacheRt->GetWidth()));
	const LONG y1 = std::min<LONG>(LONG(L->smap_cache.y + L->X.S.size), LONG(cacheRt->GetHeight()));
	D3D12_RECT clearRect{ x0, y0, x1, y1 };

	u_setrt(rt_smap_cache->dwWidth, rt_smap_cache->dwHeight, nullptr, nullptr, nullptr, rt_smap_cache->pZRT);
	SRVSManager.SetPSResource(0, nullptr);
	cacheRt->ClearDepthStencilRect(cmd, clearRect, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0);
	xrDX12::CDx12Backend::Instance().SetViewport(
		float(L->smap_cache.x), float(L->smap_cache.y),
		float(L->X.S.size), float(L->X.S.size),
		0.0f, 1.0f);
	xrDX12::CDx12Backend::Instance().SetScissor(int(x0), int(y0), int(x1), int(y1));
	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable(FALSE);
}

void CRenderTarget::smap_cache_blit(light* L)
{
	if (!rt_smap_cache || !rt_smap_cache->pSurface || !rt_smap_cache->pSurface->renderTarget ||
		!rt_smap_depth || !rt_smap_depth->pSurface || !rt_smap_depth->pSurface->renderTarget || !L)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Device* d3d = dev.GetDevice();
	ID3D12GraphicsCommandList* cmd = dev.IsFrameActive() ? dev.GetCommandList() : nullptr;
	ID3D12RootSignature* rs = xrDX12::CDx12PsoCache::Instance().GetModCompatRootSig();
	if (!d3d || !cmd || !rs)
		return;

	static std::unique_ptr<xrDX12::CDx12ShaderModule> s_copyVs;
	static std::unique_ptr<xrDX12::CDx12ShaderModule> s_copyPs;
	static bool s_copyInit = false;
	if (!s_copyInit)
	{
		s_copyInit = true;
		static const char kCopyVs[] =
			"float4 main(uint id : SV_VertexID) : SV_Position\n"
			"{ return float4(float2((id << 1) & 2, id & 2) * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 1.0f, 1.0f); }\n";
		static const char kCopyPs[] =
			"Texture2D<float> s_cache : register(t0);\n"
			"cbuffer c : register(b0) { int4 offset; };\n"
			"float main(float4 p : SV_Position) : SV_Depth\n"
			"{ return s_cache.Load(int3(int2(p.xy) + offset.xy, 0)); }\n";
		auto vs = std::make_unique<xrDX12::CDx12ShaderModule>();
		auto ps = std::make_unique<xrDX12::CDx12ShaderModule>();
		if (vs->CompileFXC("dx12_smap_cache_copy.vs", kCopyVs, sizeof(kCopyVs) - 1, "main", xrDX12::EShaderStage::Vertex) &&
			ps->CompileFXC("dx12_smap_cache_copy.ps", kCopyPs, sizeof(kCopyPs) - 1, "main", xrDX12::EShaderStage::Pixel))
		{
			s_copyVs = std::move(vs);
			s_copyPs = std::move(ps);
		}
	}
	if (!s_copyVs || !s_copyPs)
		return;

	auto* cacheRt = rt_smap_cache->pSurface->renderTarget;
	auto* dstRt   = rt_smap_depth->pSurface->renderTarget;
	if (!cacheRt->GetSrvIndex().IsValid())
		return;

	xrDX12::SPipelineStateDesc st = xrDX12::SPipelineStateDesc::Default();
	st.rasterizer.CullMode = D3D12_CULL_MODE_NONE;
	st.rasterizer.DepthClipEnable = TRUE;
	st.depthStencil.DepthEnable = TRUE;
	st.depthStencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	st.depthStencil.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	st.depthStencil.StencilEnable = FALSE;

	xrDX12::SGraphicsPsoKey key{};
	key.vsHash = s_copyVs->GetHash();
	key.psHash = s_copyPs->GetHash();
	key.renderStateHash = st.ComputeHash() ^ (uint64_t(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE) << 56) ^
		(uint64_t(dstRt->GetFormat()) * 0xBF58476D1CE4E5B9ull) ^ 0x5A7C19E3u;
	key.rootSigKind = 0;

	D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
	psoDesc.pRootSignature = rs;
	psoDesc.VS = s_copyVs->GetBytecode();
	psoDesc.PS = s_copyPs->GetBytecode();
	psoDesc.BlendState = st.blend;
	psoDesc.SampleMask = UINT_MAX;
	psoDesc.RasterizerState = st.rasterizer;
	psoDesc.DepthStencilState = st.depthStencil;
	psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	psoDesc.NumRenderTargets = 0;
	psoDesc.DSVFormat = dstRt->GetFormat();
	psoDesc.SampleDesc.Count = 1;

	ID3D12PipelineState* pso = xrDX12::CDx12PsoCache::Instance().GetOrCreateGraphicsPso(key, psoDesc);
	if (!pso)
		return;

	const uint32_t frameSlot = dev.GetFrameIndex();
	const xrDX12::SUploadSlice cbSlice = xrDX12::CDx12Allocator::Instance().AllocateUpload(frameSlot, 256, 256);
	if (!cbSlice.IsValid())
		return;
	const int offset[4] = {
		int(L->smap_cache.x) - int(L->X.S.posX),
		int(L->smap_cache.y) - int(L->X.S.posY),
		0, 0
	};
	memcpy(cbSlice.cpuPtr, offset, sizeof(offset));

	auto& srvHeap = dev.GetSrvUavHeap();
	const xrDX12::SDescriptorSlice srvSlice = srvHeap.AllocateFrameTable(frameSlot, 1);
	if (!srvSlice.IsValid())
		return;
	srvHeap.CopyPersistentTo(d3d, srvSlice.cpuStart, cacheRt->GetSrvIndex().index);

	cacheRt->TransitionTo(cmd, xrDX12::EResourceState::DepthRead);
	dstRt->TransitionTo(cmd, xrDX12::EResourceState::DepthWrite);
	dev.FlushBarriers(cmd);

	const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dstRt->GetDsvHandle();
	cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
	const D3D12_VIEWPORT vp{ float(L->X.S.posX), float(L->X.S.posY), float(L->X.S.size), float(L->X.S.size), 0.0f, 1.0f };
	const D3D12_RECT sc{
		LONG(L->X.S.posX), LONG(L->X.S.posY),
		LONG(L->X.S.posX + L->X.S.size), LONG(L->X.S.posY + L->X.S.size)
	};
	cmd->RSSetViewports(1, &vp);
	cmd->RSSetScissorRects(1, &sc);

	cmd->SetGraphicsRootSignature(rs);
	cmd->SetPipelineState(pso);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cmd->SetGraphicsRootConstantBufferView(3, cbSlice.gpuAddr);
	cmd->SetGraphicsRootDescriptorTable(9, srvSlice.gpuStart);
	cmd->DrawInstanced(3, 1, 0, 0);

	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
}

// ----------------------------------------------------------------------------
// Deferred Light Accumulator Phases
// ----------------------------------------------------------------------------
void CRenderTarget::phase_accumulator()
{
	const u32 curFrame = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame;
	if (dwAccumulatorClearMark == curFrame)
	{
		u_setrt(rt_Accumulator, nullptr, nullptr, baseZB);
	}
	else
	{
		dwAccumulatorClearMark = curFrame;
		u_setrt(rt_Accumulator, nullptr, nullptr, baseZB);
		reset_light_marker();
		clear_rt_neutral(rt_Accumulator, 0.0f, 0.0f, 0.0f, 0.0f);
		RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_ColorWriteEnable();
	}
	RImplementation.rmNormal();
}

void CRenderTarget::phase_accumulator_init()
{
	dwAccumulatorClearMark = 0;
	phase_accumulator();
}

void CRenderTarget::phase_vol_accumulator()
{
	if (!m_bHasActiveVolumetric)
	{
		m_bHasActiveVolumetric = true;
		clear_rt_neutral(rt_Generic_2, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	u_setrt(rt_Generic_2, nullptr, nullptr, baseZB);
	RCache.set_Stencil(FALSE);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_ColorWriteEnable();
}

// ----------------------------------------------------------------------------
// Directional Sun Cascade Accumulation
// ----------------------------------------------------------------------------
void CRenderTarget::accum_direct_cascade(u32 sub_phase, Fmatrix& xform, Fmatrix& xform_prev, float fBias)
{
	PIX_EVENT(SE_SUN_ACCUMULATE);
	light* fuckingsun = static_cast<light*>(RImplementation.Lights.sun_adapted._get());
	if (!fuckingsun || !s_accum_direct || !s_accum_mask)
		return;

	phase_accumulator();

	const Fmatrix& mView = GetActiveView();
	const Fmatrix& mInvView = GetActiveInvView();
	const Fmatrix& mProject = GetActiveProject();

	u32 Offset = 0;
	const u32 C = color_rgba(255, 255, 255, 255);
	const float _w = float(Width);
	const float _h = float(Height);
	const float d_Z = EPS_S, d_W = 1.0f;

	Fvector L_dir, L_clr;
	L_clr.set(fuckingsun->color.r, fuckingsun->color.g, fuckingsun->color.b);
	const float L_spec = u_diffuse2s(L_clr);
	mView.transform_dir(L_dir, fuckingsun->direction);
	L_dir.normalize();

	// 1. Stencil mask pass on first cascade
	if (SE_SUN_NEAR == sub_phase && s_accum_mask->E[SE_MASK_DIRECT])
	{
		Fvector2 p0, p1;
		p0.set(0.5f / _w, 0.5f / _h);
		p1.set((_w + 0.5f) / _w, (_h + 0.5f) / _h);

		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(EPS, _h + EPS, d_Z, d_W, C, p0.x, p1.y); ++pv;
		pv->set(EPS, EPS,      d_Z, d_W, C, p0.x, p0.y); ++pv;
		pv->set(_w + EPS, _h + EPS, d_Z, d_W, C, p1.x, p1.y); ++pv;
		pv->set(_w + EPS, EPS,      d_Z, d_W, C, p1.x, p0.y); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Geometry(g_combine);

		const float intensity = 0.3f * fuckingsun->color.r + 0.48f * fuckingsun->color.g + 0.22f * fuckingsun->color.b;
		Fvector dir = L_dir;
		dir.normalize().mul(-_sqrt(intensity + EPS));
		RCache.set_Element(s_accum_mask->E[SE_MASK_DIRECT]);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_c("Ldynamic_dir", dir.x, dir.y, dir.z, 0.0f);
		RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, dwLightMarkerID, 0x01, 0xff,
			D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE, D3DSTENCILOP_KEEP);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// 2. Shadow & clouds transform matrices
	phase_accumulator();
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable();

	const float fRange = (SE_SUN_NEAR == sub_phase) ? ps_r2_sun_depth_near_scale : ps_r2_sun_depth_far_scale;
	Fmatrix m_TexelAdjust = {
		0.5f,  0.0f, 0.0f,   0.0f,
		0.0f, -0.5f, 0.0f,   0.0f,
		0.0f,  0.0f, fRange, 0.0f,
		0.5f,  0.5f, fBias,  1.0f
	};

	Fmatrix m_shadow;
	{
		Fmatrix xf_project;
		xf_project.mul(m_TexelAdjust, fuckingsun->X.D.combine);
		m_shadow.mul(xf_project, mInvView);
		if (SE_SUN_FAR == sub_phase)
		{
			Fvector bias;
			bias.mul(L_dir, ps_r2_sun_tsm_bias);
			Fmatrix bias_t;
			bias_t.translate(bias);
			m_shadow.mulB_44(bias_t);
		}
	}

	Fmatrix m_clouds_shadow = Fidentity;
	if (g_pGamePersistent)
	{
		static float w_shift = 0.0f;
		Fmatrix m_xform;
		const float w_dir = g_pGamePersistent->Environment().CurrentEnv->wind_direction;
		float w_speed = g_pGamePersistent->Environment().CurrentEnv->wind_velocity * 0.001f;
		clamp(w_speed, 0.1f, 1.0f);
		Fvector normal;
		normal.setHP(-w_dir, 0.0f);
		w_shift -= 0.005f * w_speed * GetActiveTimeDelta();
		Fvector pos{ 0, 0, 0 };
		m_xform.build_camera_dir(pos, fuckingsun->direction, normal);
		Fvector localnormal;
		m_xform.transform_dir(localnormal, normal);
		localnormal.normalize();
		m_clouds_shadow.mul(m_xform, mInvView);
		m_xform.scale(0.002f, 0.002f, 1.0f);
		m_clouds_shadow.mulA_44(m_xform);
		m_xform.translate(localnormal.mul(w_shift));
		m_clouds_shadow.mulA_44(m_xform);
	}

	Fmatrix m_Texgen = Fidentity;
	RCache.xforms.set_W(m_Texgen);
	RCache.xforms.set_V(mView);
	RCache.xforms.set_P(mProject);
	u_compute_texgen_screen(m_Texgen);

	u32 i_offset = 0;
	u32 vertCount = 8;
	u32 primCount = 12;
	if (sub_phase == SE_SUN_FAR)
	{
		// Full-viewport unprojected quad at mid-depth so SE_SUN_FAR (D3DCMP_ALWAYS + stencil mask)
		// illuminates 100% of remaining sunlit pixels with zero frustum-box cutoff artifacts.
		static const u16 kQuadIdx[6] = { 0, 1, 2, 2, 1, 3 };
		static const Fvector3 kNdcQuad[4] = {
			{ -1.0f, -1.0f, 0.5f },
			{ -1.0f,  1.0f, 0.5f },
			{  1.0f, -1.0f, 0.5f },
			{  1.0f,  1.0f, 0.5f }
		};
		u16* pib = RCache.Index.Lock(6, i_offset);
		CopyMemory(pib, kQuadIdx, sizeof(kQuadIdx));
		RCache.Index.Unlock(6);

		Fmatrix invFull;
		const Fmatrix& fullXf = GetActiveFullTransform();
		D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&invFull), nullptr, reinterpret_cast<const D3DXMATRIX*>(&fullXf));
		Fvector4* pv = static_cast<Fvector4*>(RCache.Vertex.Lock(4, g_combine_cuboid.stride(), Offset));
		for (u32 i = 0; i < 4; ++i)
		{
			Fvector3 wp;
			invFull.transform(wp, kNdcQuad[i]);
			pv->set(wp.x, wp.y, wp.z, 1.0f);
			++pv;
		}
		RCache.Vertex.Unlock(4, g_combine_cuboid.stride());
		vertCount = 4;
		primCount = 2;
	}
	else
	{
		u16* pib = RCache.Index.Lock(12 * 3, i_offset);
		CopyMemory(pib, s_sunFaceTable, 12 * 3 * sizeof(u16));
		RCache.Index.Unlock(12 * 3);

		Fvector4* pv = static_cast<Fvector4*>(RCache.Vertex.Lock(8, g_combine_cuboid.stride(), Offset));
		Fmatrix inv_XDcombine;
		inv_XDcombine.invert(xform);

		for (u32 i = 0; i < 8; ++i)
		{
			Fvector3 tmp_vec;
			inv_XDcombine.transform(tmp_vec, s_sunCorners[i]);
			pv->set(tmp_vec.x, tmp_vec.y, tmp_vec.z, 1.0f);
			++pv;
		}
		RCache.Vertex.Unlock(8, g_combine_cuboid.stride());
	}

	if (!s_accum_direct->E[sub_phase])
		return;

	RCache.set_Geometry(g_combine_cuboid);
	RCache.set_Element(s_accum_direct->E[sub_phase]);
	// s_sunFaceTable is inward-facing CW: CULL_CCW renders only interior back faces for near/middle cuboids
	RCache.set_CullMode((sub_phase == SE_SUN_FAR) ? CULL_NONE : CULL_CCW);
	RCache.set_c("m_texgen", m_Texgen);
	RCache.set_c("Ldynamic_dir", L_dir.x, L_dir.y, L_dir.z, 0.0f);
	RCache.set_c("Ldynamic_color", L_clr.x, L_clr.y, L_clr.z, L_spec);
	RCache.set_c("m_shadow", m_shadow);
	RCache.set_c("m_sunmask", m_clouds_shadow);
	RCache.set_c("m_SMAP_res", float(RImplementation.o.smapsize), 0.0f, 0.0f, 0.0f);
	RCache.set_c("m_cascade_id", float(sub_phase + 1), 0.0f, 0.0f, 0.0f);

	if (sub_phase == SE_SUN_FAR)
	{
		Fvector3 view_viewspace{ 0, 0, 1 };
		m_shadow.transform_dir(view_viewspace);
		Fvector4 view_projlightspace{ view_viewspace.x, view_viewspace.y, 0.0f, 0.0f };
		view_projlightspace.normalize();
		RCache.set_c("view_shadow_proj", view_projlightspace);
	}

	if (SE_SUN_NEAR == sub_phase || SE_SUN_MIDDLE == sub_phase)
		RCache.set_ZFunc(D3DCMP_GREATEREQUAL);
	else
		RCache.set_ZFunc(D3DCMP_ALWAYS);

	const u32 st_mask = (sub_phase == SE_SUN_FAR) ? 0x00u : 0xFEu;
	const u32 st_pass = (sub_phase == SE_SUN_FAR) ? D3DSTENCILOP_KEEP : D3DSTENCILOP_ZERO;
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, dwLightMarkerID, 0xff, st_mask,
		D3DSTENCILOP_KEEP, st_pass, D3DSTENCILOP_KEEP);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, vertCount, i_offset, primCount);
	RCache.set_ZFunc(D3DCMP_LESSEQUAL);

	if (!(ps_r4_native_graphics && ps_r4_volumetric_froxels) &&
		RImplementation.o.advancedpp && ps_sunshafts_mode && sub_phase == SE_SUN_FAR)
	{
		accum_direct_volumetric(sub_phase, Offset, m_shadow);
	}
}

void CRenderTarget::accum_direct_blend() {}

void CRenderTarget::accum_direct_volumetric(u32 sub_phase, const u32 /*Offset*/, const Fmatrix& mShadow)
{
	PIX_EVENT(accum_direct_volumetric);

	if (!(ps_sunshafts_mode == R2SS_VOLUMETRIC || ps_sunshafts_mode == R2SS_COMBINE_SUNSHAFTS))
		return;
	if (sub_phase != SE_SUN_NEAR && sub_phase != SE_SUN_FAR)
		return;
	if (!s_accum_direct_volumetric || !s_accum_direct_volumetric->E[0])
		return;
	light* fuckingsun = static_cast<light*>(RImplementation.Lights.sun_adapted._get());
	if (!fuckingsun)
		return;

	phase_vol_accumulator();
	RCache.set_ColorWriteEnable();

	ref_selement Element = s_accum_direct_volumetric->E[0];
	if (Element && !Element->passes.empty() && Element->passes[0] && Element->passes[0]->T)
	{
		static ref_selement s_resolved_for = nullptr;
		if (!ps_r__light_lean || s_resolved_for != Element)
		{
			for (auto& loader : *Element->passes[0]->T)
			{
				if (loader.first == 0)
					loader.second.create(r2_RT_smap_depth);
			}
			if (ps_r__light_lean)
				s_resolved_for = Element;
		}
	}

	u32 Offset = 0;
	u32 i_offset = 0;
	static const u16 kQuadIdx[6] = { 0, 1, 2, 0, 2, 3 };
	static const Fvector3 kNdcQuad[4] = {
		{ -1.0f,  1.0f, 0.5f },
		{ -1.0f, -1.0f, 0.5f },
		{  1.0f, -1.0f, 0.5f },
		{  1.0f,  1.0f, 0.5f }
	};
	u16* pib = RCache.Index.Lock(6, i_offset);
	CopyMemory(pib, kQuadIdx, sizeof(kQuadIdx));
	RCache.Index.Unlock(6);

	Fmatrix invFull;
	const Fmatrix& fullXf = GetActiveFullTransform();
	D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&invFull), nullptr, reinterpret_cast<const D3DXMATRIX*>(&fullXf));
	Fvector4* pv = static_cast<Fvector4*>(RCache.Vertex.Lock(4, g_combine_cuboid.stride(), Offset));
	for (u32 i = 0; i < 4; ++i)
	{
		Fvector3 wp;
		invFull.transform(wp, kNdcQuad[i]);
		pv->set(wp.x, wp.y, wp.z, 1.0f);
		++pv;
	}
	RCache.Vertex.Unlock(4, g_combine_cuboid.stride());

	Fvector L_clr;
	L_clr.set(fuckingsun->color.r, fuckingsun->color.g, fuckingsun->color.b);

	Fmatrix m_Texgen;
	m_Texgen.identity();
	RCache.xforms.set_W(m_Texgen);
	RCache.xforms.set_V(GetActiveView());
	RCache.xforms.set_P(GetActiveProject());
	u_compute_texgen_screen(m_Texgen);

	extern float OLES_SUN_LIMIT_27_01_07;
	const float zMin = 0.0f;
	const float zMax = (SE_SUN_NEAR == sub_phase) ? ps_r2_sun_near : OLES_SUN_LIMIT_27_01_07;

	RCache.set_Geometry(g_combine_cuboid);
	RCache.set_Element(Element);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_c("Ldynamic_color", L_clr.x, L_clr.y, L_clr.z, 0.0f);
	RCache.set_c("m_shadow", mShadow);
	RCache.set_c("m_texgen", m_Texgen);
	RCache.set_c("volume_range", zMin, zMax, 0.0f, 0.0f);
	RCache.set_ZFunc((SE_SUN_NEAR == sub_phase) ? D3DCMP_GREATER : D3DCMP_ALWAYS);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, i_offset, 2);
	RCache.set_ZFunc(D3DCMP_LESSEQUAL);
}

// ----------------------------------------------------------------------------
// Dynamic Point & Spot Light Scissor + Accumulation
// ----------------------------------------------------------------------------
namespace
{
	static Fbox BuildLightVolumeBox(const Fvector* v, u32 n)
	{
		Fbox b;
		b.invalidate();
		for (u32 i = 0; i < n; ++i)
			b.modify(v[i]);
		return b;
	}

	static const Fbox* GetLightVolumeBox(light* L)
	{
		static const Fbox s_sphere = BuildLightVolumeBox(du_sphere_vertices, DU_SPHERE_NUMVERTEX);
		static const Fbox s_cone = BuildLightVolumeBox(du_cone_vertices, DU_CONE_NUMVERTEX);
		static const Fbox s_part = BuildLightVolumeBox(du_sphere_part_vertices, DU_SPHERE_PART_NUMVERTEX);

		switch (L->flags.type)
		{
		case IRender_Light::REFLECTED:
		case IRender_Light::POINT:    return &s_sphere;
		case IRender_Light::SPOT:     return &s_cone;
		case IRender_Light::OMNIPART: return &s_part;
		default:                      return nullptr;
		}
	}

	static bool ComputeLightScissorRect(light* L, const Fmatrix& FT, u32 w, u32 h, Irect& outR)
	{
		if (!L || !L->SpatialComponent)
			return false;

		// Near-plane intersection check
		Fvector4 plane;
		plane.x = -(FT._14 + FT._13);
		plane.y = -(FT._24 + FT._23);
		plane.z = -(FT._34 + FT._33);
		plane.w = -(FT._44 + FT._43);
		const float lenSq = _sqr(plane.x) + _sqr(plane.y) + _sqr(plane.z);
		if (lenSq > EPS_S)
		{
			plane.mul(-1.0f / _sqrt(lenSq));
			Fplane P;
			P.n.set(plane.x, plane.y, plane.z);
			P.d = plane.w;
			const Fsphere& sp = L->rt_sphere();
			if (P.classify(sp.P) - sp.R <= 0.0f)
				return false;
		}

		const Fbox* lb = GetLightVolumeBox(L);
		if (!lb)
			return false;

		const float fw = float(w);
		const float fh = float(h);
		float x0 = flt_max, y0 = flt_max, x1 = -flt_max, y1 = -flt_max;
		const Fmatrix& lXform = L->rt_xform();
		for (u32 c = 0; c < 8; ++c)
		{
			Fvector lp, p;
			lp.set((c & 1) ? lb->max.x : lb->min.x,
			       (c & 2) ? lb->max.y : lb->min.y,
			       (c & 4) ? lb->max.z : lb->min.z);
			lXform.transform_tiny(p, lp);

			const float cw = p.x * FT._14 + p.y * FT._24 + p.z * FT._34 + FT._44;
			if (cw < 0.001f)
				return false;
			const float inv = 1.0f / cw;
			const float cx = (p.x * FT._11 + p.y * FT._21 + p.z * FT._31 + FT._41) * inv;
			const float cy = (p.x * FT._12 + p.y * FT._22 + p.z * FT._32 + FT._42) * inv;
			const float sx = (cx * 0.5f + 0.5f) * fw;
			const float sy = (0.5f - cy * 0.5f) * fh;
			x0 = _min(x0, sx);
			x1 = _max(x1, sx);
			y0 = _min(y0, sy);
			y1 = _max(y1, sy);
		}

		outR.x1 = clampr(iFloor(clampr(x0, 0.0f, fw)), 0, int(w));
		outR.x2 = clampr(iCeil(clampr(x1, 0.0f, fw)), 0, int(w));
		outR.y1 = clampr(iFloor(clampr(y0, 0.0f, fh)), 0, int(h));
		outR.y2 = clampr(iCeil(clampr(y1, 0.0f, fh)), 0, int(h));

		if (outR.x1 <= 0 && outR.y1 <= 0 && outR.x2 >= int(w) && outR.y2 >= int(h))
			return false;
		if (outR.x2 <= outR.x1 || outR.y2 <= outR.y1)
			return false;
		return true;
	}
}

void CRenderTarget::accum_point(light* L)
{
	if (!L || !s_accum_point || !s_accum_mask)
		return;

	phase_accumulator();
	RImplementation.stats.l_visible++;

	ref_shader shader = L->s_point ? L->s_point : s_accum_point;
	const Fmatrix& mView = GetActiveView();
	const Fmatrix& mProject = GetActiveProject();

	Fvector L_pos, L_clr;
	const float L_R = L->rt_range() * 0.95f;
	const Fcolor& lCol = L->rt_color();
	L_clr.set(lCol.r, lCol.g, lCol.b);
	const float L_spec = u_diffuse2s(L_clr);
	mView.transform_tiny(L_pos, L->rt_position());

	RCache.set_xform_world(L->rt_xform());
	RCache.set_xform_view(mView);
	RCache.set_xform_project(mProject);

	Irect scissor_rect;
	const bool scissored = (ps_r__light_scissor != 0) && ComputeLightScissorRect(L, GetActiveFullTransform(), Width, Height, scissor_rect);
	if (scissored)
		RCache.set_Scissor(&scissor_rect);

	// Stencil volume mask (Carmack's reverse)
	RCache.set_Element(s_accum_mask->E[SE_MASK_POINT]);
	RCache.set_CullMode(CULL_CW);
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, dwLightMarkerID, 0x01, 0xff,
		D3DSTENCILOP_KEEP, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE);
	draw_volume(L);

	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0xff,
		D3DSTENCILOP_KEEP, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE);
	draw_volume(L);

	// Lighting pass
	Fmatrix m_Texgen;
	u_compute_texgen_screen(m_Texgen);

	u32 _id = SE_L_UNSHADOWED;
	if (L->flags.bShadow)
	{
		if (L->X.S.transluent) _id = SE_L_TRANSLUENT;
		else if (L->X.S.size == u32(RImplementation.o.smapsize)) _id = SE_L_FULLSIZE;
		else _id = SE_L_NORMAL;
	}
	if (!shader->E[_id])
	{
		if (scissored) RCache.set_Scissor(nullptr);
		return;
	}

	RCache.set_Element(shader->E[_id]);
	RCache.set_ColorWriteEnable();
	RCache.set_CullMode(CULL_CW);
	RCache.set_c("Ldynamic_pos", L_pos.x, L_pos.y, L_pos.z, 1.0f / (L_R * L_R));
	RCache.set_c("Ldynamic_color", L_clr.x, L_clr.y, L_clr.z, L_spec);
	RCache.set_c("m_texgen", m_Texgen);
	RCache.set_c("sss_id", -1);

	RCache.set_Stencil(TRUE, D3DCMP_EQUAL, dwLightMarkerID, 0xff, 0x00);
	draw_volume(L);

	if (scissored)
		RCache.set_Scissor(nullptr);

	increment_light_marker();
}

void CRenderTarget::accum_spot(light* L)
{
	if (!L || !s_accum_spot || !s_accum_mask)
		return;

	phase_accumulator();
	RImplementation.stats.l_visible++;

	ref_shader shader = (IRender_Light::OMNIPART == L->flags.type)
		? (L->s_point ? L->s_point : s_accum_point)
		: (L->s_spot ? L->s_spot : s_accum_spot);
	if (!shader) return;

	const Fmatrix& mView = GetActiveView();
	const Fmatrix& mInvView = GetActiveInvView();
	const Fmatrix& mProject = GetActiveProject();

	RCache.set_xform_world(L->rt_xform());
	RCache.set_xform_view(mView);
	RCache.set_xform_project(mProject);

	Irect scissor_rect;
	const bool scissored = (ps_r__light_scissor != 0) && ComputeLightScissorRect(L, GetActiveFullTransform(), Width, Height, scissor_rect);
	if (scissored)
		RCache.set_Scissor(&scissor_rect);

	// Stencil mask
	RCache.set_Element(s_accum_mask->E[SE_MASK_SPOT]);
	RCache.set_CullMode(CULL_CW);
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, dwLightMarkerID, 0x01, 0xff,
		D3DSTENCILOP_KEEP, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE);
	draw_volume(L);

	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0xff,
		D3DSTENCILOP_KEEP, D3DSTENCILOP_KEEP, D3DSTENCILOP_REPLACE);
	draw_volume(L);

	// Lighting pass
	Fmatrix m_Texgen, m_Texgen_J;
	u_compute_texgen_screen(m_Texgen);
	u_compute_texgen_jitter(m_Texgen_J);

	Fmatrix m_Shadow, m_Lmap;
	{
		const float smapsize = float(RImplementation.o.smapsize);
		const float fTexelOffs = 0.5f / smapsize;
		const float view_dim = float(L->X.S.size - 2) / smapsize;
		const float view_sx = float(L->X.S.posX + 1) / smapsize;
		const float view_sy = float(L->X.S.posY + 1) / smapsize;
		const float fRange = ps_r2_ls_depth_scale;
		const float fBias = ps_r2_ls_depth_bias;
		Fmatrix m_TexelAdjust = {
			view_dim * 0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, -view_dim * 0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, fRange, 0.0f,
			view_dim * 0.5f + view_sx + fTexelOffs, view_dim * 0.5f + view_sy + fTexelOffs, fBias, 1.0f
		};

		Fmatrix xf_project;
		const Fmatrix& lView = L->rt_s_view();
		const Fmatrix& lProj = L->rt_s_project();
		xf_project.mul(m_TexelAdjust, lProj);
		m_Shadow.mul(lView, mInvView);
		m_Shadow.mulA_44(xf_project);

		Fmatrix m_TexelAdjust2 = {
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, -0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, fRange, 0.0f,
			0.5f + fTexelOffs, 0.5f + fTexelOffs, fBias, 1.0f
		};
		xf_project.mul(m_TexelAdjust2, lProj);
		m_Lmap.mul(lView, mInvView);
		m_Lmap.mulA_44(xf_project);
	}

	Fvector L_clr, L_pos;
	const Fcolor& lCol = L->rt_color();
	L_clr.set(lCol.r, lCol.g, lCol.b);
	L_clr.mul(L->get_LOD());
	const float L_spec = u_diffuse2s(L_clr);
	mView.transform_tiny(L_pos, L->rt_position());

	u32 _id = SE_L_UNSHADOWED;
	if (L->flags.bShadow)
	{
		if (L->X.S.transluent) _id = SE_L_TRANSLUENT;
		else if (L->X.S.size == RImplementation.o.smapsize) _id = SE_L_FULLSIZE;
		else _id = SE_L_NORMAL;
	}
	else
	{
		m_Shadow = m_Lmap;
	}
	if (!shader->E[_id])
	{
		if (scissored) RCache.set_Scissor(nullptr);
		return;
	}

	RCache.set_Element(shader->E[_id]);
	RCache.set_ColorWriteEnable();
	RCache.set_CullMode(CULL_CW);

	const float L_R = L->rt_range() * 0.95f;
	RCache.set_c("Ldynamic_pos", L_pos.x, L_pos.y, L_pos.z, 1.0f / (L_R * L_R));
	RCache.set_c("Ldynamic_color", L_clr.x, L_clr.y, L_clr.z, L_spec);
	RCache.set_c("m_texgen", m_Texgen);
	RCache.set_c("m_texgen_J", m_Texgen_J);
	RCache.set_c("m_shadow", m_Shadow);
	RCache.set_ca("m_lmap", 0, m_Lmap._11, m_Lmap._21, m_Lmap._31, m_Lmap._41);
	RCache.set_ca("m_lmap", 1, m_Lmap._12, m_Lmap._22, m_Lmap._32, m_Lmap._42);
	RCache.set_c("sss_id", -1);

	const float fBiasSmap = 1.0f / float(RImplementation.o.smapsize);
	RCache.set_c("smap_size", float(RImplementation.o.smapsize), fBiasSmap, 0.0f, 0.0f);

	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, dwLightMarkerID, 0xff, 0x00);
	draw_volume(L);

	if (scissored)
		RCache.set_Scissor(nullptr);

	increment_light_marker();
}

void CRenderTarget::accum_reflected(light* L)
{
	if (!L || !s_accum_reflected)
		return;
	accum_point(L);
}

void CRenderTarget::accum_volumetric(light* L)
{
	if (!L || !s_accum_volume || !s_accum_volume->E[0] || !g_accum_volumetric)
		return;

	// [ SSS ] Fade through distance volumetric lights.
	if (ps_ssfx_volumetric.x > 0.0f)
	{
		const float Falloff = ps_ssfx_volumetric.y -
			std::min(std::max((L->vis.distance - 20.0f) * 0.01f, 0.0f), 1.0f) * ps_ssfx_volumetric.y;
		L->m_volumetric_intensity = Falloff;
		L->flags.bVolumetric = (Falloff > 0.0f);
	}
	if (!L->flags.bVolumetric)
		return;

	PIX_EVENT(accum_volumetric);

	if (!RImplementation.o.ssfx_volumetric || !rt_ssfx_volumetric)
	{
		phase_vol_accumulator();
	}
	else
	{
		if (!m_bHasActiveVolumetric_spot)
		{
			m_bHasActiveVolumetric_spot = true;
			clear_rt_neutral(rt_ssfx_volumetric, 0.0f, 0.0f, 0.0f, 0.0f);
		}
		u_setrt(rt_ssfx_volumetric, nullptr, nullptr, nullptr);
		RCache.set_Stencil(FALSE);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_ColorWriteEnable();
	}

	const Fmatrix& mView = GetActiveView();
	const Fmatrix& mInvView = GetActiveInvView();
	const Fmatrix& mProject = GetActiveProject();
	const Fmatrix& mFull = GetActiveFullTransform();

	RCache.set_xform_world(L->rt_xform());
	RCache.set_xform_view(mView);
	RCache.set_xform_project(mProject);
	RCache.set_ColorWriteEnable();
	RCache.set_CullMode(CULL_NONE);

	// Shadow & lightmap xforms + frustum clip planes
	Fmatrix m_Shadow, m_Lmap;
	CFrustum ClipFrustum;
	{
		const float smapsize = float(RImplementation.o.smapsize);
		const float fTexelOffs = 0.5f / smapsize;
		const float view_dim = float(L->X.S.size - 2) / smapsize;
		const float view_sx = float(L->X.S.posX + 1) / smapsize;
		const float view_sy = float(L->X.S.posY + 1) / smapsize;
		const float fRange = ps_r2_ls_depth_scale;
		const float fBias = ps_r2_ls_depth_bias;

		const Fmatrix m_TexelAdjust = {
			view_dim / 2.f, 0.0f, 0.0f, 0.0f,
			0.0f, -view_dim / 2.f, 0.0f, 0.0f,
			0.0f, 0.0f, fRange, 0.0f,
			view_dim / 2.f + view_sx + fTexelOffs, view_dim / 2.f + view_sy + fTexelOffs, fBias, 1.0f
		};

		const Fmatrix xf_view = L->rt_s_view();
		Fmatrix xf_project;
		xf_project.mul(m_TexelAdjust, L->rt_s_project());
		m_Shadow.mul(xf_view, mInvView);
		m_Shadow.mulA_44(xf_project);

		const Fmatrix m_TexelAdjust2 = {
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, -0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, fRange, 0.0f,
			0.5f + fTexelOffs, 0.5f + fTexelOffs, fBias, 1.0f
		};
		xf_project.mul(m_TexelAdjust2, L->rt_s_project());
		m_Lmap.mul(xf_view, mInvView);
		m_Lmap.mulA_44(xf_project);

		Fmatrix mFrustumSrc;
		mFrustumSrc.mul(L->rt_s_project(), xf_view);
		ClipFrustum.CreateFromMatrix(mFrustumSrc, FRUSTUM_P_ALL);
		ClipFrustum.planes[4].d -=
			(ClipFrustum.planes[4].d + ClipFrustum.planes[5].d) * (1.0f - L->m_volumetric_distance);
	}

	const Fsphere& lSp = L->rt_sphere();
	const Fvector& lPos = L->rt_position();
	const float scaledRadius = lSp.R * L->m_volumetric_distance;
	const Fvector rr = Fvector().set(scaledRadius, scaledRadius, scaledRadius);
	Fvector pt = lSp.P;
	pt.sub(lPos);
	pt.mul(L->m_volumetric_distance);
	pt.add(lPos);
	mView.transform(pt);
	Fbox aabb;
	aabb.setb(pt, rr);

	float fQuality = 1.0f;
	int iNumSlices = 10;
	Fvector L_clr, L_pos;
	const Fcolor& vCol = L->rt_color();
	L_clr.set(vCol.r, vCol.g, vCol.b);
	L_clr.mul(L->m_volumetric_distance);

	if (ps_ssfx_volumetric.x <= 0.0f)
	{
		fQuality = _max(L->m_volumetric_quality, 0.05f);
		iNumSlices = _max(10, std::min(int(VOLUMETRIC_SLICES), int(VOLUMETRIC_SLICES * fQuality)));
		fQuality = float(iNumSlices) / float(VOLUMETRIC_SLICES);
		L_clr.mul(L->m_volumetric_intensity);
		L_clr.mul(1.0f / fQuality);
		L_clr.mul(L->get_LOD());
	}
	else
	{
		fQuality = _max(ps_ssfx_volumetric.z, 0.2f);
		iNumSlices = std::min(int(VOLUMETRIC_SLICES), _max(10, int(24.0f * fQuality)));
		const float intensityMod = (L->flags.type == IRender_Light::OMNIPART || L->sss_is_playerlight) ? 0.2f : 1.0f;
		L_clr.mul(L->m_volumetric_intensity * intensityMod);
		L_clr.mul(1.0f / fQuality);
		L_clr.mul(L->get_LOD());
		fQuality = float(iNumSlices) / 120.0f;
	}

	const float L_spec = u_diffuse2s(L_clr);
	mView.transform_tiny(L_pos, lPos);

	if (s_accum_volume->E[0] && !s_accum_volume->E[0]->passes.empty() &&
		s_accum_volume->E[0]->passes[0] && s_accum_volume->E[0]->passes[0]->T)
	{
		static ref_selement s_vol_resolved = nullptr;
		if (!ps_r__light_lean || s_vol_resolved != s_accum_volume->E[0])
		{
			for (auto& loader : *s_accum_volume->E[0]->passes[0]->T)
			{
				if (loader.first == 0)
					loader.second.create(r2_RT_smap_depth);
			}
			if (ps_r__light_lean)
				s_vol_resolved = s_accum_volume->E[0];
		}
	}

	RCache.set_Element(s_accum_volume->E[0]);
	const float att_R = _max(L->m_volumetric_distance * L->rt_range() * 0.95f, 0.01f);
	RCache.set_c("Ldynamic_pos", L_pos.x, L_pos.y, L_pos.z, 1.0f / (att_R * att_R));
	RCache.set_c("Ldynamic_color", L_clr.x, L_clr.y, L_clr.z, L_spec);
	RCache.set_c("m_shadow", m_Shadow);
	RCache.set_ca("m_lmap", 0, m_Lmap._11, m_Lmap._21, m_Lmap._31, m_Lmap._41);
	RCache.set_ca("m_lmap", 1, m_Lmap._12, m_Lmap._22, m_Lmap._32, m_Lmap._42);
	RCache.set_c("vMinBounds", aabb.x1, aabb.y1, aabb.z1, 0.0f);
	RCache.set_c("vMaxBounds", aabb.x2, aabb.y2, aabb.z1 + (aabb.z2 - aabb.z1) / _max(fQuality, 0.01f), 0.0f);

	{
		static shared_str strFrustumClipPlane("FrustumClipPlane");
		Fmatrix invFull;
		D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&invFull), nullptr, reinterpret_cast<const D3DXMATRIX*>(&mFull));
		Fmatrix PlaneTransform;
		PlaneTransform.transpose(invFull);
		for (int i = 0; i < 6; ++i)
		{
			const Fvector4& ClipPlane = *reinterpret_cast<const Fvector4*>(&ClipFrustum.planes[i].n.x);
			Fvector4 TransformedPlane;
			PlaneTransform.transform(TransformedPlane, ClipPlane);
			TransformedPlane.mul(-1.0f);
			RCache.set_ca(strFrustumClipPlane, i, TransformedPlane);
		}
	}

	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
	RCache.set_Geometry(g_accum_volumetric);
	RCache.Render(D3DPT_TRIANGLELIST, 0, 0, u32(iNumSlices * 4), 0, u32(iNumSlices * 2));
	RCache.set_ColorWriteEnable();
	RCache.set_ClipPlanes(FALSE, static_cast<Fmatrix*>(nullptr), 0);
}

// ----------------------------------------------------------------------------
// Bloom, Luminance & Combine (G-Buffer + Lighting + Sky + Forward + HUD + Tonemap)
// ----------------------------------------------------------------------------
#pragma pack(push, 4)
struct v_build_r5
{
	Fvector4 p;
	Fvector2 uv0, uv1, uv2, uv3;
};
struct v_filter_r5
{
	Fvector4 p;
	Fvector4 uv[8];
};
#pragma pack(pop)

void CRenderTarget::phase_bloom()
{
	PIX_EVENT(phase_bloom);
	if (!s_bloom || !s_bloom->E[0] || !rt_Bloom_1 || !rt_Bloom_2)
	{
		clear_rt_neutral(rt_Bloom_1, 0.0f, 0.0f, 0.0f, 0.0f);
		phase_luminance();
		return;
	}

	u32 Offset = 0;
	u_setrt(rt_Bloom_1, nullptr, nullptr, nullptr);
	RCache.set_Stencil(FALSE);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_ColorWriteEnable();
	RCache.set_Z(FALSE);

	// 1. Downsample rt_Generic_0 -> rt_Bloom_1 (256x256)
	{
		const float _w = float(Width);
		const float _h = float(Height);
		const float tw = float(BLOOM_size_X);
		const float th = float(BLOOM_size_Y);
		const float _aspect_w = (_w * 0.5f) / tw;
		const float _aspect_h = (_h * 0.5f) / th;
		Fvector2 one{ (1.0f / _w) * _aspect_w, (1.0f / _h) * _aspect_h };
		Fvector2 half{ 0.5f / _w, 0.5f / _h };
		Fvector2 a_0{ half.x, half.y };
		Fvector2 a_1{ half.x + one.x, half.y };
		Fvector2 a_2{ half.x, half.y + one.y };
		Fvector2 a_3{ half.x + one.x, half.y + one.y };
		Fvector2 b_0{ 1.0f + a_0.x, 1.0f + a_0.y };
		Fvector2 b_1{ 1.0f + a_1.x, 1.0f + a_1.y };
		Fvector2 b_2{ 1.0f + a_2.x, 1.0f + a_2.y };
		Fvector2 b_3{ 1.0f + a_3.x, 1.0f + a_3.y };

		v_build_r5* pv = static_cast<v_build_r5*>(RCache.Vertex.Lock(4, g_bloom_build->vb_stride, Offset));
		pv->p.set(EPS, th + EPS, EPS, 1.0f); pv->uv0.set(a_0.x, b_0.y); pv->uv1.set(a_1.x, b_1.y); pv->uv2.set(a_2.x, b_2.y); pv->uv3.set(a_3.x, b_3.y); ++pv;
		pv->p.set(EPS, EPS,      EPS, 1.0f); pv->uv0.set(a_0.x, a_0.y); pv->uv1.set(a_1.x, a_1.y); pv->uv2.set(a_2.x, a_2.y); pv->uv3.set(a_3.x, a_3.y); ++pv;
		pv->p.set(tw + EPS, th + EPS, EPS, 1.0f); pv->uv0.set(b_0.x, b_0.y); pv->uv1.set(b_1.x, b_1.y); pv->uv2.set(b_2.x, b_2.y); pv->uv3.set(b_3.x, b_3.y); ++pv;
		pv->p.set(tw + EPS, EPS,      EPS, 1.0f); pv->uv0.set(b_0.x, a_0.y); pv->uv1.set(b_1.x, a_1.y); pv->uv2.set(b_2.x, a_2.y); pv->uv3.set(b_3.x, a_3.y); ++pv;
		RCache.Vertex.Unlock(4, g_bloom_build->vb_stride);

		const float s = ps_r2_ls_bloom_threshold;
		f_bloom_factor = 0.9f * f_bloom_factor + 0.1f * ps_r2_ls_bloom_speed * GetActiveTimeDelta();
		RCache.set_Element(s_bloom->E[0]);
		RCache.set_c("b_params", s, s, s, f_bloom_factor);
		RCache.set_Geometry(g_bloom_build);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// 2. Eye adaptation luminance downsample / Native 256-bin histogram exposure
	phase_luminance();

	// Mutual exclusion: when Native Karis Bloom is active, clear rt_Bloom_1 after phase_luminance
	// so combine_2 doesn't double-add legacy unblurred bloom, and skip legacy bloom blur passes.
	if (ps_r4_native_graphics && ps_r4_native_bloom && m_native_gfx && m_native_gfx->HasHiZThisFrame())
	{
		clear_rt_neutral(rt_Bloom_1, 0.0f, 0.0f, 0.0f, 0.0f);
		RCache.set_Z(TRUE);
		return;
	}

	// 3. Fast bloom blur (rt_Bloom_1 -> rt_Bloom_2 -> rt_Bloom_1)
	// Always run even when o.ssfx_bloom is set so combine_2 / heat distortion sampling s_ssfx_bloom
	// receives valid blurred bloom instead of pitch-black (0,0,0,0) on campfires and heat haze.
	if (s_bloom->E[3])
	{
		const float _w = float(BLOOM_size_X);
		const float _h = float(BLOOM_size_Y);
		const float ddw = (1.0f / _w) * ps_r2_ls_bloom_kernel_b;
		const float ddh = (1.0f / _h) * ps_r2_ls_bloom_kernel_b;
		const Fvector2 p0{ 0.5f / _w, 0.5f / _h };
		const Fvector2 p1{ (_w + 0.5f) / _w, (_h + 0.5f) / _h };

		v_build_r5* pv = static_cast<v_build_r5*>(RCache.Vertex.Lock(4, g_bloom_build->vb_stride, Offset));
		pv->p.set(EPS, _h + EPS, EPS, 1.0f); pv->uv0.set(p0.x - ddw, p1.y - ddh); pv->uv1.set(p0.x + ddw, p1.y + ddh); pv->uv2.set(p0.x + ddw, p1.y - ddh); pv->uv3.set(p0.x - ddw, p1.y + ddh); ++pv;
		pv->p.set(EPS, EPS,      EPS, 1.0f); pv->uv0.set(p0.x - ddw, p0.y - ddh); pv->uv1.set(p0.x + ddw, p0.y + ddh); pv->uv2.set(p0.x + ddw, p0.y - ddh); pv->uv3.set(p0.x - ddw, p0.y + ddh); ++pv;
		pv->p.set(_w + EPS, _h + EPS, EPS, 1.0f); pv->uv0.set(p1.x - ddw, p1.y - ddh); pv->uv1.set(p1.x + ddw, p1.y + ddh); pv->uv2.set(p1.x + ddw, p1.y - ddh); pv->uv3.set(p1.x - ddw, p1.y + ddh); ++pv;
		pv->p.set(_w + EPS, EPS,      EPS, 1.0f); pv->uv0.set(p1.x - ddw, p0.y - ddh); pv->uv1.set(p1.x + ddw, p0.y + ddh); pv->uv2.set(p1.x + ddw, p0.y - ddh); pv->uv3.set(p1.x - ddw, p0.y + ddh); ++pv;
		RCache.Vertex.Unlock(4, g_bloom_build->vb_stride);

		u_setrt(rt_Bloom_2, nullptr, nullptr, nullptr);
		RCache.set_Element(s_bloom->E[3]);
		RCache.set_Geometry(g_bloom_build);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

		if (s_bloom->E[4])
		{
			u_setrt(rt_Bloom_1, nullptr, nullptr, nullptr);
			RCache.set_Element(s_bloom->E[4]);
			RCache.set_Geometry(g_bloom_build);
			RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
		}
	}
	// Keep rt_ssfx_bloom1 at neutral (0,0,0,0) when SSFX physical bloom isn't active:
	// legacy rt_Bloom_1 encodes luminance in .a which darkens bright pixels via lin*(1-bloom.a)
	RCache.set_Z(TRUE);
}

void CRenderTarget::phase_luminance()
{
	PIX_EVENT(phase_luminance);
	// Native 256-Bin Compute Log-Luminance Histogram Auto-Exposure (center-weighted + outlier-trimmed)
	if (ps_r4_native_graphics && ps_r4_native_exposure && m_native_gfx && m_native_gfx->HasHiZThisFrame() &&
		rt_Bloom_1 && rt_Bloom_1->pSurface &&
		rt_LUM_pool[0] && rt_LUM_pool[0]->pSurface &&
		rt_LUM_pool[1] && rt_LUM_pool[1]->pSurface)
	{
		const bool svp_tm = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;
		const auto& optic_config = Device.m_SecondViewport.RenderOpticConfig();
		const float optic_adapt = optic_config.typed_route ? optic_config.adapt_speed : ps_s3ds_adapt_speed;
		const float optic_mgrey = optic_config.typed_route ? optic_config.middle_grey : ps_s3ds_middle_grey;
		const float tm_adapt = (svp_tm && optic_adapt > 0.f) ? optic_adapt : ps_r2_tonemap_adaptation;
		const float tm_mgrey = (svp_tm && optic_mgrey > 0.f) ? optic_mgrey : ps_r2_tonemap_middlegray;
		const float dtClamped = clampr(GetActiveTimeDelta(), 0.0f, 0.05f);
		f_luminance_adapt = 0.9f * f_luminance_adapt + 0.1f * dtClamped * tm_adapt;
		const float adaptDt = clampr(f_luminance_adapt, 0.0f, 0.25f);
		const float amount = ps_r2_ls_flags.test(R2FLAG_TONEMAP) ? ps_r2_tonemap_amount : 0.0f;

		if (m_native_gfx->DispatchAndExportHistogramExposure(
			rt_Bloom_1->pSurface->renderTarget,
			rt_LUM_pool[0]->pSurface->renderTarget,
			rt_LUM_pool[1]->pSurface->renderTarget,
			tm_mgrey, ps_r2_tonemap_low_lum, adaptDt, amount))
		{
			RCache.set_Z(TRUE);
			return;
		}
	}

	if (!s_luminance || !s_luminance->E[0] || !s_luminance->E[1] || !s_luminance->E[2] ||
		!rt_LUM_64 || !rt_LUM_8 || !rt_LUM_pool[0] || !rt_LUM_pool[1])
		return;

	u32 Offset = 0;
	const float eps = 0.0f;

	RCache.set_Stencil(FALSE);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_ColorWriteEnable();
	RCache.set_Z(FALSE);

	// Pass 0: 256x256 -> 64x64
	u_setrt(rt_LUM_64, nullptr, nullptr, nullptr);
	{
		const float ts = 64.0f;
		const float _w = float(BLOOM_size_X);
		const float _h = float(BLOOM_size_Y);
		const Fvector2 one{ 2.0f / _w, 2.0f / _h };
		const Fvector2 half{ 1.0f / _w, 1.0f / _h };
		const Fvector2 a_0{ half.x, half.y };
		const Fvector2 a_1{ half.x + one.x, half.y };
		const Fvector2 a_2{ half.x, half.y + one.y };
		const Fvector2 a_3{ half.x + one.x, half.y + one.y };
		const Fvector2 b_0{ 1.0f + a_0.x, 1.0f + a_0.y };
		const Fvector2 b_1{ 1.0f + a_1.x, 1.0f + a_1.y };
		const Fvector2 b_2{ 1.0f + a_2.x, 1.0f + a_2.y };
		const Fvector2 b_3{ 1.0f + a_3.x, 1.0f + a_3.y };

		v_build_r5* pv = static_cast<v_build_r5*>(RCache.Vertex.Lock(4, g_bloom_build->vb_stride, Offset));
		pv->p.set(eps, ts + eps, eps, 1.0f); pv->uv0.set(a_0.x, b_0.y); pv->uv1.set(a_1.x, b_1.y); pv->uv2.set(a_2.x, b_2.y); pv->uv3.set(a_3.x, b_3.y); ++pv;
		pv->p.set(eps, eps,      eps, 1.0f); pv->uv0.set(a_0.x, a_0.y); pv->uv1.set(a_1.x, a_1.y); pv->uv2.set(a_2.x, a_2.y); pv->uv3.set(a_3.x, a_3.y); ++pv;
		pv->p.set(ts + eps, ts + eps, eps, 1.0f); pv->uv0.set(b_0.x, b_0.y); pv->uv1.set(b_1.x, b_1.y); pv->uv2.set(b_2.x, b_2.y); pv->uv3.set(b_3.x, b_3.y); ++pv;
		pv->p.set(ts + eps, eps,      eps, 1.0f); pv->uv0.set(b_0.x, a_0.y); pv->uv1.set(b_1.x, a_1.y); pv->uv2.set(b_2.x, a_2.y); pv->uv3.set(b_3.x, a_3.y); ++pv;
		RCache.Vertex.Unlock(4, g_bloom_build->vb_stride);

		RCache.set_Element(s_luminance->E[0]);
		RCache.set_Geometry(g_bloom_build);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// Pass 1: 64x64 -> 8x8
	u_setrt(rt_LUM_8, nullptr, nullptr, nullptr);
	{
		const float _ts = 8.0f;
		const float _src = 64.0f;
		Fvector2 a[16], b[16];
		for (int k = 0; k < 16; ++k)
		{
			const int _x = (k * 2 + 1) % 8;
			const int _y = (k / 4) * 2 + 1;
			a[k].set(float(_x), float(_y)).div(_src);
			b[k].set(a[k]).add(1.0f);
		}

		v_filter_r5* pv = static_cast<v_filter_r5*>(RCache.Vertex.Lock(4, g_bloom_filter->vb_stride, Offset));
		pv->p.set(eps, _ts + eps, eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(a[t].x, b[t].y, b[t + 8].y, a[t + 8].x); ++pv;
		pv->p.set(eps, eps,       eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(a[t].x, a[t].y, a[t + 8].y, a[t + 8].x); ++pv;
		pv->p.set(_ts + eps, _ts + eps, eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(b[t].x, b[t].y, b[t + 8].y, b[t + 8].x); ++pv;
		pv->p.set(_ts + eps, eps,       eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(b[t].x, a[t].y, a[t + 8].y, b[t + 8].x); ++pv;
		RCache.Vertex.Unlock(4, g_bloom_filter->vb_stride);

		RCache.set_Element(s_luminance->E[1]);
		RCache.set_Geometry(g_bloom_filter);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// Pass 2: 8x8 -> 1x1 (rt_LUM_pool[1] adapting from t_LUM_src = rt_LUM_pool[0])
	u_setrt(rt_LUM_pool[1], nullptr, nullptr, nullptr);
	{
		const float _ts = 1.0f;
		const float _src = 8.0f;
		Fvector2 a[16], b[16];
		for (int k = 0; k < 16; ++k)
		{
			const int _x = (k * 2 + 1) % 8;
			const int _y = (k / 4) * 2 + 1;
			a[k].set(float(_x), float(_y)).div(_src);
			b[k].set(a[k]).add(1.0f);
		}

		v_filter_r5* pv = static_cast<v_filter_r5*>(RCache.Vertex.Lock(4, g_bloom_filter->vb_stride, Offset));
		pv->p.set(eps, _ts + eps, eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(a[t].x, b[t].y, b[t + 8].y, a[t + 8].x); ++pv;
		pv->p.set(eps, eps,       eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(a[t].x, a[t].y, a[t + 8].y, a[t + 8].x); ++pv;
		pv->p.set(_ts + eps, _ts + eps, eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(b[t].x, b[t].y, b[t + 8].y, b[t + 8].x); ++pv;
		pv->p.set(_ts + eps, eps,       eps, 1.0f); for (int t = 0; t < 8; ++t) pv->uv[t].set(b[t].x, a[t].y, a[t + 8].y, b[t + 8].x); ++pv;
		RCache.Vertex.Unlock(4, g_bloom_filter->vb_stride);

		f_luminance_adapt = 0.9f * f_luminance_adapt + 0.1f * GetActiveTimeDelta() * ps_r2_tonemap_adaptation;
		const float amount = ps_r2_ls_flags.test(R2FLAG_TONEMAP) ? ps_r2_tonemap_amount : 0.0f;
		Fvector3 _none{ 1.0f, 0.0f, 1.0f };
		Fvector3 _full{ ps_r2_tonemap_middlegray, 1.0f, ps_r2_tonemap_low_lum };
		Fvector3 _result;
		_result.lerp(_none, _full, amount);

		RCache.set_Element(s_luminance->E[2]);
		RCache.set_Geometry(g_bloom_filter);
		RCache.set_c("MiddleGray", _result.x, _result.y, _result.z, f_luminance_adapt);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	RCache.set_Z(TRUE);
}

void CRenderTarget::SyncLiveEnvmapsForDxr()
{
	if (!g_pGamePersistent)
		return;
	CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
	if (envdesc.m_pDescriptorMixer)
	{
		auto& envdescren = *reinterpret_cast<dxEnvDescriptorMixerRender*>(&*envdesc.m_pDescriptorMixer);
		const STextureList& env_textures = envdescren.sky_r_textures_env;
		if (env_textures.size() >= 1 && env_textures[0].second && !env_textures[0].second->IsLoaded())
			env_textures[0].second->Load();
		if (env_textures.size() >= 2 && env_textures[1].second && !env_textures[1].second->IsLoaded())
			env_textures[1].second->Load();
		ID3DBaseTexture* e0 = (env_textures.size() >= 1 && env_textures[0].second) ? env_textures[0].second->surface_get() : nullptr;
		ID3DBaseTexture* e1 = (env_textures.size() >= 2 && env_textures[1].second) ? env_textures[1].second->surface_get() : nullptr;
		xrDX12::HoldSkyUntilLoaded(e0, e1);
		if (t_envmap_0) t_envmap_0->surface_set(e0);
		_RELEASE(e0);
		if (t_envmap_1) t_envmap_1->surface_set(e1);
		_RELEASE(e1);
	}

	auto texSrvBind = [](const ref_texture& t) -> xrDX12::NativePass::SSrvBind
	{
		if (!t) return xrDX12::NativePass::SSrvBind::Null();
		return xrDX12::NativePass::SSrvBind::FromSrvView(t->get_SRView());
	};

	// Match Atmospherics v2.69 / SSS 24 hm_weather_colors() exact linear weather calibration
	const float lumHemi = ps_r2_sun_lumscale_hemi;
	const Fvector envPrev{
		(envdesc.hemi_color.x * 2.0f + EPS) * 2.0f * lumHemi,
		(envdesc.hemi_color.y * 2.0f + EPS) * 2.0f * lumHemi,
		(envdesc.hemi_color.z * 2.0f + EPS) * 2.0f * lumHemi
	};
	const Fvector envTint{
		powf(_max(envdesc.hemi_color.x, 0.0f), 2.2f),
		powf(_max(envdesc.hemi_color.y, 0.0f), 2.2f),
		powf(_max(envdesc.hemi_color.z, 0.0f), 2.2f)
	};
	const float lPrev = envPrev.x * 0.2126f + envPrev.y * 0.7152f + envPrev.z * 0.0722f;
	const float lTint = _max(envTint.x * 0.2126f + envTint.y * 0.7152f + envTint.z * 0.0722f, 1e-6f);
	const float scale = (lPrev / lTint) * 1.75f; // ATMOS_CUBE_LEVEL
	const Fvector envColLin{ envTint.x * scale, envTint.y * scale, envTint.z * scale };

	const float ambMul = ps_r2_sun_lumscale_amb + g_pGamePersistent->nv_shader_data.lum_factor;
	const float minamb = 0.001f;
	const Fvector ambColLin{
		powf(_max(envdesc.ambient.x * 2.0f, minamb) * ambMul, 2.2f),
		powf(_max(envdesc.ambient.y * 2.0f, minamb) * ambMul, 2.2f),
		powf(_max(envdesc.ambient.z * 2.0f, minamb) * ambMul, 2.2f)
	};

	CDxrManagerDX12::Instance().SetEnvironmentLighting(
		texSrvBind(t_envmap_0), texSrvBind(t_envmap_1),
		envdesc.weight, envColLin, ambColLin, envdesc.sky_rotation);
}

void CRenderTarget::phase_combine()
{
	PIX_EVENT(phase_combine);
	ensure_neutral_rts_cleared();

	const bool _menu_pp = g_pGamePersistent ? g_pGamePersistent->OnRenderPPUI_query() : false;
	const Fmatrix& mInvView = GetActiveInvView();
	const Fmatrix& mProject = GetActiveProject();
	const Fmatrix& mFull = GetActiveFullTransform();

	// Ping-pong exposure pool (last frame's adapted rt_LUM_pool[1] becomes this frame's source)
	std::swap(rt_LUM_pool[0], rt_LUM_pool[1]);
	if (t_LUM_src && rt_LUM_pool[0] && rt_LUM_pool[0]->pSurface)
		t_LUM_src->surface_set(rt_LUM_pool[0]->pSurface);
	if (t_LUM_dest && rt_LUM_pool[1] && rt_LUM_pool[1]->pSurface)
		t_LUM_dest->surface_set(rt_LUM_pool[1]->pSurface);

	// Track previous-frame matrices for motion vectors / mblur
	Fvector2 m_blur_scale;
	{
		static Fmatrix m_saved_viewproj = Fidentity;
		if (isMain)
		{
			static Fvector3 saved_position{ 0, 0, 0 };
			Position_previous.set(saved_position);
			saved_position.set(GetActiveCamPos());
			Matrix_previous.mul(m_saved_viewproj, mInvView);
			Matrix_current.set(mProject);
			m_saved_viewproj.set(mFull);
		}
		const float scale = ps_r2_mblur * 0.5f;
		m_blur_scale.set(scale, -scale).div(12.0f);
	}

	// Clear HDR scene target & bind (rt_Generic_1 matches its optimized distortion neutral clear value)
	const bool svp_pass = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;
	const bool hasHiZ = (m_native_gfx && m_native_gfx->HasHiZThisFrame());

	auto rtPtr = [](const ref_rt& r) -> xrDX12::CDx12RenderTarget*
	{
		return (r && r->pSurface) ? r->pSurface->renderTarget : nullptr;
	};
	auto texSrvBind = [](const ref_texture& t) -> xrDX12::NativePass::SSrvBind
	{
		if (!t) return xrDX12::NativePass::SSrvBind::Null();
		return xrDX12::NativePass::SSrvBind::FromSrvView(t->get_SRView());
	};

	auto* posRt   = rtPtr(rt_Position);
	auto* colRt   = rtPtr(rt_Color);
	auto* accRt   = rtPtr(rt_Accumulator);
	auto* gen0Rt  = rtPtr(rt_Generic_0);
	auto* genRt   = rtPtr(rt_Generic);
	auto* genTmp  = rtPtr(rt_Generic_temp);
	auto* mvRt    = rtPtr(rt_ssfx_motion_vectors);
	auto* lum0Rt  = rtPtr(rt_LUM_pool[0]);

	// 0. Native XeGTAO + Global Illumination (strict mutual exclusion with SSS AO / IL)
	if (!_menu_pp)
	{
		bus_readback_capture(ShaderBus::readback_light, rt_Accumulator ? rt_Accumulator->pSurface : nullptr);
		phase_bus(ShaderBus::stage_lighting);
	}
	const bool use_dxr_ao = (!svp_pass && ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_ao &&
		CDxrManagerDX12::Instance().HasAoThisFrame() && hasHiZ && posRt != nullptr);
	const bool use_native_gtao = (!use_dxr_ao && ps_r4_native_graphics && ps_r4_native_gtao && hasHiZ && posRt != nullptr);
	bool native_gtao_consumed_in_combine1 = false;
	// AO may still be running on the async queue; wait only on m_asyncAoGiFence so Froxels stay overlapped with combine/SSR/water
	if (auto& dev = xrDX12::CDx12Device::Instance(); m_asyncAoGiFence != 0 && !dev.HasDirectWaitedFor(m_asyncAoGiFence))
	{
		dev.SyncDirectAfterAsyncFence(m_asyncAoGiFence);
		RCache.MarkRTDirty();
	}
	bool ssfx_PrevPos_Required = false;
	bool dxr_gi_replaced_ambient = false;
	if (!_menu_pp && (Device.true_pip_on || !svp_pass))
	{
		PIX_EVENT(ambient_and_indirect);
		clear_rt_neutral(rt_ssfx_temp, 0.0f, 0.0f, 0.0f, 1.0f);
		clear_rt_neutral(rt_ssfx_temp2, 0.0f, 0.0f, 0.0f, 1.0f);

		if (use_dxr_ao)
		{
			const auto dxrAoBind = CDxrManagerDX12::Instance().GetAoSrvBind();
			if (RImplementation.o.ssfx_ao)
			{
				if (auto* t = rtPtr(rt_ssfx_temp)) m_native_gfx->ExportExternalAO(t, dxrAoBind, Width, Height);
				native_gtao_consumed_in_combine1 = true;
			}
			else if (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra && ps_r_ssao > 0)
			{
				if (auto* t = rtPtr(rt_ssao_temp))
				{
					m_native_gfx->ExportExternalAO(t, dxrAoBind, Width, Height);
					native_gtao_consumed_in_combine1 = true;
				}
			}
		}
		else if (use_native_gtao)
		{
			if (!m_native_gfx->HasGtaoThisFrame()) // may already have run on the async queue
				m_native_gfx->DispatchGTAO(posRt, mvRt, svp_pass);
			if (m_native_gfx->HasGtaoThisFrame())
			{
				if (RImplementation.o.ssfx_ao)
				{
					// combine_1.ps samples ssfx_ao from r2_RT_ssfx_temp (see blender_combine.cpp)
					if (auto* t = rtPtr(rt_ssfx_temp)) m_native_gfx->ExportGTAO(t, Width, Height);
					native_gtao_consumed_in_combine1 = true;
				}
				else if (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra && ps_r_ssao > 0)
				{
					if (auto* t = rtPtr(rt_ssao_temp))
					{
						m_native_gfx->ExportGTAO(t, Width, Height);
						native_gtao_consumed_in_combine1 = true;
					}
				}
			}
		}
		else if (RImplementation.o.ssfx_ao && ps_ssfx_ao.y > 0.0f && s_ssfx_ao)
		{
			ssfx_PrevPos_Required = true;
			phase_ssfx_ao();
		}
		else if (!RImplementation.o.ssfx_ao && !svp_pass && ps_r_ssao > 0 && s_ssao)
		{
			if (RImplementation.o.ssao_opt_data && rt_half_depth && s_ssao->E[1])
				phase_downsamp();
			if (RImplementation.o.ssao_blur_on && rt_ssao_temp && s_ssao->E[0])
				phase_ssao();
		}

		const auto aoForGi = use_dxr_ao
			? CDxrManagerDX12::Instance().GetAoSrvBind()
			: m_native_gfx->GetGtaoSrvBind();
		const bool dxr_gi_enabled = (ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_gi && CDxrManagerDX12::Instance().IsReady());
		const bool use_dxr_gi = (!svp_pass && dxr_gi_enabled && hasHiZ && posRt && colRt && accRt &&
			m_native_gfx->GetSTBNTex() && m_native_gfx->GetHiZTex());
		const bool dlssRRActive = (ps_r4_upscaler == 2 && ps_r5_dlss_rr > 0 &&
			CStreamlineManager::Instance().IsDlssRRSupported());

		// World light volume: ONLY needed for Ultra SSR when DXR Reflections are OFF.
		// DXR GI uses SHARC directly and no longer pays for the redundant 3D voxel clipmap!
		const bool use_dxr_refl_now = (!svp_pass && ps_r5_dxr && ps_r5_dxr_reflections && CDxrManagerDX12::Instance().IsReady());
		const bool use_ssr_world_vol = (!svp_pass && !use_dxr_refl_now && ps_r4_native_ssr && ps_r__ssfx_ssr_enable && ps_r4_native_ssr_quality >= 2);
		if (m_native_world_gi && !svp_pass && hasHiZ && use_ssr_world_vol)
		{
			const bool hasLights = m_native_lighting && m_native_lighting->HasClustersThisFrame();
			m_native_world_gi->Dispatch(
				m_native_gfx->GetViewContext(),
				posRt, colRt, accRt, mvRt,
				hasLights ? m_native_lighting->GetClusterLightSrvBind() : xrDX12::NativePass::SSrvBind::Null(),
				hasLights ? m_native_lighting->GetClusterLightCount() : 0u,
				Width, Height);
		}

		if (use_dxr_gi || (svp_pass && dxr_gi_enabled))
		{
			if (rt_ssfx_il && !m_ssfx_il_cleared)
			{
				clear_rt_neutral(rt_ssfx_il, 0.0f, 0.0f, 0.0f, 0.0f);
				m_ssfx_il_cleared = true;
			}
			if (use_dxr_gi)
			{
				SyncLiveEnvmapsForDxr();
				if (CDxrManagerDX12::Instance().DispatchRayTracedGI(
					m_native_gfx->GetHiZTex(), posRt, colRt, accRt, mvRt, m_native_gfx->GetSTBNTex(),
					aoForGi,
					m_native_gfx->GetViewContext(),
					m_native_gfx->GetPrevViewProj(),
					m_native_gfx->HasPrevHiZ(),
					dlssRRActive,
					Width, Height))
				{
					dxr_gi_replaced_ambient = (ps_r5_dxr_gi_replace != 0);
				}
			}
		}
		else if (use_dxr_ao || use_native_gtao)
		{
			// Native XeGTAO / DXR AO handles multi-bounce ambient occlusion; suppress SSS's heavy
			// 32-sample screen-space IL pass (and its forced rt_ssfx_prevPos copy) unless the user
			// disables Native Graphics / Native AO to fall back to SSS.
			if (rt_ssfx_il && !m_ssfx_il_cleared)
			{
				clear_rt_neutral(rt_ssfx_il, 0.0f, 0.0f, 0.0f, 0.0f);
				m_ssfx_il_cleared = true;
			}
		}
		else if (RImplementation.o.ssfx_il && ps_ssfx_il.y > 0.0f && s_ssfx_ao)
		{
			ssfx_PrevPos_Required = true;
			m_ssfx_il_cleared = false;
			phase_ssfx_il();
		}
	}

	clear_rt_neutral(rt_Generic_0, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Generic_1, 127.0f / 255.0f, 127.0f / 255.0f, 0.0f, 127.0f / 255.0f);
	u_setrt(rt_Generic_0, rt_Generic_1, rt_Heat, baseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// 1. Skybox & Clouds (pin SVP sky to Main tonemap under NVG so scope clouds match eye view)
	if (g_pGamePersistent)
	{
		extern Fvector4 ps_dev_param_8;
		PIX_EVENT(render_sky);
		const bool svp_nvg_sky = Device.true_pip_on && svp_pass && ps_dev_param_8.x >= 1.f &&
			RImplementation.TargetMain && !isMain && RImplementation.TargetMain->rt_LUM_pool[0] &&
			RImplementation.TargetMain->rt_LUM_pool[0]->pSurface && t_LUM_dest;
		if (svp_nvg_sky)
			t_LUM_dest->surface_set(RImplementation.TargetMain->rt_LUM_pool[0]->pSurface);

		g_pGamePersistent->Environment().RenderSky();
		g_pGamePersistent->Environment().RenderClouds();

		if (svp_nvg_sky && rt_LUM_pool[1] && rt_LUM_pool[1]->pSurface)
			t_LUM_dest->surface_set(rt_LUM_pool[1]->pSurface);
	}

	// 2. Deferred Combine 1 (G-Buffer + Accumulator + Hemi/Ambient + Fog -> rt_Generic_0)
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	u32 Offset = 0;

	if (!_menu_pp && s_combine && s_combine->E[0] && g_pGamePersistent)
	{
		PIX_EVENT(combine_1);
		CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
		const float minamb = 0.001f;
		Fvector4 ambclr{
			_max(envdesc.ambient.x * 2.0f, minamb),
			_max(envdesc.ambient.y * 2.0f, minamb),
			_max(envdesc.ambient.z * 2.0f, minamb),
			0.0f
		};
		ambclr.mul(ps_r2_sun_lumscale_amb + g_pGamePersistent->nv_shader_data.lum_factor);

		Fvector4 envclr{
			(envdesc.hemi_color.x * 2.0f + EPS) * 2.0f * ps_r2_sun_lumscale_hemi,
			(envdesc.hemi_color.y * 2.0f + EPS) * 2.0f * ps_r2_sun_lumscale_hemi,
			(envdesc.hemi_color.z * 2.0f + EPS) * 2.0f * ps_r2_sun_lumscale_hemi,
			envdesc.weight
		};
		// Phase 1 Real-RT Lighting: when physical Sky + Multi-Bounce RTGI ran into rt_Accumulator,
		// zero out combine_1's baked diffuse hemi & ambient while keeping envclr.w (sky cubemap blend)
		// so Atmospherics fog/sky/NVG/tonemap stay 100% intact and rooms darken naturally!
		if (dxr_gi_replaced_ambient)
		{
			ambclr.set(0.0f, 0.0f, 0.0f, 0.0f);
			envclr.x = 0.0f;
			envclr.y = 0.0f;
			envclr.z = 0.0f;
		}
		Fvector4 fogclr{ envdesc.fog_color.x, envdesc.fog_color.y, envdesc.fog_color.z, 0.0f };

		const float cur_fov = GetActiveFov();
		const float fovRatio = tanf(deg2rad(67.5f * 0.5f)) / _max(tanf(deg2rad(cur_fov * 0.5f)), 0.01f);
		const float fSSAONoise = 2.0f * fovRatio;
		const float fSSAOKernelSize = 150.0f * fovRatio;

		Fvector4 sunclr{ 0, 0, 0, 0 }, sundir{ 0, -1, 0, 0 };
		if (light* fuckingsun = static_cast<light*>(RImplementation.Lights.sun_adapted._get()))
		{
			Fvector L_dir, L_clr;
			L_clr.set(fuckingsun->color.r, fuckingsun->color.g, fuckingsun->color.b);
			const float L_spec = u_diffuse2s(L_clr);
			GetActiveView().transform_dir(L_dir, fuckingsun->direction);
			L_dir.normalize();
			sunclr.set(L_clr.x, L_clr.y, L_clr.z, L_spec);
			sundir.set(L_dir.x, L_dir.y, L_dir.z, 0.0f);
		}

		// Bind live environment cubemaps (force lazy-load if deferred during level_Load)
		if (envdesc.m_pDescriptorMixer)
		{
			auto& envdescren = *reinterpret_cast<dxEnvDescriptorMixerRender*>(&*envdesc.m_pDescriptorMixer);
			const STextureList& sky_textures = envdescren.sky_r_textures;
			if (sky_textures.size() >= 1 && sky_textures[0].second && !sky_textures[0].second->IsLoaded())
				sky_textures[0].second->Load();
			if (sky_textures.size() >= 2 && sky_textures[1].second && !sky_textures[1].second->IsLoaded())
				sky_textures[1].second->Load();
			const STextureList& env_textures = envdescren.sky_r_textures_env;
			if (env_textures.size() >= 1 && env_textures[0].second && !env_textures[0].second->IsLoaded())
				env_textures[0].second->Load();
			if (env_textures.size() >= 2 && env_textures[1].second && !env_textures[1].second->IsLoaded())
				env_textures[1].second->Load();
			ID3DBaseTexture* e0 = (env_textures.size() >= 1 && env_textures[0].second) ? env_textures[0].second->surface_get() : nullptr;
			ID3DBaseTexture* e1 = (env_textures.size() >= 2 && env_textures[1].second) ? env_textures[1].second->surface_get() : nullptr;
			xrDX12::HoldSkyUntilLoaded(e0, e1);
			if (t_envmap_0) t_envmap_0->surface_set(e0);
			_RELEASE(e0);
			if (t_envmap_1) t_envmap_1->surface_set(e1);
			_RELEASE(e1);
		}

		const float scale_X = float(Width) / float(TEX_jitter);
		const float scale_Y = float(Height) / float(TEX_jitter);

		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(-1,  1, 0, 1, 0, 0,       scale_Y); ++pv;
		pv->set(-1, -1, 0, 0, 0, 0,       0);       ++pv;
		pv->set( 1,  1, 1, 1, 0, scale_X, scale_Y); ++pv;
		pv->set( 1, -1, 1, 0, 0, scale_X, 0);       ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		RCache.set_Element(s_combine->E[0]);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
		RCache.set_Geometry(g_combine);
		RCache.set_c("m_v2w", mInvView);
		RCache.set_c("L_ambient", ambclr);
		RCache.set_c("Ldynamic_color", sunclr);
		RCache.set_c("Ldynamic_dir", sundir);
		RCache.set_c("env_color", envclr);
		RCache.set_c("fog_color", fogclr);
		RCache.set_c("ssao_noise_tile_factor", fSSAONoise);
		RCache.set_c("ssao_kernel_size", fSSAOKernelSize);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// 2b. Standalone Jimenez multi-bounce colored XeGTAO / DXR AO when combine_1 did not read an AO RT
	// (Skip when RTGI already replaced ambient and applied micro-crevice grounding in CSApply!)
	if (!dxr_gi_replaced_ambient && use_dxr_ao && !native_gtao_consumed_in_combine1 && !_menu_pp && gen0Rt)
	{
		m_native_gfx->ApplyExternalAOStandalone(gen0Rt, CDxrManagerDX12::Instance().GetAoSrvBind(), posRt, colRt, accRt, Width, Height);
	}
	else if (!dxr_gi_replaced_ambient && use_native_gtao && !native_gtao_consumed_in_combine1 && !_menu_pp && m_native_gfx->HasGtaoThisFrame() && gen0Rt)
	{
		m_native_gfx->ApplyGTAOStandalone(gen0Rt, posRt, colRt, accRt, Width, Height);
	}

	// Before the snapshot below so reflections and water see the dimmed rooms too
	// (Skip when RTGI already replaced ambient — physical ray-traced darkness replaces artificial interior dimming!)
	if (!dxr_gi_replaced_ambient && ps_r4_native_graphics && ps_r4_native_interior_darkness > 0.0f && !_menu_pp && hasHiZ)
		m_native_gfx->ApplyInteriorDarkness(gen0Rt, posRt, accRt, Width, Height);

	// 2c. Night / underground dominant dynamic-light contact shadow grounding (before pre-SSR snapshot)
	// Mutually exclusive with DXR dynamic light shadows to prevent double-darkening dynamic lights
	if (!_menu_pp && !svp_pass && ps_r4_native_graphics && ps_r4_native_contact_shadows &&
		hasHiZ && gen0Rt && posRt && m_native_gfx->HasContactShadowsThisFrame() &&
		!m_native_gfx->GetViewContext().sunActive &&
		!CDxrManagerDX12::Instance().HasDynLightsThisFrame())
	{
		m_native_gfx->ApplyNightContactShadowsToScene(gen0Rt, posRt, Width, Height);
	}

	// Copy pre-SSR scene snapshot to rt_Generic_temp for SSR and water refraction (matches stock
	// SSS24 pipeline so wet/puddle SSR on submerged terrain never bleeds through shallow water).
	{
		PIX_EVENT(copy_scene_opaque);
		copy_rt(rt_Generic_temp, rt_Generic_0);
	}
	bool gen0_dirty = false;

	// 2d. DXR Hardware Reflections / Stochastic Hi-Z GGX SSR + World-Space Local Specular IBL Fallback
	const bool ssr_allowed = ps_r__ssfx_ssr_enable && (!svp_pass || ps_r__svp_skip_ssr < 2);
	const bool use_dxr_refl = (!svp_pass && !_menu_pp && ps_r4_native_graphics && ps_r5_dxr && ps_r5_dxr_reflections &&
		hasHiZ && posRt && colRt && genTmp &&
		CDxrManagerDX12::Instance().IsReady() && m_native_gfx->GetHiZTex() != nullptr &&
		m_native_gfx->GetSTBNTex() != nullptr && mvRt != nullptr && lum0Rt != nullptr);
	const bool use_native_ssr = (ps_r4_native_graphics && ps_r4_native_ssr && ssr_allowed && hasHiZ &&
		posRt && colRt && genTmp && !_menu_pp);
	if (use_dxr_refl || use_native_ssr)
	{
		CNativeWorldGI* wgiSrc = (RImplementation.TargetMain && RImplementation.TargetMain->m_native_world_gi)
			? RImplementation.TargetMain->m_native_world_gi : m_native_world_gi;
		const bool hasWgiIbl = (!svp_pass && ps_r4_native_ssr_quality >= 2 && wgiSrc && wgiSrc->HasClipmapValid());
		xrDX12::NativePass::SCbvSlice wgiCb{};
		if (hasWgiIbl)
			wgiCb = xrDX12::NativePass::UploadCB(&wgiSrc->GetSpecFallbackCB(), sizeof(CNativeWorldGI::SWgiSpecFallbackCB));

		auto ssrEnv0 = texSrvBind(t_envmap_0);
		auto ssrEnv1 = texSrvBind(t_envmap_1);
		if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv && g_pGamePersistent->Environment().CurrentEnv->m_pDescriptorMixer)
		{
			auto& envdescren = *reinterpret_cast<dxEnvDescriptorMixerRender*>(&*g_pGamePersistent->Environment().CurrentEnv->m_pDescriptorMixer);
			const STextureList& sky_textures = (CRenderThread::IsOnRenderThread() && envdescren.rt_snapshot_valid)
				? envdescren.rt_sky_r_textures : envdescren.sky_r_textures;
			if (sky_textures.size() >= 1 && sky_textures[0].second && sky_textures[0].second->get_SRView())
				ssrEnv0 = texSrvBind(sky_textures[0].second);
			if (sky_textures.size() >= 2 && sky_textures[1].second && sky_textures[1].second->get_SRView())
				ssrEnv1 = texSrvBind(sky_textures[1].second);
		}
		const bool dlssRRActive = (ps_r4_upscaler == 2 && ps_r5_dlss_rr > 0 &&
			CStreamlineManager::Instance().IsDlssRRSupported());

		bool dxrReflHandled = false;
		if (use_dxr_refl)
		{
			if (CDxrManagerDX12::Instance().DispatchRayTracedReflections(
				m_native_gfx->GetHiZTex(), m_native_gfx->GetHiZMipCount(),
				posRt, colRt, genTmp, mvRt, m_native_gfx->GetSTBNTex(),
				ssrEnv0, ssrEnv1, lum0Rt,
				hasWgiIbl ? &wgiSrc->GetSpecFallbackCB() : nullptr,
				hasWgiIbl ? wgiSrc->GetClipmapRadSrv(0) : xrDX12::NativePass::SSrvBind::Null(),
				hasWgiIbl ? wgiSrc->GetClipmapRadSrv(1) : xrDX12::NativePass::SSrvBind::Null(),
				m_native_gfx->GetViewContext(),
				m_native_gfx->GetPrevViewProj(),
				m_native_gfx->HasPrevHiZ(),
				dlssRRActive,
				Width, Height))
			{
				if (gen0Rt)
				{
					m_native_gfx->ApplyExternalSSRToScene(gen0Rt, CDxrManagerDX12::Instance().GetReflSrvBind(), Width, Height);
					gen0_dirty = true;
				}
				dxrReflHandled = true;
			}
		}

		if (!dxrReflHandled && use_native_ssr)
		{
			m_native_gfx->DispatchSSR(
				posRt, colRt, genTmp, mvRt,
				ssrEnv0, ssrEnv1, lum0Rt, svp_pass,
				wgiCb,
				hasWgiIbl ? wgiSrc->GetClipmapRadSrv(0) : xrDX12::NativePass::SSrvBind::Null(),
				hasWgiIbl ? wgiSrc->GetClipmapRadSrv(1) : xrDX12::NativePass::SSrvBind::Null());
			if (m_native_gfx->HasSsrThisFrame() && gen0Rt)
			{
				m_native_gfx->ApplySSRToScene(gen0Rt, Width, Height);
				gen0_dirty = true;
			}
		}
	}
	else if (!_menu_pp && RImplementation.o.ssfx_ssr && ssr_allowed && s_ssfx_ssr)
	{
		ssfx_PrevPos_Required = true;
		phase_ssfx_ssr();
		gen0_dirty = true;
	}

	// 2e2. SSS24 dynamic rain ripples simulation (once per frame on Main)
	{
		const bool need_ssfx_ripples = RImplementation.o.ssfx_water
			|| RImplementation.o.ssfx_terrain || ps_r2_ls_flags.test(R3FLAG_DYN_WET_SURF);
		if (!svp_pass && !_menu_pp && RImplementation.o.ssfx_rain_ripples && need_ssfx_ripples)
			phase_ssfx_rain_ripples();
	}

	// 2f. Water rendering (SSS 24 Water SSR + Blur + Waves + Draw)
	// Note: rt_Generic_temp intentionally stays on the pre-SSR snapshot during water so
	// ssfx_water refraction never picks up underwater terrain puddle SSR reflections.
	{
		PIX_EVENT(render_water);

		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();

		const bool water_chain = RImplementation.o.ssfx_water && !RImplementation.o.ssfx_ice && s_ssfx_water_ssr && s_ssfx_water_blur
			&& ((svp_pass && ps_r__svp_skip_ssr == 0) || !svp_pass);
		const bool lean_water = (ps_r__pp_lean != 0) && RImplementation.GMBase.RGraph.mapWater.empty();
		if (water_chain && lean_water)
		{
			if (!m_lean_water_cleared)
			{
				clear_rt_neutral(rt_ssfx_water, 0.0f, 0.0f, 0.0f, 1.0f);
				m_lean_water_cleared = true;
			}
		}
		if (water_chain && !lean_water && !_menu_pp)
		{
			m_lean_water_cleared = false;
			clear_rt_neutral(rt_ssfx_temp, 0.0f, 0.0f, 0.0f, 1.0f);
			clear_rt_neutral(rt_ssfx_temp2, 0.0f, 0.0f, 0.0f, 1.0f);

			u_setrt(rt_ssfx_temp, nullptr, nullptr, nullptr);
			const float w = float(Width);
			const float h = float(Height);
			const float water_res = _max(ps_ssfx_water.x, 1.0f);
			set_viewport_size(HW.pContext, w / water_res, h / water_res);

			RCache.set_xform_world(Fidentity);
			RImplementation.GMBase.r_dsgraph_render_water_ssr();

			set_viewport_size(HW.pContext, w, h);
			copy_rt(rt_ssfx_water, rt_ssfx_temp);
			phase_ssfx_water_blur();
			if (!svp_pass)
				phase_ssfx_water_waves();
		}

		if (!RImplementation.o.ssfx_ice && !RImplementation.GMBase.RGraph.mapWater.empty())
		{
			ref_rt waterMvRt = RImplementation.o.ssfx_motionvectors ? rt_ssfx_motion_vectors : ref_rt(nullptr);
			u_setrt(rt_Generic_0, nullptr, waterMvRt, baseZB);
			RCache.set_Stencil(FALSE);
			RCache.set_ColorWriteEnable();
			Device.m_SecondViewport.force_water_reflect = svp_pass && (ps_r__svp_skip_ssr == 0);
			RCache.set_xform_world(Fidentity);
			const u32 water_calls0 = RCache.stat.calls;
			RImplementation.GMBase.r_dsgraph_render_water(!svp_pass);
			if (RCache.stat.calls != water_calls0)
				gen0_dirty = true;
			Device.m_SecondViewport.force_water_reflect = false;
		}
	}

	// 2g. SSS Rain Refraction Buffer + Rain/Thunderbolts (before forward, matching R4)
	if (!_menu_pp && g_pGamePersistent)
	{
		PIX_EVENT(render_rain);
		if (RImplementation.o.ssfx_rain && s_ssfx_rain)
			phase_ssfx_rain();
		u_setrt(rt_Generic_0, nullptr, rt_ssfx_motion_vectors, baseZB);
		const u32 last_calls0 = RCache.stat.calls;
		g_pGamePersistent->Environment().RenderLast();
		if (RCache.stat.calls != last_calls0)
			gen0_dirty = true;
	}

	// Refresh rt_Generic_temp before forward rendering (for glass refraction & Forward+ particle lighting)
	const bool want_fwd_particle_lights = (!svp_pass && !_menu_pp &&
		ps_r4_native_graphics && ps_r4_clustered_lights && hasHiZ &&
		m_native_lighting && m_native_lighting->HasClustersThisFrame() &&
		posRt && genTmp && genRt && gen0Rt);
	const bool need_upscaler_reactive_delta = (isMain && !svp_pass && !_menu_pp &&
		ps_r4_upscaler >= 2 && CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler) &&
		m_native_gfx && genTmp && gen0Rt);
	const bool do_copy_scene_water = (gen0_dirty || want_fwd_particle_lights);
	if (need_upscaler_reactive_delta && do_copy_scene_water)
	{
		// Capture SSR reflections, water surface, and rain streak delta BEFORE rt_Generic_temp is refreshed
		m_native_gfx->AccumulateUpscalerReactiveDelta(genTmp, gen0Rt, Width, Height, 0.045f, 0.90f, 0.72f, false);
	}
	if (do_copy_scene_water)
	{
		PIX_EVENT(copy_scene_water);
		copy_rt(rt_Generic_temp, rt_Generic_0);
	}

	if (isMain)
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(5); // TS_Comb1End

	// 3. Forward Rendering (Alpha-blended geometry, Particles, Rain, HUD, True PIP Reticle)
	u_setrt(rt_Generic_0, rt_Heat, rt_ssfx_motion_vectors, baseZB);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_Stencil(FALSE);
	RCache.set_ColorWriteEnable();
	const u32 fwd_calls0 = RCache.stat.calls;
	RImplementation.render_forward();

	// 3b. Forward+ Clustered Dynamic Lighting on World Smoke, Gunsmoke, Storm Rain & Campfire Plumes
	if (want_fwd_particle_lights && RCache.stat.calls != fwd_calls0)
	{
		copy_rt(rt_Generic, rt_Generic_0);
		m_native_lighting->ApplyForwardParticleLighting(
			m_native_gfx->GetViewContext(), gen0Rt, posRt, genTmp, genRt, Width, Height);
	}
	if (need_upscaler_reactive_delta)
	{
		// Capture forward-rendered particles (fire, smoke, gunsmoke, sparks, muzzle flashes, anomalies, glass)
		// before volumetric fog and LUT grading so DLSS / FSR 3.1 reactive masks stay clean and ghost-free.
		m_native_gfx->AccumulateUpscalerReactiveDelta(genTmp, gen0Rt, Width, Height, 0.025f, 1.65f, 0.95f, do_copy_scene_water);
	}
	if (isMain)
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(6); // TS_FwdEnd

	// 3c. 3D Froxel Volumetric Fog & God Rays Apply (Main + zero-cost SVP reprojection) OR Legacy Volumetric Combine
	const bool native_froxels_active = (ps_r4_native_graphics && ps_r4_volumetric_froxels &&
		((!svp_pass && m_froxels) || (svp_pass && RImplementation.TargetMain && RImplementation.TargetMain->m_froxels)));
	if (!_menu_pp && !(svp_pass && ps_r__svp_skip_volumetric) && native_froxels_active && gen0Rt && posRt && lum0Rt)
	{
		// Synchronize Direct queue with any in-flight Async Compute Froxel passes before sampling m_integratedTex
		xrDX12::CDx12Device::Instance().SyncDirectAfterAsyncCompute();
		RCache.MarkRTDirty();
		if (!svp_pass && m_froxels)
		{
			m_froxels->ApplyToScene(gen0Rt, posRt, lum0Rt, Width, Height);
		}
		else if (svp_pass && RImplementation.TargetMain && RImplementation.TargetMain->m_froxels)
		{
			Fmatrix svpInvVP;
			D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&svpInvVP), nullptr, reinterpret_cast<const D3DXMATRIX*>(&mFull));
			auto* mainLum0 = rtPtr(RImplementation.TargetMain->rt_LUM_pool[0]);
			const Fvector camPos = GetActiveCamPos();
			const Fvector camDir = GetActiveCamDir();
			RImplementation.TargetMain->m_froxels->ApplyToScene(
				gen0Rt, posRt, mainLum0 ? mainLum0 : lum0Rt,
				Width, Height, &svpInvVP, &camPos, &camDir);
		}
	}
	else if (!_menu_pp && !native_froxels_active && !(svp_pass && ps_r__svp_skip_volumetric) &&
		(m_bHasActiveVolumetric || m_bHasActiveVolumetric_spot) && s_combine_volumetric)
	{
		phase_combine_volumetric();
	}

	// 4. Shader Bus scene stage + readback, then Bloom & Eye-Adaptation Luminance
	phase_bus(ShaderBus::stage_scene);
	bus_readback_capture(ShaderBus::readback_scene, rt_Generic_0 ? rt_Generic_0->pSurface : nullptr);

	RCache.set_Stencil(FALSE);
	phase_bloom();

	// 4b. Distortion pass (heat shimmer over campfires, anomalies, refractions)
	BOOL bDistort = RImplementation.o.distortion_enabled;
	if (bDistort &&
		RImplementation.GMBase.RGraph.mapStaticSorted.Distort.empty() &&
		RImplementation.GMBase.RGraph.mapDynamicSorted.Distort.empty() &&
		RImplementation.GMBase.RGraph.mapHUDSorted.Distort.empty() &&
		!_menu_pp)
	{
		bDistort = FALSE;
	}
	if (bDistort && rt_Generic_1)
	{
		PIX_EVENT(render_distort_objects);
		u_setrt(rt_Generic_1, nullptr, nullptr, baseZB);
		clear_rt_neutral(rt_Generic_1, 127.0f / 255.0f, 127.0f / 255.0f, 0.0f, 127.0f / 255.0f);
		RCache.set_CullMode(CULL_CCW);
		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();
		RImplementation.GMBase.r_dsgraph_render_distort();
		if (g_pGamePersistent)
			g_pGamePersistent->OnRenderPPUI_PP();
		// True PIP distort guard: keep the composited scope lens neutral so combine_2 never warps it
		if (ps_r__svp_distort_guard && Device.true_pip_on && isMain &&
			Device.IsRenderSVPActive() && !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
		{
			EnsureScopeShaders();
			draw_scope(s_svp_distort_stamp, []() { RCache.set_c("scope_phase", 0); });
		}
	}

	// Mutual exclusion flags (1:1 parity with R4: never double-run legacy & native passes)
	const bool native_bloom_active = (ps_r4_native_graphics && ps_r4_native_bloom && hasHiZ && gen0Rt != nullptr);

	// 4b0. Legacy screen-space sunshafts & fog scattering (skipped whenever Native 3D Froxel Volumetrics are active)
	if (!_menu_pp && !native_froxels_active && s_sunshafts)
	{
		if (ps_sunshafts_mode == R2SS_SCREEN_SPACE || ps_sunshafts_mode == R2SS_COMBINE_SUNSHAFTS)
			phase_sunshafts();
	}
	const bool run_legacy_fog_scat = (!_menu_pp && !native_froxels_active && RImplementation.o.ssfx_fog && ps_ssfx_fog_scattering > 0 && s_ssfx_fog_scattering);
	if (run_legacy_fog_scat)
		phase_ssfx_fog_scattering();

	// 4b1. True PIP SVP TAA (runs on SVP pass before lens capture so scope interior is antialiased)
	const bool svp_dlss_skip_aa = (ps_r__svp_dlss != 0 && svp_pass);
	const bool hw_upscaler_ready = (isMain && !svp_pass && ps_r4_native_graphics != 0 && ps_r4_upscaler >= 2 &&
		CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler));
	const bool native_temporal_wanted = (ps_r4_native_graphics != 0) &&
		((ps_r4_upscaler >= 2) || (ps_r4_upscaler == 1 && ps_r4_native_taa != 0));
	const bool native_taa_enabled = (native_temporal_wanted && hasHiZ && gen0Rt && posRt);
	// Allow SSS TAA to run cleanly whenever engine upscaling/Native TAA is disabled (r4_upscaler 0 or r4_native_taa 0)
	const bool legacy_taa_wanted = (!native_temporal_wanted && RImplementation.o.ssfx_taa && ps_ssfx_taa.x > 0.0f && s_ssfx_taa);
	if (svp_pass)
		svp_gun_split();
	if (svp_pass && !svp_dlss_skip_aa)
	{
		if (native_taa_enabled)
		{
			m_native_gfx->DispatchAndApplyTAA(gen0Rt, posRt, mvRt, Width, Height, true, m_taa_seed_history);
			m_taa_seed_history = false;
		}
		else if (legacy_taa_wanted)
		{
			phase_ssfx_taa();
		}
	}

	if (svp_pass)
		svp_gun_composite();

	const bool isScaledMain = (isMain && !svp_pass && IsScaled() && rt_scene_aa && rt_scene_final);

	// 4b1b. SSS Motion Blur (skipped on SVP when r__svp_skip_motionblur is set).
	// When a hardware temporal upscaler (DLSS/FSR) is active, never blur the low-res jittered frame
	// BEFORE upscaling (it destroys sub-pixel edges and causes severe ghosting); defer it post-upscale
	// at 100% native resolution instead.
	const bool want_ssfx_mblur = (!_menu_pp && RImplementation.o.ssfx_motionblur && ps_ssfx_motionblur.y > 0.0f && s_ssfx_motion_blur &&
		!svp_dlss_skip_aa && !(svp_pass && ps_r__svp_skip_motionblur));
	if (want_ssfx_mblur && !hw_upscaler_ready)
	{
		phase_ssfx_motion_blur();
	}

	// 4b2. 3DSS / True PIP Scope Reticle & Lens Composite (Main viewport only)
	// When True PIP is OFF and DLSS / FSR / Native TAA is active, defer legacy 3DSS until AFTER upscaling/TAA
	// so the zoomed scope interior and reticle stay razor-sharp at full display resolution.
	const bool defer_legacy_3dss = (isMain && !Device.true_pip_on && scope_3D_fake_enabled &&
		m_native_gfx && (isScaledMain || hw_upscaler_ready || native_taa_enabled));
	// When True PIP is ON and DLSS / FSR is active, also defer lens/reticle compositing until AFTER
	// upscaling + SwitchToDisplayResolution() so the SVP image and crisp reticle render at 100% display resolution.
	const bool defer_true_pip = (isMain && Device.true_pip_on && m_native_gfx &&
		(isScaledMain || hw_upscaler_ready));
	if (isMain && !defer_legacy_3dss && !defer_true_pip &&
		(scope_3D_fake_enabled ||
			(Device.true_pip_on &&
				(Device.IsRenderSVPActive() ||
					!RImplementation.GMBase.RGraph.mapReflexHUDSorted.empty() ||
					!RImplementation.GMBase.RGraph.mapTransparentHUDSorted.empty() ||
					!RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty()))))
	{
		phase_3DSSReticle();
	}

	// 4b3. Blur Pyramid (runs only when an active consumer reads rt_blur_2/4/8: NVG, HeatVision, scopes, legacy DoF/PP bloom, gasmask)
	extern Fvector4 ps_dev_param_8;
	const bool nvg_or_hv = (ps_r2_nightvision > 0 || ps_r2_heatvision > 0 || floorf(ps_dev_param_8.x) >= 1.0f);
	const bool run_legacy_dof = (ps_r2_ls_flags.test(R2FLAG_DOF) && !(svp_pass && ps_r__svp_skip_dof));
	const bool run_legacy_pp_bloom = (!RImplementation.o.ssfx_bloom && !native_bloom_active);
	const bool scope_needs_blur = (!svp_pass) && (scope_fake_enabled || Device.IsRenderSVPActive() || !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty());
	// Atmospherics v2.69 combine_2_naa.ps samples s_blur_2 when USE_DISTORT + ATMOS_BLOOM_PHYS is active
	// or if the user enables ATMOS_CLARITY in atmos_opt_clarity.h.
	static int s_atmosClarityEnabled = -1;
	if (s_atmosClarityEnabled < 0)
	{
		s_atmosClarityEnabled = 0;
		string_path clarityPath;
		strconcat(sizeof(clarityPath), clarityPath, ::Render->getShaderPath(), "atmos_opt_clarity.h");
		if (IReader* R = FS.r_open("$game_shaders$", clarityPath))
		{
			xr_string src(static_cast<const char*>(R->pointer()), R->length());
			FS.r_close(R);
			if (src.find("ATMOS_CLARITY 1") != xr_string::npos || src.find("ATMOS_CLARITY\t1") != xr_string::npos)
				s_atmosClarityEnabled = 1;
		}
	}
	const bool atmos_needs_blur = (bDistort && RImplementation.o.ssfx_bloom) || (s_atmosClarityEnabled != 0);

	const bool need_phase_blur = (run_legacy_dof || run_legacy_fog_scat || run_legacy_pp_bloom || nvg_or_hv || scope_needs_blur || atmos_needs_blur || ps_r2_mask_control.x > 0.0f);
	if (need_phase_blur && s_blur && rt_blur_2 && rt_blur_4 && rt_blur_8)
	{
		PIX_EVENT(phase_blur);
		phase_blur();
	}

	// 4b4. Native Compute 6-Mip Karis Dual-Kawase Bloom (additive onto rt_Generic_0) OR SSS Bloom OR legacy PP Bloom fallback
	const bool hdr10_bloom_active = (isMain && !_menu_pp && RImplementation.o.dx11_hdr10 && !isScaledMain && ps_r4_hdr10_bloom_on != 0);
	if (native_bloom_active)
	{
		if (rt_ssfx_bloom1)
			clear_rt_neutral(rt_ssfx_bloom1, 0.0f, 0.0f, 0.0f, 0.0f);
		if (!_menu_pp && !nvg_or_hv && !hdr10_bloom_active && (!svp_pass || ps_r__svp_bloom))
			m_native_gfx->DispatchAndExportBloom(gen0Rt, rtPtr(rt_ssfx_bloom_emissive), mvRt, Width, Height, svp_pass);
	}
	else if (hdr10_bloom_active)
	{
		if (rt_ssfx_bloom1)
			clear_rt_neutral(rt_ssfx_bloom1, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	else if (RImplementation.o.ssfx_bloom && s_ssfx_bloom)
	{
		if (!svp_pass || ps_r__svp_bloom)
			phase_ssfx_bloom();
		else if (rt_ssfx_bloom1)
			clear_rt_neutral(rt_ssfx_bloom1, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	else if (run_legacy_pp_bloom && s_pp_bloom)
	{
		phase_pp_bloom();
	}
	if (isMain)
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(7); // TS_BloomEnd

	// 4b5. Legacy DoF, Color LUT, Gasmask DuDv/Drops, NightVision (+ True PIP NVG Split), HeatVision & Fakescope
	if (run_legacy_dof && s_dof)
		phase_dof();

	if (!(svp_pass && ps_r__svp_skip_lut) && s_lut)
		phase_lut();

	// 4c. Anti-Aliasing / Upscaling (strict mutual exclusion: Hardware Upscaler / Native TAA supersedes SMAA).
	// Screen-locked eye overlays (gasmask, raindrops, NVG, heatvision, fakescope) run AFTER upscaling/TAA below
	// so temporal upscalers (DLSS/DLAA/FSR/TAA) never reproject fixed screen masks or animated grain with
	// world-space camera motion vectors.
	const bool cameraCutThisFrame = (isMain && !svp_pass && m_native_gfx) ? m_native_gfx->ConsumeCameraCut() : false;
	if (isMain)
	{
		if (cameraCutThisFrame)
			m_taa_seed_history = true;
		const bool legacy_svp_frame_now = !Device.true_pip_on && (Device.m_rt_view.legacy_svp_frame || Device.m_SecondViewport.IsSVPFrame());
		if ((hw_upscaler_ready || native_taa_enabled || legacy_taa_wanted || isScaledMain) && !legacy_svp_frame_now)
		{
			phase_ssfx_taa();
		}
		else if (ps_smaa_quality > 0 && s_smaa)
		{
			phase_smaa();
		}
		else if (m_native_gfx)
		{
			m_native_gfx->InvalidateHistory();
		}
	}

	if (want_ssfx_mblur && hw_upscaler_ready && !isScaledMain)
	{
		phase_ssfx_motion_blur();
	}

	if (ssfx_PrevPos_Required && rt_ssfx_prevPos && rt_Position)
		copy_rt(rt_ssfx_prevPos, rt_Position);

	// 4d. Switch to native display resolution after upscaling so post-DLSS 3DSS scopes, eye overlays, 3D PDA, combine_2 & phase_pp run at 100% display res
	static const shared_str s_rtNameGeneric0(r2_RT_generic0);
	static const shared_str s_rtNameAlbedo(r2_RT_albedo);
	static const shared_str s_rtNameGeneric(r2_RT_generic);
	static const shared_str s_rtNamePos(r2_RT_P);
	static const shared_str s_rtNameHeat(r2_RT_heat);
	const bool scaledHeatOverride = (isScaledMain && rt_upscaled_heat && rt_upscaled_heat->pTexture
		&& (ps_r2_heatvision > 0 || ps_r2_nightvision > 0));
	if (isScaledMain)
	{
		SwitchToDisplayResolution();
		if (rt_scene_aa && rt_scene_aa->pTexture)
			RCache.override_Texture(s_rtNameGeneric0, rt_scene_aa->pTexture);
		if (rt_upscaled_pos && rt_upscaled_pos->pTexture)
			RCache.override_Texture(s_rtNamePos, rt_upscaled_pos->pTexture);
		if (scaledHeatOverride)
			RCache.override_Texture(s_rtNameHeat, rt_upscaled_heat->pTexture);
	}

	// Suppress ssfx_jitter for all post-upscaling/post-TAA draws (deferred 3DSS, eye overlays,
	// and HUD_AFTER_UPSCALING: 3D PDA pda_overlay, reflex reticles, weapon laser dots) so shaders
	// calling ssfx_taa_jitter() stay rock-solid on the unjittered display-resolution frame.
	extern bool g_post_upscaling_suppress_jitter;
	struct SPostUpscaleJitterGuard
	{
		bool prev;
		explicit SPostUpscaleJitterGuard(bool active) : prev(g_post_upscaling_suppress_jitter)
		{
			if (active)
				g_post_upscaling_suppress_jitter = true;
		}
		~SPostUpscaleJitterGuard() { g_post_upscaling_suppress_jitter = prev; }
	} postUpscaleJitterGuard(!svp_pass);

	// 4e. Deferred legacy 3DSS reticle pass (r__svpscope 0 + DLSS/FSR/Native TAA) at full display resolution
	bool displayDepthCopied = false;
	if (isMain && defer_legacy_3dss && !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
	{
		if (isScaledMain && rt_scene_aa && rt_scene_final && rt_upscaled_pos && m_native_gfx)
		{
			static const shared_str s_rtNameGenericTemp("$user$generic_temp");
			static const shared_str s_rtNameGeneric2(r2_RT_generic2);
			static const shared_str s_rtNameSceneFinal(r2_RT_scene_final);
			static const shared_str s_rtNameUpscaledPos(r2_RT_upscaled_pos);
			static const shared_str s_rtNameUpscaledHeat(r2_RT_upscaled_heat);

			if (auto* scaledDepthRt = GetScaledDepthRt(); scaledDepthRt && HW.secret_pBaseZB)
			{
				m_native_gfx->CopyDepthToDsv(scaledDepthRt, HW.secret_pBaseZB, DisplayWidth, DisplayHeight);
				displayDepthCopied = true;
			}
			else if (HW.secret_pBaseZB)
			{
				clear_dsv(HW.secret_pBaseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
			}

			if (auto* sceneFinalRt = rtPtr(rt_scene_final); sceneFinalRt && rt_scene_aa && rt_scene_aa->pSurface)
			{
				m_native_gfx->CopyTextureToRtv(sceneFinalRt,
					xrDX12::NativePass::SSrvBind::FromRT(rt_scene_aa->pSurface->renderTarget),
					DisplayWidth, DisplayHeight);
			}

			if (rt_upscaled_pos_copy && rt_upscaled_pos_copy->pSurface && rt_upscaled_pos && rt_upscaled_pos->pSurface)
				copy_rt(rt_upscaled_pos_copy, rt_upscaled_pos);

			const ref_texture& safePosTex = (rt_upscaled_pos_copy && rt_upscaled_pos_copy->pTexture)
				? rt_upscaled_pos_copy->pTexture : rt_upscaled_pos->pTexture;
			RCache.override_Texture(s_rtNameGenericTemp, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameSceneFinal, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameGeneric2, safePosTex);
			RCache.override_Texture(s_rtNameUpscaledPos, safePosTex);
			if (rt_upscaled_heat && rt_upscaled_heat->pTexture)
			{
				RCache.override_Texture(s_rtNameHeat, rt_upscaled_heat->pTexture);
				RCache.override_Texture(s_rtNameUpscaledHeat, rt_upscaled_heat->pTexture);
			}

			u_setrt(rt_scene_aa, (rt_upscaled_pos_copy && rt_upscaled_pos_copy->pTexture) ? rt_upscaled_pos : nullptr, nullptr, HW.secret_pBaseZB);
			RCache.set_CullMode(CULL_CCW);
			RCache.set_Stencil(FALSE);
			RCache.set_ColorWriteEnable();

			RImplementation.render_Reticle();

			RCache.set_Stencil(FALSE);
			RCache.set_CullMode(CULL_CCW);
			RCache.set_ColorWriteEnable();
			u_setrt(rt_scene_aa, nullptr, nullptr, HW.secret_pBaseZB);

			if (rt_Generic_temp && rt_Generic_temp->pTexture)
				RCache.override_Texture(s_rtNameGenericTemp, rt_Generic_temp->pTexture);
			if (rt_Generic_2 && rt_Generic_2->pTexture)
				RCache.override_Texture(s_rtNameGeneric2, rt_Generic_2->pTexture);
			if (rt_upscaled_pos && rt_upscaled_pos->pTexture)
				RCache.override_Texture(s_rtNameUpscaledPos, rt_upscaled_pos->pTexture);
			if (rt_Heat && rt_Heat->pTexture)
				RCache.override_Texture(s_rtNameHeat, scaledHeatOverride ? rt_upscaled_heat->pTexture : rt_Heat->pTexture);
			if (rt_upscaled_heat && rt_upscaled_heat->pTexture)
				RCache.override_Texture(s_rtNameUpscaledHeat, rt_upscaled_heat->pTexture);
			else if (rt_Heat && rt_Heat->pTexture)
				RCache.override_Texture(s_rtNameUpscaledHeat, rt_Heat->pTexture);
		}
		else
		{
			phase_3DSSReticle();
		}
	}

	// 4e1b. Deferred True PIP lens/reticle composite under DLSS / FSR at 100% native display resolution
	if (isMain && defer_true_pip &&
		(Device.IsRenderSVPActive() ||
			!RImplementation.GMBase.RGraph.mapReflexHUDSorted.empty() ||
			!RImplementation.GMBase.RGraph.mapTransparentHUDSorted.empty() ||
			!RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty()))
	{
		if (isScaledMain && !displayDepthCopied)
		{
			if (auto* scaledDepthRt = GetScaledDepthRt(); scaledDepthRt && HW.secret_pBaseZB && m_native_gfx)
			{
				m_native_gfx->CopyDepthToDsv(scaledDepthRt, HW.secret_pBaseZB, DisplayWidth, DisplayHeight);
				displayDepthCopied = true;
			}
			else if (HW.secret_pBaseZB)
			{
				clear_dsv(HW.secret_pBaseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
			}
		}
		m_post_display_res = isScaledMain;
		phase_3DSSReticle();
		m_post_display_res = false;
	}

	// 4e2. Post-upscaling / post-TAA eye-side overlays (gasmask, raindrops, NVG, heatvision, fakescope)
	// at 100% native display resolution so DLSS/DLAA/FSR/TAA never temporally smear screen-locked masks or grain.
	if (!svp_pass)
	{
		m_post_display_res = isScaledMain;
		if (ps_r2_mask_control.x > 0.0f)
		{
			if (s_gasmask_dudv)
				phase_gasmask_dudv();
			if (ps_r2_drops_control.x > 0.0f && s_gasmask_drops)
				phase_gasmask_drops();
		}

		if (ps_r2_nightvision > 0 && s_nightvision)
		{
			if (isScaledMain && !displayDepthCopied && Device.true_pip_on && Device.IsRenderSVPActive()
				&& !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
			{
				if (auto* scaledDepthRt = GetScaledDepthRt(); scaledDepthRt && HW.secret_pBaseZB && m_native_gfx)
				{
					m_native_gfx->CopyDepthToDsv(scaledDepthRt, HW.secret_pBaseZB, DisplayWidth, DisplayHeight);
					displayDepthCopied = true;
				}
				else if (HW.secret_pBaseZB)
				{
					clear_dsv(HW.secret_pBaseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
				}
			}
			if (!svp_nvg_pass())
				phase_nightvision();
		}

		if (ps_r2_heatvision > 0 && s_heatvision)
			phase_heatvision();

		if (scope_fake_enabled && !(Device.true_pip_on && Device.IsRenderSVPActive()) && s_fakescope)
			phase_fakescope();
		m_post_display_res = false;
	}

	// 4f. Post-upscaling 100% native display-resolution HUD screens (3D PDA pda_overlay & :afterupscaling(true) shaders)
	// plus deferred True PIP main-view reflex / canted red dots (honoring SSS24 :afterupscaling(true) so TAA/DLSS
	// and gasmask raindrops never erase or warp tiny 1-2px reticles).
	const bool post_upscale_reflex = isMain && !svp_pass && Device.true_pip_on
		&& !RImplementation.GMBase.RGraph.mapReflexHUDSorted.empty()
		&& !RImplementation.o.dx10_msaa && ps_r2_nightvision == 0 && ps_r2_heatvision == 0;
	if (isMain && !svp_pass && (!RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.empty() || post_upscale_reflex))
	{
		PIX_EVENT(HUD_AFTER_UPSCALING);
		if (isScaledMain && rt_scene_aa)
		{
			if (!displayDepthCopied)
			{
				if (auto* scaledDepthRt = GetScaledDepthRt(); scaledDepthRt && HW.secret_pBaseZB && m_native_gfx)
				{
					m_native_gfx->CopyDepthToDsv(scaledDepthRt, HW.secret_pBaseZB, DisplayWidth, DisplayHeight);
					displayDepthCopied = true;
				}
				else if (HW.secret_pBaseZB)
				{
					clear_dsv(HW.secret_pBaseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);
				}
			}
			u_setrt(rt_scene_aa, nullptr, nullptr, HW.secret_pBaseZB);
		}
		else
		{
			u_setrt(rt_Generic_0, nullptr, nullptr, baseZB);
		}
		RCache.set_CullMode(CULL_CCW);
		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();
		if (!RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.empty())
			RImplementation.GMBase.r_dsgraph_render_hud_after_upscaling();
		if (post_upscale_reflex)
		{
			extern int ps_r__svp_reflex_capture;
			const bool svp_main = Device.IsRenderSVPActive();
			const u32 cur_session = Device.GetRenderSVPSession();
			const u32 cur_epoch = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.svp_optic_epoch : Device.m_SecondViewport.svp_optic_epoch;
			const bool reflex_in_svp = ps_r__svp_reflex_capture && svp_main
				&& Device.m_SecondViewport.svp_reflex_capture_ok
				&& Device.m_SecondViewport.svp_reflex_capture_epoch == cur_epoch
				&& Device.m_SecondViewport.svp_reflex_capture_session == cur_session;
			if (!reflex_in_svp)
			{
				RCache.set_CullMode(CULL_CCW);
				RCache.set_Stencil(FALSE);
				RCache.set_ColorWriteEnable();
				draw_reflex(false);
			}
		}
	}
	else if (isMain && !RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.empty())
	{
		RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.clear();
	}

	// Clear True PIP / 3DSS capture maps at main-pass tail after every consumer (including post-upscaling reflex)
	if (isMain)
	{
		RImplementation.GMBase.RGraph.mapScopeHUDSorted.clear();
		RImplementation.GMBase.RGraph.mapScopeHUDObjective.clear();
		RImplementation.GMBase.RGraph.mapReflexHUDSorted.clear();
		RImplementation.GMBase.RGraph.mapTransparentHUDSorted.clear();
	}

	// 5. Final Combine 2 + Tonemapping (routes through rt_scene_final/rt_Color -> phase_pp when active or in HDR10)
	// In HDR10 mode, phase_pp() runs postprocess.ps which performs HDR10_ToDisplay_World (grading, tonemap, BT.2020, ST.2084 PQ).
	const bool hdr10_output = (RImplementation.o.dx11_hdr10 != 0);
	const bool run_engine_pp = (isMain && s_postprocess && (isScaledMain ? rt_scene_final != nullptr : rt_Color != nullptr) &&
		(hdr10_output || (!_menu_pp && (u_need_PP() || RImplementation.m_bMakeAsyncSS))));
	if (isScaledMain)
	{
		if (run_engine_pp)
			u_setrt(rt_scene_final, nullptr, nullptr, HW.secret_pBaseZB);
		else
			u_setrt(Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, HW.secret_pBaseRT, nullptr, nullptr, HW.secret_pBaseZB);
	}
	else
	{
		if (run_engine_pp)
			u_setrt(rt_Color, nullptr, nullptr, baseZB);
		else
			u_setrt(Width, Height, baseRT, nullptr, nullptr, baseZB);
	}
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	const bool useCombineAA = ps_r2_ls_flags.test(R2FLAG_AA) != 0;
	u32 combine2Elem = useCombineAA ? (bDistort ? 3u : 1u) : (bDistort ? 4u : 2u);
	if (s_combine && !s_combine->E[combine2Elem])
		combine2Elem = (bDistort && s_combine->E[4]) ? 4u : 2u;
	if (s_combine && s_combine->E[combine2Elem])
	{
		PIX_EVENT(combine_2);
		struct v_aa
		{
			Fvector4 p;
			Fvector2 uv0, uv1, uv2, uv3, uv4;
			Fvector4 uv5, uv6;
		};

		const float _w = float(Device.m_rt_view.dwWidth);
		const float _h = float(Device.m_rt_view.dwHeight);
		const float ddw = 1.0f / _w;
		const float ddh = 1.0f / _h;
		const Fvector2 p0{ 0.5f / _w, 0.5f / _h };
		const Fvector2 p1{ (_w + 0.5f) / _w, (_h + 0.5f) / _h };

		v_aa* pv = static_cast<v_aa*>(RCache.Vertex.Lock(4, g_aa_AA->vb_stride, Offset));
		auto emit = [&](float px, float py, float u, float v)
		{
			pv->p.set(px, py, EPS, 1.0f);
			pv->uv0.set(u, v);
			pv->uv1.set(u - ddw, v - ddh);
			pv->uv2.set(u + ddw, v + ddh);
			pv->uv3.set(u + ddw, v - ddh);
			pv->uv4.set(u - ddw, v + ddh);
			pv->uv5.set(u - ddw, v, v, u + ddw);
			pv->uv6.set(u, v - ddh, v + ddh, u);
			++pv;
		};
		emit(EPS,      _h + EPS, p0.x, p1.y);
		emit(EPS,      EPS,      p0.x, p0.y);
		emit(_w + EPS, _h + EPS, p1.x, p1.y);
		emit(_w + EPS, EPS,      p1.x, p0.y);
		RCache.Vertex.Unlock(4, g_aa_AA->vb_stride);

		RCache.set_Element(s_combine->E[combine2Elem]);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_c("e_barrier", ps_r2_aa_barier.x, ps_r2_aa_barier.y, ps_r2_aa_barier.z, 0.0f);
		RCache.set_c("e_weights", ps_r2_aa_weight.x, ps_r2_aa_weight.y, ps_r2_aa_weight.z, 0.0f);
		RCache.set_c("e_kernel",  ps_r2_aa_kernel, ps_r2_aa_kernel, ps_r2_aa_kernel, 0.0f);
		RCache.set_c("m_current", Matrix_current);
		RCache.set_c("m_previous", Matrix_previous);
		RCache.set_c("m_blur", m_blur_scale.x, m_blur_scale.y, 0.0f, 0.0f);
		RCache.set_c("mask_control", ps_r2_mask_control.x, ps_r2_mask_control.y, ps_r2_mask_control.z, ps_r2_mask_control.w);
		RCache.set_c("tnmp_a", ps_r2_tnmp_a);
		RCache.set_c("tnmp_b", ps_r2_tnmp_b);
		RCache.set_c("tnmp_c", ps_r2_tnmp_c);
		RCache.set_c("tnmp_d", ps_r2_tnmp_d);
		RCache.set_c("tnmp_e", ps_r2_tnmp_e);
		RCache.set_c("tnmp_f", ps_r2_tnmp_f);
		RCache.set_c("tnmp_w", ps_r2_tnmp_w);
		RCache.set_c("tnmp_exposure", ps_r2_tnmp_exposure);
		RCache.set_c("tnmp_gamma", ps_r2_tnmp_gamma);
		RCache.set_c("tnmp_onoff", ps_r2_tnmp_onoff);

		RCache.set_Geometry(g_aa_AA);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// HDR10 post-combine bloom and lens flare passes (sample rt_Generic_0, write rt_Color before HDR10_ToDisplay_World)
	if (isMain && !_menu_pp && hdr10_output && !isScaledMain && rt_Color && rt_Generic_0 && rt_HDR10_HalfRes[0] && rt_HDR10_HalfRes[1])
	{
		if (ps_r4_hdr10_bloom_on && s_hdr10_bloom_downsample && s_hdr10_bloom_blur && s_hdr10_bloom_upsample)
		{
			copy_rt(rt_Generic_0, rt_Color);
			phase_hdr10_bloom();
		}
		if (ps_r4_hdr10_flare_on && s_hdr10_lens_flare_downsample && s_hdr10_lens_flare_fgen && s_hdr10_lens_flare_blur && s_hdr10_lens_flare_upsample)
		{
			copy_rt(rt_Generic_0, rt_Color);
			phase_hdr10_lens_flare();
		}
	}

	// Lens flares over final tonemapped frame (both main and SVP, matching DX11)
	if (g_pGamePersistent && ps_r2_anomaly_flags.test(R2_AN_FLAG_FLARES) && ps_r2_heatvision == 0)
		g_pGamePersistent->Environment().RenderFlares();

	phase_bus(ShaderBus::stage_post);

	// Engine Post-Process (radiation noise, psi/concussion duality, hit/bleed tint, blowout color maps) -> Backbuffer
	if (run_engine_pp)
	{
		static const shared_str s_rtNameSceneFinal(r2_RT_scene_final);
		static const shared_str s_rtNameSceneAA(r2_RT_scene_aa);
		if (isScaledMain)
		{
			RCache.override_Texture(s_rtNameAlbedo, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameGeneric, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameSceneFinal, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameSceneAA, rt_scene_aa->pTexture);
		}
		else if (isMain)
		{
			if (rt_Color && rt_Color->pTexture)
				RCache.override_Texture(s_rtNameSceneFinal, rt_Color->pTexture);
			if (rt_Generic_0 && rt_Generic_0->pTexture)
				RCache.override_Texture(s_rtNameSceneAA, rt_Generic_0->pTexture);
		}
		phase_pp();
	}

	if (isScaledMain)
	{
		if (rt_Generic_0 && rt_Generic_0->pTexture) RCache.override_Texture(s_rtNameGeneric0, rt_Generic_0->pTexture);
		if (rt_Color && rt_Color->pTexture)         RCache.override_Texture(s_rtNameAlbedo, rt_Color->pTexture);
		if (rt_Generic && rt_Generic->pTexture)     RCache.override_Texture(s_rtNameGeneric, rt_Generic->pTexture);
		// Keep $user$position bound to rt_upscaled_pos through 2D UI (e.g. s3ds_scope_late.ps);
		// TargetMain->SetActive() resets $user$position to rt_Position at the start of next frame.
		if (rt_Heat && rt_Heat->pTexture)           RCache.override_Texture(s_rtNameHeat, rt_Heat->pTexture);
	}

	if (isMain)
	{
		// 5b. NVIDIA Streamline DX12 DLSS-G Frame Generation (2x/3x/4x MFG, HUD-less backbuffer snapshot before 2D UI)
		auto& slMgr = CStreamlineManager::Instance();
		if (slMgr.IsDlssGSupported())
		{
			if (ps_r5_dlss_fg > 0 && !_menu_pp && m_native_gfx)
			{
				auto& dev = xrDX12::CDx12Device::Instance();
				ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
				auto* mvTex = CNativeUpscalerManager::Instance().GetLastPreparedMvTex();
				if (!mvTex && rt_Position && rt_Position->pSurface)
				{
					auto* rawMvRt = (rt_ssfx_motion_vectors && rt_ssfx_motion_vectors->pSurface)
						? rt_ssfx_motion_vectors->pSurface->renderTarget : nullptr;
					xrDX12::CDx12NativeTexture2D* dummyReact = nullptr;
					m_native_gfx->PrepareUpscalerMotionVectors(rt_Position->pSurface->renderTarget, rawMvRt,
						Width, Height, &mvTex, &dummyReact);
				}
				ID3D12Resource* hudLessRes = dev.GetCurrentBackBuffer();
				ID3D12Resource* depthRes = GetHardwareDepthResource();
				if (cmd && hudLessRes && depthRes && mvTex && mvTex->IsValid())
				{
					// Transition resources to COMMON via Enhanced Barriers for clean legacy-barrier Streamline interop
					dev.TransitionTexture(cmd, hudLessRes, xrDX12::EResourceState::RenderTarget, xrDX12::EResourceState::Undefined);
					auto* scaledDepthRt = GetScaledDepthRt();
					if (scaledDepthRt)
						scaledDepthRt->TransitionTo(cmd, xrDX12::EResourceState::Undefined);
					else
						dev.QueueTransition(cmd, depthRes, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON, false, true);
					mvTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
					dev.FlushBarriers(cmd);

					const auto& RV = Device.m_rt_view;
					float jx = 0.0f, jy = 0.0f;
					if (ps_r4_upscaler == 1)
						GetNativeTaaJitterPx(RV.dwFrame, jx, jy);
					else if (ps_r4_upscaler == 3 && CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler))
						GetFsr3JitterPx(RV.dwFrame, Width, DisplayWidth > 0 ? DisplayWidth : Width, jx, jy);
					else if (ps_r4_upscaler >= 2)
						GetUpscalerHalton16Px(RV.dwFrame, jx, jy);

					SStreamlineFrameConsts slConsts{};
					slConsts.view = RV.mView;
					slConsts.proj = RV.mProject;
					slConsts.prevView = RV.mView_prev;
					slConsts.prevProj = RV.mProject_prev;
					slConsts.jitterPx.set(jx, jy);
					slConsts.cameraNear = VIEWPORT_NEAR;
					slConsts.cameraFar = Device.m_rt_env.valid ? Device.m_rt_env.far_plane :
						(g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv ? g_pGamePersistent->Environment().CurrentEnv->far_plane : 1000.0f);
					slConsts.cameraFovRad = deg2rad(RV.fFOV);
					slConsts.cameraAspect = (RV.fASPECT > 0.001f) ? (1.0f / RV.fASPECT) : (float(DisplayWidth) / float(_max(DisplayHeight, 1u)));
					slConsts.camPos = RV.vCameraPosition;
					slConsts.camUp = RV.vCameraTop;
					slConsts.camRight = RV.vCameraRight;
					slConsts.camFwd = RV.vCameraDirection;
					slConsts.resetHistory = m_taa_seed_history || cameraCutThisFrame;

					slMgr.UpdateFrameGeneration(cmd, ps_r5_dlss_fg,
						hudLessRes, D3D12_RESOURCE_STATE_COMMON,
						depthRes, D3D12_RESOURCE_STATE_COMMON,
						mvTex->GetResource(), D3D12_RESOURCE_STATE_COMMON,
						Width, Height, DisplayWidth, DisplayHeight,
						dev.GetBackBufferFormat(), xrDX12::kMaxFramesInFlight,
						&slConsts);

					dev.TransitionTexture(cmd, hudLessRes, xrDX12::EResourceState::Undefined, xrDX12::EResourceState::RenderTarget);
					if (scaledDepthRt)
						scaledDepthRt->TransitionTo(cmd, xrDX12::EResourceState::DepthWrite);
					else
						dev.QueueTransition(cmd, depthRes, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE, false, true);
					dev.FlushBarriers(cmd);
					ID3D12DescriptorHeap* heaps[2] = { dev.GetSrvUavHeap().GetHeap(), dev.GetSamplerHeap().GetHeap() };
					cmd->SetDescriptorHeaps(2, heaps);
					xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
					RCache.Invalidate(false);
					RCache.MarkRTDirty();
				}
			}
			else if (slMgr.IsDlssGActive())
			{
				slMgr.DisableFrameGeneration(false);
			}
		}

		// 5c. AMD FidelityFX FSR SDK v2.4.0 Frame Generation (mutually exclusive with DLSS-G)
		auto& fsrMgr = CFsr3Manager::Instance();
		if (fsrMgr.IsFrameGenSupported())
		{
			const bool wantFsrFg = (ps_r5_fsr_fg > 0 && !slMgr.IsDlssGActive() && !_menu_pp && m_native_gfx != nullptr);
			if (wantFsrFg)
			{
				auto& dev = xrDX12::CDx12Device::Instance();
				ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
				auto* mvTex = CNativeUpscalerManager::Instance().GetLastPreparedMvTex();
				if (!mvTex && rt_Position && rt_Position->pSurface)
				{
					auto* rawMvRt = (rt_ssfx_motion_vectors && rt_ssfx_motion_vectors->pSurface)
						? rt_ssfx_motion_vectors->pSurface->renderTarget : nullptr;
					xrDX12::CDx12NativeTexture2D* dummyReact = nullptr;
					m_native_gfx->PrepareUpscalerMotionVectors(rt_Position->pSurface->renderTarget, rawMvRt,
						Width, Height, &mvTex, &dummyReact);
				}
				ID3D12Resource* backBufRes = dev.GetCurrentBackBuffer();
				auto* hudLessTex = EnsureFsrHudLessTex(DisplayWidth, DisplayHeight, dev.GetBackBufferFormat());
				ID3D12Resource* depthRes = GetHardwareDepthResource();
				if (cmd && backBufRes && hudLessTex && hudLessTex->IsValid() && depthRes && mvTex && mvTex->IsValid())
				{
					// Snapshot live backbuffer BEFORE 2D HUD/UI draws so FfxApiFgDispatchCallback reads a clean
					// HUD-less texture in COMMON state (safe for Enhanced <-> Legacy FFX interop during Present()).
					dev.TransitionTexture(cmd, backBufRes, xrDX12::EResourceState::RenderTarget, xrDX12::EResourceState::CopySrc);
					hudLessTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
					dev.FlushBarriers(cmd);
					cmd->CopyResource(hudLessTex->GetResource(), backBufRes);
					dev.TransitionTexture(cmd, backBufRes, xrDX12::EResourceState::CopySrc, xrDX12::EResourceState::RenderTarget);
					hudLessTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);

					auto* scaledDepthRt = GetScaledDepthRt();
					if (scaledDepthRt)
						scaledDepthRt->TransitionTo(cmd, xrDX12::EResourceState::Undefined);
					else
						dev.QueueTransition(cmd, depthRes, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON, false, true);
					mvTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
					dev.FlushBarriers(cmd);

					const auto& RV = Device.m_rt_view;
					float jx = 0.0f, jy = 0.0f;
					if (ps_r4_upscaler == 1)
						GetNativeTaaJitterPx(RV.dwFrame, jx, jy);
					else if (ps_r4_upscaler == 3 && CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler))
						GetFsr3JitterPx(RV.dwFrame, Width, DisplayWidth > 0 ? DisplayWidth : Width, jx, jy);
					else if (ps_r4_upscaler >= 2)
						GetUpscalerHalton16Px(RV.dwFrame, jx, jy);

					SFsrFrameGenInputs fgIn{};
					fgIn.hudLessRes = hudLessTex->GetResource();
					fgIn.depthRes = depthRes;
					fgIn.motionVecRes = mvTex->GetResource();
					fgIn.renderWidth = Width;
					fgIn.renderHeight = Height;
					fgIn.displayWidth = DisplayWidth;
					fgIn.displayHeight = DisplayHeight;
					fgIn.backbufferFmt = dev.GetBackBufferFormat();
					fgIn.jitterPx.set(jx, jy);
					fgIn.frameTimeDeltaMs = _max(RV.fTimeDelta * 1000.0f, 1.0f);
					fgIn.cameraNear = VIEWPORT_NEAR;
					fgIn.cameraFar = Device.m_rt_env.valid ? Device.m_rt_env.far_plane :
						(g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv ? g_pGamePersistent->Environment().CurrentEnv->far_plane : 1000.0f);
					fgIn.cameraFovVerticalRad = deg2rad(RV.fFOV);
					fgIn.camPos = RV.vCameraPosition;
					fgIn.camUp = RV.vCameraTop;
					fgIn.camRight = RV.vCameraRight;
					fgIn.camFwd = RV.vCameraDirection;
					fgIn.allowAsyncCompute = (ps_r5_async_compute != 0);
					fgIn.resetHistory = m_taa_seed_history || cameraCutThisFrame;

					fsrMgr.UpdateFrameGeneration(cmd, true, fgIn);

					if (scaledDepthRt)
						scaledDepthRt->TransitionTo(cmd, xrDX12::EResourceState::DepthWrite);
					else
						dev.QueueTransition(cmd, depthRes, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE, false, true);
					dev.FlushBarriers(cmd);
					ID3D12DescriptorHeap* heaps[2] = { dev.GetSrvUavHeap().GetHeap(), dev.GetSamplerHeap().GetHeap() };
					cmd->SetDescriptorHeaps(2, heaps);
					xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
					RCache.Invalidate(false);
					RCache.MarkRTDirty();
				}
			}
			else if (fsrMgr.IsFrameGenActive())
			{
				fsrMgr.DisableFrameGeneration();
			}
		}

		bus_readback_capture(ShaderBus::readback_backbuffer, nullptr);
	}

	RCache.set_Stencil(FALSE);
}

void CRenderTarget::phase_smaa()
{
	PIX_EVENT(SMAA);
	if (!isMain || !s_smaa || !rt_smaa_edgetex || !rt_smaa_blendtex || !rt_Generic_0 || !rt_Generic)
		return;
	if (!s_smaa->E[0] || !s_smaa->E[1] || !s_smaa->E[2])
		return;

	u32 Offset = 0;
	const u32 C = color_rgba(0, 0, 0, 255);
	const float d_Z = EPS_S;
	const float d_W = 1.0f;
	const float w = float(Width);
	const float h = float(Height);

	auto drawQuad = [&](ShaderElement* elem)
	{
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(0.0f, h,    d_Z, d_W, C, 0.0f, 1.0f); ++pv;
		pv->set(0.0f, 0.0f, d_Z, d_W, C, 0.0f, 0.0f); ++pv;
		pv->set(w,    h,    d_Z, d_W, C, 1.0f, 1.0f); ++pv;
		pv->set(w,    0.0f, d_Z, d_W, C, 1.0f, 0.0f); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Element(elem);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	};

	// Pass 1: Edge detection
	u_setrt(rt_smaa_edgetex, nullptr, nullptr, nullptr);
	clear_rt_neutral(rt_smaa_edgetex, 0.0f, 0.0f, 0.0f, 0.0f);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	drawQuad(&*s_smaa->E[0]);

	// Pass 2: Blending weight calculation
	u_setrt(rt_smaa_blendtex, nullptr, nullptr, nullptr);
	clear_rt_neutral(rt_smaa_blendtex, 0.0f, 0.0f, 0.0f, 0.0f);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	drawQuad(&*s_smaa->E[1]);

	// Pass 3: Neighborhood blending -> rt_Generic, then copy back to rt_Generic_0
	u_setrt(rt_Generic, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	drawQuad(&*s_smaa->E[2]);
	copy_rt(rt_Generic_0, rt_Generic);
}

void CRenderTarget::phase_combine_volumetric()
{
	PIX_EVENT(phase_combine_volumetric);
	if (!s_combine_volumetric || !s_combine_volumetric->E[0])
		return;
	u32 Offset = 0;
	u_setrt(rt_Generic_0, rt_Generic_1, nullptr, baseZB);
	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
	FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
	pv->set(-1,  1, 0, 1, 0, 0, 1); ++pv;
	pv->set(-1, -1, 0, 0, 0, 0, 0); ++pv;
	pv->set( 1,  1, 1, 1, 0, 1, 1); ++pv;
	pv->set( 1, -1, 1, 0, 0, 1, 0); ++pv;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);
	RCache.set_Element(s_combine_volumetric->E[0]);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	RCache.set_ColorWriteEnable();
}

void CRenderTarget::phase_rain()
{
	u_setrt(rt_Color, nullptr, nullptr, baseZB);
	RImplementation.rmNormal();
}

void CRenderTarget::phase_ssfx_rain()
{
	PIX_EVENT(PHASE_SSFX_RAIN);
	if (!s_ssfx_rain || !s_ssfx_rain->E[0] || !rt_ssfx_rain)
		return;
	u32 Offset = 0;
	const u32 C = color_rgba(0, 0, 0, 255);
	const float w = float(Device.m_rt_view.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight);

	u_setrt(rt_ssfx_rain, nullptr, nullptr, nullptr);
	set_viewport_size(HW.pContext, float(rt_ssfx_rain->dwWidth), float(rt_ssfx_rain->dwHeight));
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); ++pv;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); ++pv;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); ++pv;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); ++pv;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ssfx_rain->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	set_viewport_size(HW.pContext, w, h);
}

void CRenderTarget::draw_rain(light& RainSetup)
{
	if (!s_rain || !s_rain->E[1] || !s_rain->E[2] || !s_rain->E[3] || !g_pGamePersistent || !g_pGamePersistent->Environment().CurrentEnv)
		return;

	const float fRainFactor = g_pGamePersistent->Environment().CurrentEnv->rain_density;
	u32 Offset = 0;
	const u32 C = color_rgba(255, 255, 255, 255);
	const float _w = float(Device.m_rt_view.dwWidth);
	const float _h = float(Device.m_rt_view.dwHeight);
	const float d_W = 1.0f;

	Fvector L_dir, W_dirX, W_dirZ;
	Device.m_rt_view.mView.transform_dir(L_dir, RainSetup.direction);
	L_dir.normalize();
	Device.m_rt_view.mView.transform_dir(W_dirX, Fvector().set(1.0f, 0.0f, 0.0f));
	W_dirX.normalize();
	Device.m_rt_view.mView.transform_dir(W_dirZ, Fvector().set(0.0f, 0.0f, 1.0f));
	W_dirZ.normalize();

	const float fRainFar = (ps_ssfx_gloss_method == 0) ? ps_r3_dyn_wet_surf_far : 250.0f;
	Fvector center_pt;
	center_pt.mad(Device.m_rt_view.vCameraPosition, Device.m_rt_view.vCameraDirection, fRainFar);
	Device.m_rt_view.mFullTransform.transform(center_pt);
	const float d_Z = center_pt.z;

	const float fRange = 1.0f;
	const float fBias = -0.0001f;
	const float smapsize = float(RImplementation.o.smapsize);
	const float fTexelOffs = 0.5f / smapsize;
	const float view_dimX = float(RainSetup.X.D.maxX - RainSetup.X.D.minX) / smapsize;
	const float view_dimY = view_dimX;
	const float view_sx = float(RainSetup.X.D.minX) / smapsize;
	const float view_sy = float(RainSetup.X.D.minY) / smapsize;
	Fmatrix m_TexelAdjust = {
		view_dimX / 2.f, 0.0f, 0.0f, 0.0f,
		0.0f, -view_dimY / 2.f, 0.0f, 0.0f,
		0.0f, 0.0f, fRange, 0.0f,
		view_dimX / 2.f + view_sx + fTexelOffs, view_dimY / 2.f + view_sy + fTexelOffs, fBias, 1.0f
	};

	Fmatrix m_shadow;
	{
		FPU::m64r();
		Fmatrix xf_project;
		xf_project.mul(m_TexelAdjust, RainSetup.X.D.combine);
		m_shadow.mul(xf_project, Device.m_rt_view.mInvView);
		FPU::m24r();
	}

	Fmatrix m_clouds_shadow;
	{
		Fmatrix m_xform;
		m_xform.identity();
		m_clouds_shadow.mul(m_xform, Device.m_rt_view.mInvView);
	}

	const float scale_X = _w / float(TEX_jitter);
	FVF::TL2uv* pv = static_cast<FVF::TL2uv*>(RCache.Vertex.Lock(4, g_combine_2UV->vb_stride, Offset));
	pv->set(-1, -1, d_Z, d_W, C, 0, 1, 0, scale_X); ++pv;
	pv->set(-1,  1, d_Z, d_W, C, 0, 0, 0, 0);       ++pv;
	pv->set( 1, -1, d_Z, d_W, C, 1, 1, scale_X, scale_X); ++pv;
	pv->set( 1,  1, d_Z, d_W, C, 1, 0, scale_X, 0); ++pv;
	RCache.Vertex.Unlock(4, g_combine_2UV->vb_stride);
	RCache.set_Geometry(g_combine_2UV);

	// 1. Patch normal -> rt_Accumulator
	u_setrt(rt_Accumulator, nullptr, nullptr, baseZB);
	RCache.set_Element(s_rain->E[1]);
	RCache.set_c("Ldynamic_dir", L_dir.x, L_dir.y, L_dir.z, 0.0f);
	RCache.set_c("WorldX", W_dirX.x, W_dirX.y, W_dirX.z, 0.0f);
	RCache.set_c("WorldZ", W_dirZ.x, W_dirZ.y, W_dirZ.z, 0.0f);
	RCache.set_c("m_shadow", m_shadow);
	RCache.set_c("m_sunmask", m_clouds_shadow);
	RCache.set_c("RainDensity", fRainFactor, 0.0f, 0.0f, 0.0f);
	RCache.set_c("RainFallof", ps_r3_dyn_wet_surf_near, ps_r3_dyn_wet_surf_far, 0.0f, 0.0f);
	RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x01, 0x01, 0);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	// 2. Apply normal -> rt_Position
	u_setrt(rt_Position, nullptr, nullptr, baseZB);
	RCache.set_Element(s_rain->E[2]);
	RCache.set_c("Ldynamic_dir", L_dir.x, L_dir.y, L_dir.z, 0.0f);
	RCache.set_c("m_shadow", m_shadow);
	RCache.set_c("m_sunmask", m_clouds_shadow);
	RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x01, 0x01, 0);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	// 3. Apply gloss -> rt_Color
	u_setrt(rt_Color, nullptr, nullptr, baseZB);
	RCache.set_Element(s_rain->E[3]);
	RCache.set_c("Ldynamic_dir", L_dir.x, L_dir.y, L_dir.z, 0.0f);
	RCache.set_c("m_shadow", m_shadow);
	RCache.set_c("m_sunmask", m_clouds_shadow);
	RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x01, 0x01, 0);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}

void CRenderTarget::phase_ssfx_ao()
{
	PIX_EVENT(phase_ssfx_ao);
	if (!s_ssfx_ao || !s_ssfx_ao->E[0] || !s_ssfx_ao->E[1] || !s_ssfx_ao->E[2])
		return;
	u32 Offset = 0;
	const u32 C = color_rgba(0, 0, 0, 255);
	const float d_Z = EPS_S, d_W = 1.0f;
	const float w = float(Device.m_rt_view.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight);
	const float ScaleFactor = std::min(std::max(ps_ssfx_ao.x, 1.0f), 8.0f);
	const float scale_X = w / ScaleFactor;
	const float scale_Y = h / ScaleFactor;
	const Fvector2 p0{ 0.0f, 0.0f };
	Fvector2 p1{ 1.0f / ScaleFactor, 1.0f / ScaleFactor };

	auto emitQuad = [&]()
	{
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); ++pv;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); ++pv;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); ++pv;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	};

	u_setrt(rt_ssfx_temp, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	set_viewport_size(HW.pContext, scale_X, scale_Y);
	RCache.set_Element(s_ssfx_ao->E[0]);
	RCache.set_c("ao_setup", ps_ssfx_ao);
	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	emitQuad();

	copy_rt(rt_ssfx_ao, rt_ssfx_temp);

	p1.set(1.0f, 1.0f);
	set_viewport_size(HW.pContext, w, h);

	const float steps[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
	for (int p = 0; p < 4; ++p)
	{
		u_setrt((p & 1) ? rt_ssfx_temp : rt_ssfx_temp3, nullptr, nullptr, nullptr);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);
		RCache.set_Element(s_ssfx_ao->E[(p & 1) ? 2 : 1]);
		RCache.set_c("blur_setup", (p == 0) ? ps_ssfx_ao.x : 1.0f, steps[p], scale_X, scale_Y);
		RCache.set_c("ao_setup", ps_ssfx_ao);
		emitQuad();
	}
	set_viewport_size(HW.pContext, w, h);
}

void CRenderTarget::phase_ssfx_il()
{
	PIX_EVENT(phase_ssfx_il);
	if (!s_ssfx_ao || !s_ssfx_ao->E[3] || !s_ssfx_ao->E[4] || !s_ssfx_ao->E[5])
		return;
	u32 Offset = 0;
	const u32 C = color_rgba(0, 0, 0, 255);
	const float d_Z = EPS_S, d_W = 1.0f;
	const float w = float(Device.m_rt_view.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight);
	const float ScaleFactor = std::min(std::max(ps_ssfx_il.x, 1.0f), 8.0f);
	const float scale_X = w / ScaleFactor;
	const float scale_Y = h / ScaleFactor;
	const Fvector2 p0{ 0.0f, 0.0f };
	const Fvector2 p1{ 1.0f / ScaleFactor, 1.0f / ScaleFactor };

	auto emitQuad = [&]()
	{
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); ++pv;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); ++pv;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); ++pv;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	};

	u_setrt(rt_ssfx_temp2, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	set_viewport_size(HW.pContext, scale_X, scale_Y);
	RCache.set_Element(s_ssfx_ao->E[3]);
	RCache.set_c("ao_setup", ps_ssfx_il);
	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	emitQuad();

	copy_rt(rt_ssfx_il, rt_ssfx_temp2);

	const float steps[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
	for (int p = 0; p < 4; ++p)
	{
		u_setrt((p & 1) ? rt_ssfx_temp2 : rt_ssfx_temp3, nullptr, nullptr, nullptr);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);
		set_viewport_size(HW.pContext, scale_X, scale_Y);
		RCache.set_Element(s_ssfx_ao->E[(p & 1) ? 5 : 4]);
		RCache.set_c("blur_setup", 1.0f, steps[p], scale_X, scale_Y);
		RCache.set_c("ao_setup", ps_ssfx_il);
		emitQuad();
	}
	set_viewport_size(HW.pContext, w, h);
}

void CRenderTarget::phase_downsamp()
{
	if (!s_ssao || !s_ssao->E[1] || !rt_half_depth)
		return;

	PIX_EVENT(phase_downsamp);
	clear_rt_neutral(rt_half_depth, 0.0f, 0.0f, 0.0f, 0.0f);
	u_setrt(rt_half_depth, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	u32 w = Device.m_rt_view.dwWidth;
	u32 h = Device.m_rt_view.dwHeight;
	if (RImplementation.o.ssao_half_data)
	{
		w = std::max(w / 2u, 1u);
		h = std::max(h / 2u, 1u);
		set_viewport_size(HW.pContext, float(w), float(h));
	}

	const float scale_X = float(w) / float(TEX_jitter);
	const float scale_Y = float(h) / float(TEX_jitter);
	u32 Offset = 0;
	FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
	pv->set(-1,  1, 0, 1, 0, 0,       scale_Y); ++pv;
	pv->set(-1, -1, 0, 0, 0, 0,       0);       ++pv;
	pv->set( 1,  1, 1, 1, 0, scale_X, scale_Y); ++pv;
	pv->set( 1, -1, 1, 0, 0, scale_X, 0);       ++pv;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ssao->E[1]);
	RCache.set_Geometry(g_combine);
	RCache.set_c("m_v2w", Device.m_rt_view.mInvView);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	if (RImplementation.o.ssao_half_data)
		set_viewport_size(HW.pContext, float(Device.m_rt_view.dwWidth), float(Device.m_rt_view.dwHeight));
}

void CRenderTarget::phase_ssao()
{
	if (!s_ssao || !s_ssao->E[0] || !rt_ssao_temp)
		return;

	PIX_EVENT(phase_ssao);
	clear_rt_neutral(rt_ssao_temp, 0.0f, 0.0f, 0.0f, 0.0f);
	u_setrt(rt_ssao_temp, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	const float fovTan = tanf(deg2rad(std::max(Device.m_rt_view.fFOV, 1.0f)));
	const float refTan = tanf(deg2rad(67.5f));
	const float fSSAONoise = 2.0f * refTan / fovTan;
	const float fSSAOKernelSize = 150.0f * refTan / fovTan;

	const float _w = float(Device.m_rt_view.dwWidth) * 0.5f;
	const float _h = float(Device.m_rt_view.dwHeight) * 0.5f;
	const float scale_X = _w / float(TEX_jitter);
	const float scale_Y = _h / float(TEX_jitter);

	set_viewport_size(HW.pContext, _w, _h);

	u32 Offset = 0;
	FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
	pv->set(-1,  1, 0, 1, 0, 0,       scale_Y); ++pv;
	pv->set(-1, -1, 0, 0, 0, 0,       0);       ++pv;
	pv->set( 1,  1, 1, 1, 0, scale_X, scale_Y); ++pv;
	pv->set( 1, -1, 1, 0, 0, scale_X, 0);       ++pv;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ssao->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.set_c("m_v2w", Device.m_rt_view.mInvView);
	RCache.set_c("ssao_noise_tile_factor", fSSAONoise);
	RCache.set_c("ssao_kernel_size", fSSAOKernelSize);
	RCache.set_c("resolution", _w, _h, 1.0f / std::max(_w, 1.0f), 1.0f / std::max(_h, 1.0f));
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	set_viewport_size(HW.pContext, float(Device.m_rt_view.dwWidth), float(Device.m_rt_view.dwHeight));
	RCache.set_Stencil(FALSE);
}

void CRenderTarget::phase_ssfx_bloom()
{
	PIX_EVENT(phase_ssfx_bloom);
	if (!s_ssfx_bloom || !s_ssfx_bloom_downsample || !s_ssfx_bloom_upsample || !rt_ssfx_bloom1)
		return;
	u32 Offset = 0;
	const u32 C = color_rgba(0, 0, 0, 0);
	const float w = float(Device.m_rt_view.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight);

	auto emitQuad = [&]()
	{
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); ++pv;
		pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); ++pv;
		pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); ++pv;
		pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	};

	// Bloom build (half res)
	u_setrt(rt_ssfx_bloom1, nullptr, nullptr, nullptr);
	set_viewport_size(HW.pContext, float(rt_ssfx_bloom1->dwWidth), float(rt_ssfx_bloom1->dwHeight));
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_ssfx_bloom->E[0]);
	emitQuad();

	// Lens flare (when gasmask active)
	if (ps_r2_mask_control.x > 0.0f && s_ssfx_bloom_lens && rt_ssfx_bloom_tmp4 && rt_ssfx_bloom_tmp4_2 && rt_ssfx_bloom_lens)
	{
		u_setrt(rt_ssfx_bloom_tmp4, nullptr, nullptr, nullptr);
		set_viewport_size(HW.pContext, float(rt_ssfx_bloom_tmp4->dwWidth), float(rt_ssfx_bloom_tmp4->dwHeight));
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);
		RCache.set_Element(s_ssfx_bloom_lens->E[0]);
		emitQuad();

		ref_rt* rt_LensBlur[2] = { &rt_ssfx_bloom_tmp4_2, &rt_ssfx_bloom_lens };
		for (int lb = 0; lb < 2; ++lb)
		{
			u_setrt(*rt_LensBlur[lb], nullptr, nullptr, nullptr);
			set_viewport_size(HW.pContext, float((*rt_LensBlur[lb])->dwWidth), float((*rt_LensBlur[lb])->dwHeight));
			RCache.set_CullMode(CULL_NONE);
			RCache.set_Stencil(FALSE);
			RCache.set_Element(s_ssfx_bloom_lens->E[1 + lb]);
			RCache.set_c("blur_setup", w / 4.0f, h / 4.0f, 0.0f, 2.0f + 3.0f * lb);
			emitQuad();
		}
	}

	ref_rt* rt_Down[6] = { &rt_ssfx_bloom_tmp2, &rt_ssfx_bloom_tmp4, &rt_ssfx_bloom_tmp8, &rt_ssfx_bloom_tmp16, &rt_ssfx_bloom_tmp32, &rt_ssfx_bloom_tmp64 };
	for (int ds = 0; ds < 6; ++ds)
	{
		const int s = 1 << (ds + 1);
		u_setrt(*rt_Down[ds], nullptr, nullptr, nullptr);
		set_viewport_size(HW.pContext, float((*rt_Down[ds])->dwWidth), float((*rt_Down[ds])->dwHeight));
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);
		RCache.set_Element(s_ssfx_bloom_downsample->E[ds]);
		RCache.set_c("blur_setup", w / float(s), h / float(s), 0.0f, ps_ssfx_bloom_2.x);
		emitQuad();
	}

	ref_rt* rt_Up[5] = { &rt_ssfx_bloom_tmp32_2, &rt_ssfx_bloom_tmp16_2, &rt_ssfx_bloom_tmp8_2, &rt_ssfx_bloom_tmp4_2, &rt_ssfx_bloom_tmp2 };
	for (int us = 0; us < 5; ++us)
	{
		const int s = 1 << (5 - us);
		u_setrt(*rt_Up[us], nullptr, nullptr, nullptr);
		set_viewport_size(HW.pContext, float((*rt_Up[us])->dwWidth), float((*rt_Up[us])->dwHeight));
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);
		RCache.set_Element(s_ssfx_bloom_upsample->E[us]);
		RCache.set_c("blur_setup", w / float(s), h / float(s), 0.0f, ps_ssfx_bloom_2.x);
		emitQuad();
	}

	// Combine -> rt_ssfx_bloom1
	u_setrt(rt_ssfx_bloom1, nullptr, nullptr, nullptr);
	set_viewport_size(HW.pContext, float(rt_ssfx_bloom1->dwWidth), float(rt_ssfx_bloom1->dwHeight));
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_ssfx_bloom->E[1]);
	RCache.set_c("mask_control", ps_r2_mask_control.x, ps_r2_mask_control.y, ps_r2_mask_control.z, ps_r2_mask_control.w);
	emitQuad();

	set_viewport_size(HW.pContext, w, h);
}

void CRenderTarget::phase_ssfx_taa()
{
	PIX_EVENT(phase_ssfx_taa);
	const bool isSVPPass = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;

	// True PIP TAA hard-skip mask over the composited scope lens (Native TAA & legacy SSFX TAA only;
	// under DLSS/FSR True PIP is deferred post-upscaling at full display resolution so no mask or raw copy is needed).
	const bool isScaledMain = (isMain && !isSVPPass && IsScaled() && rt_scene_aa && rt_scene_aa->pSurface);
	const bool hwUpscalerActive = (isMain && !isSVPPass && ps_r4_upscaler >= 2 &&
		CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler));
	bool svpLensMasked = false;
	if (!hwUpscalerActive && !isScaledMain && ps_r__svp_taa_mask && Device.true_pip_on && !isSVPPass && isMain && Device.IsRenderSVPActive() &&
		!RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty() && rt_ssfx_motion_vectors)
	{
		EnsureScopeShaders();
		u_setrt(rt_ssfx_motion_vectors, nullptr, nullptr, nullptr);
		const u32 calls_before = RCache.stat.calls;
		draw_scope(s_svp_taa_stamp, []()
		{
			RCache.set_c("scope_phase", 0);
			RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_ALPHA);
		});
		RCache.set_ColorWriteEnable();
		svpLensMasked = (RCache.stat.calls != calls_before);
	}

	// Unified DX12 Upscaler & Temporal AA (DLSS 4.5 / FSR 3.1.2 DX12 / Native Compute TAA + RCAS)
	const bool native_temporal_wanted = (ps_r4_native_graphics != 0) &&
		((ps_r4_upscaler >= 2) || (ps_r4_upscaler == 1 && ps_r4_native_taa != 0));
	if ((native_temporal_wanted || isScaledMain) && m_native_gfx &&
		rt_Generic_0 && rt_Generic_0->pSurface && rt_Position && rt_Position->pSurface)
	{
		auto* gen0Rt = rt_Generic_0->pSurface->renderTarget;
		auto* outRt  = isScaledMain ? rt_scene_aa->pSurface->renderTarget : gen0Rt;
		auto* posRt  = rt_Position->pSurface->renderTarget;
		auto* colRt  = (rt_Color && rt_Color->pSurface) ? rt_Color->pSurface->renderTarget : nullptr;
		auto* mvRt   = (rt_ssfx_motion_vectors && rt_ssfx_motion_vectors->pSurface)
			? rt_ssfx_motion_vectors->pSurface->renderTarget : nullptr;

		SNativeUpscalerInputs uin{};
		uin.colorInputRt = gen0Rt;
		uin.colorOutputRt = outRt;
		uin.posRt = posRt;
		uin.colRt = colRt;
		uin.mvRt = mvRt;
		// Preserve crisp pre-upscale True PIP scope lens & reticle so DLSS/DLAA/FSR never blur them.
		if (svpLensMasked && ps_r4_upscaler >= 2 && CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler))
		{
			if (isScaledMain)
			{
				uin.rawLensRt = gen0Rt;
			}
			else if (rt_Generic && rt_Generic->pSurface)
			{
				copy_rt(rt_Generic, rt_Generic_0);
				uin.rawLensRt = rt_Generic->pSurface->renderTarget;
			}
		}
		uin.depthRt = GetScaledDepthRt();
		uin.depthRes = GetHardwareDepthResource();
		uin.frameIndex = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame;
		uin.renderWidth = Width;
		uin.renderHeight = Height;
		uin.displayWidth = isScaledMain ? DisplayWidth : Width;
		uin.displayHeight = isScaledMain ? DisplayHeight : Height;
		uin.dlssPreset = ps_r4_dlss_preset;
		uin.sharpness = clampr(ps_r4_native_rcas_sharpness, 0.0f, 1.0f);
		uin.isSVP = isSVPPass;
		// Matches DX11 (rendertarget_phase_smaa.cpp): FP16 linear/HDR when HDR10 is active, SDR RGBA8 otherwise.
		uin.isHDR = (RImplementation.o.dx11_hdr10 != 0);
		uin.resetHistory = m_taa_seed_history;

		const u32 vendorId = xrDX12::CDx12Device::Instance().GetCaps().vendorId;
		CNativeUpscalerManager::Instance().Evaluate(
			m_native_gfx, ps_r4_upscaler, ps_r4_upscaler_quality, vendorId, uin);
		m_taa_seed_history = false;

		if (isScaledMain && rt_upscaled_pos && rt_upscaled_pos->pSurface)
		{
			auto* heatRt = (rt_Heat && rt_Heat->pSurface) ? rt_Heat->pSurface->renderTarget : nullptr;
			auto* dstHeatRt = (rt_upscaled_heat && rt_upscaled_heat->pSurface) ? rt_upscaled_heat->pSurface->renderTarget : nullptr;
			m_native_gfx->UpscalePosAndHeat(posRt, heatRt, rt_upscaled_pos->pSurface->renderTarget, dstHeatRt,
				DisplayWidth, DisplayHeight);
		}
		return;
	}

	// Allow external SSS TAA to run cleanly whenever engine upscaling/Native TAA is disabled
	if (!RImplementation.o.ssfx_taa || ps_ssfx_taa.x <= 0.0f || !s_ssfx_taa || !s_ssfx_taa->E[0] || !s_ssfx_taa->E[1] || !s_ssfx_taa->E[2])
		return;

	if (m_taa_seed_history)
	{
		m_taa_seed_history = false;
		copy_rt(rt_ssfx_prev_frame, rt_Generic_0);
	}

	u32 Offset = 0;
	const u32 C = color_rgba(255, 255, 255, 255);
	const float w = float(Device.m_rt_view.dwWidth);
	const float h = float(Device.m_rt_view.dwHeight);

	auto emitQuad = [&]()
	{
		FVF::TL* pv = static_cast<FVF::TL*>(RCache.Vertex.Lock(4, g_combine->vb_stride, Offset));
		pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); ++pv;
		pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); ++pv;
		pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); ++pv;
		pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); ++pv;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	};

	u_setrt(rt_ssfx_accum, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_ssfx_taa->E[0]);
	emitQuad();
	copy_rt(rt_ssfx_taa, rt_ssfx_accum);

	u_setrt(rt_Color, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_ssfx_taa->E[1]);
	emitQuad();
	copy_rt(rt_ssfx_prev_frame, rt_Color);

	u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);
	RCache.set_Element(s_ssfx_taa->E[2]);
	RCache.set_c("taa_setup", ps_ssfx_taa);
	emitQuad();
}

void CRenderTarget::phase_menu_pp() { RImplementation.render_menu(); }
void CRenderTarget::phase_copy_to_backbuffer(const ref_rt& /*src*/) {}
