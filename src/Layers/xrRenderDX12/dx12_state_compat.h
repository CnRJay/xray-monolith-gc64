#pragma once

// ============================================================================
// xrRenderDX12 — X-Ray State / Sampler Compatibility Layer (Zero DX11)
// ============================================================================
// Translates X-Ray's SimulatorStates, dx10State, and dx10StateManager directly
// into xrDX12::SPipelineStateDesc + xrDX12::CDx12SamplerCache + CDx12Backend.

#include "dx12_common_types.h"
#include "dx12_state.h"

class SimulatorStates;
struct R_constant;

namespace dx10StateUtils
{
	D3D_CULL_MODE            ConvertCullMode(D3DCULL Mode);
	D3D_COMPARISON_FUNC      ConvertCmpFunction(D3DCMPFUNC Func);
	D3D_STENCIL_OP           ConvertStencilOp(D3DSTENCILOP Op);
	D3D_BLEND                ConvertBlendArg(D3DBLEND Arg);
	D3D_BLEND_OP             ConvertBlendOp(D3DBLENDOP Op);
	D3D_TEXTURE_ADDRESS_MODE ConvertTextureAddressMode(D3DTEXTUREADDRESS Mode);

	void ResetDescription(D3D_RASTERIZER_DESC& desc);
	void ResetDescription(D3D_DEPTH_STENCIL_DESC& desc);
	void ResetDescription(D3D_BLEND_DESC& desc);
	void ResetDescription(D3D_SAMPLER_DESC& desc);
}

class dx10State
{
public:
	dx10State();
	~dx10State();

	static dx10State* Create(SimulatorStates& state_code);

	HRESULT Apply();
	void Release();

	void UpdateStencilRef(UINT Ref) { m_uiStencilRef = Ref; }
	void UpdateAlphaRef(UINT Ref)   { m_uiAlphaRef = Ref; }

	const xrDX12::SPipelineStateDesc& GetDesc() const { return m_desc; }

private:
	static void InitSamplers(xr_vector<xrDX12::SDescriptorIndex>& outSamplers,
	                         SimulatorStates& state_code, int iBaseSamplerIndex);

	xrDX12::SPipelineStateDesc           m_desc;
	xr_vector<xrDX12::SDescriptorIndex>  m_VSSamplers;
	xr_vector<xrDX12::SDescriptorIndex>  m_PSSamplers;
	xr_vector<xrDX12::SDescriptorIndex>  m_GSSamplers;
	xr_vector<xrDX12::SDescriptorIndex>  m_HSSamplers;
	xr_vector<xrDX12::SDescriptorIndex>  m_DSSamplers;
	xr_vector<xrDX12::SDescriptorIndex>  m_CSSamplers;

	UINT m_uiStencilRef = UINT(-1);
	UINT m_uiAlphaRef   = 0;
};

class dx10StateManager
{
public:
	dx10StateManager();
	~dx10StateManager() = default;

	void Reset();
	void Apply();
	void UnmapConstants();

	void SetPipelineState(const xrDX12::SPipelineStateDesc& desc);
	void SetStencilRef(UINT uiStencilRef);
	UINT GetStencilRef() const { return m_uiStencilRef; }
	void SetAlphaRef(UINT uiAlphaRef);
	void BindAlphaRef(R_constant* C);

	void SetStencil(u32 Enable, u32 Func, u32 Ref, u32 Mask, u32 WriteMask, u32 Fail, u32 Pass, u32 ZFail);
	void SetDepthFunc(u32 Func);
	void SetDepthEnable(u32 Enable);
	void SetDepthWriteEnable(u32 Enable);
	void SetBlendDesc(const D3D_BLEND_DESC& desc);
	void SetBlendFactor(const float rgba[4]);
	void SetBlendFactor(float v) { const float f[4] = { v, v, v, v }; SetBlendFactor(f); }
	void SetColorWriteEnable(u32 WriteMask);
	void SetFillMode(u32 Mode);
	void SetCullMode(u32 Mode);
	void SetMultisample(u32 Enable);
	void SetSampleMask(u32 Mask);

	void EnableScissoring(BOOL bEnable = TRUE);
	void OverrideScissoring(bool bOverride = true, BOOL bValue = TRUE);

private:
	UINT        m_uiStencilRef = 0;
	UINT        m_uiAlphaRef = 0;
	R_constant* m_cAlphaRef = nullptr;
	bool        m_bOverrideScissoring = false;
	BOOL        m_bOverrideScissoringValue = FALSE;
	UINT        m_uiSampleMask = 0xFFFFFFFFu;
};

extern dx10StateManager StateManager;
