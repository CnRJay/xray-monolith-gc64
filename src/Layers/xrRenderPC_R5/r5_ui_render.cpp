#include "stdafx.h"
#include "r5_ui_render.h"
#include "r5.h"

#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/xrRender_console.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_backend.h"

#include "../../xrEngine/GameFont.h"
#include "../../xrEngine/x_ray.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

static_assert(sizeof(SR5UiVertexTL) == sizeof(FVF::TL), "SR5UiVertexTL must match FVF::TL layout");
static_assert(sizeof(SR5UiVertexLIT) == sizeof(FVF::LIT), "SR5UiVertexLIT must match FVF::LIT layout");

namespace
{
	std::mutex g_r5CustomUiShaderMutex;
	std::unordered_map<std::string, ref_shader> g_r5CustomUiShaders;

	ref_shader GetCachedCustomUiShader(const char* sh, const char* tex)
	{
		std::string key(tex ? tex : "");
		key.push_back('|');
		key.append(sh ? sh : "");

		std::lock_guard<std::mutex> lock(g_r5CustomUiShaderMutex);
		auto it = g_r5CustomUiShaders.find(key);
		if (it != g_r5CustomUiShaders.end())
			return it->second;

		ref_shader s;
		s.create(sh, tex);
		g_r5CustomUiShaders.emplace(std::move(key), s);
		return s;
	}

	void ClearCustomUiShaderCache()
	{
		std::lock_guard<std::mutex> lock(g_r5CustomUiShaderMutex);
		for (auto& kv : g_r5CustomUiShaders)
			kv.second.destroy();
		g_r5CustomUiShaders.clear();
	}

	bool ToD3DPrimCount(IUIRender::ePrimitiveType primType, u32 vertCount, D3DPRIMITIVETYPE& outType, u32& outPrimCount)
	{
		switch (primType)
		{
		case IUIRender::ptTriStrip:
			if (vertCount < 3) return false;
			outType = D3DPT_TRIANGLESTRIP;
			outPrimCount = vertCount - 2;
			return true;
		case IUIRender::ptTriList:
			outType = D3DPT_TRIANGLELIST;
			outPrimCount = vertCount / 3;
			return outPrimCount > 0;
		case IUIRender::ptLineStrip:
			if (vertCount < 2) return false;
			outType = D3DPT_LINESTRIP;
			outPrimCount = vertCount - 1;
			return true;
		case IUIRender::ptLineList:
			outType = D3DPT_LINELIST;
			outPrimCount = vertCount / 2;
			return outPrimCount > 0;
		default:
			return false;
		}
	}
}

extern ENGINE_API xr_atomic_bool g_bRendering;
extern ENGINE_API Fvector2 g_current_font_scale;
extern float ps_r4_hdr10_whitepoint_nits;
extern float ps_r4_hdr10_ui_nits;
extern float ps_r4_hdr10_pda_intensity;
extern float ps_r4_hdr10_ui_saturation;
extern int   ps_r4_hdr10_pda;
extern int   ps_r4_hdr10_colorspace;

dxUIRenderR5 UIRenderImplR5;

namespace
{
	struct alignas(16) SUiConstants
	{
		float mWVP[16];     // Used by LIT shader (transposed column-major for HLSL mul)
		float screenInv[2]; // 1/width, 1/height
		float alphaRef;     // 0..1 threshold
		float invertAlpha;  // 1.0 for font2, 0.0 otherwise
		float hdr10P1[4];   // x=whitepointNits, y=uiNitsScalar, z=hdr10Active, w=isPda
		float hdr10P2[4];   // x=colorspace, y=pdaIntensity, z=uiSaturation, w=0
	};

	void FillUiHdr10Constants(SUiConstants& cb)
	{
		if (!RImplementation.o.dx11_hdr10)
			return;
		auto& be = xrDX12::CDx12Backend::Instance();
		const DXGI_FORMAT boundFmt = (be.GetNumBoundRtvs() > 0) ? be.GetBoundRtvFormat(0) : xrDX12::CDx12Device::Instance().GetBackBufferFormat();
		const bool isBackbufferHdr10 = (boundFmt == DXGI_FORMAT_R10G10B10A2_UNORM);
		if (!isBackbufferHdr10 && !ps_r4_hdr10_pda)
			return;

		const float wp = std::max(ps_r4_hdr10_whitepoint_nits, 1.0f);
		cb.hdr10P1[0] = wp;
		cb.hdr10P1[1] = ps_r4_hdr10_ui_nits / wp;
		cb.hdr10P1[2] = 1.0f;
		cb.hdr10P1[3] = ps_r4_hdr10_pda ? 1.0f : 0.0f;
		cb.hdr10P2[0] = float(ps_r4_hdr10_colorspace);
		cb.hdr10P2[1] = ps_r4_hdr10_pda_intensity;
		cb.hdr10P2[2] = ps_r4_hdr10_ui_saturation + 1.0f;
		cb.hdr10P2[3] = 0.0f;
	}

