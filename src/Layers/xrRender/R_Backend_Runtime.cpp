#include "stdafx.h"
#pragma hdrstop

#if !defined(USE_DX12)
#pragma warning(push)
#pragma warning(disable:4995)
#include <d3dx9.h>
#pragma warning(pop)
#endif

#include "../../xrCDB/frustum.h"

#if defined(USE_DX12)
#include "../xrRenderDX12/dx12_state_compat.h"
#include "../xrRenderDX12/dx12_r_backend_runtime.h"
#elif defined(USE_DX10) || defined(USE_DX11)
#include "../xrRenderDX10/StateManager/dx10StateManager.h"
#include "../xrRenderDX10/StateManager/dx10ShaderResourceStateCache.h"
#endif	USE_DX10
#include "xrRender_console.h"

void CBackend::OnFrameEnd()
{
	//#ifndef DEDICATED_SERVER
#ifndef _EDITOR
	if (!g_dedicated_server)
#endif
	{	
#if defined(USE_DX11) || defined(USE_DX12)
		if (RImplementation.TargetMain)
		{
			RImplementation.TargetMain->SetActive();
			if (RImplementation.TargetMain->IsScaled())
				RImplementation.TargetMain->SwitchToDisplayResolution();
		}
#endif

#if defined(USE_DX12)
		Invalidate();
#elif defined(USE_DX10) || defined(USE_DX11)

		HW.pContext->ClearState();
		Invalidate();
#else	//	USE_DX10

		for (u32 stage = 0; stage < HW.Caps.raster.dwStages; stage++)
			CHK_DX(HW.pDevice->SetTexture(0,0));
		CHK_DX(HW.pDevice->SetStreamSource (0,0,0,0));
		CHK_DX(HW.pDevice->SetIndices (0));
		CHK_DX(HW.pDevice->SetVertexShader (0));
		CHK_DX(HW.pDevice->SetPixelShader (0));
		Invalidate();
#endif	//	USE_DX10
	}
	//#endif
}

void CBackend::OnFrameBegin()
{
	//#ifndef DEDICATED_SERVER
#ifndef _EDITOR
	if (!g_dedicated_server)
#endif
	{
		PGO(Msg("PGO:*****frame[%d]*****",RDEVICE.dwFrame));
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		Invalidate();
		//	DX9 sets base rt nd base zb by default
		RImplementation.rmNormal();
#if defined(USE_DX11) || defined(USE_DX12)
		if (RImplementation.TargetMain)
		{
			RImplementation.TargetMain->SetActive();
			if (RImplementation.TargetMain->IsScaled())
			{
				// Keep frame-start base RT/ZB + viewport at native display resolution so pre-scene
				// swapchain UI passes (3D PDA render-to-target) have matching RTV/DSV dimensions.
				// CRender::RenderSubmit / CRender::Render switches to scaled resolution via SetActive(true).
				RImplementation.TargetMain->SwitchToDisplayResolution();
			}
			else
			{
				set_RT(HW.pBaseRT);
				set_ZB(HW.pBaseZB);
			}
		}
		else
		{
			set_RT(HW.pBaseRT);
			set_ZB(HW.pBaseZB);
		}
#else
		set_RT(HW.pBaseRT);
		set_ZB(HW.pBaseZB);
#endif
#endif	//	USE_DX10
		Memory.mem_fill(&stat, 0, sizeof(stat));
		Vertex.Flush();
		Index.Flush();
		set_Stencil(FALSE);
	}
	//#endif
}

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
void CBackend::unbind_texture(CTexture* t)
{
	for (u32 i = 0; i < mtMaxPixelShaderTextures; ++i)
		if (textures_ps[i] == t)
		{
			textures_ps[i] = nullptr;
			SRVSManager.SetPSResource(i, nullptr);
		}
	for (u32 i = 0; i < mtMaxVertexShaderTextures; ++i)
		if (textures_vs[i] == t)
		{
			textures_vs[i] = nullptr;
			SRVSManager.SetVSResource(i, nullptr);
		}
	for (u32 i = 0; i < mtMaxGeometryShaderTextures; ++i)
		if (textures_gs[i] == t)
		{
			textures_gs[i] = nullptr;
			SRVSManager.SetGSResource(i, nullptr);
		}
#if defined(USE_DX11) || defined(USE_DX12)
	for (u32 i = 0; i < mtMaxHullShaderTextures; ++i)
		if (textures_hs[i] == t)
		{
			textures_hs[i] = nullptr;
			SRVSManager.SetHSResource(i, nullptr);
		}
	for (u32 i = 0; i < mtMaxDomainShaderTextures; ++i)
		if (textures_ds[i] == t)
		{
			textures_ds[i] = nullptr;
			SRVSManager.SetDSResource(i, nullptr);
		}
	for (u32 i = 0; i < mtMaxComputeShaderTextures; ++i)
		if (textures_cs[i] == t)
		{
			textures_cs[i] = nullptr;
			SRVSManager.SetCSResource(i, nullptr);
		}
#endif

	// the next set_Textures must rebind even an equal list
	T = nullptr;
	SRVSManager.Apply();
}
#endif

