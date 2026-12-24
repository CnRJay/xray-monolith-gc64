#include "stdafx.h"
#include "dx12_state_compat.h"
#include "dx12_backend.h"
#include "../xrRender/tss_def.h"
#include "../xrRender/SH_Texture.h"
#include "../xrRender/xrRender_console.h"

dx10StateManager StateManager;

namespace dx10StateUtils
{
	D3D_CULL_MODE ConvertCullMode(D3DCULL Mode)
	{
		switch (Mode)
		{
		case D3DCULL_NONE: return D3D12_CULL_MODE_NONE;
		case D3DCULL_CW:   return D3D12_CULL_MODE_FRONT;
		case D3DCULL_CCW:  return D3D12_CULL_MODE_BACK;
		default:           return D3D12_CULL_MODE_BACK;
		}
	}

	D3D_COMPARISON_FUNC ConvertCmpFunction(D3DCMPFUNC Func)
	{
		switch (Func)
		{
		case D3DCMP_NEVER:        return D3D12_COMPARISON_FUNC_NEVER;
		case D3DCMP_LESS:         return D3D12_COMPARISON_FUNC_LESS;
		case D3DCMP_EQUAL:        return D3D12_COMPARISON_FUNC_EQUAL;
		case D3DCMP_LESSEQUAL:    return D3D12_COMPARISON_FUNC_LESS_EQUAL;
		case D3DCMP_GREATER:      return D3D12_COMPARISON_FUNC_GREATER;
		case D3DCMP_NOTEQUAL:     return D3D12_COMPARISON_FUNC_NOT_EQUAL;
		case D3DCMP_GREATEREQUAL: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
		case D3DCMP_ALWAYS:       return D3D12_COMPARISON_FUNC_ALWAYS;
		default:                  return D3D12_COMPARISON_FUNC_LESS_EQUAL;
		}
	}

	D3D_STENCIL_OP ConvertStencilOp(D3DSTENCILOP Op)
	{
		switch (Op)
		{
		case D3DSTENCILOP_KEEP:    return D3D12_STENCIL_OP_KEEP;
		case D3DSTENCILOP_ZERO:    return D3D12_STENCIL_OP_ZERO;
		case D3DSTENCILOP_REPLACE: return D3D12_STENCIL_OP_REPLACE;
		case D3DSTENCILOP_INCRSAT: return D3D12_STENCIL_OP_INCR_SAT;
		case D3DSTENCILOP_DECRSAT: return D3D12_STENCIL_OP_DECR_SAT;
		case D3DSTENCILOP_INVERT:  return D3D12_STENCIL_OP_INVERT;
		case D3DSTENCILOP_INCR:    return D3D12_STENCIL_OP_INCR;
		case D3DSTENCILOP_DECR:    return D3D12_STENCIL_OP_DECR;
		default:                   return D3D12_STENCIL_OP_KEEP;
		}
	}

	D3D_BLEND ConvertBlendArg(D3DBLEND Arg)
	{
		switch (Arg)
		{
		case D3DBLEND_ZERO:            return D3D12_BLEND_ZERO;
		case D3DBLEND_ONE:             return D3D12_BLEND_ONE;
		case D3DBLEND_SRCCOLOR:        return D3D12_BLEND_SRC_COLOR;
		case D3DBLEND_INVSRCCOLOR:     return D3D12_BLEND_INV_SRC_COLOR;
		case D3DBLEND_SRCALPHA:        return D3D12_BLEND_SRC_ALPHA;
		case D3DBLEND_INVSRCALPHA:     return D3D12_BLEND_INV_SRC_ALPHA;
		case D3DBLEND_DESTALPHA:       return D3D12_BLEND_DEST_ALPHA;
		case D3DBLEND_INVDESTALPHA:    return D3D12_BLEND_INV_DEST_ALPHA;
		case D3DBLEND_DESTCOLOR:       return D3D12_BLEND_DEST_COLOR;
		case D3DBLEND_INVDESTCOLOR:    return D3D12_BLEND_INV_DEST_COLOR;
		case D3DBLEND_SRCALPHASAT:     return D3D12_BLEND_SRC_ALPHA_SAT;
		case D3DBLEND_BOTHSRCALPHA:    return D3D12_BLEND_SRC_ALPHA;
		case D3DBLEND_BOTHINVSRCALPHA: return D3D12_BLEND_INV_SRC_ALPHA;
		case D3DBLEND_BLENDFACTOR:     return D3D12_BLEND_BLEND_FACTOR;
		case D3DBLEND_INVBLENDFACTOR:  return D3D12_BLEND_INV_BLEND_FACTOR;
		default:                       return D3D12_BLEND_ONE;
		}
	}