	const char* kUiShaderSource = R"HLSL(
cbuffer UiCB : register(b0)
{
	float4x4 gWVP;
	float2   gScreenInv;
	float    gAlphaRef;
	float    gInvertAlpha;
	float4   gHdr10P1; // x=whitepoint, y=uiScalar, z=hdr10On, w=isPda
	float4   gHdr10P2; // x=colorspace, y=pdaIntensity, z=uiSaturation, w=0
};

Texture2D    gTex : register(t0);
SamplerState gSmp : register(s0);

struct VSInTL
{
	float4 pos   : POSITION;
	float4 color : COLOR0;
	float2 uv    : TEXCOORD0;
};

struct VSInLIT
{
	float3 pos   : POSITION;
	float4 color : COLOR0;
	float2 uv    : TEXCOORD0;
};

struct PSIn
{
	float4 pos   : SV_POSITION;
	float4 color : COLOR0;
	float2 uv    : TEXCOORD0;
};

PSIn VS_TL(VSInTL i)
{
	PSIn o;
	float x = (i.pos.x + 0.5f) * gScreenInv.x * 2.0f - 1.0f;
	float y = 1.0f - (i.pos.y + 0.5f) * gScreenInv.y * 2.0f;
	o.pos   = float4(x, y, saturate(i.pos.z), 1.0f);
	o.color = i.color;
	o.uv    = i.uv;
	return o;
}

PSIn VS_LIT(VSInLIT i)
{
	PSIn o;
	o.pos   = mul(float4(i.pos, 1.0f), gWVP);
	o.color = i.color;
	o.uv    = i.uv;
	return o;
}

float3 UiHdr10Convert(float3 col, float alpha)
{
	col = max(0.0f, col);
	col = pow(col, 2.2f);
	if (gHdr10P1.w > 0.5f)
	{
		col *= gHdr10P1.y * gHdr10P2.y;
		return pow(col, 1.0f / 2.2f);
	}

	float sat = lerp(gHdr10P2.z, 1.0f, alpha);
	float luma = dot(col, float3(0.2126390f, 0.7151687f, 0.0721923f));
	col = lerp(luma.xxx, col, sat);

	static const float3x3 kRec709ToP3 = {
		{ 0.82246197f, 0.17753803f, 0.00000000f },
		{ 0.03319420f, 0.96680580f, 0.00000000f },
		{ 0.01708263f, 0.07239744f, 0.91051993f }
	};
	static const float3x3 kRec709To2020 = {
		{ 0.62740390f, 0.32928304f, 0.04331307f },
		{ 0.06909729f, 0.91954040f, 0.01136232f },
		{ 0.01639144f, 0.08801331f, 0.89559525f }
	};
	static const float3x3 kP3To2020 = {
		{ 0.75383303f, 0.19859737f, 0.04756960f },
		{ 0.04574385f, 0.94177722f, 0.01247893f },
		{ -0.00121034f, 0.01760172f, 0.98360862f }
	};

	if (gHdr10P2.x == 1.0f)
		col = mul(kP3To2020, saturate(mul(kRec709ToP3, col)));
	else if (gHdr10P2.x == 2.0f)
		col = saturate(mul(kRec709To2020, col));
	else
		col = mul(kRec709To2020, saturate(col));

	float3 norm = max(0.0f, gHdr10P1.x * gHdr10P1.y * col / 10000.0f);
	static const float m1 = 2610.0f / 4096.0f / 4.0f;
	static const float m2 = 2523.0f / 4096.0f * 128.0f;
	static const float c1 = 3424.0f / 4096.0f;
	static const float c2 = 2413.0f / 4096.0f * 32.0f;
	static const float c3 = 2392.0f / 4096.0f * 32.0f;
	float3 cp = pow(norm, m1);
	return pow((c1 + c2 * cp) / (1.0f + c3 * cp), m2);
}

float4 PS_UI(PSIn i) : SV_TARGET
{
	float4 tex = gTex.Sample(gSmp, i.uv);
	if (gInvertAlpha > 0.5f)
		tex.a = 1.0f - tex.a;
	float4 outCol = tex * i.color;
	if (gAlphaRef > 0.0f && outCol.a < gAlphaRef)
		discard;
	if (gHdr10P1.z > 0.5f)
		outCol.rgb = UiHdr10Convert(outCol.rgb, outCol.a);
	return outCol;
}
)HLSL";

	bool CompileHlslStage(const char* entry, const char* target, std::vector<uint8_t>& outBytecode, uint64_t& outHash)
	{
		ComPtr<ID3DBlob> code, err;
		UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
		HRESULT hr = D3DCompile(
			kUiShaderSource, strlen(kUiShaderSource),
			"xrDX12_UI.hlsl", nullptr, nullptr,
			entry, target, flags, 0, &code, &err);
		if (FAILED(hr) || !code)
		{
			Msg("! [DX12] UI shader compile failed (%s/%s): %s",
				entry, target, err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown");
			return false;
		}
		outBytecode.resize(code->GetBufferSize());
		memcpy(outBytecode.data(), code->GetBufferPointer(), code->GetBufferSize());
		outHash = xrDX12::CDx12PsoCache::HashBytes(outBytecode.data(), outBytecode.size());
		return true;
	}

	D3D12_PRIMITIVE_TOPOLOGY ToD3D12Topology(IUIRender::ePrimitiveType t)
	{
		switch (t)
		{
		case IUIRender::ptTriList:   return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		case IUIRender::ptTriStrip:  return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
		case IUIRender::ptLineStrip: return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
		case IUIRender::ptLineList:  return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
		default:                     return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		}
	}

	D3D12_PRIMITIVE_TOPOLOGY_TYPE ToD3D12TopologyType(IUIRender::ePrimitiveType t)
	{
		if (t == IUIRender::ptLineList || t == IUIRender::ptLineStrip)
			return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
		return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	}

	u32 CalcProgressColor(u32 idx, u32 total, int stage, int maxStage)
	{
		if (maxStage <= 0) return 0xFFFFFFFFu;
		float kk = (float(stage + 1) / float(maxStage)) * float(total);
		float f = 1.0f / (expf((float(idx) - kk) * 0.5f) + 1.0f);
		return color_argb_f(f, 1.0f, 1.0f, 1.0f);
	}
} // namespace

// =============================================================================
// dxUIShaderR5
// =============================================================================

void dxUIShaderR5::Copy(IUIShader& _in)
{
	*this = static_cast<const dxUIShaderR5&>(_in);
}

void dxUIShaderR5::create(LPCSTR sh, LPCSTR tex, bool no_cache)
{
	m_shaderName = sh ? sh : "";
	m_customShader.destroy();
	m_texture.reset();
	m_isNull = false;

	std::string shLower = m_shaderName;
	for (char& c : shLower)
	{
		if (c == '/') c = '\\';
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}

	if (shLower == "null")
	{
		m_isNull = true;
		m_inited = true;
		return;
	}

	// Route custom scripted/engine UI shaders (e.g. 3DSS s3ds_scope_late, custom HUD post-UI shaders,
	// or UI statics sampling $user$ render targets) through the real X-Ray RCache shader pipeline
	// instead of the built-in single-texture UI shader, matching DX11 dxUIShader parity.
	const bool texIsEngineRt = (tex && tex[0] == '$');
	const bool isSimpleBuiltInUi = !texIsEngineRt && (
		shLower.empty() ||
		shLower == "hud\\default" ||
		shLower == "hud\\font" ||
		shLower == "hud\\font2" ||
		shLower == "hud\\movie" ||
		shLower == "hud\\crosshair" ||
		shLower == "hud\\cursor" ||
		shLower == "hud\\fog_of_war" ||
		shLower == "hud\\p3d");

	if (!isSimpleBuiltInUi && DEV)
	{
		if (no_cache)
			m_customShader.create(sh, tex);
		else
			m_customShader = GetCachedCustomUiShader(sh, tex);
	}

	m_blendMode = ER5UiBlendMode::AlphaBlend;
	m_invertAlpha = false;
	m_clampSampler = true;

	if (shLower.find("add") != std::string::npos)
		m_blendMode = ER5UiBlendMode::Additive;
	if (shLower.find("font2") != std::string::npos)
		m_invertAlpha = true;
	if (shLower.find("wrap") != std::string::npos || shLower.find("tile") != std::string::npos)
		m_clampSampler = false;

	if (!m_customShader)
	{
		if (tex && tex[0])
			m_texture = xrDX12::CDx12TextureManager::Instance().Load(tex, no_cache);
		else
			m_texture = xrDX12::CDx12TextureManager::Instance().GetWhiteTexture();
	}

	m_inited = true;
}

// =============================================================================
// dxUISequenceVideoItemR5
// =============================================================================

void dxUISequenceVideoItemR5::Copy(IUISequenceVideoItem& _in)
{
	*this = static_cast<const dxUISequenceVideoItemR5&>(_in);
}

void dxUISequenceVideoItemR5::CaptureTexture()
{
	m_texture = UIRenderImplR5.GetActiveTexture();
}

BOOL dxUISequenceVideoItemR5::video_IsPlaying()
{
	return (m_texture && m_texture->VideoIsPlaying()) ? TRUE : FALSE;
}

void dxUISequenceVideoItemR5::video_Sync(u32 _time)
{
	if (m_texture)
		m_texture->VideoSync(_time);
}

void dxUISequenceVideoItemR5::video_Play(BOOL looped, u32 _time)
{
	if (m_texture)
		m_texture->VideoPlay(looped != FALSE, _time);
}

void dxUISequenceVideoItemR5::video_Stop()
{
	if (m_texture)
		m_texture->VideoStop();
}

// =============================================================================
// dxUIRenderR5
// =============================================================================

bool dxUIRenderR5::CompileUiShaders()
{
	if (m_shadersReady)
		return true;

	if (!CompileHlslStage("VS_TL", "vs_5_0", m_vsTLBytecode, m_vsTLHash))
		return false;
	if (!CompileHlslStage("VS_LIT", "vs_5_0", m_vsLITBytecode, m_vsLITHash))
		return false;
	if (!CompileHlslStage("PS_UI", "ps_5_0", m_psUiBytecode, m_psUiHash))
		return false;

	m_shadersReady = true;
	return true;
}

