#pragma once

// ============================================================================
// xrRenderDX12 — CBackend Runtime Translation to Native CDx12Backend
// ============================================================================

#include "dx12_state_compat.h"
#include "dx12_backend.h"
#include "dx12_device.h"
#include "dx12_pso_cache.h"
#include "../xrRender/R_Backend.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrCore/profiler.h"

// Thin DX12 SRV manager mirroring dx10ShaderResourceStateCache's public API
class dx12ShaderResourceStateCache
{
public:
	void ResetDeviceState() { xrDX12::CDx12Backend::Instance().ClearResourceBindings(); }
	void Apply() {}
	void InvalidatePSResources(u32 count)
	{
		for (u32 i = 0; i < count && i < xrDX12::CDx12Backend::kMaxPsSrvs; ++i)
			xrDX12::CDx12Backend::Instance().SetPsSRV(i, {}, nullptr);
	}
	void InvalidateCSResources(u32 count)
	{
		for (u32 i = 0; i < count && i < xrDX12::CDx12Backend::kMaxPsSrvs; ++i)
			xrDX12::CDx12Backend::Instance().SetCsSRV(i, {}, nullptr);
	}

	void SetPSResource(u32 uiSlot, ID3DShaderResourceView* pRes)
	{
		if (pRes)
			xrDX12::CDx12Backend::Instance().SetPsSRV(uiSlot, pRes->GetLiveSrvIndex(), pRes->ownerRT);
		else
			xrDX12::CDx12Backend::Instance().SetPsSRV(uiSlot, {}, nullptr);
	}
	void SetVSResource(u32 uiSlot, ID3DShaderResourceView* pRes)
	{
		if (pRes)
			xrDX12::CDx12Backend::Instance().SetVsSRV(uiSlot, pRes->GetLiveSrvIndex(), pRes->ownerRT);
		else
			xrDX12::CDx12Backend::Instance().SetVsSRV(uiSlot, {}, nullptr);
	}
	void SetGSResource(u32 uiSlot, ID3DShaderResourceView* pRes)
	{
		if (pRes)
			xrDX12::CDx12Backend::Instance().SetGsSRV(uiSlot, pRes->GetLiveSrvIndex(), pRes->ownerRT);
		else
			xrDX12::CDx12Backend::Instance().SetGsSRV(uiSlot, {}, nullptr);
	}
	void SetDSResource(u32 uiSlot, ID3DShaderResourceView* pRes)
	{
		if (pRes)
			xrDX12::CDx12Backend::Instance().SetDsSRV(uiSlot, pRes->GetLiveSrvIndex(), pRes->ownerRT);
		else
			xrDX12::CDx12Backend::Instance().SetDsSRV(uiSlot, {}, nullptr);
	}
	void SetHSResource(u32 /*uiSlot*/, ID3DShaderResourceView* /*pRes*/) {}
	void SetCSResource(u32 uiSlot, ID3DShaderResourceView* pRes)
	{
		if (pRes)
			xrDX12::CDx12Backend::Instance().SetCsSRV(uiSlot, pRes->GetLiveSrvIndex(), pRes->ownerRT);
		else
			xrDX12::CDx12Backend::Instance().SetCsSRV(uiSlot, {}, nullptr);
	}
};

extern dx12ShaderResourceStateCache SRVSManager;