	D3D_BLEND_OP ConvertBlendOp(D3DBLENDOP Op)
	{
		switch (Op)
		{
		case D3DBLENDOP_ADD:         return D3D12_BLEND_OP_ADD;
		case D3DBLENDOP_SUBTRACT:    return D3D12_BLEND_OP_SUBTRACT;
		case D3DBLENDOP_REVSUBTRACT: return D3D12_BLEND_OP_REV_SUBTRACT;
		case D3DBLENDOP_MIN:         return D3D12_BLEND_OP_MIN;
		case D3DBLENDOP_MAX:         return D3D12_BLEND_OP_MAX;
		default:                     return D3D12_BLEND_OP_ADD;
		}
	}

	D3D_TEXTURE_ADDRESS_MODE ConvertTextureAddressMode(D3DTEXTUREADDRESS Mode)
	{
		switch (Mode)
		{
		case D3DTADDRESS_WRAP:       return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		case D3DTADDRESS_MIRROR:     return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
		case D3DTADDRESS_CLAMP:      return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		case D3DTADDRESS_BORDER:     return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
		case D3DTADDRESS_MIRRORONCE: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
		default:                     return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		}
	}

	void ResetDescription(D3D_RASTERIZER_DESC& desc)
	{
		ZeroMemory(&desc, sizeof(desc));
		desc.FillMode = D3D12_FILL_MODE_SOLID;
		desc.CullMode = D3D12_CULL_MODE_BACK;
		desc.FrontCounterClockwise = FALSE;
		desc.DepthBias = 0;
		desc.DepthBiasClamp = 0.0f;
		desc.SlopeScaledDepthBias = 0.0f;
		desc.DepthClipEnable = TRUE;
		desc.MultisampleEnable = FALSE;
		desc.AntialiasedLineEnable = FALSE;
		desc.ForcedSampleCount = 0;
		desc.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
	}

	void ResetDescription(D3D_DEPTH_STENCIL_DESC& desc)
	{
		ZeroMemory(&desc, sizeof(desc));
		desc.DepthEnable = TRUE;
		desc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
		desc.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
		desc.StencilEnable = FALSE;
		desc.StencilReadMask = 0xFF;
		desc.StencilWriteMask = 0xFF;
		desc.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
		desc.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
		desc.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
		desc.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		desc.BackFace = desc.FrontFace;
	}

	void ResetDescription(D3D_BLEND_DESC& desc)
	{
		ZeroMemory(&desc, sizeof(desc));
		desc.AlphaToCoverageEnable = FALSE;
		desc.IndependentBlendEnable = FALSE;
		for (int i = 0; i < 8; ++i)
		{
			desc.RenderTarget[i].BlendEnable = FALSE;
			desc.RenderTarget[i].LogicOpEnable = FALSE;
			desc.RenderTarget[i].SrcBlend = D3D12_BLEND_ONE;
			desc.RenderTarget[i].DestBlend = D3D12_BLEND_ZERO;
			desc.RenderTarget[i].BlendOp = D3D12_BLEND_OP_ADD;
			desc.RenderTarget[i].SrcBlendAlpha = D3D12_BLEND_ONE;
			desc.RenderTarget[i].DestBlendAlpha = D3D12_BLEND_ZERO;
			desc.RenderTarget[i].BlendOpAlpha = D3D12_BLEND_OP_ADD;
			desc.RenderTarget[i].LogicOp = D3D12_LOGIC_OP_NOOP;
			desc.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		}
	}

	void ResetDescription(D3D_SAMPLER_DESC& desc)
	{
		ZeroMemory(&desc, sizeof(desc));
		desc.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		desc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		desc.MipLODBias = 0.0f;
		desc.MaxAnisotropy = 1;
		desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		desc.MinLOD = 0.0f;
		desc.MaxLOD = D3D12_FLOAT32_MAX;
	}
}