ID3D12PipelineState* dxUIRenderR5::GetUiPso(bool isLit, ER5UiBlendMode blend, D3D12_PRIMITIVE_TOPOLOGY_TYPE topoType, CullMode cull)
{
	if (!CompileUiShaders())
		return nullptr;

	auto& dev = xrDX12::CDx12Device::Instance();
	auto& be = xrDX12::CDx12Backend::Instance();
	auto& cache = xrDX12::CDx12PsoCache::Instance();
	ID3D12RootSignature* rs = cache.GetUiRootSig();
	if (!rs)
		return nullptr;

	const DXGI_FORMAT rtvFmt = (be.GetNumBoundRtvs() > 0 && be.GetBoundRtvFormat(0) != DXGI_FORMAT_UNKNOWN)
		? be.GetBoundRtvFormat(0)
		: dev.GetBackBufferFormat();
	const DXGI_FORMAT dsvFmt = be.GetBoundDsvFormat();

	xrDX12::SGraphicsPsoKey key{};
	key.vsHash = isLit ? m_vsLITHash : m_vsTLHash;
	key.psHash = m_psUiHash;
	key.inputLayoutHash = isLit ? 2ull : 1ull;
	key.renderStateHash = (uint64_t(blend) << 0) | (uint64_t(topoType) << 8) |
		(uint64_t(cull) << 16) | (uint64_t(rtvFmt) << 24) | (uint64_t(dsvFmt) << 36);
	key.rootSigKind = 2; // UI RootSig

	static const D3D12_INPUT_ELEMENT_DESC kLayoutTL[3] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "COLOR",    0, DXGI_FORMAT_B8G8R8A8_UNORM,     0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
	};
	static const D3D12_INPUT_ELEMENT_DESC kLayoutLIT[3] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "COLOR",    0, DXGI_FORMAT_B8G8R8A8_UNORM,     0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
	desc.pRootSignature = rs;
	desc.VS = isLit
		? D3D12_SHADER_BYTECODE{ m_vsLITBytecode.data(), m_vsLITBytecode.size() }
		: D3D12_SHADER_BYTECODE{ m_vsTLBytecode.data(), m_vsTLBytecode.size() };
	desc.PS = D3D12_SHADER_BYTECODE{ m_psUiBytecode.data(), m_psUiBytecode.size() };

	desc.BlendState.AlphaToCoverageEnable = FALSE;
	desc.BlendState.IndependentBlendEnable = FALSE;
	auto& rt0 = desc.BlendState.RenderTarget[0];
	rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	if (blend == ER5UiBlendMode::AlphaBlend)
	{
		rt0.BlendEnable = TRUE;
		rt0.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		rt0.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
		rt0.BlendOp = D3D12_BLEND_OP_ADD;
		rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
		rt0.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
		rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
	}
	else if (blend == ER5UiBlendMode::Additive)
	{
		rt0.BlendEnable = TRUE;
		rt0.SrcBlend = D3D12_BLEND_SRC_ALPHA;
		rt0.DestBlend = D3D12_BLEND_ONE;
		rt0.BlendOp = D3D12_BLEND_OP_ADD;
		rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
		rt0.DestBlendAlpha = D3D12_BLEND_ONE;
		rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
	}
	else
	{
		rt0.BlendEnable = FALSE;
	}

	desc.SampleMask = UINT_MAX;
	desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	desc.RasterizerState.CullMode = (cull == cmCW) ? D3D12_CULL_MODE_FRONT
		: (cull == cmCCW) ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
	desc.RasterizerState.FrontCounterClockwise = FALSE;
	desc.RasterizerState.DepthClipEnable = TRUE;

	desc.DepthStencilState.DepthEnable = FALSE;
	desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
	desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	desc.DepthStencilState.StencilEnable = FALSE;

	desc.InputLayout.pInputElementDescs = isLit ? kLayoutLIT : kLayoutTL;
	desc.InputLayout.NumElements = 3;
	desc.PrimitiveTopologyType = topoType;
	desc.NumRenderTargets = 1;
	desc.RTVFormats[0] = rtvFmt;
	desc.DSVFormat = dsvFmt;
	desc.SampleDesc.Count = 1;

	return cache.GetOrCreateGraphicsPso(key, desc);
}

void dxUIRenderR5::CreateUIGeom()
{
	CompileUiShaders();
	m_geomTL.create(FVF::F_TL, RCache.Vertex.Buffer(), 0);
	m_geomLIT.create(FVF::F_LIT, RCache.Vertex.Buffer(), 0);
	m_activeTex = xrDX12::CDx12TextureManager::Instance().GetWhiteTexture();
}

void dxUIRenderR5::DestroyUIGeom()
{
	m_recordingBucket = -1;
	for (int i = 0; i < kNumBuckets; ++i)
		m_buckets[i].Clear();
	m_activeTex.reset();
	m_activeCustomShader.destroy();
	m_activeNullShader = false;
	m_recTex.reset();
	m_recCustomShader.destroy();
	m_recNullShader = false;
	ClearCustomUiShaderCache();
	m_geomTL = nullptr;
	m_geomLIT = nullptr;
	m_scratchTL.clear();
	m_scratchLIT.clear();
}

void dxUIRenderR5::SetViewProj(const Fmatrix& mV, const Fmatrix& mP)
{
	m_xformView = mV;
	m_xformProj = mP;
}

void dxUIRenderR5::SetShader(IUIShader& shader)
{
	const auto& sh = static_cast<const dxUIShaderR5&>(shader);
	const ref_shader& customSh = sh.GetCustomShader();
	const bool isNull = sh.IsNullShader();
	auto tex = sh.GetTexture();
	if (!tex && !customSh && !isNull)
		tex = xrDX12::CDx12TextureManager::Instance().GetWhiteTexture();

	if (m_recordingBucket >= 0)
	{
		const ER5UiBlendMode blend = sh.GetBlendMode();
		const bool invAlpha = sh.IsInvertedAlpha();
		const bool clampSmp = sh.UseClampSampler();
		if (!m_recShaderSet || m_recTex != tex || m_recCustomShader != customSh || m_recNullShader != isNull ||
			m_recBlend != blend || m_recInvertAlpha != invAlpha || m_recClampSampler != clampSmp)
		{
			m_recShaderSet = true;
			m_recTex = tex;
			m_recCustomShader = customSh;
			m_recNullShader = isNull;
			m_recBlend = blend;
			m_recInvertAlpha = invAlpha;
			m_recClampSampler = clampSmp;

			auto& cmds = m_buckets[m_recordingBucket].cmds;
			if (!cmds.empty() && cmds.back().type == SUiCmd::SetShader)
			{
				auto& back = cmds.back();
				back.tex = tex;
				back.customShader = customSh;
				back.isNullShader = isNull;
				back.blend = blend;
				back.invertAlpha = invAlpha;
				back.clampSampler = clampSmp;
			}
			else
			{
				SUiCmd cmd{};
				cmd.type = SUiCmd::SetShader;
				cmd.tex = tex;
				cmd.customShader = customSh;
				cmd.isNullShader = isNull;
				cmd.blend = blend;
				cmd.invertAlpha = invAlpha;
				cmd.clampSampler = clampSmp;
				cmds.push_back(std::move(cmd));
			}
		}
	}

	m_activeTex = std::move(tex);
	m_activeCustomShader = customSh;
	m_activeNullShader = isNull;
	m_activeBlend = sh.GetBlendMode();
	m_activeInvertAlpha = sh.IsInvertedAlpha();
	m_activeClampSampler = sh.UseClampSampler();
}

void dxUIRenderR5::SetAlphaRef(int aref)
{
	m_alphaRef = aref;
	if (m_recordingBucket >= 0)
	{
		if (m_recAlphaRef == aref)
			return;
		m_recAlphaRef = aref;
		auto& cmds = m_buckets[m_recordingBucket].cmds;
		if (!cmds.empty() && cmds.back().type == SUiCmd::SetAlphaRef)
		{
			cmds.back().intArg = aref;
		}
		else
		{
			SUiCmd cmd{};
			cmd.type = SUiCmd::SetAlphaRef;
			cmd.intArg = aref;
			cmds.push_back(std::move(cmd));
		}
	}
}