#if defined(USE_DX11) || defined(USE_DX12)
void CBackend::clear_cs_resources()
{
	for (u32 i = 0; i < mtMaxComputeShaderTextures; ++i)
	{
		textures_cs[i] = nullptr;
		SRVSManager.SetCSResource(i, nullptr);
	}
	T = nullptr;
	SRVSManager.Apply();
}
#endif

void CBackend::Invalidate(bool clearTextureOverrides)
{
	pRT[0] = NULL;
	pRT[1] = NULL;
	pRT[2] = NULL;
	pRT[3] = NULL;
	pZB = NULL;

	decl = NULL;
	vb = NULL;
	ib = NULL;
	vb_stride = 0;

	state = NULL;
	ps = NULL;
	vs = NULL;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)	
	gs = NULL;
#endif
	
#if defined(USE_DX11) || defined(USE_DX12)
	hs = 0;
	ds = 0;
	cs = 0;
#endif
	ctable = NULL;
	m_sbase_c = NULL;
	m_sbase_known = false;

	T = NULL;
	M = NULL;
	C = NULL;

	stencil_enable = u32(-1);
	stencil_func = u32(-1);
	stencil_ref = u32(-1);
	stencil_mask = u32(-1);
	stencil_writemask = u32(-1);
	stencil_fail = u32(-1);
	stencil_pass = u32(-1);
	stencil_zfail = u32(-1);
	fill_mode = u32(-1);
	cull_mode = u32(-1);
	z_enable = u32(-1);
	z_func = u32(-1);
	alpha_ref = u32(-1);
	colorwrite_mask = u32(-1);

	//	Since constant buffers are unmapped (for DirecX 10)
	//	transform setting handlers should be unmapped too.
	xforms.unmap();

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	m_pInputLayout = NULL;
	m_PrimitiveTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
	m_bChangedRTorZB = false;
	m_pInputSignature = NULL;
	m_layout_decl = NULL;
	m_layout_sig = NULL;
	m_layout_cached = false;
	m_smapsize_zb = NULL;
	m_smapsize_w = 0;
	m_smapsize_h = 0;
	m_smap_null_ps = false;
	for (int i = 0; i < MaxCBuffers; ++i)
	{
		m_aPixelConstants[i] = 0;
		m_aVertexConstants[i] = 0;
		m_aGeometryConstants[i] = 0;
#if defined(USE_DX11) || defined(USE_DX12)
		m_aHullConstants[i] = 0;
		m_aDomainConstants[i] = 0;
		m_aComputeConstants[i] = 0;
#endif
	}
	for (int s = 0; s < MaxCBStages; ++s)
		m_cb_slot_count[s] = 0;

	StateManager.Reset();
	//	Redundant call. Just no note that we need to unmap const
	//	if we create dedicated class.
	StateManager.UnmapConstants();
