#include "stdafx.h"
#include "r5.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/FBasicVisual.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRenderDX12/dx12_buffer_utils.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../../xrEngine/fmesh.h"
#include "../../xrEngine/xrLevel.h"
#include "../../xrEngine/x_ray.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrCore/stream_reader.h"

#include <malloc.h>

// ============================================================================
// xrRenderPC_R5 — Native DX12 Level Loader (Sprint 13.2)
// ============================================================================

void CRender::level_Load(IReader* fs)
{
	R_ASSERT(0 != g_pGameLevel);
	R_ASSERT(!b_loaded);

	pApp->LoadBegin();
	dxRenderDeviceRender::Instance().Resources->DeferredLoad(TRUE);
	IReader* chunk = nullptr;

	// 1. Level Shaders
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

	// 2. Components
	xr_delete(Wallmarks);
	xr_delete(Details);
	Wallmarks = xr_new<CWallmarksEngine>();
	Details = xr_new<CDetailManager>();

	if (!g_dedicated_server)
	{
		// 3. Static Level Geometry (VB, IB, SWI)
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

		// 4. Visuals
		g_pGamePersistent->LoadTitle();
		chunk = fs->open_chunk(fsL_VISUALS);
		if (chunk)
		{
			LoadVisuals(chunk);
			chunk->close();
		}

		// 5. Grass / Details
		g_pGamePersistent->LoadTitle();
		Details->Load();
	}

	// 6. Sectors & Portals
	g_pGamePersistent->LoadTitle();
	LoadSectors(fs);

	// 7. HOM / Intel MOC Occlusion
	HOM.Load();

	// 8. Lights
	LoadLights(fs);

	pApp->LoadEnd();
	b_loaded = TRUE;

	Msg("* [DX12 R5] Level loaded: %u visuals, %u sectors, %u portals, %u shaders",
		u32(Visuals.size()), u32(Sectors.size()), u32(Portals.size()), u32(Shaders.size()));
}

void CRender::level_Unload()
{
	if (0 == g_pGameLevel) return;
	if (!b_loaded) return;

	// Ensure GPU has finished reading level VB/IB/textures before releasing
	xrDX12::CDx12Device::Instance().FlushAllQueues();

	GMBase.clear();
	GMBaseSVP.clear();
	for (sun::cascade& cascade : m_sun_cascades)
		cascade.GMCascade.clear();
	m_far_vista_cascade.GMCascade.clear();
	m_cascade2_cache.valid = false;
	m_far_vista_cache.valid = false;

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
			dx10BufferUtils::CreateVertexBuffer(&_VB[i], pData, vCount * vSize, true);
			xr_free(pData);
		}
		fs->close();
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
			dx10BufferUtils::CreateIndexBuffer(&_IB[i], pData, iCount * 2, true);
			xr_free(pData);
		}
		fs->close();
	}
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