void dxUIRenderR5::SetScissor(Irect* rect)
{
	m_hasScissor = (rect != nullptr);
	if (rect)
		m_scissor = *rect;

	if (m_recordingBucket >= 0)
	{
		if (m_recScissorSet && m_recHasScissor == m_hasScissor &&
			(!m_hasScissor || (m_recScissor.x1 == m_scissor.x1 && m_recScissor.y1 == m_scissor.y1 &&
				m_recScissor.x2 == m_scissor.x2 && m_recScissor.y2 == m_scissor.y2)))
		{
			return;
		}
		m_recScissorSet = true;
		m_recHasScissor = m_hasScissor;
		m_recScissor = m_scissor;

		auto& cmds = m_buckets[m_recordingBucket].cmds;
		if (!cmds.empty() && cmds.back().type == SUiCmd::SetScissor)
		{
			cmds.back().hasScissor = m_hasScissor;
			cmds.back().scissor = m_scissor;
		}
		else
		{
			SUiCmd cmd{};
			cmd.type = SUiCmd::SetScissor;
			cmd.hasScissor = m_hasScissor;
			cmd.scissor = m_scissor;
			cmds.push_back(std::move(cmd));
		}
		return;
	}

	auto& dev = xrDX12::CDx12Device::Instance();
	D3D12_RECT r{ 0, 0, static_cast<LONG>(dev.GetWidth()), static_cast<LONG>(dev.GetHeight()) };
	if (rect)
	{
		r.left = std::clamp<LONG>(rect->x1, 0, static_cast<LONG>(dev.GetWidth()));
		r.top = std::clamp<LONG>(rect->y1, 0, static_cast<LONG>(dev.GetHeight()));
		r.right = std::clamp<LONG>(rect->x2, r.left, static_cast<LONG>(dev.GetWidth()));
		r.bottom = std::clamp<LONG>(rect->y2, r.top, static_cast<LONG>(dev.GetHeight()));
	}
	m_scissorEmpty = (r.right <= r.left || r.bottom <= r.top);
	if (!m_scissorEmpty && dev.IsFrameActive() && dev.GetCommandList())
		dev.GetCommandList()->RSSetScissorRects(1, &r);
}

void dxUIRenderR5::GetActiveTextureResolution(Fvector2& res)
{
	if (m_activeTex && m_activeTex->GetWidth() > 0 && m_activeTex->GetHeight() > 0)
		res.set(float(m_activeTex->GetWidth()), float(m_activeTex->GetHeight()));
	else
		res.set(1.0f, 1.0f);
}

bool dxUIRenderR5::GetTextureResolution(LPCSTR name, Fvector2& res)
{
	res.set(0.0f, 0.0f);
	auto tex = xrDX12::CDx12TextureManager::Instance().Find(name);
	if (!tex || tex->GetWidth() == 0 || tex->GetHeight() == 0)
		return false;
	res.set(float(tex->GetWidth()), float(tex->GetHeight()));
	return true;
}

LPCSTR dxUIRenderR5::UpdateShaderName(LPCSTR tex_name, LPCSTR sh_name)
{
	string_path buff{};
	if (tex_name && FS.exist(buff, "$game_textures$", tex_name, ".ogm"))
		return "hud\\movie";
	return sh_name;
}

void dxUIRenderR5::CacheSetXformWorld(const Fmatrix& M)
{
	m_xformWorld = M;
	if (m_recordingBucket >= 0)
	{
		SUiCmd cmd{};
		cmd.type = SUiCmd::SetXformWorld;
		cmd.xform = M;
		m_buckets[m_recordingBucket].cmds.push_back(std::move(cmd));
	}
}

void dxUIRenderR5::CacheSetCullMode(CullMode m)
{
	m_cullMode = m;
	if (m_recordingBucket >= 0)
	{
		if (m_recCullSet && m_recCullMode == m)
			return;
		m_recCullSet = true;
		m_recCullMode = m;
		auto& cmds = m_buckets[m_recordingBucket].cmds;
		if (!cmds.empty() && cmds.back().type == SUiCmd::SetCullMode)
		{
			cmds.back().cullMode = static_cast<u8>(m);
		}
		else
		{
			SUiCmd cmd{};
			cmd.type = SUiCmd::SetCullMode;
			cmd.cullMode = static_cast<u8>(m);
			cmds.push_back(std::move(cmd));
		}
	}
}

void dxUIRenderR5::StartPrimitive(u32 iMaxVerts, ePrimitiveType primType, ePointType pointType)
{
	m_maxVerts = iMaxVerts;
	m_primType = primType;
	m_pointType = pointType;

	if (m_recordingBucket >= 0)
	{
		auto& b = m_buckets[m_recordingBucket];
		m_recVertStart = (pointType == pttLIT) ? static_cast<u32>(b.litVerts.size()) : static_cast<u32>(b.tlVerts.size());
		return;
	}

	if (pointType == pttLIT)
	{
		m_scratchLIT.clear();
		m_scratchLIT.reserve(iMaxVerts);
	}
	else
	{
		m_scratchTL.clear();
		m_scratchTL.reserve(iMaxVerts);
	}
}

void dxUIRenderR5::PushPoint(float x, float y, float z, u32 C, float u, float v)
{
	if (m_recordingBucket >= 0)
	{
		auto& b = m_buckets[m_recordingBucket];
		if (m_pointType == pttLIT)
			b.litVerts.push_back({ x, y, z, C, u, v });
		else
			b.tlVerts.push_back({ x, y, 0.0001f, 0.9999f, C, u, v });
		return;
	}

	if (m_pointType == pttLIT)
		m_scratchLIT.push_back({ x, y, z, C, u, v });
	else
		m_scratchTL.push_back({ x, y, 0.0001f, 0.9999f, C, u, v });
}

void dxUIRenderR5::FlushPrimitive()
{
	if (m_recordingBucket >= 0)
	{
		auto& b = m_buckets[m_recordingBucket];
		const u32 endSz = (m_pointType == pttLIT) ? static_cast<u32>(b.litVerts.size()) : static_cast<u32>(b.tlVerts.size());
		const u32 count = endSz - m_recVertStart;
		if (count > 0)
		{
			const SUiCmd::EType drawType = (m_pointType == pttLIT) ? SUiCmd::DrawLIT : SUiCmd::DrawTL;
			const bool canCoalesce = (m_primType == ptTriList || m_primType == ptLineList) &&
				!b.cmds.empty() &&
				b.cmds.back().type == drawType &&
				b.cmds.back().primType == static_cast<u8>(m_primType) &&
				(b.cmds.back().vertOffset + b.cmds.back().vertCount == m_recVertStart) &&
				(b.cmds.back().vertCount + count <= 30000u);
			if (canCoalesce)
			{
				b.cmds.back().vertCount += count;
			}
			else
			{
				SUiCmd cmd{};
				cmd.type = drawType;
				cmd.primType = static_cast<u8>(m_primType);
				cmd.vertOffset = m_recVertStart;
				cmd.vertCount = count;
				b.cmds.push_back(std::move(cmd));
			}
		}
		m_primType = ptNone;
		m_pointType = pttNone;
		return;
	}

	if (m_pointType == pttLIT && !m_scratchLIT.empty())
	{
		DrawPrimLIT(m_activeTex, m_activeCustomShader, m_activeNullShader,
			m_activeBlend, m_activeInvertAlpha, m_activeClampSampler,
			m_primType, m_scratchLIT.data(), static_cast<u32>(m_scratchLIT.size()));
	}
	else if (m_pointType == pttTL && !m_scratchTL.empty())
	{
		DrawPrimTL(m_activeTex, m_activeCustomShader, m_activeNullShader,
			m_activeBlend, m_activeInvertAlpha, m_activeClampSampler,
			m_primType, m_scratchTL.data(), static_cast<u32>(m_scratchTL.size()));
	}

	m_primType = ptNone;
	m_pointType = pttNone;
}