dx10State::dx10State()
	: m_desc(xrDX12::SPipelineStateDesc::Default())
	, m_uiStencilRef(UINT(-1))
	, m_uiAlphaRef(0)
{
}

dx10State::~dx10State() = default;

dx10State* dx10State::Create(SimulatorStates& state_code)
{
	dx10State* pState = xr_new<dx10State>();
	state_code.UpdateState(*pState);

	dx10StateUtils::ResetDescription(pState->m_desc.rasterizer);
	dx10StateUtils::ResetDescription(pState->m_desc.depthStencil);
	dx10StateUtils::ResetDescription(pState->m_desc.blend);

	state_code.UpdateDesc(pState->m_desc.rasterizer);
	state_code.UpdateDesc(pState->m_desc.depthStencil);
	state_code.UpdateDesc(pState->m_desc.blend);

	// Sanitize DX9-style blend factors for DX12 legality (color factors are illegal in alpha blend slots)
	auto sanitizeAlphaBlend = [](D3D12_BLEND b) -> D3D12_BLEND
	{
		switch (b)
		{
		case D3D12_BLEND_SRC_COLOR:      return D3D12_BLEND_SRC_ALPHA;
		case D3D12_BLEND_INV_SRC_COLOR:  return D3D12_BLEND_INV_SRC_ALPHA;
		case D3D12_BLEND_DEST_COLOR:     return D3D12_BLEND_DEST_ALPHA;
		case D3D12_BLEND_INV_DEST_COLOR: return D3D12_BLEND_INV_DEST_ALPHA;
		case D3D12_BLEND_SRC1_COLOR:     return D3D12_BLEND_SRC1_ALPHA;
		case D3D12_BLEND_INV_SRC1_COLOR: return D3D12_BLEND_INV_SRC1_ALPHA;
		default:                         return b;
		}
	};
	bool anyDiff = false;
	for (int i = 0; i < 8; ++i)
	{
		auto& rt = pState->m_desc.blend.RenderTarget[i];
		if (!rt.BlendEnable)
		{
			rt.SrcBlend = D3D12_BLEND_ONE;
			rt.DestBlend = D3D12_BLEND_ZERO;
			rt.BlendOp = D3D12_BLEND_OP_ADD;
			rt.SrcBlendAlpha = D3D12_BLEND_ONE;
			rt.DestBlendAlpha = D3D12_BLEND_ZERO;
			rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		}
		else
		{
			rt.SrcBlendAlpha = sanitizeAlphaBlend(rt.SrcBlendAlpha);
			rt.DestBlendAlpha = sanitizeAlphaBlend(rt.DestBlendAlpha);
		}
		if (i > 0 && memcmp(&rt, &pState->m_desc.blend.RenderTarget[0], sizeof(rt)) != 0)
			anyDiff = true;
	}
	pState->m_desc.blend.IndependentBlendEnable = anyDiff ? TRUE : FALSE;

	pState->m_desc.stencilRef = (pState->m_uiStencilRef != UINT(-1)) ? pState->m_uiStencilRef : 0u;

	InitSamplers(pState->m_VSSamplers, state_code, CTexture::rstVertex);
	InitSamplers(pState->m_PSSamplers, state_code, CTexture::rstPixel);
	InitSamplers(pState->m_GSSamplers, state_code, CTexture::rstGeometry);
	InitSamplers(pState->m_HSSamplers, state_code, CTexture::rstHull);
	InitSamplers(pState->m_DSSamplers, state_code, CTexture::rstDomain);
	InitSamplers(pState->m_CSSamplers, state_code, CTexture::rstCompute);

	return pState;
}