ICF dx10ConstantBuffer& R_constants::GetCBuffer(R_constant* C, BufferType BType)
{
	switch (BType)
	{
	case BT_PixelBuffer:
	{
		const int iBufferIndex = (C->destination & RC_dest_pixel_cb_index_mask) >> RC_dest_pixel_cb_index_shift;
		VERIFY(iBufferIndex < CBackend::MaxCBuffers);
		VERIFY(RCache.m_aPixelConstants[iBufferIndex]);
		return *RCache.m_aPixelConstants[iBufferIndex];
	}
	case BT_VertexBuffer:
	{
		const int iBufferIndex = (C->destination & RC_dest_vertex_cb_index_mask) >> RC_dest_vertex_cb_index_shift;
		VERIFY(iBufferIndex < CBackend::MaxCBuffers);
		VERIFY(RCache.m_aVertexConstants[iBufferIndex]);
		return *RCache.m_aVertexConstants[iBufferIndex];
	}
	case BT_GeometryBuffer:
	{
		const int iBufferIndex = (C->destination & RC_dest_geometry_cb_index_mask) >> RC_dest_geometry_cb_index_shift;
		VERIFY(iBufferIndex < CBackend::MaxCBuffers);
		VERIFY(RCache.m_aGeometryConstants[iBufferIndex]);
		return *RCache.m_aGeometryConstants[iBufferIndex];
	}
	case BT_HullBuffer:
	{
		const int iBufferIndex = (C->destination & RC_dest_hull_cb_index_mask) >> RC_dest_hull_cb_index_shift;
		VERIFY(iBufferIndex < CBackend::MaxCBuffers);
		VERIFY(RCache.m_aHullConstants[iBufferIndex]);
		return *RCache.m_aHullConstants[iBufferIndex];
	}
	case BT_DomainBuffer:
	{
		const int iBufferIndex = (C->destination & RC_dest_domain_cb_index_mask) >> RC_dest_domain_cb_index_shift;
		VERIFY(iBufferIndex < CBackend::MaxCBuffers);
		VERIFY(RCache.m_aDomainConstants[iBufferIndex]);
		return *RCache.m_aDomainConstants[iBufferIndex];
	}
	case BT_Compute:
	{
		const int iBufferIndex = (C->destination & RC_dest_compute_cb_index_mask) >> RC_dest_compute_cb_index_shift;
		VERIFY(iBufferIndex < CBackend::MaxCBuffers);
		VERIFY(RCache.m_aComputeConstants[iBufferIndex]);
		return *RCache.m_aComputeConstants[iBufferIndex];
	}
	default:
		FATAL("Unreachable code");
		return *RCache.m_aPixelConstants[0];
	}
}

IC void CBackend::set_xform(u32 /*ID*/, const Fmatrix& /*M*/)
{
	stat.xforms++;
}

IC void CBackend::set_RT(ID3DRenderTargetView* RT, u32 ID)
{
	if (ID < 4 && RT != pRT[ID])
	{
		stat.target_rt++;
		pRT[ID] = RT;
		m_bChangedRTorZB = true;
	}
}

IC void CBackend::set_ZB(ID3DDepthStencilView* ZB)
{
	if (ZB != pZB)
	{
		stat.target_zb++;
		pZB = ZB;
		m_bChangedRTorZB = true;
	}
}

ICF void CBackend::set_Format(SDeclaration* _decl)
{
	if (decl != _decl)
		decl = _decl;
	if (!_decl)
	{
		m_layout_decl = nullptr;
		m_layout_cached = false;
	}
}

ICF void CBackend::set_PS(ID3DPixelShader* _ps, LPCSTR _n)
{
	if (ps != _ps)
	{
		stat.ps++;
		ps = _ps;
		xrDX12::CDx12Backend::Instance().SetPS(ps);
#ifdef DEBUG
		ps_name = _n;
#endif
	}
}

ICF void CBackend::set_GS(ID3DGeometryShader* _gs, LPCSTR _n)
{
	if (gs != _gs)
	{
		gs = _gs;
		xrDX12::CDx12Backend::Instance().SetGS(gs);
#ifdef DEBUG
		gs_name = _n;
#endif
	}
}

ICF void CBackend::set_HS(ID3D11HullShader* _hs, LPCSTR _n)
{
	if (hs != _hs)
	{
		hs = _hs;
		xrDX12::CDx12Backend::Instance().SetHS(hs);
#ifdef DEBUG
		hs_name = _n;
#endif
	}
}

ICF void CBackend::set_DS(ID3D11DomainShader* _ds, LPCSTR _n)
{
	if (ds != _ds)
	{
		ds = _ds;
		xrDX12::CDx12Backend::Instance().SetDS(ds);
#ifdef DEBUG
		ds_name = _n;
#endif
	}
}