void dxUIRenderR5::DrawPrimTL(const std::shared_ptr<xrDX12::CDx12Texture>& texIn,
	const ref_shader& customShader, bool isNullShader,
	ER5UiBlendMode blend, bool invertAlpha, bool clampSampler,
	ePrimitiveType primType, const SR5UiVertexTL* verts, u32 vertCount)
{
	if (!verts || vertCount == 0 || m_scissorEmpty || isNullShader)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive() || !dev.GetCommandList())
		return;

	if (customShader)
	{
		D3DPRIMITIVETYPE d3dPrimType = D3DPT_TRIANGLELIST;
		u32 primCount = 0;
		if (!ToD3DPrimCount(primType, vertCount, d3dPrimType, primCount))
			return;
		if (!m_geomTL)
			m_geomTL.create(FVF::F_TL, RCache.Vertex.Buffer(), 0);
		if (!m_geomTL)
			return;

		RCache.set_Shader(const_cast<ref_shader&>(customShader));
		RCache.set_AlphaRef(m_alphaRef);
		RCache.set_CullMode(CULL_NONE + m_cullMode);
		RCache.set_Scissor(m_hasScissor ? &m_scissor : nullptr);

		u32 lockOffset = 0;
		FVF::TL* dst = static_cast<FVF::TL*>(RCache.Vertex.Lock(vertCount, m_geomTL.stride(), lockOffset));
		CopyMemory(dst, verts, size_t(vertCount) * sizeof(FVF::TL));
		RCache.Vertex.Unlock(vertCount, m_geomTL.stride());
		RCache.set_Geometry(m_geomTL);
		RCache.Render(d3dPrimType, lockOffset, primCount);
		return;
	}

	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	const uint32_t frameSlot = dev.GetFrameIndex();

	// Flush any pending RCache RT/ZB binding (e.g. render_menu -> rt_Generic_0 / rt_scene_aa / rt_Generic_1)
	// and backbuffer/RT transition barriers before selecting the RTV-format-matched PSO and drawing.
	RCache.ApplyRTandZB();
	dev.FlushBarriers(cmd);

	auto tex = texIn ? texIn : xrDX12::CDx12TextureManager::Instance().GetWhiteTexture();
	if (!tex)
		return;
	tex->UpdateDynamic(cmd, frameSlot);
	const xrDX12::SDescriptorIndex srvIdx = tex->GetActiveSrvIndex();
	if (!srvIdx.IsValid())
		return;

	ID3D12PipelineState* pso = GetUiPso(false, blend, ToD3D12TopologyType(primType), m_cullMode);
	if (!pso)
		return;

	auto& alloc = xrDX12::CDx12Allocator::Instance();
	const uint64_t vbBytes = uint64_t(vertCount) * sizeof(SR5UiVertexTL);
	xrDX12::SUploadSlice vbSlice = alloc.AllocateUpload(frameSlot, vbBytes, 16);
	xrDX12::SUploadSlice cbSlice = alloc.AllocateUpload(frameSlot, sizeof(SUiConstants), 256);
	if (!vbSlice.IsValid() || !cbSlice.IsValid())
		return;

	memcpy(vbSlice.cpuPtr, verts, vbBytes);

	SUiConstants cb{};
	cb.screenInv[0] = 1.0f / float(std::max(dev.GetWidth(), 1u));
	cb.screenInv[1] = 1.0f / float(std::max(dev.GetHeight(), 1u));
	cb.alphaRef = float(m_alphaRef) / 255.0f;
	cb.invertAlpha = invertAlpha ? 1.0f : 0.0f;
	FillUiHdr10Constants(cb);
	memcpy(cbSlice.cpuPtr, &cb, sizeof(cb));

	cmd->SetPipelineState(pso);
	cmd->SetGraphicsRootSignature(xrDX12::CDx12PsoCache::Instance().GetUiRootSig());
	cmd->SetGraphicsRootConstantBufferView(0, cbSlice.gpuAddr);
	cmd->SetGraphicsRootDescriptorTable(1, dev.GetSrvUavHeap().GetGpuHandle(srvIdx.index));
	cmd->SetGraphicsRootDescriptorTable(2, dev.GetSamplerHeap().GetGpuHandle(
		clampSampler ? xrDX12::kSamplerLinearClamp : xrDX12::kSamplerLinearWrap));

	D3D12_VERTEX_BUFFER_VIEW vbv{};
	vbv.BufferLocation = vbSlice.gpuAddr;
	vbv.SizeInBytes = static_cast<UINT>(vbBytes);
	vbv.StrideInBytes = sizeof(SR5UiVertexTL);
	cmd->IASetVertexBuffers(0, 1, &vbv);
	cmd->IASetPrimitiveTopology(ToD3D12Topology(primType));
	cmd->DrawInstanced(vertCount, 1, 0, 0);
	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
}

void dxUIRenderR5::DrawPrimLIT(const std::shared_ptr<xrDX12::CDx12Texture>& texIn,
	const ref_shader& customShader, bool isNullShader,
	ER5UiBlendMode blend, bool invertAlpha, bool clampSampler,
	ePrimitiveType primType, const SR5UiVertexLIT* verts, u32 vertCount)
{
	if (!verts || vertCount == 0 || m_scissorEmpty || isNullShader)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive() || !dev.GetCommandList())
		return;

	if (customShader)
	{
		D3DPRIMITIVETYPE d3dPrimType = D3DPT_TRIANGLELIST;
		u32 primCount = 0;
		if (!ToD3DPrimCount(primType, vertCount, d3dPrimType, primCount))
			return;
		if (!m_geomLIT)
			m_geomLIT.create(FVF::F_LIT, RCache.Vertex.Buffer(), 0);
		if (!m_geomLIT)
			return;

		RCache.set_Shader(const_cast<ref_shader&>(customShader));
		RCache.set_AlphaRef(m_alphaRef);
		RCache.set_xform_world(m_xformWorld);
		RCache.set_CullMode(CULL_NONE + m_cullMode);
		RCache.set_Scissor(m_hasScissor ? &m_scissor : nullptr);

		u32 lockOffset = 0;
		FVF::LIT* dst = static_cast<FVF::LIT*>(RCache.Vertex.Lock(vertCount, m_geomLIT.stride(), lockOffset));
		CopyMemory(dst, verts, size_t(vertCount) * sizeof(FVF::LIT));
		RCache.Vertex.Unlock(vertCount, m_geomLIT.stride());
		RCache.set_Geometry(m_geomLIT);
		RCache.Render(d3dPrimType, lockOffset, primCount);
		return;
	}

	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	const uint32_t frameSlot = dev.GetFrameIndex();

	// Flush any pending RCache RT/ZB binding (e.g. render_menu -> rt_Generic_0 / rt_scene_aa / rt_Generic_1)
	// and backbuffer/RT transition barriers before selecting the RTV-format-matched PSO and drawing.
	RCache.ApplyRTandZB();
	dev.FlushBarriers(cmd);

	auto tex = texIn ? texIn : xrDX12::CDx12TextureManager::Instance().GetWhiteTexture();
	if (!tex)
		return;
	tex->UpdateDynamic(cmd, frameSlot);
	const xrDX12::SDescriptorIndex srvIdx = tex->GetActiveSrvIndex();
	if (!srvIdx.IsValid())
		return;

	ID3D12PipelineState* pso = GetUiPso(true, blend, ToD3D12TopologyType(primType), m_cullMode);
	if (!pso)
		return;

	auto& alloc = xrDX12::CDx12Allocator::Instance();
	const uint64_t vbBytes = uint64_t(vertCount) * sizeof(SR5UiVertexLIT);
	xrDX12::SUploadSlice vbSlice = alloc.AllocateUpload(frameSlot, vbBytes, 16);
	xrDX12::SUploadSlice cbSlice = alloc.AllocateUpload(frameSlot, sizeof(SUiConstants), 256);
	if (!vbSlice.IsValid() || !cbSlice.IsValid())
		return;

	memcpy(vbSlice.cpuPtr, verts, vbBytes);

	Fmatrix mWV, mWVP, mWVP_T;
	mWV.mul(m_xformView, m_xformWorld);
	mWVP.mul(m_xformProj, mWV);
	mWVP_T.transpose(mWVP);

	SUiConstants cb{};
	memcpy(cb.mWVP, &mWVP_T, sizeof(cb.mWVP));
	cb.screenInv[0] = 1.0f / float(std::max(dev.GetWidth(), 1u));
	cb.screenInv[1] = 1.0f / float(std::max(dev.GetHeight(), 1u));
	cb.alphaRef = float(m_alphaRef) / 255.0f;
	cb.invertAlpha = invertAlpha ? 1.0f : 0.0f;
	FillUiHdr10Constants(cb);
	memcpy(cbSlice.cpuPtr, &cb, sizeof(cb));

	cmd->SetPipelineState(pso);
	cmd->SetGraphicsRootSignature(xrDX12::CDx12PsoCache::Instance().GetUiRootSig());
	cmd->SetGraphicsRootConstantBufferView(0, cbSlice.gpuAddr);
	cmd->SetGraphicsRootDescriptorTable(1, dev.GetSrvUavHeap().GetGpuHandle(srvIdx.index));
	cmd->SetGraphicsRootDescriptorTable(2, dev.GetSamplerHeap().GetGpuHandle(
		clampSampler ? xrDX12::kSamplerLinearClamp : xrDX12::kSamplerLinearWrap));

	D3D12_VERTEX_BUFFER_VIEW vbv{};
	vbv.BufferLocation = vbSlice.gpuAddr;
	vbv.SizeInBytes = static_cast<UINT>(vbBytes);
	vbv.StrideInBytes = sizeof(SR5UiVertexLIT);
	cmd->IASetVertexBuffers(0, 1, &vbv);
	cmd->IASetPrimitiveTopology(ToD3D12Topology(primType));
	cmd->DrawInstanced(vertCount, 1, 0, 0);
	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
}