#if !defined(USE_DX12)
	SSManager.ResetDeviceState();
#endif
	SRVSManager.ResetDeviceState();

	for (u32 gs_it = 0; gs_it < mtMaxGeometryShaderTextures;) textures_gs[gs_it++] = 0;
#if defined(USE_DX11) || defined(USE_DX12)
	for (u32 hs_it = 0; hs_it < mtMaxHullShaderTextures;) textures_hs[hs_it++] = 0;
	for (u32 ds_it = 0; ds_it < mtMaxDomainShaderTextures;) textures_ds[ds_it++] = 0;
	for (u32 cs_it = 0; cs_it < mtMaxComputeShaderTextures;) textures_cs[cs_it++] = 0;
	textures_cs_used = 0;
	if (clearTextureOverrides)
		textureOverrides.clear();
#endif
#endif	//	USE_DX10

	for (u32 ps_it = 0; ps_it < mtMaxPixelShaderTextures;) textures_ps[ps_it++] = 0;
	textures_ps_used = 0;
	for (u32 vs_it = 0; vs_it < mtMaxVertexShaderTextures;) textures_vs[vs_it++] = 0;
#ifdef _EDITOR
	for (u32 m_it =0; m_it< 8;)		matrices	[m_it++]	= 0;
#endif
}

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
void CBackend::InvalidatePSResources(u32 count)
{
	if (count > mtMaxPixelShaderTextures)
		count = mtMaxPixelShaderTextures;
	T = nullptr;
	if (count > 0)
		ZeroMemory(textures_ps, count * sizeof(textures_ps[0]));
	SRVSManager.InvalidatePSResources(count);
}
void CBackend::InvalidateNativePassState(bool preserveRT)
{
	ID3DRenderTargetView* savedRt[4] = { pRT[0], pRT[1], pRT[2], pRT[3] };
	ID3DDepthStencilView* savedZb = pZB;
	const bool hadRt = (savedRt[0] || savedRt[1] || savedRt[2] || savedRt[3] || savedZb);

	Invalidate(false);

	if (preserveRT && hadRt)
	{
		for (int i = 0; i < 4; ++i)
			pRT[i] = savedRt[i];
		pZB = savedZb;
		m_bChangedRTorZB = true;
	}
}
void CBackend::MarkRTDirty()
{
	if (pRT[0] || pRT[1] || pRT[2] || pRT[3] || pZB)
		m_bChangedRTorZB = true;
}
#if defined(USE_DX11) || defined(USE_DX12)
void CBackend::InvalidateCSResources(u32 count)
{
	if (count > mtMaxComputeShaderTextures)
		count = mtMaxComputeShaderTextures;
	T = nullptr;
	if (count > 0)
		ZeroMemory(textures_cs, count * sizeof(textures_cs[0]));
	SRVSManager.InvalidateCSResources(count);
}
#endif
#endif

void CBackend::set_ClipPlanes(u32 _enable, Fplane* _planes /*=NULL */, u32 count/* =0*/)
{
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	//	TODO: DX10: Implement in the corresponding vertex shaders
	//	Use this to set up location, were shader setup code will get data
	//VERIFY(!"CBackend::set_ClipPlanes not implemented!");
	return;
#else	//	USE_DX10
	if (0 == HW.Caps.geometry.dwClipPlanes) return;
	if (!_enable)
	{
		CHK_DX(HW.pDevice->SetRenderState(D3DRS_CLIPPLANEENABLE,FALSE));
		return;
	}

	// Enable and setup planes
	VERIFY(_planes && count);
	if (count > HW.Caps.geometry.dwClipPlanes) count = HW.Caps.geometry.dwClipPlanes;

	D3DXMATRIX worldToClipMatrixIT;
	D3DXMatrixInverse(&worldToClipMatrixIT,NULL, (D3DXMATRIX*)&RDEVICE.mFullTransform);
	D3DXMatrixTranspose(&worldToClipMatrixIT, &worldToClipMatrixIT);
	for (u32 it = 0; it < count; it++)
	{
		Fplane& P = _planes[it];
		D3DXPLANE planeWorld(-P.n.x, -P.n.y, -P.n.z, -P.d), planeClip;
		D3DXPlaneNormalize(&planeWorld, &planeWorld);
		D3DXPlaneTransform(&planeClip, &planeWorld, &worldToClipMatrixIT);
		CHK_DX(HW.pDevice->SetClipPlane(it,planeClip));
	}

	// Enable them
	u32 e_mask = (1 << count) - 1;
	CHK_DX(HW.pDevice->SetRenderState(D3DRS_CLIPPLANEENABLE,e_mask));
#endif	//	USE_DX10
}