void dx10State::InitSamplers(xr_vector<xrDX12::SDescriptorIndex>& outSamplers,
                             SimulatorStates& state_code, int iBaseSamplerIndex)
{
	D3D_SAMPLER_DESC descArray[D3D_COMMONSHADER_SAMPLER_SLOT_COUNT];
	bool SamplerUsed[D3D_COMMONSHADER_SAMPLER_SLOT_COUNT];

	for (int i = 0; i < D3D_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i)
	{
		SamplerUsed[i] = false;
		dx10StateUtils::ResetDescription(descArray[i]);
	}

	state_code.UpdateDesc(descArray, SamplerUsed, iBaseSamplerIndex);

	int iMaxSampler = D3D_COMMONSHADER_SAMPLER_SLOT_COUNT - 1;
	for (; iMaxSampler > -1; --iMaxSampler)
	{
		if (SamplerUsed[iMaxSampler])
			break;
	}

	if (iMaxSampler > -1)
	{
		auto& smpCache = xrDX12::CDx12SamplerCache::Instance();
		outSamplers.reserve(iMaxSampler + 1);
		for (int i = 0; i <= iMaxSampler; ++i)
		{
			if (SamplerUsed[i])
			{
				D3D_SAMPLER_DESC& sd = descArray[i];
				if (sd.Filter == D3D12_FILTER_ANISOTROPIC || sd.Filter == D3D12_FILTER_COMPARISON_ANISOTROPIC)
					sd.MaxAnisotropy = 16u; // Canonical key; CDx12SamplerCache applies runtime ps_r__tf_Anisotropic
				else
					sd.MaxAnisotropy = 1u;
				if (sd.AddressU != D3D12_TEXTURE_ADDRESS_MODE_BORDER &&
					sd.AddressV != D3D12_TEXTURE_ADDRESS_MODE_BORDER &&
					sd.AddressW != D3D12_TEXTURE_ADDRESS_MODE_BORDER)
				{
					sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 0.0f;
				}
				if ((sd.Filter & 0x80) == 0)
					sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
				outSamplers.push_back(smpCache.GetOrCreate(sd));
			}
			else
				outSamplers.push_back({});
		}
	}
}

HRESULT dx10State::Apply()
{
	xrDX12::SPipelineStateDesc desc = m_desc;
	if (m_uiStencilRef != UINT(-1))
	{
		desc.stencilRef = m_uiStencilRef;
		StateManager.SetPipelineState(desc);
		StateManager.SetStencilRef(m_uiStencilRef);
	}
	else
	{
		desc.stencilRef = StateManager.GetStencilRef();
		StateManager.SetPipelineState(desc);
	}
	StateManager.SetAlphaRef(m_uiAlphaRef);

	auto& backend = xrDX12::CDx12Backend::Instance();
	auto applyStage = [&](const xr_vector<xrDX12::SDescriptorIndex>& arr, xrDX12::EShaderStage stage)
	{
		// Canonicalize all 16 slots so sampler table hashes depend ONLY on this dx10State,
		// never on stale slots inherited from earlier draws. Unconfigured slots remain invalid
		// so CDx12Backend resolves them by shader reflection name (e.g. smp_nofilter -> PointClamp).
		for (u32 i = 0; i < xrDX12::CDx12Backend::kMaxSamplers; ++i)
		{
			const xrDX12::SDescriptorIndex idx = (i < arr.size() && arr[i].IsValid())
				? arr[i]
				: xrDX12::SDescriptorIndex{};
			backend.SetStageSampler(stage, i, idx);
		}
	};

	applyStage(m_PSSamplers, xrDX12::EShaderStage::Pixel);
	applyStage(m_VSSamplers, xrDX12::EShaderStage::Vertex);
	applyStage(m_GSSamplers, xrDX12::EShaderStage::Geometry);
	applyStage(m_DSSamplers, xrDX12::EShaderStage::Domain);
	applyStage(m_CSSamplers, xrDX12::EShaderStage::Compute);
	return S_OK;
}

void dx10State::Release()
{
	dx10State* p = this;
	xr_delete(p);
}

// ============================================================================
// dx10StateManager -> CDx12Backend
// ============================================================================

dx10StateManager::dx10StateManager()
{
	Reset();
}

void dx10StateManager::Reset()
{
	m_uiStencilRef = 0;
	m_uiAlphaRef = 0;
	m_cAlphaRef = nullptr;
	m_bOverrideScissoring = false;
	m_bOverrideScissoringValue = FALSE;
	m_uiSampleMask = 0xFFFFFFFFu;
	xrDX12::CDx12Backend::Instance().SetState(xrDX12::SPipelineStateDesc::Default());
}

void dx10StateManager::Apply()
{
	if (m_cAlphaRef)
		RCache.set_c(m_cAlphaRef, float(m_uiAlphaRef) / 255.0f);
}

void dx10StateManager::UnmapConstants()
{
	m_cAlphaRef = nullptr;
}

void dx10StateManager::SetPipelineState(const xrDX12::SPipelineStateDesc& desc)
{
	xrDX12::CDx12Backend::Instance().SetState(desc);
}