void dxUIRenderR5::DrawQuadsTL(const std::shared_ptr<xrDX12::CDx12Texture>& tex,
	ER5UiBlendMode blend, bool invertAlpha, bool clampSampler,
	const SR5UiVertexTL* verts, u32 vertCount)
{
	if (!verts || vertCount < 4)
		return;

	const u32 quadCount = vertCount / 4;
	if (m_recordingBucket >= 0)
	{
		auto& b = m_buckets[m_recordingBucket];
		const u32 offset = static_cast<u32>(b.tlVerts.size());
		const u32 vCount = quadCount * 4;
		b.tlVerts.insert(b.tlVerts.end(), verts, verts + vCount);
		const bool canCoalesce = !b.cmds.empty() &&
			b.cmds.back().type == SUiCmd::DrawFontQuads &&
			b.cmds.back().tex == tex &&
			b.cmds.back().blend == blend &&
			b.cmds.back().invertAlpha == invertAlpha &&
			b.cmds.back().clampSampler == clampSampler &&
			(b.cmds.back().vertOffset + b.cmds.back().vertCount == offset) &&
			(b.cmds.back().vertCount + vCount <= 16384u);
		if (canCoalesce)
		{
			b.cmds.back().vertCount += vCount;
		}
		else
		{
			SUiCmd cmd{};
			cmd.type = SUiCmd::DrawFontQuads;
			cmd.tex = tex;
			cmd.blend = blend;
			cmd.invertAlpha = invertAlpha;
			cmd.clampSampler = clampSampler;
			cmd.vertOffset = offset;
			cmd.vertCount = vCount;
			b.cmds.push_back(std::move(cmd));
		}
		return;
	}

	// Expand X-Ray quad vertex layout (BL, TL, BR, TR) -> 2 triangles (0,1,2) & (2,1,3)
	std::vector<SR5UiVertexTL> expanded;
	expanded.resize(size_t(quadCount) * 6);
	for (u32 q = 0; q < quadCount; ++q)
	{
		const SR5UiVertexTL* s = verts + q * 4;
		SR5UiVertexTL* d = expanded.data() + q * 6;
		d[0] = s[0];
		d[1] = s[1];
		d[2] = s[2];
		d[3] = s[2];
		d[4] = s[1];
		d[5] = s[3];
	}

	const CullMode prevCull = m_cullMode;
	m_cullMode = cmNONE;
	static const ref_shader kNoCustomShader;
	DrawPrimTL(tex, kNoCustomShader, false, blend, invertAlpha, clampSampler, ptTriList, expanded.data(), static_cast<u32>(expanded.size()));
	m_cullMode = prevCull;
}

void dxUIRenderR5::BeginRecord(int bucket, bool clear)
{
	if (bucket < 0 || bucket >= kNumBuckets)
		return;
	if (clear)
		m_buckets[bucket].Clear();
	m_recordingBucket = bucket;
	m_recShaderSet = false;
	m_recTex.reset();
	m_recCustomShader.destroy();
	m_recNullShader = false;
	m_recAlphaRef = -1;
	m_recScissorSet = false;
	m_recCullSet = false;
}

void dxUIRenderR5::EndRecord()
{
	m_recordingBucket = -1;
}

void dxUIRenderR5::RecordUI3DDirect(u32 batch_idx)
{
	if (m_recordingBucket < 0)
		return;
	SUiCmd cmd{};
	cmd.type = SUiCmd::DrawUI3DDirect;
	cmd.intArg = static_cast<int>(batch_idx);
	m_buckets[m_recordingBucket].cmds.push_back(cmd);
	m_recShaderSet = false;
	m_recAlphaRef = -1;
	m_recCullSet = false;
}

void dxUIRenderR5::Replay(int bucket)
{
	if (bucket < 0 || bucket >= kNumBuckets)
		return;

	auto& b = m_buckets[bucket];
	if (b.cmds.empty())
		return;

	const int prevRec = m_recordingBucket;
	m_recordingBucket = -1;

	for (const auto& cmd : b.cmds)
	{
		switch (cmd.type)
		{
		case SUiCmd::SetShader:
			m_activeTex = cmd.tex;
			m_activeCustomShader = cmd.customShader;
			m_activeNullShader = cmd.isNullShader;
			m_activeBlend = cmd.blend;
			m_activeInvertAlpha = cmd.invertAlpha;
			m_activeClampSampler = cmd.clampSampler;
			break;
		case SUiCmd::SetAlphaRef:
			m_alphaRef = cmd.intArg;
			break;
		case SUiCmd::SetScissor:
		{
			Irect r = cmd.scissor;
			SetScissor(cmd.hasScissor ? &r : nullptr);
			break;
		}
		case SUiCmd::SetXformWorld:
			m_xformWorld = cmd.xform;
			break;
		case SUiCmd::SetCullMode:
			m_cullMode = static_cast<CullMode>(cmd.cullMode);
			break;
		case SUiCmd::DrawTL:
			if (cmd.vertOffset + cmd.vertCount <= b.tlVerts.size())
				DrawPrimTL(m_activeTex, m_activeCustomShader, m_activeNullShader,
					m_activeBlend, m_activeInvertAlpha, m_activeClampSampler,
					static_cast<ePrimitiveType>(cmd.primType), b.tlVerts.data() + cmd.vertOffset, cmd.vertCount);
			break;
		case SUiCmd::DrawLIT:
			if (cmd.vertOffset + cmd.vertCount <= b.litVerts.size())
				DrawPrimLIT(m_activeTex, m_activeCustomShader, m_activeNullShader,
					m_activeBlend, m_activeInvertAlpha, m_activeClampSampler,
					static_cast<ePrimitiveType>(cmd.primType), b.litVerts.data() + cmd.vertOffset, cmd.vertCount);
			break;
		case SUiCmd::DrawFontQuads:
			if (cmd.vertOffset + cmd.vertCount <= b.tlVerts.size())
				DrawQuadsTL(cmd.tex, cmd.blend, cmd.invertAlpha, cmd.clampSampler,
					b.tlVerts.data() + cmd.vertOffset, cmd.vertCount);
			break;
		case SUiCmd::DrawUI3DDirect:
			if (::Render)
				::Render->ReplayUI3DDirect(static_cast<u32>(cmd.intArg));
			SetScissor(m_hasScissor ? &m_scissor : nullptr);
			break;
		}
	}

	m_recordingBucket = prevRec;
}