ICF void CBackend::set_CS(ID3D11ComputeShader* _cs, LPCSTR _n)
{
	if (cs != _cs)
	{
		cs = _cs;
		xrDX12::CDx12Backend::Instance().SetCS(cs);
#ifdef DEBUG
		cs_name = _n;
#endif
	}
}

ICF bool CBackend::is_TessEnabled()
{
	return (ds != nullptr || hs != nullptr);
}

ICF void CBackend::set_VS(ID3DVertexShader* _vs, LPCSTR _n)
{
	if (vs != _vs)
	{
		stat.vs++;
		vs = _vs;
		xrDX12::CDx12Backend::Instance().SetVS(vs);
#ifdef DEBUG
		vs_name = _n;
#endif
	}
}

ICF void CBackend::set_Vertices(ID3DVertexBuffer* _vb, u32 _vb_stride)
{
	if ((vb != _vb) || (vb_stride != _vb_stride))
	{
		vb = _vb;
		vb_stride = _vb_stride;
		if (vb)
			xrDX12::CDx12Backend::Instance().SetVertexBuffer(0, vb, vb_stride, 0);
	}
}

ICF void CBackend::set_Indices(ID3DIndexBuffer* _ib)
{
	if (ib != _ib)
	{
		ib = _ib;
		if (ib)
			xrDX12::CDx12Backend::Instance().SetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
	}
}

ICF void CBackend::InvalidateDynamicVB(ID3DVertexBuffer* _vb, u32 _fallbackStride)
{
	if (vb == _vb && _vb)
	{
		const u32 stride = vb_stride ? vb_stride : _fallbackStride;
		vb = nullptr;
		set_Vertices(_vb, stride);
	}
}

ICF void CBackend::InvalidateDynamicIB(ID3DIndexBuffer* _ib)
{
	if (ib == _ib && _ib)
	{
		ib = nullptr;
		set_Indices(_ib);
	}
}

IC D3D_PRIMITIVE_TOPOLOGY TranslateTopology(D3DPRIMITIVETYPE T)
{
	static const D3D_PRIMITIVE_TOPOLOGY translateTable[] =
	{
		D3D_PRIMITIVE_TOPOLOGY_UNDEFINED,
		D3D_PRIMITIVE_TOPOLOGY_POINTLIST,
		D3D_PRIMITIVE_TOPOLOGY_LINELIST,
		D3D_PRIMITIVE_TOPOLOGY_LINESTRIP,
		D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
		D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
		D3D_PRIMITIVE_TOPOLOGY_UNDEFINED,
	};
	if (T >= sizeof(translateTable) / sizeof(translateTable[0]))
		return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	return translateTable[T];
}

IC u32 GetIndexCount(D3DPRIMITIVETYPE T, u32 iPrimitiveCount)
{
	switch (T)
	{
	case D3DPT_POINTLIST:     return iPrimitiveCount;
	case D3DPT_LINELIST:      return iPrimitiveCount * 2;
	case D3DPT_LINESTRIP:     return iPrimitiveCount + 1;
	case D3DPT_TRIANGLELIST:  return iPrimitiveCount * 3;
	case D3DPT_TRIANGLESTRIP: return iPrimitiveCount + 2;
	default:                  return iPrimitiveCount * 3;
	}
}

IC void CBackend::ApplyPrimitieTopology(D3D_PRIMITIVE_TOPOLOGY Topology)
{
	m_PrimitiveTopology = Topology;
}