void dx10StateManager::SetStencilRef(UINT uiStencilRef)
{
	m_uiStencilRef = uiStencilRef;
	xrDX12::CDx12Backend::Instance().SetStencilRef(uiStencilRef);
}

void dx10StateManager::SetAlphaRef(UINT uiAlphaRef)
{
	m_uiAlphaRef = uiAlphaRef;
	if (m_cAlphaRef)
		RCache.set_c(m_cAlphaRef, float(m_uiAlphaRef) / 255.0f);
}

void dx10StateManager::BindAlphaRef(R_constant* C)
{
	m_cAlphaRef = C;
	if (m_cAlphaRef)
		RCache.set_c(m_cAlphaRef, float(m_uiAlphaRef) / 255.0f);
}

void dx10StateManager::SetStencil(u32 Enable, u32 Func, u32 Ref, u32 Mask, u32 WriteMask, u32 Fail, u32 Pass, u32 ZFail)
{
	m_uiStencilRef = Ref;
	xrDX12::CDx12Backend::Instance().SetStencilState(
		Enable != 0,
		Ref,
		dx10StateUtils::ConvertCmpFunction(static_cast<D3DCMPFUNC>(Func)),
		static_cast<uint8_t>(Mask),
		static_cast<uint8_t>(WriteMask),
		dx10StateUtils::ConvertStencilOp(static_cast<D3DSTENCILOP>(Fail)),
		dx10StateUtils::ConvertStencilOp(static_cast<D3DSTENCILOP>(ZFail)),
		dx10StateUtils::ConvertStencilOp(static_cast<D3DSTENCILOP>(Pass)));
}

void dx10StateManager::SetDepthFunc(u32 Func)
{
	auto& st = xrDX12::CDx12Backend::Instance().MutableState();
	st.depthStencil.DepthFunc = dx10StateUtils::ConvertCmpFunction(static_cast<D3DCMPFUNC>(Func));
}

void dx10StateManager::SetDepthEnable(u32 Enable)
{
	auto& st = xrDX12::CDx12Backend::Instance().MutableState();
	st.depthStencil.DepthEnable = Enable ? TRUE : FALSE;
}

void dx10StateManager::SetDepthWriteEnable(u32 Enable)
{
	xrDX12::CDx12Backend::Instance().SetDepthWriteEnable(Enable != 0);
}

void dx10StateManager::SetBlendDesc(const D3D_BLEND_DESC& desc)
{
	xrDX12::CDx12Backend::Instance().SetBlendDesc(desc);
}

void dx10StateManager::SetBlendFactor(const float rgba[4])
{
	xrDX12::CDx12Backend::Instance().SetBlendFactor(rgba);
}

void dx10StateManager::SetColorWriteEnable(u32 WriteMask)
{
	auto& st = xrDX12::CDx12Backend::Instance().MutableState();
	for (int i = 0; i < 8; ++i)
		st.blend.RenderTarget[i].RenderTargetWriteMask = static_cast<UINT8>(WriteMask);
}

void dx10StateManager::SetFillMode(u32 Mode)
{
	xrDX12::CDx12Backend::Instance().SetFillMode(
		Mode == D3DFILL_WIREFRAME ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID);
}

void dx10StateManager::SetCullMode(u32 Mode)
{
	xrDX12::CDx12Backend::Instance().SetCullMode(
		dx10StateUtils::ConvertCullMode(static_cast<D3DCULL>(Mode)));
}

void dx10StateManager::SetMultisample(u32 Enable)
{
	auto& st = xrDX12::CDx12Backend::Instance().MutableState();
	st.rasterizer.MultisampleEnable = Enable ? TRUE : FALSE;
}

void dx10StateManager::SetSampleMask(u32 Mask)
{
	m_uiSampleMask = Mask;
}

void dx10StateManager::EnableScissoring(BOOL /*bEnable*/)
{
	// DX12 always enforces scissor rect; ResetScissor() resets to full RT bounds.
}

void dx10StateManager::OverrideScissoring(bool bOverride, BOOL bValue)
{
	m_bOverrideScissoring = bOverride;
	m_bOverrideScissoringValue = bValue;
	if (!bOverride || !bValue)
		xrDX12::CDx12Backend::Instance().ResetScissor();
}