// =============================================================================
// dxFontRender
// =============================================================================

void dxFontRender::Initialize(LPCSTR cShader, LPCSTR cTexture)
{
	m_invertAlpha = false;
	if (cShader)
	{
		std::string s(cShader);
		for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (s.find("font2") != std::string::npos)
			m_invertAlpha = true;
	}
	m_texture = xrDX12::CDx12TextureManager::Instance().Load(cTexture);
}

void dxFontRender::OnRender(CGameFont& owner)
{
	if (!m_texture)
		return;

	if (!(owner.uFlags & CGameFont::fsValid))
	{
		owner.vTS.set(int(m_texture->GetWidth()), int(m_texture->GetHeight()));
		if (owner.vTS.y > 0)
			owner.fTCHeight = owner.fHeight / float(owner.vTS.y);
		owner.uFlags |= CGameFont::fsValid;
	}

	if (owner.vTS.x <= 0 || owner.vTS.y <= 0 || owner.strings.empty())
		return;

	std::vector<SR5UiVertexTL> verts;
	verts.reserve(256);

	for (u32 i = 0; i < owner.strings.size(); ++i)
	{
		CGameFont::String& PS = owner.strings[i];
		wide_char wsStr[MAX_MB_CHARS];
		int len = owner.IsMultibyte() ? mbhMulti2Wide(wsStr, nullptr, MAX_MB_CHARS, PS.string) : xr_strlen(PS.string);
		if (len <= 0)
			continue;

		float X = float(iFloor(PS.x));
		float Y = float(iFloor(PS.y));
		float S = PS.height * g_current_font_scale.y;
		float Y2 = Y + S;
		float fSize = 0.0f;

		const float hs = fis_zero(owner.fHeight) ? 1.0f : (PS.height / owner.fHeight);

		if (PS.align)
		{
			fSize = owner.IsMultibyte() ? owner.SizeOf_(wsStr) : owner.SizeOf_(PS.string);
			if (!fis_zero(owner.GetHeight()))
				fSize *= PS.height / owner.GetHeight();
		}

		switch (PS.align)
		{
		case CGameFont::alCenter:
			X -= (iFloor(fSize * 0.5f)) * g_current_font_scale.x;
			break;
		case CGameFont::alRight:
			X -= iFloor(fSize);
			break;
		}

		u32 clr = PS.c;
		u32 clr2 = clr;
		if (owner.uFlags & CGameFont::fsGradient)
		{
			clr2 = color_rgba(color_get_R(clr) / 2, color_get_G(clr) / 2, color_get_B(clr) / 2, color_get_A(clr));
		}

		// Cancel +0.5f in TL vertex shader for exact 1:1 texel-to-pixel mapping
		X -= 0.5f;
		Y -= 0.5f;
		Y2 -= 0.5f;

		for (int j = 0; j < len; ++j)
		{
			Fvector l = owner.IsMultibyte() ? owner.GetCharTC(wsStr[1 + j]) : owner.GetCharTC((u16)(u8)PS.string[j]);
			float scw = l.z * hs * g_current_font_scale.x;
			float fTCWidth = l.z / float(owner.vTS.x);

			if (!fis_zero(l.z))
			{
				const float tu = l.x / float(owner.vTS.x);
				const float tv = l.y / float(owner.vTS.y);

				verts.push_back({ X,       Y2, 0.0001f, 0.9999f, clr2, tu,            tv + owner.fTCHeight });
				verts.push_back({ X,       Y,  0.0001f, 0.9999f, clr,  tu,            tv });
				verts.push_back({ X + scw, Y2, 0.0001f, 0.9999f, clr2, tu + fTCWidth, tv + owner.fTCHeight });
				verts.push_back({ X + scw, Y,  0.0001f, 0.9999f, clr,  tu + fTCWidth, tv });
			}

			X += scw * owner.vInterval.x;
			if (owner.IsMultibyte())
			{
				X -= 2.0f;
				if (IsNeedSpaceCharacter(wsStr[1 + j]))
					X += owner.fXStep;
			}
		}
	}

	if (!verts.empty())
	{
		UIRenderImplR5.DrawQuadsTL(m_texture, ER5UiBlendMode::AlphaBlend, m_invertAlpha, true,
			verts.data(), static_cast<u32>(verts.size()));
	}
}

// =============================================================================
// dxConsoleRenderR5
// =============================================================================

void dxConsoleRenderR5::OnRender(bool bGame)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return;

	const float w = float(Device.dwWidth);
	const float h = bGame ? (float(Device.dwHeight) * 0.5f) : float(Device.dwHeight);
	const u32 col = color_rgba(24, 26, 30, 224);

	SR5UiVertexTL quad[4] = {
		{ -0.5f,     h - 0.5f, 0.0001f, 0.9999f, col, 0.0f, 1.0f },
		{ -0.5f,    -0.5f,     0.0001f, 0.9999f, col, 0.0f, 0.0f },
		{ w - 0.5f,  h - 0.5f, 0.0001f, 0.9999f, col, 1.0f, 1.0f },
		{ w - 0.5f, -0.5f,     0.0001f, 0.9999f, col, 1.0f, 0.0f },
	};

	UIRenderImplR5.DrawQuadsTL(
		xrDX12::CDx12TextureManager::Instance().GetWhiteTexture(),
		ER5UiBlendMode::AlphaBlend, false, true, quad, 4);
}

// =============================================================================
// dxApplicationRender
// =============================================================================

void dxApplicationRender::Copy(IApplicationRender& _in)
{
	*this = static_cast<const dxApplicationRender&>(_in);
}

void dxApplicationRender::LoadBegin()
{
	auto& tm = xrDX12::CDx12TextureManager::Instance();
	m_progressTex = tm.Load("ui\\ui_actor_loadgame_screen");
	m_sidePanelsTex = tm.Load("ui\\ui_actor_widescreen_sidepanels");
	discord_gameinfo.loadscreen = true;
}

void dxApplicationRender::destroy_loading_shaders()
{
	m_levelLogoTex.reset();
	m_progressTex.reset();
	m_sidePanelsTex.reset();
	discord_gameinfo.loadscreen = false;
	discord_gameinfo.ex_update = true;
}

void dxApplicationRender::setLevelLogo(LPCSTR pszLogoName)
{
	if (pszLogoName && pszLogoName[0])
		m_levelLogoTex = xrDX12::CDx12TextureManager::Instance().Load(pszLogoName);
	else
		m_levelLogoTex.reset();
}

void dxApplicationRender::KillHW()
{
	// Device lifecycle is owned by dxRenderDeviceRenderR5
}

