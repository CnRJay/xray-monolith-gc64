#include "stdafx.h"
#include "r5_rendertarget.h"
#include "r5.h"
#include "r5_native_graphics.h"
#include "r5_native_lighting.h"
#include "r5_native_world_gi.h"
#include "r5_volumetric_froxels.h"
#include "r5_native_post.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_backend.h"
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

#include <cmath>
#include <random>

// ============================================================================
// xrRenderPC_R5 — Native DX12 Deferred Render Target Phases (Sprint 13.2)
// ============================================================================

extern float OLES_SUN_LIMIT_27_01_07;
extern Fvector4 ps_r2_mask_control;
extern float ps_r2_tnmp_a, ps_r2_tnmp_b, ps_r2_tnmp_c, ps_r2_tnmp_d, ps_r2_tnmp_e, ps_r2_tnmp_f, ps_r2_tnmp_w;
extern float ps_r2_tnmp_exposure, ps_r2_tnmp_gamma, ps_r2_tnmp_onoff;

static const Fvector3 s_sunCorners[8] = {
	{ -1, -1, 0.0f }, { -1, -1, +1.0f },
	{ -1, +1, +1.0f }, { -1, +1, 0.0f },
	{ +1, +1, +1.0f }, { +1, +1, 0.0f },
	{ +1, -1, +1.0f }, { +1, -1, 0.0f }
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
	// Simple proxy uses cone geometry for now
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
	draw_volume(L);
}