#ifndef DEDICATED_SREVER
void CBackend::set_ClipPlanes(u32 _enable, Fmatrix* _xform /*=NULL */, u32 fmask/* =0xff */)
{
	if (0 == HW.Caps.geometry.dwClipPlanes) return;
	if (!_enable)
	{
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		//	TODO: DX10: Implement in the corresponding vertex shaders
		//	Use this to set up location, were shader setup code will get data
		//VERIFY(!"CBackend::set_ClipPlanes not implemented!");
#else	//	USE_DX10
		CHK_DX(HW.pDevice->SetRenderState(D3DRS_CLIPPLANEENABLE,FALSE));
#endif	//	USE_DX10
		return;
	}
	VERIFY(_xform && fmask);
	CFrustum F;
	F.CreateFromMatrix(*_xform, fmask);
	set_ClipPlanes(_enable, F.planes, F.p_count);
}

#if defined(USE_DX11) || defined(USE_DX12)
void CBackend::override_Texture(shared_str name, ref_texture texture) {
	textureOverrides[name] = texture;
	T = NULL; // Make sure to clear the current cached textures to force a rebind
}
void CBackend::clear_TextureOverrides() {
	textureOverrides.clear();
	T = NULL;
}
#endif

void CBackend::set_Textures(STextureList* _T)
{
	if (T == _T) return;
	T = _T;
	//	If resources weren't set at all we should clear from resource #0.
	int _last_ps = -1;
	int _last_vs = -1;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	int _last_gs = -1;
#	if defined(USE_DX11) || defined(USE_DX12)
	int _last_hs = -1;
	int _last_ds = -1;
	int _last_cs = -1;
#	endif
#endif	//	USE_DX10
	STextureList::iterator _it = _T->begin();
	STextureList::iterator _end = _T->end();
#if defined(USE_DX11) || defined(USE_DX12)
	const bool trackNeed = (ps_r4_tex_stream != 0 && ps_r4_tex_stream_screen_size != 0);
	u16 need = 0;
	bool needComputed = false;
#endif

	for (; _it != _end; _it++)
	{
		std::pair<u32, ref_texture>& loader = *_it;
		u32 load_id = loader.first;
		CTexture* load_surf = &*loader.second;
#if defined(USE_DX11) || defined(USE_DX12)
		if (nullptr != load_surf && textureOverrides.count(load_surf->cName))
			load_surf = textureOverrides[load_surf->cName]._get();
		if (trackNeed && load_surf && load_surf->bStreamed)
		{
			if (!needComputed)
			{
				need = _T->GetNeed(CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame);
				needComputed = true;
			}
			load_surf->NoteNeed(need);
		}
#endif

		//		if (load_id < 256)		{
		if (load_id < CTexture::rstVertex)
		{
			//	Set up pixel shader resources
			VERIFY(load_id<mtMaxPixelShaderTextures);
			// ordinary pixel surface
			if ((int)load_id > _last_ps) _last_ps = load_id;
			if (textures_ps[load_id] != load_surf)
			{
				textures_ps[load_id] = load_surf;
#ifdef DEBUG
				stat.textures			++;
#endif
				if (load_surf)
				{
					PGO(Msg("PGO:tex%d:%s",load_id,load_surf->cName.c_str()));
					load_surf->bind(load_id);
					//					load_surf->Apply	(load_id);
				}
			}
		}
		else
#if	defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
			if (load_id < CTexture::rstGeometry)
#endif	//	UDE_DX10
		{
			//	Set up pixel shader resources
			VERIFY(load_id < CTexture::rstVertex+mtMaxVertexShaderTextures);

			// vertex only //d-map or vertex	
			u32 load_id_remapped = load_id - CTexture::rstVertex;
			if ((int)load_id_remapped > _last_vs) _last_vs = load_id_remapped;
			if (textures_vs[load_id_remapped] != load_surf)
			{
				textures_vs[load_id_remapped] = load_surf;
#ifdef DEBUG
				stat.textures	++;
#endif
				if (load_surf)
				{
					PGO(Msg("PGO:tex%d:%s",load_id,load_surf->cName.c_str()));
					load_surf->bind(load_id);
					//					load_surf->Apply	(load_id);
				}
			}
		}
#if	defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
			else if (load_id < CTexture::rstHull)
			{
				//	Set up pixel shader resources
				VERIFY(load_id < CTexture::rstGeometry+mtMaxGeometryShaderTextures);

				// vertex only //d-map or vertex	
				u32 load_id_remapped = load_id - CTexture::rstGeometry;
				if ((int)load_id_remapped > _last_gs) _last_gs = load_id_remapped;
				if (textures_gs[load_id_remapped] != load_surf)
				{
					textures_gs[load_id_remapped] = load_surf;
#ifdef DEBUG
				stat.textures	++;
#endif
					if (load_surf)
					{
						PGO(Msg("PGO:tex%d:%s",load_id,load_surf->cName.c_str()));
						load_surf->bind(load_id);
						//					load_surf->Apply	(load_id);
					}
				}
			}
#if defined(USE_DX11) || defined(USE_DX12)
			else if (load_id < CTexture::rstDomain)
			{
				//	Set up pixel shader resources
				VERIFY(load_id < CTexture::rstHull+mtMaxHullShaderTextures);

				// vertex only //d-map or vertex	
				u32 load_id_remapped = load_id - CTexture::rstHull;
				if ((int)load_id_remapped > _last_hs) _last_hs = load_id_remapped;
				if (textures_hs[load_id_remapped] != load_surf)
				{
					textures_hs[load_id_remapped] = load_surf;
#ifdef DEBUG
				stat.textures	++;
#endif
					if (load_surf)
					{
						PGO(Msg("PGO:tex%d:%s",load_id,load_surf->cName.c_str()));
						load_surf->bind(load_id);
						//					load_surf->Apply	(load_id);
					}
				}
			}
			else if (load_id < CTexture::rstCompute)
			{
				//	Set up pixel shader resources
				VERIFY(load_id < CTexture::rstDomain+mtMaxDomainShaderTextures);

				// vertex only //d-map or vertex	
				u32 load_id_remapped = load_id - CTexture::rstDomain;
				if ((int)load_id_remapped > _last_ds) _last_ds = load_id_remapped;
				if (textures_ds[load_id_remapped] != load_surf)
				{
					textures_ds[load_id_remapped] = load_surf;
#ifdef DEBUG
				stat.textures	++;
#endif
					if (load_surf)
					{
						PGO(Msg("PGO:tex%d:%s",load_id,load_surf->cName.c_str()));
						load_surf->bind(load_id);
						//					load_surf->Apply	(load_id);
					}
				}
			}
			else if (load_id < CTexture::rstInvalid)
			{
				//	Set up pixel shader resources
				VERIFY(load_id < CTexture::rstCompute+mtMaxComputeShaderTextures);

				// vertex only //d-map or vertex	
				u32 load_id_remapped = load_id - CTexture::rstCompute;
				if ((int)load_id_remapped > _last_cs) _last_cs = load_id_remapped;
				if (textures_cs[load_id_remapped] != load_surf)
				{
					textures_cs[load_id_remapped] = load_surf;
#ifdef DEBUG
				stat.textures	++;
#endif
					if (load_surf)
					{
						PGO(Msg("PGO:tex%d:%s",load_id,load_surf->cName.c_str()));
						load_surf->bind(load_id);
						//					load_surf->Apply	(load_id);
					}
				}
			}
#endif
			else
				VERIFY("Invalid enum");
#endif	//	UDE_DX10
	}


	// clear remaining stages (PS)
	const u32 ps_used = u32(_last_ps + 1);
	for (++_last_ps; _last_ps < int(textures_ps_used); _last_ps++)
	{
		if (!textures_ps[_last_ps])
			continue;

		textures_ps[_last_ps] = 0;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		//	TODO: DX10: Optimise: set all resources at once
		ID3DShaderResourceView* pRes = 0;
		//HW.pDevice->PSSetShaderResources(_last_ps, 1, &pRes);
		SRVSManager.SetPSResource(_last_ps, pRes);
#else	//	USE_DX10
		CHK_DX(HW.pDevice->SetTexture(_last_ps,NULL));
#endif	//	USE_DX10
	}
	textures_ps_used = ps_used;
	// clear remaining stages (VS)
	for (++_last_vs; _last_vs < mtMaxVertexShaderTextures; _last_vs++)
	{
		if (!textures_vs[_last_vs])
			continue;

		textures_vs[_last_vs] = 0;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		//	TODO: DX10: Optimise: set all resources at once
		ID3DShaderResourceView* pRes = 0;
		//HW.pDevice->VSSetShaderResources(_last_vs, 1, &pRes);
		SRVSManager.SetVSResource(_last_vs, pRes);
#else	//	USE_DX10
		CHK_DX(HW.pDevice->SetTexture(_last_vs+CTexture::rstVertex,NULL));
#endif	//	USE_DX10
	}

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	// clear remaining stages (VS)
	for (++_last_gs; _last_gs < mtMaxGeometryShaderTextures; _last_gs++)
	{
		if (!textures_gs[_last_gs])
			continue;

		textures_gs[_last_gs] = 0;

		//	TODO: DX10: Optimise: set all resources at once
		ID3DShaderResourceView* pRes = 0;
		//HW.pDevice->GSSetShaderResources(_last_gs, 1, &pRes);
		SRVSManager.SetGSResource(_last_gs, pRes);
	}
#if defined(USE_DX11) || defined(USE_DX12)
	for (++_last_hs; _last_hs < mtMaxHullShaderTextures; _last_hs++)
	{
		if (!textures_hs[_last_hs])
			continue;

		textures_hs[_last_hs] = 0;

		//	TODO: DX10: Optimise: set all resources at once
		ID3DShaderResourceView* pRes = 0;
		SRVSManager.SetHSResource(_last_hs, pRes);
	}
	for (++_last_ds; _last_ds < mtMaxDomainShaderTextures; _last_ds++)
	{
		if (!textures_ds[_last_ds])
			continue;

		textures_ds[_last_ds] = 0;

		//	TODO: DX10: Optimise: set all resources at once
		ID3DShaderResourceView* pRes = 0;
		SRVSManager.SetDSResource(_last_ds, pRes);
	}
	const u32 cs_used = u32(_last_cs + 1);
	for (++_last_cs; _last_cs < int(textures_cs_used); _last_cs++)
	{
		if (!textures_cs[_last_cs])
			continue;

		textures_cs[_last_cs] = 0;

		//	TODO: DX10: Optimise: set all resources at once
		ID3DShaderResourceView* pRes = 0;
		SRVSManager.SetCSResource(_last_cs, pRes);
	}
	textures_cs_used = cs_used;
#endif
#endif	//	USE_DX10
}
#else

void	CBackend::set_ClipPlanes	(u32 _enable, Fmatrix*	_xform  /*=NULL */, u32 fmask/* =0xff */) {}
void CBackend::set_Textures			(STextureList* _T) {}

#endif