IC void CBackend::Compute(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ)
{
	stat.calls++;
	SRVSManager.Apply();
	StateManager.Apply();
	constants.flush();
	xrDX12::CDx12Backend::Instance().DispatchModCompat(cs, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
}

IC void CBackend::ComputeIndirect(ID3DBuffer* args, u32 offset)
{
	if (!args || !args->GetResource())
		return;
	stat.calls++;
	SRVSManager.Apply();
	StateManager.Apply();
	constants.flush();
	xrDX12::CDx12Backend::Instance().DispatchModCompatIndirect(cs, args->GetResource(), offset);
}

IC void CBackend::Render(D3DPRIMITIVETYPE T, u32 baseV, u32 startV, u32 countV, u32 startI, u32 PC)
{
	if (PC == 0) return;
	D3D_PRIMITIVE_TOPOLOGY Topology = TranslateTopology(T);
	u32 iIndexCount = GetIndexCount(T, PC);
	if (hs != nullptr || ds != nullptr)
		Topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;

	stat.calls++;
	stat.verts += countV;
	stat.polys += PC;

	ApplyPrimitieTopology(Topology);
	SRVSManager.Apply();
	ApplyRTandZB();
	ApplyVertexLayout();
	StateManager.Apply();
	constants.flush();

	xrDX12::CDx12Backend::Instance().DrawIndexed(Topology, iIndexCount, startI, static_cast<int32_t>(baseV), 1, 0);
}

IC void CBackend::RenderInstanced(D3DPRIMITIVETYPE T, u32 instanceCount, u32 baseV, u32 startV, u32 countV, u32 startI,
                                  u32 PC, u32 startInstance)
{
	if (PC == 0 || instanceCount == 0) return;
	D3D_PRIMITIVE_TOPOLOGY Topology = TranslateTopology(T);
	u32 iIndexCount = GetIndexCount(T, PC);
	if (hs != nullptr || ds != nullptr)
		Topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;

	stat.calls++;
	stat.verts += countV * instanceCount;
	stat.polys += PC * instanceCount;

	ApplyPrimitieTopology(Topology);
	SRVSManager.Apply();
	ApplyRTandZB();
	ApplyVertexLayout();
	StateManager.Apply();
	constants.flush();

	xrDX12::CDx12Backend::Instance().DrawIndexed(Topology, iIndexCount, startI, static_cast<int32_t>(baseV), instanceCount, startInstance);
}

IC void CBackend::RenderInstancedIndirect(D3DPRIMITIVETYPE T, ID3D12Resource* argsBuf, u32 argsByteOffset)
{
	if (!argsBuf) return;
	D3D_PRIMITIVE_TOPOLOGY Topology = TranslateTopology(T);
	if (hs != nullptr || ds != nullptr)
		Topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;

	stat.calls++;

	ApplyPrimitieTopology(Topology);
	SRVSManager.Apply();
	ApplyRTandZB();
	ApplyVertexLayout();
	StateManager.Apply();
	constants.flush();

	xrDX12::CDx12Backend::Instance().DrawIndexedIndirect(Topology, argsBuf, argsByteOffset);
}

IC void CBackend::RenderIndexedIndirectWithIB32(D3DPRIMITIVETYPE T, ID3D12Resource* ib32, u32 ib32ByteSize, ID3D12Resource* argsBuf, u32 argsByteOffset)
{
	if (!ib32 || !argsBuf || ib32ByteSize == 0) return;
	D3D_PRIMITIVE_TOPOLOGY Topology = TranslateTopology(T);
	if (hs != nullptr || ds != nullptr)
		Topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;

	stat.calls++;

	ApplyPrimitieTopology(Topology);
	SRVSManager.Apply();
	ApplyRTandZB();
	ApplyVertexLayout();
	StateManager.Apply();
	constants.flush();

	auto& be = xrDX12::CDx12Backend::Instance();
	be.SetIndexBuffer(ib32->GetGPUVirtualAddress(), ib32ByteSize, DXGI_FORMAT_R32_UINT);
	be.DrawIndexedIndirect(Topology, argsBuf, argsByteOffset);
	// Force next set_IB() to rebind the regular 16-bit geometry IB
	ib = nullptr;
}

IC void CBackend::RenderIndexedIndirectMultiWithIB32(D3DPRIMITIVETYPE T, ID3D12Resource* ib32, u32 ib32ByteSize, ID3D12Resource* argsBuf, u32 argsByteOffset, u32 commandCount)
{
	if (!ib32 || !argsBuf || ib32ByteSize == 0 || commandCount == 0) return;
	D3D_PRIMITIVE_TOPOLOGY Topology = TranslateTopology(T);
	if (hs != nullptr || ds != nullptr)
		Topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;

	stat.calls++;

	ApplyPrimitieTopology(Topology);
	SRVSManager.Apply();
	ApplyRTandZB();
	ApplyVertexLayout();
	StateManager.Apply();
	constants.flush();

	auto& be = xrDX12::CDx12Backend::Instance();
	be.SetIndexBuffer(ib32->GetGPUVirtualAddress(), ib32ByteSize, DXGI_FORMAT_R32_UINT);
	be.DrawIndexedIndirectMulti(Topology, argsBuf, argsByteOffset, commandCount);
	ib = nullptr;
}

IC void CBackend::Render(D3DPRIMITIVETYPE T, u32 startV, u32 PC)
{
	if (T == D3DPT_TRIANGLEFAN || PC == 0)
		return;
	D3D_PRIMITIVE_TOPOLOGY Topology = TranslateTopology(T);
	u32 iVertexCount = GetIndexCount(T, PC);

	stat.calls++;
	stat.verts += 3 * PC;
	stat.polys += PC;

	ApplyPrimitieTopology(Topology);
	SRVSManager.Apply();
	ApplyRTandZB();
	ApplyVertexLayout();
	StateManager.Apply();
	constants.flush();

	xrDX12::CDx12Backend::Instance().Draw(Topology, iVertexCount, startV, 1, 0);
}

IC void CBackend::set_Geometry(SGeometry* _geom)
{
	set_Format(&*_geom->dcl);
	set_Vertices(_geom->vb, _geom->vb_stride);
	set_Indices(_geom->ib);
}

IC void CBackend::set_Scissor(Irect* R)
{
	if (R)
	{
		StateManager.EnableScissoring(TRUE);
		xrDX12::CDx12Backend::Instance().SetScissor(R->lt.x, R->lt.y, R->rb.x, R->rb.y);
	}
	else
	{
		StateManager.EnableScissoring(FALSE);
		xrDX12::CDx12Backend::Instance().ResetScissor();
	}
}

IC void CBackend::set_Stencil(u32 _enable, u32 _func, u32 _ref, u32 _mask, u32 _writemask, u32 _fail, u32 _pass, u32 _zfail)
{
	StateManager.SetStencil(_enable, _func, _ref, _mask, _writemask, _fail, _pass, _zfail);
}

IC void CBackend::set_Z(u32 _enable)
{
	StateManager.SetDepthEnable(_enable);
}

IC void CBackend::set_ZFunc(u32 _func)
{
	StateManager.SetDepthFunc(_func);
}

IC void CBackend::set_AlphaRef(u32 _value)
{
	StateManager.SetAlphaRef(_value);
}

IC void CBackend::set_ColorWriteEnable(u32 _mask)
{
	StateManager.SetColorWriteEnable(_mask);
}

ICF void CBackend::set_FillMode(u32 _mode)
{
	StateManager.SetFillMode(_mode);
}

ICF void CBackend::set_CullMode(u32 _mode)
{
	StateManager.SetCullMode(_mode);
}

IC void CBackend::ApplyVertexLayout()
{
	if (!decl)
	{
		xrDX12::CDx12Backend::Instance().SetInputLayout(nullptr, 0, 0);
		m_layout_decl = nullptr;
		m_layout_cached = false;
		return;
	}

	if (m_layout_cached && m_layout_decl == decl)
		return;

	const u32 count = decl->dx10_dcl_code.empty() ? 0u : static_cast<u32>(decl->dx10_dcl_code.size());
	// Note: dx10_dcl_code in DX12 ConvertVertexDeclaration has NO sentinel element at the end
	const uint64_t h = count > 0
		? xrDX12::CDx12PsoCache::HashBytes(decl->dx10_dcl_code.data(), count * sizeof(D3D12_INPUT_ELEMENT_DESC))
		: 0ull;
	xrDX12::CDx12Backend::Instance().SetInputLayout(
		count > 0 ? decl->dx10_dcl_code.data() : nullptr, count, h);

	m_layout_decl = decl;
	m_layout_sig = m_pInputSignature;
	m_layout_cached = true;
}

ICF void CBackend::set_VS(ref_vs& _vs)
{
	m_pInputSignature = (_vs && _vs->signature) ? _vs->signature->signature : nullptr;
	set_VS(_vs ? _vs->vs : nullptr, _vs ? _vs->cName.c_str() : nullptr);
}

ICF void CBackend::set_VS(SVS* _vs)
{
	m_pInputSignature = (_vs && _vs->signature) ? _vs->signature->signature : nullptr;
	set_VS(_vs ? _vs->vs : nullptr, _vs ? _vs->cName.c_str() : nullptr);
}

IC bool CBackend::CBuffersNeedUpdate(ref_cbuffer buf1[MaxCBuffers], ref_cbuffer buf2[MaxCBuffers], u32& uiMin, u32& uiMax)
{
	bool bRes = false;
	int i = 0;
	while ((i < MaxCBuffers) && (buf1[i] == buf2[i]))
		++i;
	uiMin = i;
	for (; i < MaxCBuffers; ++i)
	{
		if (buf1[i] != buf2[i])
		{
			bRes = true;
			uiMax = i;
		}
	}
	return bRes;
}

IC void CBackend::set_Constants(R_constant_table* C)
{
	if (ctable == C) return;
	ctable = C;
	m_sbase_known = false;
	xforms.unmap();
	hemi.unmap();
	bus_object.unmap();
	tree.unmap();
	LOD.unmap();
	StateManager.UnmapConstants();
	if (nullptr == C) return;

	for (int i = 0; i < MaxCBuffers; ++i)
	{
		m_aPixelConstants[i] = nullptr;
		m_aVertexConstants[i] = nullptr;
		m_aGeometryConstants[i] = nullptr;
		m_aHullConstants[i] = nullptr;
		m_aDomainConstants[i] = nullptr;
		m_aComputeConstants[i] = nullptr;
	}
	for (int s = 0; s < MaxCBStages; ++s)
		m_cb_slot_count[s] = 0;

	for (auto& kv : C->m_CBTable)
	{
		const u32 uiBufferIndex = kv.first;
		const u32 slot = uiBufferIndex & CB_BufferIndexMask;
		if (slot >= MaxCBuffers)
			continue;
		switch (uiBufferIndex & CB_BufferTypeMask)
		{
		case CB_BufferPixelShader:
			m_aPixelConstants[slot] = kv.second;
			cb_slot_push(CBStage_Pixel, slot);
			break;
		case CB_BufferVertexShader:
			m_aVertexConstants[slot] = kv.second;
			cb_slot_push(CBStage_Vertex, slot);
			break;
		case CB_BufferGeometryShader:
			m_aGeometryConstants[slot] = kv.second;
			cb_slot_push(CBStage_Geometry, slot);
			break;
		case CB_BufferHullShader:
			m_aHullConstants[slot] = kv.second;
			cb_slot_push(CBStage_Hull, slot);
			break;
		case CB_BufferDomainShader:
			m_aDomainConstants[slot] = kv.second;
			cb_slot_push(CBStage_Domain, slot);
			break;
		case CB_BufferComputeShader:
			m_aComputeConstants[slot] = kv.second;
			cb_slot_push(CBStage_Compute, slot);
			break;
		default:
			break;
		}
	}

	// Process constant-loaders (including Blender_Recorder_StandartBinding & bus_*)
	for (auto& rc : C->table)
	{
		R_constant* Cs = &*rc;
		if (Cs && Cs->handler)
			Cs->handler->setup(Cs);
	}
}

ICF void CBackend::ApplyRTandZB()
{
	if (!m_bChangedRTorZB)
		return;
	m_bChangedRTorZB = false;

	xrDX12::CDx12RenderTarget* colorRts[4]{};
	bool swapchainAt0 = false;
	u32 count = 0;
	for (u32 i = 0; i < 4; ++i)
	{
		if (pRT[i])
		{
			if (i == 0 && pRT[i]->isSwapchainBackbuffer)
				swapchainAt0 = true;
			else
				colorRts[i] = pRT[i]->ownerRT;
			count = i + 1;
		}
	}

	const bool useSwapchainDepth = (pZB && pZB->isSwapchainDepth);
	xrDX12::CDx12RenderTarget* depthRt = (pZB && !useSwapchainDepth) ? pZB->ownerRT : nullptr;

	// Mirror CDx12Backend::SetRenderTargets's SRV conflict-unbinding in RCache's texture cache
	// so the next set_Textures() that samples any $user$ RT never skips re-binding a stale null SRV.
	bool invalidatedAny = false;
	for (u32 s = 0; s < mtMaxPixelShaderTextures; ++s)
		if (textures_ps[s] && textures_ps[s]->flags.bUser) { textures_ps[s] = nullptr; invalidatedAny = true; }
	for (u32 s = 0; s < mtMaxVertexShaderTextures; ++s)
		if (textures_vs[s] && textures_vs[s]->flags.bUser) { textures_vs[s] = nullptr; invalidatedAny = true; }
	for (u32 s = 0; s < mtMaxGeometryShaderTextures; ++s)
		if (textures_gs[s] && textures_gs[s]->flags.bUser) { textures_gs[s] = nullptr; invalidatedAny = true; }
	for (u32 s = 0; s < mtMaxDomainShaderTextures; ++s)
		if (textures_ds[s] && textures_ds[s]->flags.bUser) { textures_ds[s] = nullptr; invalidatedAny = true; }
	if (invalidatedAny)
		T = nullptr;

	xrDX12::CDx12Backend::Instance().SetRenderTargets(count, colorRts, depthRt, swapchainAt0, useSwapchainDepth);
}

IC void CBackend::InvalidateTextureSlot(const CTexture* tex)
{
	if (!tex)
		return;
	bool invalidated = false;
	for (u32 s = 0; s < mtMaxPixelShaderTextures; ++s)
		if (textures_ps[s] == tex) { textures_ps[s] = nullptr; invalidated = true; }
	for (u32 s = 0; s < mtMaxVertexShaderTextures; ++s)
		if (textures_vs[s] == tex) { textures_vs[s] = nullptr; invalidated = true; }
	for (u32 s = 0; s < mtMaxGeometryShaderTextures; ++s)
		if (textures_gs[s] == tex) { textures_gs[s] = nullptr; invalidated = true; }
	for (u32 s = 0; s < mtMaxDomainShaderTextures; ++s)
		if (textures_ds[s] == tex) { textures_ds[s] = nullptr; invalidated = true; }
	if (invalidated)
		T = nullptr;
}

IC void CBackend::get_ConstantDirect(shared_str& n, u32 DataSize, void** pVData, void** pGData, void** pPData)
{
	R_constant* C = get_c(n);
	if (C)
		constants.access_direct(C, DataSize, pVData, pGData, pPData);
	else
	{
		if (pVData) *pVData = nullptr;
		if (pGData) *pGData = nullptr;
		if (pPData) *pPData = nullptr;
	}
}

IC bool CBackend::set_ConstantData(R_constant* C, const void* src, u32 DataSize)
{
	if (!C || !src || DataSize == 0)
		return false;
	void* vData = nullptr;
	void* gData = nullptr;
	void* pData = nullptr;
	constants.access_direct(C, DataSize, &vData, &gData, &pData);
	if (!vData && !gData && !pData)
		return false;
	if (vData) CopyMemory(vData, src, DataSize);
	if (gData) CopyMemory(gData, src, DataSize);
	if (pData) CopyMemory(pData, src, DataSize);
	return true;
}