// ----------------------------------------------------------------------------
// G-Buffer Scene Phases
// ----------------------------------------------------------------------------
void CRenderTarget::phase_scene_prepare()
{
	ensure_neutral_rts_cleared();

	u_setrt(Width, Height, rt_Position ? rt_Position->pRT : nullptr, nullptr, nullptr, baseZB);

	clear_rt_neutral(rt_Position, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Color, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Heat, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_ssfx_motion_vectors, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_dsv(baseZB, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0);

	// True PIP SVP circular early-Z corner mask (leaves stencil=0 outside r=0.55)
	if (!isMain && Device.true_pip_on && Device.m_SecondViewport.IsSVPFrame() && s_occq && s_occq->E[3])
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
}

void CRenderTarget::phase_scene_begin()
{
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
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	RCache.set_ColorWriteEnable(FALSE);
}

void CRenderTarget::phase_wallmarks()
{
	u_setrt(rt_Color, nullptr, nullptr, baseZB);
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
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
		invFull.invert(GetActiveFullTransform());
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

		// Tight light-NDC Z receiver slice so the cuboid never extends 320m past low-visibility far_plane
		const u32 cIdx = (sub_phase == SE_SUN_NEAR) ? 0u : 1u;
		const float z0 = RImplementation.m_sun_cascade_zrecv[cIdx].x;
		const float z1 = RImplementation.m_sun_cascade_zrecv[cIdx].y;

		Fvector4* pv = static_cast<Fvector4*>(RCache.Vertex.Lock(8, g_combine_cuboid.stride(), Offset));
		Fmatrix inv_XDcombine;
		inv_XDcombine.invert(xform);

		for (u32 i = 0; i < 8; ++i)
		{
			Fvector3 corner = s_sunCorners[i];
			corner.z = (corner.z < 0.5f) ? z0 : z1;
			Fvector3 tmp_vec;
			inv_XDcombine.transform(tmp_vec, corner);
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
	{
		const float cascadeId = (sub_phase == SE_SUN_NEAR) ? 0.0f : ((sub_phase == SE_SUN_MIDDLE) ? 1.0f : 2.0f);
		RCache.set_c("m_cascade_id", cascadeId, 0.0f, 0.0f, 0.0f);
	}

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
}

void CRenderTarget::accum_direct_blend() {}
void CRenderTarget::accum_direct_volumetric(u32 /*sub_phase*/, const u32 /*Offset*/, const Fmatrix& /*mShadow*/) {}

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
			if (P.classify(L->SpatialComponent->spatial.sphere.P) - L->SpatialComponent->spatial.sphere.R <= 0.0f)
				return false;
		}

		const Fbox* lb = GetLightVolumeBox(L);
		if (!lb)
			return false;

		const float fw = float(w);
		const float fh = float(h);
		float x0 = flt_max, y0 = flt_max, x1 = -flt_max, y1 = -flt_max;
		for (u32 c = 0; c < 8; ++c)
		{
			Fvector lp, p;
			lp.set((c & 1) ? lb->max.x : lb->min.x,
			       (c & 2) ? lb->max.y : lb->min.y,
			       (c & 4) ? lb->max.z : lb->min.z);
			L->m_xform.transform_tiny(p, lp);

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
	const float L_R = L->range * 0.95f;
	L_clr.set(L->color.r, L->color.g, L->color.b);
	const float L_spec = u_diffuse2s(L_clr);
	mView.transform_tiny(L_pos, L->position);

	RCache.set_xform_world(L->m_xform);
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

	RCache.set_xform_world(L->m_xform);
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
		xf_project.mul(m_TexelAdjust, L->X.S.project);
		m_Shadow.mul(L->X.S.view, mInvView);
		m_Shadow.mulA_44(xf_project);

		Fmatrix m_TexelAdjust2 = {
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, -0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, fRange, 0.0f,
			0.5f + fTexelOffs, 0.5f + fTexelOffs, fBias, 1.0f
		};
		xf_project.mul(m_TexelAdjust2, L->X.S.project);
		m_Lmap.mul(L->X.S.view, mInvView);
		m_Lmap.mulA_44(xf_project);
	}

	Fvector L_clr, L_pos;
	L_clr.set(L->color.r, L->color.g, L->color.b);
	L_clr.mul(L->get_LOD());
	const float L_spec = u_diffuse2s(L_clr);
	mView.transform_tiny(L_pos, L->position);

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

	const float L_R = L->range * 0.95f;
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

	RCache.set_Stencil(TRUE, D3DCMP_EQUAL, dwLightMarkerID, 0xff, 0x00);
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

void CRenderTarget::accum_volumetric(light* /*L*/) {}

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
		const float adaptDt = GetActiveTimeDelta() * tm_adapt;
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

void CRenderTarget::phase_combine()
{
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

	// 0. Native XeGTAO + Global Illumination (strict mutual exclusion: World GI supersedes SSGI)
	const bool use_native_gtao = (ps_r4_native_graphics && ps_r4_native_gtao && hasHiZ && posRt != nullptr);
	bool native_gtao_consumed_in_combine1 = false;
	if (!_menu_pp && (Device.true_pip_on || !svp_pass))
	{
		if (use_native_gtao)
		{
			m_native_gfx->DispatchGTAO(posRt, mvRt, svp_pass);
			if (m_native_gfx->HasGtaoThisFrame())
			{
				if (RImplementation.o.ssfx_ao)
				{
					if (auto* t = rtPtr(rt_ssfx_temp)) m_native_gfx->ExportGTAO(t, Width, Height);
					if (auto* a = rtPtr(rt_ssfx_ao))   m_native_gfx->ExportGTAO(a, Width, Height);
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

		const bool use_native_world_gi = (!svp_pass && ps_r4_native_graphics && ps_r4_native_world_gi &&
			ps_r4_native_world_gi_intensity > 0.001f && m_native_world_gi && hasHiZ &&
			posRt && colRt && accRt && m_native_gfx->GetSTBNTex());
		const bool use_native_ssgi = (!use_native_world_gi && ps_r4_native_graphics && ps_r4_native_ssgi &&
			hasHiZ && posRt && colRt && accRt);

		if (use_native_world_gi || use_native_ssgi)
		{
			if (rt_ssfx_il && !m_ssfx_il_cleared)
			{
				clear_rt_neutral(rt_ssfx_il, 0.0f, 0.0f, 0.0f, 0.0f);
				m_ssfx_il_cleared = true;
			}
		}

		if (use_native_world_gi)
		{
			const auto dynLightsSrv = (m_native_lighting && m_native_lighting->HasClustersThisFrame())
				? m_native_lighting->GetClusterLightSrvBind()
				: xrDX12::NativePass::SSrvBind::Null();
			const u32 dynLightCount = (m_native_lighting && m_native_lighting->HasClustersThisFrame())
				? m_native_lighting->GetClusterLightCount() : 0u;
			m_native_world_gi->Dispatch(
				m_native_gfx->GetViewContext(),
				posRt, colRt, accRt, mvRt,
				*m_native_gfx->GetSTBNTex(),
				dynLightsSrv, dynLightCount,
				Width, Height, false);
			if (m_native_world_gi->HasGIThisFrame() && m_native_gfx->GetGtaoSrvBind().srv.IsValid())
			{
				m_native_world_gi->ApplyToAccumulator(
					accRt, posRt, colRt, m_native_gfx->GetGtaoSrvBind(), Width, Height);
			}
		}
		else if (use_native_ssgi)
		{
			m_native_gfx->DispatchSSGI(posRt, accRt, colRt, mvRt, svp_pass);
			if (m_native_gfx->HasSsgiThisFrame())
				m_native_gfx->ApplySSGIToAccumulator(accRt, posRt, colRt, Width, Height);
		}
	}

	clear_rt_neutral(rt_Generic_0, 0.0f, 0.0f, 0.0f, 0.0f);
	clear_rt_neutral(rt_Generic_1, 127.0f / 255.0f, 127.0f / 255.0f, 0.0f, 127.0f / 255.0f);
	u_setrt(rt_Generic_0, rt_Generic_1, rt_Heat, baseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// 1. Skybox & Clouds
	if (g_pGamePersistent)
	{
		g_pGamePersistent->Environment().RenderSky();
		g_pGamePersistent->Environment().RenderClouds();
	}

	// 2. Deferred Combine 1 (G-Buffer + Accumulator + Hemi/Ambient + Fog -> rt_Generic_0)
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	u32 Offset = 0;

	if (!_menu_pp && s_combine && s_combine->E[0] && g_pGamePersistent)
	{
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
			if (sky_textures.size() >= 1 && sky_textures[0].second && !sky_textures[0].second->flags.bLoaded)
				sky_textures[0].second->Load();
			if (sky_textures.size() >= 2 && sky_textures[1].second && !sky_textures[1].second->flags.bLoaded)
				sky_textures[1].second->Load();
			const STextureList& env_textures = envdescren.sky_r_textures_env;
			if (env_textures.size() >= 1 && env_textures[0].second && !env_textures[0].second->flags.bLoaded)
				env_textures[0].second->Load();
			if (env_textures.size() >= 2 && env_textures[1].second && !env_textures[1].second->flags.bLoaded)
				env_textures[1].second->Load();
			ID3DBaseTexture* e0 = (env_textures.size() >= 1 && env_textures[0].second) ? env_textures[0].second->surface_get() : nullptr;
			ID3DBaseTexture* e1 = (env_textures.size() >= 2 && env_textures[1].second) ? env_textures[1].second->surface_get() : nullptr;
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

	// 2b. Standalone Jimenez multi-bounce colored XeGTAO when combine_1 did not read an AO RT
	if (use_native_gtao && !native_gtao_consumed_in_combine1 && !_menu_pp && m_native_gfx->HasGtaoThisFrame() && gen0Rt)
	{
		m_native_gfx->ApplyGTAOStandalone(gen0Rt, posRt, colRt, accRt, Width, Height);
	}

	// 2c. Native Physically-Based Sky Atmosphere + 3D Volumetric Clouds + Aerial Perspective
	// Composited BEFORE rt_Generic_temp copy + SSR + Water so puddles & water reflect live 3D clouds
	if (ps_r4_native_graphics && (ps_r4_native_sky || ps_r4_native_clouds) && !_menu_pp && hasHiZ && gen0Rt && posRt && lum0Rt)
	{
		if (ps_r4_native_clouds && !m_native_gfx->HasCloudsThisFrame())
			m_native_gfx->DispatchCloudsAndShadows(false, svp_pass);
		m_native_gfx->ApplySkyAndCloudsToScene(gen0Rt, posRt, lum0Rt, Width, Height, svp_pass);
	}

	// Copy scene snapshot to rt_Generic_temp for SSR / refraction / water / scope shaders
	copy_rt(rt_Generic_temp, rt_Generic_0);
	bool gen0_dirty = false;

	// 2d. Stochastic Hi-Z GGX SSR + World-Space Local Specular IBL Fallback
	const bool ssr_allowed = ps_r__ssfx_ssr_enable && (!svp_pass || ps_r__svp_skip_ssr < 2);
	const bool use_native_ssr = (ps_r4_native_graphics && ps_r4_native_ssr && ssr_allowed && hasHiZ &&
		posRt && colRt && genTmp && !_menu_pp);
	bool native_ssr_pending = false;
	if (use_native_ssr)
	{
		CNativeWorldGI* wgiSrc = (RImplementation.TargetMain && RImplementation.TargetMain->m_native_world_gi)
			? RImplementation.TargetMain->m_native_world_gi : m_native_world_gi;
		const bool hasWgiIbl = (!svp_pass && wgiSrc && wgiSrc->HasClipmapValid());
		xrDX12::NativePass::SCbvSlice wgiCb{};
		if (hasWgiIbl)
			wgiCb = xrDX12::NativePass::UploadCB(&wgiSrc->GetSpecFallbackCB(), sizeof(CNativeWorldGI::SWgiSpecFallbackCB));

		m_native_gfx->DispatchSSR(
			posRt, colRt, genTmp, mvRt,
			texSrvBind(t_envmap_0), texSrvBind(t_envmap_1), lum0Rt, svp_pass,
			wgiCb,
			hasWgiIbl ? wgiSrc->GetClipmapRadSrv(0) : xrDX12::NativePass::SSrvBind::Null(),
			hasWgiIbl ? wgiSrc->GetClipmapRadSrv(1) : xrDX12::NativePass::SSrvBind::Null());
		native_ssr_pending = m_native_gfx->HasSsrThisFrame();
	}

	// 2e. Fused 4-in-1 Native Scene Composite (SSR + Sun GGX/Foliage/Skin + Clustered GGX + POM/NightContact)
	const bool want_pbr = (ps_r4_native_graphics && (ps_r4_native_pbr_lighting || ps_r4_native_foliage_sss > 0.001f));
	const bool want_cluster = (ps_r4_native_graphics && ps_r4_clustered_lights && !svp_pass &&
		m_native_lighting && m_native_lighting->HasClustersThisFrame());
	const bool want_pom = (ps_r4_native_graphics && ps_r4_native_pom && ps_r4_native_pom_strength > 0.001f && !svp_pass);
	const bool want_night_contact = (ps_r4_native_graphics && ps_r4_native_contact_shadows && !svp_pass &&
		m_native_gfx && m_native_gfx->HasContactShadowsThisFrame());

	if (!_menu_pp && (native_ssr_pending || want_pbr || want_cluster || want_pom || want_night_contact) &&
		hasHiZ && gen0Rt && posRt && colRt)
	{
		const auto contactSrv = m_native_gfx->HasContactShadowsThisFrame()
			? m_native_gfx->GetContactShadowSrvBind() : xrDX12::NativePass::SSrvBind::Null();
		const auto ssrSrv = native_ssr_pending
			? m_native_gfx->GetSsrSrvBind() : xrDX12::NativePass::SSrvBind::Null();
		const auto gtaoSrv = m_native_gfx->HasGtaoThisFrame()
			? m_native_gfx->GetGtaoSrvBind() : xrDX12::NativePass::SSrvBind::Null();

		const bool fusedOk = (m_native_lighting != nullptr) && m_native_lighting->ApplyFusedSceneComposite(
			m_native_gfx->GetViewContext(),
			gen0Rt, posRt, colRt,
			contactSrv, ssrSrv, gtaoSrv,
			want_pbr, want_cluster, want_pom,
			Width, Height);

		if (fusedOk)
		{
			gen0_dirty = true;
		}
		else if (native_ssr_pending)
		{
			m_native_gfx->ApplySSRToScene(gen0Rt, Width, Height);
			gen0_dirty = true;
		}
	}

	// 2f. Native DX12 PBR Water (or classic water fallback when r4_native_graphics/r4_native_water is off)
	const bool use_native_water = (ps_r4_native_graphics && ps_r4_native_water && hasHiZ && !_menu_pp && gen0Rt && posRt);
	if (use_native_water)
	{
		if (!RImplementation.GMBase.RGraph.mapWater.empty())
		{
			CNativeGraphics* rainSrc = (RImplementation.TargetMain && RImplementation.TargetMain->m_native_gfx)
				? RImplementation.TargetMain->m_native_gfx : m_native_gfx;
			auto env0Bind = texSrvBind(t_envmap_0);
			auto env1Bind = texSrvBind(t_envmap_1);
			if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv &&
				g_pGamePersistent->Environment().CurrentEnv->m_pDescriptorMixer)
			{
				CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
				auto& envdescren = *reinterpret_cast<dxEnvDescriptorMixerRender*>(&*envdesc.m_pDescriptorMixer);
				const STextureList& sky_textures = envdescren.sky_r_textures;
				if (sky_textures.size() >= 1 && sky_textures[0].second && sky_textures[0].second->get_SRView())
					env0Bind = xrDX12::NativePass::SSrvBind::FromSrvView(sky_textures[0].second->get_SRView());
				if (sky_textures.size() >= 2 && sky_textures[1].second && sky_textures[1].second->get_SRView())
					env1Bind = xrDX12::NativePass::SSrvBind::FromSrvView(sky_textures[1].second->get_SRView());
			}
			const auto rainOccBind = (rainSrc && rainSrc->HasRainOcclusion())
				? rainSrc->GetRainOccSrvBind() : xrDX12::NativePass::SSrvBind::Null();
			const Fmatrix& rainOccVp = rainSrc ? rainSrc->GetRainOcclusionViewProj() : Fidentity;
			const bool rainOccValid = (rainSrc && rainSrc->HasRainOcclusion());

			if (m_native_gfx->RenderWater(gen0Rt, baseZB, posRt, env0Bind, env1Bind, lum0Rt,
				rainOccBind, rainOccVp, rainOccValid, Width, Height, svp_pass, !svp_pass))
			{
				gen0_dirty = true;
			}
		}
	}
	else if (!RImplementation.GMBase.RGraph.mapWater.empty())
	{
		if (gen0_dirty)
			copy_rt(rt_Generic_temp, rt_Generic_0);
		u_setrt(rt_Generic_0, nullptr, nullptr, baseZB);
		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();
		RCache.set_xform_world(Fidentity);
		RImplementation.GMBase.r_dsgraph_render_water(!svp_pass);
		gen0_dirty = true;
	}

	// Refresh rt_Generic_temp before forward rendering (for glass refraction & Forward+ particle lighting)
	const bool want_fwd_particle_lights = (!svp_pass && !_menu_pp &&
		ps_r4_native_graphics && ps_r4_clustered_lights && hasHiZ &&
		m_native_lighting && m_native_lighting->HasClustersThisFrame() &&
		posRt && genTmp && genRt && gen0Rt);
	if (gen0_dirty || want_fwd_particle_lights)
		copy_rt(rt_Generic_temp, rt_Generic_0);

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
	if (isMain)
		xrDX12::CDx12Device::Instance().WriteGpuTimestamp(6); // TS_FwdEnd

	// 3c. 3D Froxel Volumetric Fog & God Rays Apply (Main + zero-cost SVP reprojection)
	if (!_menu_pp && !(svp_pass && ps_r__svp_skip_volumetric) && ps_r4_native_graphics && ps_r4_volumetric_froxels && gen0Rt && posRt && lum0Rt)
	{
		if (!svp_pass && m_froxels)
		{
			m_froxels->ApplyToScene(gen0Rt, posRt, lum0Rt, Width, Height);
		}
		else if (svp_pass && RImplementation.TargetMain && RImplementation.TargetMain->m_froxels)
		{
			Fmatrix svpInvVP;
			svpInvVP.invert(mFull);
			auto* mainLum0 = rtPtr(RImplementation.TargetMain->rt_LUM_pool[0]);
			const Fvector camPos = GetActiveCamPos();
			const Fvector camDir = GetActiveCamDir();
			RImplementation.TargetMain->m_froxels->ApplyToScene(
				gen0Rt, posRt, mainLum0 ? mainLum0 : lum0Rt,
				Width, Height, &svpInvVP, &camPos, &camDir);
		}
	}

	// 4. Bloom & Eye-Adaptation Luminance (phase_bloom calls phase_luminance internally)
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
	const bool native_froxels_active = (ps_r4_native_graphics && ps_r4_volumetric_froxels &&
		((!svp_pass && m_froxels) || (svp_pass && RImplementation.TargetMain && RImplementation.TargetMain->m_froxels)));
	const bool native_post_ready = (isMain && ps_r4_native_graphics && !_menu_pp && !svp_pass &&
		hasHiZ && m_native_post != nullptr);
	const bool native_dof_active = (native_post_ready && ps_r4_native_dof != 0 && ps_r4_native_dof_strength > 0.01f);
	const bool native_visor_active = (native_post_ready && ps_r4_native_visor_rain != 0 && ps_r4_native_visor_rain_strength > 0.01f);
	const bool native_bloom_active = (ps_r4_native_graphics && ps_r4_native_bloom && hasHiZ && gen0Rt != nullptr);

	// 4b0. Legacy screen-space sunshafts (skipped whenever Native 3D Froxel Volumetrics are active)
	if (!_menu_pp && !native_froxels_active && s_sunshafts)
	{
		if (ps_sunshafts_mode == R2SS_SCREEN_SPACE || ps_sunshafts_mode == R2SS_COMBINE_SUNSHAFTS)
			phase_sunshafts();
	}

	// 4b1. True PIP SVP TAA (runs on SVP pass before lens capture so scope interior is antialiased)
	const bool native_taa_enabled = (ps_r4_native_graphics && ps_r4_native_taa && hasHiZ && gen0Rt && posRt);
	if (svp_pass && native_taa_enabled)
	{
		m_native_gfx->DispatchAndApplyTAA(gen0Rt, posRt, mvRt, Width, Height, true, m_taa_seed_history);
		m_taa_seed_history = false;
	}

	// 4b2. 3DSS / True PIP Scope Reticle & Lens Composite (Main viewport only)
	// When True PIP is OFF and Native TAA is active, defer legacy 3DSS until AFTER TAA so the zoomed scope stays crisp.
	const bool defer_legacy_3dss = (isMain && !Device.true_pip_on && scope_3D_fake_enabled && native_taa_enabled);
	if (isMain && !defer_legacy_3dss &&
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
	const bool run_legacy_dof = (!native_dof_active && ps_r2_ls_flags.test(R2FLAG_DOF) && !(svp_pass && ps_r__svp_skip_dof));
	const bool run_legacy_pp_bloom = (!RImplementation.o.ssfx_bloom && !native_bloom_active);
	const bool scope_needs_blur = (scope_fake_enabled || Device.IsRenderSVPActive() || !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty());
	const bool need_phase_blur = (run_legacy_dof || run_legacy_pp_bloom || nvg_or_hv || scope_needs_blur || ps_r2_mask_control.x > 0.0f);
	if (need_phase_blur && s_blur && rt_blur_2 && rt_blur_4 && rt_blur_8)
		phase_blur();

	// 4b4. Native Compute 6-Mip Karis Dual-Kawase Bloom (additive onto rt_Generic_0) OR legacy PP Bloom fallback
	if (native_bloom_active && !_menu_pp && !nvg_or_hv)
	{
		if (rt_ssfx_bloom1)
			clear_rt_neutral(rt_ssfx_bloom1, 0.0f, 0.0f, 0.0f, 0.0f);
		if (!svp_pass || ps_r__svp_bloom)
			m_native_gfx->DispatchAndExportBloom(gen0Rt, Width, Height, svp_pass);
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

	if (ps_r2_mask_control.x > 0.0f && !svp_pass)
	{
		if (s_gasmask_dudv)
			phase_gasmask_dudv();
		if (ps_r2_drops_control.x > 0.0f && !native_visor_active && s_gasmask_drops)
			phase_gasmask_drops();
	}

	if (ps_r2_nightvision > 0 && !svp_pass && s_nightvision)
	{
		if (!svp_nvg_pass())
			phase_nightvision();
	}

	if (ps_r2_heatvision > 0 && !svp_pass && s_heatvision)
		phase_heatvision();

	if (scope_fake_enabled && !(Device.true_pip_on && Device.IsRenderSVPActive()) && !svp_pass && s_fakescope)
		phase_fakescope();

	// 4c. Anti-Aliasing (strict mutual exclusion: Native DX12 TAA+RCAS supersedes SMAA)
	if (isMain)
	{
		if (native_taa_enabled)
		{
			// Stamp True PIP TAA hard-skip mask into rt_ssfx_motion_vectors.a over the composited scope lens
			if (ps_r__svp_taa_mask && Device.true_pip_on && Device.IsRenderSVPActive() &&
				!RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty() && rt_ssfx_motion_vectors)
			{
				EnsureScopeShaders();
				u_setrt(rt_ssfx_motion_vectors, nullptr, nullptr, nullptr);
				draw_scope(s_svp_taa_stamp, []()
				{
					RCache.set_c("scope_phase", 0);
					RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_ALPHA);
				});
				RCache.set_ColorWriteEnable();
			}
			m_native_gfx->DispatchAndApplyTAA(gen0Rt, posRt, mvRt, Width, Height, false, m_taa_seed_history);
			m_taa_seed_history = false;
		}
		else if (ps_smaa_quality > 0 && s_smaa)
		{
			phase_smaa();
		}
		else if (m_native_gfx)
		{
			m_native_gfx->InvalidateHistory();
		}

		if (defer_legacy_3dss && !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
			phase_3DSSReticle();

		// Clear True PIP / 3DSS capture maps at main-pass tail after every consumer
		RImplementation.GMBase.RGraph.mapScopeHUDSorted.clear();
		RImplementation.GMBase.RGraph.mapScopeHUDObjective.clear();
		RImplementation.GMBase.RGraph.mapReflexHUDSorted.clear();
		RImplementation.GMBase.RGraph.mapTransparentHUDSorted.clear();
	}

	// 4d. Native AgX Filmic Tonemapping (SDR only; automatically defers to HDR10, NVG, HeatVision)
	const bool native_agx_enabled = (ps_r4_native_graphics && ps_r4_native_tonemap > 0 &&
		!RImplementation.o.dx11_hdr10 && !_menu_pp &&
		ps_r2_nightvision == 0 && ps_r2_heatvision == 0 &&
		hasHiZ && gen0Rt && genRt);
	const bool use_native_agx = native_agx_enabled && !svp_pass;
	if (use_native_agx)
	{
		copy_rt(rt_Generic, rt_Generic_0);
		m_native_gfx->ApplyAgXTonemap(gen0Rt, genRt, Width, Height, ps_r4_native_tonemap, ps_r2_tnmp_exposure);
	}

	// 4e. Native Compute Post-Processing: Separable Bokeh ADS DoF, McGuire Motion Blur & Visor Raindrops
	if (isMain && ps_r4_native_graphics && !_menu_pp && !svp_pass && hasHiZ && m_native_post &&
		gen0Rt && posRt && m_native_gfx->GetSTBNTex())
	{
		const bool isPipOn = Device.true_pip_on && Device.IsRenderSVPActive();
		const bool isIndoors = (Device.m_rt_env.valid && Device.m_rt_env.hemi_color.magnitude() < 0.04f);
		m_native_post->ExecutePostPasses(
			m_native_gfx->GetViewContext(),
			gen0Rt, posRt, mvRt,
			*m_native_gfx->GetSTBNTex(),
			Width, Height, isPipOn, isIndoors);
	}

	// 5. Final Combine 2 + Tonemapping (routes through rt_Color -> phase_pp when radiation/psi/damage/colormaps active)
	extern bool g_dx12AutoShotCaptureCombine2;
	const bool run_engine_pp = (isMain && !_menu_pp && !g_dx12AutoShotCaptureCombine2 &&
		s_postprocess && rt_Color && (u_need_PP() || RImplementation.m_bMakeAsyncSS));
	if (isMain && g_dx12AutoShotCaptureCombine2 && rt_Generic)
		u_setrt(rt_Generic, nullptr, nullptr, baseZB);
	else if (run_engine_pp)
		u_setrt(rt_Color, nullptr, nullptr, baseZB);
	else
		u_setrt(Width, Height, baseRT, nullptr, nullptr, baseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	const u32 combine2Elem = (bDistort && s_combine && s_combine->E[4]) ? 4u : 2u;
	if (s_combine && s_combine->E[combine2Elem])
	{
		struct v_aa
		{
			Fvector4 p;
			Fvector2 uv0, uv1, uv2, uv3, uv4;
			Fvector4 uv5, uv6;
		};

		const float _w = float(Width);
		const float _h = float(Height);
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
		RCache.set_c("tnmp_onoff", native_agx_enabled ? 0.0f : ps_r2_tnmp_onoff);

		RCache.set_Geometry(g_aa_AA);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// Lens flares over final tonemapped frame
	if (isMain && g_pGamePersistent && ps_r2_anomaly_flags.test(R2_AN_FLAG_FLARES) && ps_r2_heatvision == 0)
		g_pGamePersistent->Environment().RenderFlares();

	// Engine Post-Process (radiation noise, psi/concussion duality, hit/bleed tint, blowout color maps) -> Backbuffer
	if (run_engine_pp)
		phase_pp();

	RCache.set_Stencil(FALSE);
}

void CRenderTarget::phase_smaa()
{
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

void CRenderTarget::phase_combine_volumetric() {}
void CRenderTarget::phase_menu_pp() {}
void CRenderTarget::phase_copy_to_backbuffer(const ref_rt& /*src*/) {}