void dxApplicationRender::DrawFace(const std::shared_ptr<xrDX12::CDx12Texture>& tex, Frect& coords, Frect& texCoords, const Fvector2& tsz)
{
	if (!tex)
		return;

	const float u0 = texCoords.lt.x / tsz.x;
	const float v0 = texCoords.lt.y / tsz.y;
	const float u1 = texCoords.rb.x / tsz.x;
	const float v1 = texCoords.rb.y / tsz.y;
	const u32 C = 0xFFFFFFFFu;

	SR5UiVertexTL quad[4] = {
		{ coords.lt.x, coords.rb.y, 0.0001f, 0.9999f, C, u0, v1 },
		{ coords.lt.x, coords.lt.y, 0.0001f, 0.9999f, C, u0, v0 },
		{ coords.rb.x, coords.rb.y, 0.0001f, 0.9999f, C, u1, v1 },
		{ coords.rb.x, coords.lt.y, 0.0001f, 0.9999f, C, u1, v0 },
	};

	UIRenderImplR5.DrawQuadsTL(tex, ER5UiBlendMode::AlphaBlend, false, true, quad, 4);
}

void dxApplicationRender::load_draw_internal(CApplication& owner)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return;

	const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	dev.ClearBackBuffer(clearColor, 1.0f, 0);

	if (!m_progressTex)
		return;

	const float _w = float(Device.dwWidth);
	const float _h = float(Device.dwHeight);
	const bool b_ws = (_w / _h) > 1.34f;
	const bool b_16x9 = b_ws && ((_w / _h) > 1.77f);
	const float ws_k = b_16x9 ? 0.75f : 0.8333f;
	const float ws_w = b_ws ? (b_16x9 ? 171.0f : 102.6f) : 0.0f;

	Fvector2 k{ _w / 1024.0f, _h / 768.0f };
	Fvector2 tsz{ 1024.0f, 1024.0f };
	const float offs = -0.5f;
	Fvector2 back_offset = b_ws ? Fvector2{ ws_w * ws_k, 0.0f } : Fvector2{ 0.0f, 0.0f };

	// Progress bar
	{
		Fvector2 back_tex_size{ 506.0f, 4.0f };
		Fvector2 back_size{ b_ws ? (506.0f * ws_k) : 506.0f, 4.0f };
		Frect back_tex_coords;
		back_tex_coords.lt.set(0.0f, 772.0f);
		back_tex_coords.rb.add(back_tex_coords.lt, back_tex_size);
		back_tex_coords.lt.x /= tsz.x; back_tex_coords.lt.y /= tsz.y;
		back_tex_coords.rb.x /= tsz.x; back_tex_coords.rb.y /= tsz.y;

		Frect back_coords;
		back_coords.lt.set(b_ws ? (260.0f * ws_k) : 260.0f, 599.0f);
		back_coords.lt.add(back_offset);
		back_coords.rb.add(back_coords.lt, back_size);
		back_coords.lt.mul(k);
		back_coords.rb.mul(k);

		const u32 v_cnt = 40;
		std::vector<SR5UiVertexTL> strip;
		strip.reserve(2 * (v_cnt + 1));
		const float posDelta = back_coords.width() / float(v_cnt);
		const float tcDelta = back_tex_coords.width() / float(v_cnt);
		for (u32 idx = 0; idx <= v_cnt; ++idx)
		{
			const u32 clr = CalcProgressColor(idx, v_cnt, owner.load_stage, owner.max_load_stage);
			strip.push_back({ back_coords.lt.x + posDelta * idx + offs, back_coords.rb.y + offs, EPS_S, 1.0f, clr, back_tex_coords.lt.x + tcDelta * idx, back_tex_coords.rb.y });
			strip.push_back({ back_coords.lt.x + posDelta * idx + offs, back_coords.lt.y + offs, EPS_S, 1.0f, clr, back_tex_coords.lt.x + tcDelta * idx, back_tex_coords.lt.y });
		}
		static const ref_shader kNoCustomShader;
		UIRenderImplR5.DrawPrimTL(m_progressTex, kNoCustomShader, false, ER5UiBlendMode::AlphaBlend, false, true,
			IUIRender::ptTriStrip, strip.data(), static_cast<u32>(strip.size()));
	}

	// Background picture
	{
		Fvector2 back_size{ b_ws ? (1024.0f * ws_k) : 1024.0f, 768.0f };
		Frect back_tex_coords;
		back_tex_coords.lt.set(0.0f, 0.0f);
		back_tex_coords.rb.set(1024.0f, 768.0f);

		Frect back_coords;
		back_coords.lt.set(offs, offs);
		back_coords.lt.add(back_offset);
		back_coords.rb.add(back_coords.lt, back_size);
		back_coords.lt.mul(k);
		back_coords.rb.mul(k);
		DrawFace(m_progressTex, back_coords, back_tex_coords, tsz);
	}

	// Widescreen side panels
	if (b_ws && m_sidePanelsTex)
	{
		Fvector2 side_size{ ws_w * ws_k, 768.0f };
		Frect tcLeft{ 0.0f, 0.0f, 128.0f, 768.0f };
		Frect rcLeft;
		rcLeft.lt.set(offs, offs);
		rcLeft.rb.add(rcLeft.lt, side_size);
		rcLeft.lt.mul(k); rcLeft.rb.mul(k);
		DrawFace(m_sidePanelsTex, rcLeft, tcLeft, tsz);

		Frect tcRight{ 128.0f, 0.0f, 256.0f, 768.0f };
		Frect rcRight;
		rcRight.lt.set(1024.0f - side_size.x + offs, offs);
		rcRight.rb.add(rcRight.lt, side_size);
		rcRight.lt.mul(k); rcRight.rb.mul(k);
		DrawFace(m_sidePanelsTex, rcRight, tcRight, tsz);
	}

	// Title text
	if (owner.pFontSystem)
	{
		owner.pFontSystem->Clear();
		owner.pFontSystem->SetColor(color_rgba(103, 103, 103, 255));
		owner.pFontSystem->SetAligment(CGameFont::alCenter);
		owner.pFontSystem->OutSet(_w * 0.5f, 622.0f * k.y);
		owner.pFontSystem->OutNext("%s", owner.ls_header);
		owner.pFontSystem->OutNext("");
		owner.pFontSystem->OutNext("%s", owner.ls_tip_number);
		if (owner.ls_tip[0])
			owner.pFontSystem->OutNext("%s", owner.ls_tip);
		owner.pFontSystem->OnRender();
	}

	// Level logo
	if (m_levelLogoTex)
	{
		Frect r;
		r.lt.set(0.0f, 173.0f);
		if (b_ws) r.lt.x *= ws_k;
		r.lt.add(back_offset);
		r.lt.x += offs; r.lt.y += offs;
		Fvector2 logoSz{ b_ws ? (1024.0f * ws_k) : 1024.0f, 399.0f };
		r.rb.add(r.lt, logoSz);
		r.lt.mul(k); r.rb.mul(k);
		Frect tc{ 0.0f, 0.0f, 1.0f, 0.77926f };
		Fvector2 one{ 1.0f, 1.0f };
		DrawFace(m_levelLogoTex, r, tc, one);
	}
}

// =============================================================================
// dxStatsRenderR5
// =============================================================================

void dxStatsRenderR5::OutData1(CGameFont& F)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	uint64_t used = 0, budget = 0;
	dev.QueryVramBudget(used, budget);
	F.OutNext("DX12 GPU:  %s", dev.GetCaps().adapterName);
	F.OutNext("DX12 VRAM: %.1f / %.1f MB | PSOs: %uG %uC",
		double(used) / (1024.0 * 1024.0),
		double(budget) / (1024.0 * 1024.0),
		xrDX12::CDx12PsoCache::Instance().GetCachedGraphicsCount(),
		xrDX12::CDx12PsoCache::Instance().GetCachedComputeCount());
}
