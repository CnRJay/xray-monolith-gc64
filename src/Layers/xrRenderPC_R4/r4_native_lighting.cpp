#include "stdafx.h"
#include "r4_native_lighting.h"
#include "r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"
#include <d3dcompiler.h>

extern int ps_r4_native_graphics;
extern int ps_r4_native_pcss;
extern float ps_r4_native_pcss_softness;
extern int ps_r4_native_pbr_lighting;
extern float ps_r4_native_foliage_sss;
extern int ps_r4_clustered_lights;
extern int ps_r4_native_pom;
extern float ps_r4_native_pom_strength;

namespace
{
	template <typename T>
	void SafeRelease(T*& ptr)
	{
		if (ptr)
		{
			ptr->Release();
			ptr = nullptr;
		}
	}

	bool CompileShaderFromGamedata(LPCSTR relPath, LPCSTR target, const D3D_SHADER_MACRO* macros, ID3DBlob** outBlob)
	{
		return CDX11ShaderCache::Instance().CompileOrLoadFromFile(
			relPath, "main", target, macros, CDX11ShaderCache::kNativeFastFlags, outBlob, "NativeLighting");
	}

	ID3D11ComputeShader* CreateCS(LPCSTR relPath, bool msaa)
	{
		const D3D_SHADER_MACRO msaaMacros[] = { { "MSAA_SAMPLES", "1" }, { nullptr, nullptr } };
		ID3DBlob* blob = nullptr;
		if (!CompileShaderFromGamedata(relPath, "cs_5_0", msaa ? msaaMacros : nullptr, &blob))
			return nullptr;
		ID3D11ComputeShader* cs = nullptr;
		HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs);
		SafeRelease(blob);
		return cs;
	}

	ID3D11PixelShader* CreatePS(LPCSTR relPath, bool msaa)
	{
		const D3D_SHADER_MACRO msaaMacros[] = { { "MSAA_SAMPLES", "1" }, { nullptr, nullptr } };
		ID3DBlob* blob = nullptr;
		if (!CompileShaderFromGamedata(relPath, "ps_5_0", msaa ? msaaMacros : nullptr, &blob))
			return nullptr;
		ID3D11PixelShader* ps = nullptr;
		HW.pDevice->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps);
		SafeRelease(blob);
		return ps;
	}

	ID3D11VertexShader* CreateVS(LPCSTR relPath)
	{
		ID3DBlob* blob = nullptr;
		if (!CompileShaderFromGamedata(relPath, "vs_5_0", nullptr, &blob))
			return nullptr;
		ID3D11VertexShader* vs = nullptr;
		HW.pDevice->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &vs);
		SafeRelease(blob);
		return vs;
	}

	void DrawFullscreenPass(
		ID3D11DeviceContext* ctx,
		ID3D11RenderTargetView* dstRtv,
		ID3D11VertexShader* vs,
		ID3D11PixelShader* ps,
		ID3D11Buffer* cb,
		ID3D11ShaderResourceView* const* srvs, u32 srvCount,
		ID3D11SamplerState* const* smps, u32 smpCount,
		ID3D11BlendState* blendState,
		ID3D11RasterizerState* rsState,
		ID3D11DepthStencilState* dsState,
		u32 width, u32 height)
	{
		SNativePassStateGuard guard(ctx, srvCount > 0 ? srvCount : 1u, true);

		D3D11_VIEWPORT vp = {};
		vp.Width = float(width);
		vp.Height = float(height);
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;

		ctx->RSSetViewports(1, &vp);
		ctx->RSSetState(rsState);
		ctx->OMSetDepthStencilState(dsState, 0);
		const float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		ctx->OMSetBlendState(blendState, blendFactor, 0xFFFFFFFF);
		ctx->OMSetRenderTargets(1, &dstRtv, nullptr);

		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(vs, nullptr, 0);
		ctx->GSSetShader(nullptr, nullptr, 0);
		ctx->HSSetShader(nullptr, nullptr, 0);
		ctx->DSSetShader(nullptr, nullptr, 0);
		ctx->PSSetShader(ps, nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, &cb);
		if (srvCount > 0)
			ctx->PSSetShaderResources(0, srvCount, srvs);
		if (smpCount > 0)
			ctx->PSSetSamplers(0, smpCount, smps);

		ctx->Draw(3, 0);
	}
}

CNativeLighting::CNativeLighting()
{
}

CNativeLighting::~CNativeLighting()
{
	Destroy();
}

void CNativeLighting::BeginFrame()
{
	m_pcssAnyCascade = false;
	m_pcssBuiltThisFrame = false;
	m_clustersBuiltThisFrame = false;
	m_clusterLightCount = 0;
	m_shadowedBatchCount = 0;
}

void CNativeLighting::DestroySizeResources()
{
	SafeRelease(m_pcssAccumUav);
	SafeRelease(m_pcssAccumSrv);
	SafeRelease(m_pcssAccumTex);
	SafeRelease(m_pcssResolvedUav);
	SafeRelease(m_pcssResolvedSrv);
	SafeRelease(m_pcssResolvedTex);
	SafeRelease(m_shadowedSpecUav);
	SafeRelease(m_shadowedSpecSrv);
	SafeRelease(m_shadowedSpecTex);
	m_width = 0;
	m_height = 0;
}

void CNativeLighting::DestroyShaders()
{
	SafeRelease(m_vsFullscreen);
	for (int i = 0; i < 2; ++i)
	{
		SafeRelease(m_csPcssSun[i]);
		SafeRelease(m_csPcssDenoise[i]);
		SafeRelease(m_psPbrLighting[i]);
		SafeRelease(m_psClusteredLighting[i]);
		SafeRelease(m_psPomRelief[i]);
		SafeRelease(m_psSceneComposite[i]);
		SafeRelease(m_csShadowedLightsPbr[i]);
	}
	SafeRelease(m_psPcssApply);
	SafeRelease(m_csLightCull);
	SafeRelease(m_psForwardLights);

	SafeRelease(m_cb);
	SafeRelease(m_clusterForwardCb);
	SafeRelease(m_smpPointClamp);
	SafeRelease(m_smpLinearClamp);
	SafeRelease(m_smpShadowCmp);
	SafeRelease(m_blendMul);
	SafeRelease(m_blendAdd);
	SafeRelease(m_blendComposite);
	SafeRelease(m_rsNoCull);
	SafeRelease(m_dsDisable);

	SafeRelease(m_clusterLightsSrv);
	SafeRelease(m_clusterLightsBuf);
	SafeRelease(m_clusterGridUav);
	SafeRelease(m_clusterGridSrv);
	SafeRelease(m_clusterGridBuf);
	SafeRelease(m_clusterIndicesUav);
	SafeRelease(m_clusterIndicesSrv);
	SafeRelease(m_clusterIndicesBuf);
	SafeRelease(m_shadowedLightsSrv);
	SafeRelease(m_shadowedLightsBuf);

	m_shadersAttempted = false;
	m_shadersReady = false;
}

void CNativeLighting::Destroy()
{
	DestroySizeResources();
	DestroyShaders();
	BeginFrame();
}

bool CNativeLighting::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted || !HW.pDevice)
		return false;
	m_shadersAttempted = true;

	D3D11_BUFFER_DESC cbd = {};
	cbd.ByteWidth = (sizeof(SNativeLightingCB) + 15) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)))
		return false;

	D3D11_BUFFER_DESC fcbd = {};
	fcbd.ByteWidth = sizeof(Fvector4) * 2;
	fcbd.Usage = D3D11_USAGE_DYNAMIC;
	fcbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	fcbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	HW.pDevice->CreateBuffer(&fcbd, nullptr, &m_clusterForwardCb);

	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	HW.pDevice->CreateSamplerState(&sd, &m_smpPointClamp);

	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	HW.pDevice->CreateSamplerState(&sd, &m_smpLinearClamp);

	D3D11_SAMPLER_DESC csd = {};
	csd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
	csd.AddressU = csd.AddressV = csd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
	csd.BorderColor[0] = csd.BorderColor[1] = csd.BorderColor[2] = csd.BorderColor[3] = 1.0f;
	csd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
	csd.MaxLOD = D3D11_FLOAT32_MAX;
	HW.pDevice->CreateSamplerState(&csd, &m_smpShadowCmp);

	// Multiplicative blend (dst * src) for PCSS penumbra modulation
	D3D11_BLEND_DESC bd = {};
	bd.RenderTarget[0].BlendEnable = TRUE;
	bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;
	bd.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
	bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
	HW.pDevice->CreateBlendState(&bd, &m_blendMul);

	// Additive blend (dst + src) for GGX / foliage translucency / clustered lights / POM
	D3D11_BLEND_DESC abd = {};
	abd.RenderTarget[0].BlendEnable = TRUE;
	abd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	abd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
	abd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	abd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	abd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	abd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	abd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
	HW.pDevice->CreateBlendState(&abd, &m_blendAdd);

	// Fused composite blend: Dst_new = Src.rgb * 1 + Dst_old * Src.a
	D3D11_BLEND_DESC cbdBlend = {};
	cbdBlend.RenderTarget[0].BlendEnable = TRUE;
	cbdBlend.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	cbdBlend.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
	cbdBlend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	cbdBlend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	cbdBlend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	cbdBlend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	cbdBlend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
	HW.pDevice->CreateBlendState(&cbdBlend, &m_blendComposite);

	D3D11_RASTERIZER_DESC rsd = {};
	rsd.FillMode = D3D11_FILL_SOLID;
	rsd.CullMode = D3D11_CULL_NONE;
	rsd.DepthClipEnable = FALSE;
	HW.pDevice->CreateRasterizerState(&rsd, &m_rsNoCull);

	D3D11_DEPTH_STENCIL_DESC dsd = {};
	dsd.DepthEnable = FALSE;
	dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	HW.pDevice->CreateDepthStencilState(&dsd, &m_dsDisable);

	m_vsFullscreen = CreateVS("r3\\native_apply.vs");
	m_csPcssSun[0] = CreateCS("r3\\native_pcss_sun.cs", false);
	m_csPcssSun[1] = CreateCS("r3\\native_pcss_sun.cs", true);
	m_csPcssDenoise[0] = CreateCS("r3\\native_pcss_denoise.cs", false);
	m_csPcssDenoise[1] = CreateCS("r3\\native_pcss_denoise.cs", true);
	m_psPcssApply = CreatePS("r3\\native_pcss_apply.ps", false);
	m_psPbrLighting[0] = CreatePS("r3\\native_pbr_lighting.ps", false);
	m_psPbrLighting[1] = CreatePS("r3\\native_pbr_lighting.ps", true);

	// Optional shaders (loaded lazily when present on disk for Steps 5 & 6)
	string_path checkPath;
	FS.update_path(checkPath, "$game_shaders$", "r3\\native_light_cull.cs");
	if (FS.exist(checkPath))
	{
		m_csLightCull = CreateCS("r3\\native_light_cull.cs", false);
		m_psClusteredLighting[0] = CreatePS("r3\\native_clustered_lighting.ps", false);
		m_psClusteredLighting[1] = CreatePS("r3\\native_clustered_lighting.ps", true);
	}
	FS.update_path(checkPath, "$game_shaders$", "r3\\native_pom_relief.ps");
	if (FS.exist(checkPath))
	{
		m_psPomRelief[0] = CreatePS("r3\\native_pom_relief.ps", false);
		m_psPomRelief[1] = CreatePS("r3\\native_pom_relief.ps", true);
	}
	FS.update_path(checkPath, "$game_shaders$", "r3\\native_scene_composite.ps");
	if (FS.exist(checkPath))
	{
		m_psSceneComposite[0] = CreatePS("r3\\native_scene_composite.ps", false);
		m_psSceneComposite[1] = CreatePS("r3\\native_scene_composite.ps", true);
	}
	FS.update_path(checkPath, "$game_shaders$", "r3\\native_forward_lights.ps");
	if (FS.exist(checkPath))
	{
		m_psForwardLights = CreatePS("r3\\native_forward_lights.ps", false);
	}
	FS.update_path(checkPath, "$game_shaders$", "r3\\native_shadowed_lights_pbr.cs");
	if (FS.exist(checkPath))
	{
		m_csShadowedLightsPbr[0] = CreateCS("r3\\native_shadowed_lights_pbr.cs", false);
		m_csShadowedLightsPbr[1] = CreateCS("r3\\native_shadowed_lights_pbr.cs", true);
	}

	m_shadersReady = (m_vsFullscreen && m_csPcssSun[0] && m_csPcssDenoise[0] && m_psPcssApply && m_psPbrLighting[0]);
	if (m_shadersReady)
		Msg("* [NativeLighting] DX11 Compute PCSS / GGX / Foliage / Clustered shaders initialized.");
	return m_shadersReady;
}

bool CNativeLighting::EnsureSizeResources(u32 width, u32 height)
{
	if (width == 0 || height == 0 || !HW.pDevice)
		return false;
	if (m_width == width && m_height == height && m_pcssAccumTex && m_pcssResolvedTex)
		return true;

	DestroySizeResources();

	auto makeTex2D = [](u32 w, u32 h, DXGI_FORMAT fmt, ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, ID3D11UnorderedAccessView** uav) -> bool
	{
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = w;
		td.Height = h;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = fmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, tex)))
			return false;
		if (FAILED(HW.pDevice->CreateShaderResourceView(*tex, nullptr, srv)))
			return false;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(*tex, nullptr, uav)))
			return false;
		return true;
	};

	if (!makeTex2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_pcssAccumTex, &m_pcssAccumSrv, &m_pcssAccumUav))
		return false;
	if (!makeTex2D(width, height, DXGI_FORMAT_R8G8_UNORM, &m_pcssResolvedTex, &m_pcssResolvedSrv, &m_pcssResolvedUav))
		return false;
	if (!makeTex2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_shadowedSpecTex, &m_shadowedSpecSrv, &m_shadowedSpecUav))
		return false;

	if (!m_shadowedLightsBuf && HW.pDevice)
	{
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(SNativeShadowedLightGPU) * MAX_SHADOWED_LIGHTS_PER_BATCH;
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(SNativeShadowedLightGPU);
		if (SUCCEEDED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_shadowedLightsBuf)))
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
			srvd.Format = DXGI_FORMAT_UNKNOWN;
			srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srvd.Buffer.NumElements = MAX_SHADOWED_LIGHTS_PER_BATCH;
			HW.pDevice->CreateShaderResourceView(m_shadowedLightsBuf, &srvd, &m_shadowedLightsSrv);
		}
	}

	m_width = width;
	m_height = height;
	return true;
}

bool CNativeLighting::EnsureClusterResources()
{
	if (m_clusterLightsBuf && m_clusterGridBuf && m_clusterIndicesBuf)
		return true;
	if (!HW.pDevice)
		return false;

	// 1. Dynamic structured buffer for uploaded active point/spot lights
	{
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(SNativeClusterLightGPU) * MAX_CLUSTER_LIGHTS;
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(SNativeClusterLightGPU);
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_clusterLightsBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = MAX_CLUSTER_LIGHTS;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_clusterLightsBuf, &srvd, &m_clusterLightsSrv)))
			return false;
	}

	// 2. Per-cluster (offset, count) uint2 buffer
	{
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(u32) * 2 * CLUSTER_COUNT;
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(u32) * 2;
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_clusterGridBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = CLUSTER_COUNT;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_clusterGridBuf, &srvd, &m_clusterGridSrv)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
		uavd.Format = DXGI_FORMAT_UNKNOWN;
		uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavd.Buffer.NumElements = CLUSTER_COUNT;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_clusterGridBuf, &uavd, &m_clusterGridUav)))
			return false;
	}

	// 3. Flat per-cluster light index buffer (fixed slot stride MAX_LIGHTS_PER_CLUSTER -> zero atomics!)
	{
		const u32 totalIndices = CLUSTER_COUNT * MAX_LIGHTS_PER_CLUSTER;
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(u32) * totalIndices;
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(u32);
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_clusterIndicesBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = totalIndices;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_clusterIndicesBuf, &srvd, &m_clusterIndicesSrv)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
		uavd.Format = DXGI_FORMAT_UNKNOWN;
		uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavd.Buffer.NumElements = totalIndices;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_clusterIndicesBuf, &uavd, &m_clusterIndicesUav)))
			return false;
	}

	return true;
}

void CNativeLighting::UpdateCB(const SNativeLightingCB& cb)
{
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (SUCCEEDED(HW.pContext->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		CopyMemory(mapped.pData, &cb, sizeof(cb));
		HW.pContext->Unmap(m_cb, 0);
	}
}

void CNativeLighting::AccumulateSunCascadePCSS(
	CRenderGraph& rg,
	u32 cascadeIdx,
	ID3D11ShaderResourceView* smapSrv,
	u32 smapSize,
	const Fmatrix& mShadowViewToUVZ,
	const Fmatrix& mShadowPrevViewToUVZ,
	float cascadeBias,
	float cascadeWorldSize,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* stbnSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!ps_r4_native_graphics || !ps_r4_native_pcss || !smapSrv || !posSrv || !stbnSrv)
		return;
	if (!EnsureShaders() || !EnsureSizeResources(width, height))
		return;

	ID3D11ComputeShader* cs = m_csPcssSun[msaa ? 1 : 0];
	if (!cs)
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.mShadow = mShadowViewToUVZ;
	cb.mShadowPrev = mShadowPrevViewToUVZ;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	// Sun direction TOWARD sun in view space (-vSunDirView)
	cb.vSunDirView.set(-vc.vSunDirView.x, -vc.vSunDirView.y, -vc.vSunDirView.z, vc.bSunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, vc.fSunIntensity);
	cb.vPcssParams.set(float(cascadeIdx), float(smapSize), 1.15f, ps_r4_native_pcss_softness);
	const float vistaFlag = (cascadeIdx == 2u && ps_r4_native_far_shadows) ? 2.0f : (cascadeIdx > 0 ? 1.0f : 0.0f);
	cb.vPcssExtra.set(cascadeWorldSize, float(vc.frameIndex & 63u), vistaFlag, std::max(_abs(cascadeBias), 0.0008f));
	cb.vMisc.set(vc.isSVP ? 1.0f : 0.0f, msaa ? 1.0f : 0.0f, 0.0f, 0.0f);
	UpdateCB(cb);

	// Explicitly unbind active OM targets (rt_smap_depth DSV is still bound after draw_sun_cascade_smap!)
	ID3D11RenderTargetView* oldRtvs[8] = {};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8] = {};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	PIX_EVENT(NATIVE_PCSS_CASCADE);
	rg.Pass("NativePCSS_Cascade")
		.ReadSRV(posSrv)
		.ReadSRV(smapSrv)
		.ReadSRV(stbnSrv)
		.WriteUAV(m_pcssAccumUav)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[3] = { posSrv, smapSrv, stbnSrv };
			ID3D11SamplerState* smps[2] = { m_smpPointClamp, m_smpShadowCmp };
			ctx->CSSetShader(cs, nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, &m_cb);
			ctx->CSSetShaderResources(0, 3, srvs);
			ctx->CSSetSamplers(0, 2, smps);
			ctx->CSSetUnorderedAccessViews(0, 1, &m_pcssAccumUav, nullptr);
			ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		});

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto*& rtv : oldRtvs) SafeRelease(rtv);
	SafeRelease(oldDsv);

	m_pcssAnyCascade = true;
}

void CNativeLighting::FinalizePCSS(
	CRenderGraph& rg,
	ID3D11ShaderResourceView* posSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!m_pcssAnyCascade || !posSrv || !m_shadersReady || !m_pcssAccumSrv || !m_pcssResolvedUav)
		return;
	ID3D11ComputeShader* cs = m_csPcssDenoise[msaa ? 1 : 0];
	if (!cs)
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	SNativeLightingCB cb = {};
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_PCSS_DENOISE);
	rg.Pass("NativePCSS_Denoise")
		.ReadSRV(posSrv)
		.ReadSRV(m_pcssAccumSrv)
		.WriteUAV(m_pcssResolvedUav)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[2] = { posSrv, m_pcssAccumSrv };
			ctx->CSSetShader(cs, nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, &m_cb);
			ctx->CSSetShaderResources(0, 2, srvs);
			ctx->CSSetUnorderedAccessViews(0, 1, &m_pcssResolvedUav, nullptr);
			ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		});

	m_pcssBuiltThisFrame = true;
}

void CNativeLighting::ApplyPCSSToAccumulator(
	CRenderGraph& rg,
	ID3D11RenderTargetView* accumRtv,
	u32 width, u32 height)
{
	if (!m_pcssBuiltThisFrame || !accumRtv || !m_psPcssApply || !m_pcssResolvedSrv)
		return;

	SNativeLightingCB cb = {};
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vPcssParams.set(0.0f, 2048.0f, 1.15f, ps_r4_native_pcss_softness);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_PCSS_APPLY);
	rg.Pass("NativePCSS_Apply")
		.ReadSRV(m_pcssResolvedSrv)
		.WriteRTV(accumRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[1] = { m_pcssResolvedSrv };
			ID3D11SamplerState* smps[1] = { m_smpLinearClamp };
			DrawFullscreenPass(ctx, accumRtv, m_vsFullscreen, m_psPcssApply, m_cb,
				srvs, 1, smps, 1, m_blendMul, m_rsNoCull, m_dsDisable, width, height);
		});
}

void CNativeLighting::ApplyPBRLightingToScene(
	CRenderGraph& rg,
	ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	ID3D11ShaderResourceView* contactSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!ps_r4_native_graphics || (!ps_r4_native_pbr_lighting && ps_r4_native_foliage_sss <= 0.001f))
		return;
	if (!sceneRtv || !posSrv || !colorSrv || !EnsureShaders())
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	if (!vc.bSunActive)
		return;

	ID3D11PixelShader* ps = m_psPbrLighting[msaa ? 1 : 0];
	if (!ps)
		return;

	ID3D11ShaderResourceView* pcssSrv = m_pcssBuiltThisFrame ? m_pcssResolvedSrv : nullptr;

	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSunDirView.set(-vc.vSunDirView.x, -vc.vSunDirView.y, -vc.vSunDirView.z, 1.0f);
	// Clear-sky attenuation factor in vSunColor.w: overcast/rain suppresses direct sun GGX & backlit foliage glow
	const float clearSkyFactor = clampr(1.0f - vc.fRainDensity * 1.4f, 0.0f, 1.0f) * clampr(vc.fSunIntensity * 1.25f, 0.0f, 1.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, clearSkyFactor);
	cb.vPbrParams.set(ps_r4_native_pbr_lighting ? 1.0f : 0.0f, ps_r4_native_foliage_sss, ps_r4_native_pom_strength, 45.0f);
	cb.vMisc.set(vc.isSVP ? 1.0f : 0.0f, msaa ? 1.0f : 0.0f, contactSrv ? 1.0f : 0.0f, pcssSrv ? 1.0f : 0.0f);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_PBR_GGX_FOLIAGE);
	rg.Pass("NativePBR_GGX_Foliage")
		.ReadSRV(posSrv)
		.ReadSRV(colorSrv)
		.ReadSRV(pcssSrv)
		.ReadSRV(contactSrv)
		.WriteRTV(sceneRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			// If PCSS wasn't built this frame, bind contactSrv or null; shader gates by vMisc.w
			ID3D11ShaderResourceView* srvs[4] = { posSrv, colorSrv, pcssSrv ? pcssSrv : contactSrv, contactSrv };
			ID3D11SamplerState* smps[1] = { m_smpLinearClamp };
			DrawFullscreenPass(ctx, sceneRtv, m_vsFullscreen, ps, m_cb,
				srvs, 4, smps, 1, m_blendAdd, m_rsNoCull, m_dsDisable, width, height);
		});
}

void CNativeLighting::BuildLightClusters(
	CRenderGraph& rg,
	const SNativeClusterLightGPU* lights,
	u32 lightCount,
	u32 width, u32 height)
{
	m_clustersBuiltThisFrame = false;
	m_clusterLightCount = 0;

	if (!ps_r4_native_graphics || !ps_r4_clustered_lights || !lights || lightCount == 0)
		return;
	if (!EnsureShaders() || !m_csLightCull || !EnsureClusterResources())
		return;

	const u32 count = std::min(lightCount, MAX_CLUSTER_LIGHTS);
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (FAILED(HW.pContext->Map(m_clusterLightsBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return;
	CopyMemory(mapped.pData, lights, sizeof(SNativeClusterLightGPU) * count);
	HW.pContext->Unmap(m_clusterLightsBuf, 0);

	const SRenderViewContext& vc = rg.GetViewContext();
	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);

	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(count));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);
	UpdateCB(cb);

	if (m_clusterForwardCb)
	{
		D3D11_MAPPED_SUBRESOURCE fmapped = {};
		if (SUCCEEDED(HW.pContext->Map(m_clusterForwardCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &fmapped)))
		{
			Fvector4 fwdData[2] = { cb.vClusterParams, cb.vClusterDepth };
			CopyMemory(fmapped.pData, fwdData, sizeof(fwdData));
			HW.pContext->Unmap(m_clusterForwardCb, 0);
		}
	}

	PIX_EVENT(NATIVE_CLUSTER_LIGHT_CULL);
	rg.Pass("NativeCluster_Cull")
		.ReadSRV(m_clusterLightsSrv)
		.WriteUAV(m_clusterGridUav)
		.WriteUAV(m_clusterIndicesUav)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[1] = { m_clusterLightsSrv };
			ID3D11UnorderedAccessView* uavs[2] = { m_clusterGridUav, m_clusterIndicesUav };
			ctx->CSSetShader(m_csLightCull, nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, &m_cb);
			ctx->CSSetShaderResources(0, 1, srvs);
			ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
			ctx->Dispatch(CLUSTER_GRID_X / 4, (CLUSTER_GRID_Y + 3) / 4, CLUSTER_GRID_Z / 4);
		});

	m_clusterLightCount = count;
	m_clustersBuiltThisFrame = true;
}

void CNativeLighting::AccumulateShadowedLightsPBR(
	CRenderGraph& rg,
	const SNativeShadowedLightGPU* lights,
	u32 lightCount,
	ID3D11ShaderResourceView* atlasSrv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	ID3D11ShaderResourceView* stbnSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!ps_r4_native_graphics || !ps_r4_native_pbr_lighting || !lights || lightCount == 0)
		return;
	if (!atlasSrv || !posSrv || !colorSrv || !stbnSrv)
		return;
	if (!EnsureShaders() || !EnsureSizeResources(width, height))
		return;

	ID3D11ComputeShader* cs = m_csShadowedLightsPbr[msaa ? 1 : 0];
	if (!cs || !m_shadowedLightsBuf || !m_shadowedLightsSrv || !m_shadowedSpecUav)
		return;

	const u32 count = std::min(lightCount, MAX_SHADOWED_LIGHTS_PER_BATCH);
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (FAILED(HW.pContext->Map(m_shadowedLightsBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return;
	CopyMemory(mapped.pData, lights, sizeof(SNativeShadowedLightGPU) * count);
	HW.pContext->Unmap(m_shadowedLightsBuf, 0);

	const SRenderViewContext& vc = rg.GetViewContext();
	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vPcssParams.set(float(m_shadowedBatchCount), float(RImplementation.o.smapsize), 1.0f, ps_r4_native_pcss_softness);
	cb.vPcssExtra.set(0.0f, float(vc.frameIndex & 63u), 0.0f, 0.0f);
	cb.vClusterParams.set(0.0f, 0.0f, 0.0f, float(count));
	UpdateCB(cb);

	// Unbind OM targets temporarily so rt_smap_depth DSV never conflicts with tShadowAtlas SRV
	ID3D11RenderTargetView* oldRtvs[8] = {};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8] = {};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	PIX_EVENT(NATIVE_SHADOWED_LIGHTS_PBR);
	rg.Pass("NativeShadowedLights_PBR")
		.ReadSRV(posSrv)
		.ReadSRV(colorSrv)
		.ReadSRV(atlasSrv)
		.ReadSRV(stbnSrv)
		.ReadSRV(m_shadowedLightsSrv)
		.WriteUAV(m_shadowedSpecUav)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[5] = { posSrv, colorSrv, atlasSrv, stbnSrv, m_shadowedLightsSrv };
			ID3D11SamplerState* smps[2] = { m_smpPointClamp, m_smpShadowCmp };
			ctx->CSSetShader(cs, nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, &m_cb);
			ctx->CSSetShaderResources(0, 5, srvs);
			ctx->CSSetSamplers(0, 2, smps);
			ctx->CSSetUnorderedAccessViews(0, 1, &m_shadowedSpecUav, nullptr);
			ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		});

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto*& rtv : oldRtvs) SafeRelease(rtv);
	SafeRelease(oldDsv);

	++m_shadowedBatchCount;
}

void CNativeLighting::ApplyClusteredLightingToScene(
	CRenderGraph& rg,
	ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!m_clustersBuiltThisFrame || m_clusterLightCount == 0 || !sceneRtv || !posSrv || !colorSrv)
		return;
	ID3D11PixelShader* ps = m_psClusteredLighting[msaa ? 1 : 0];
	if (!ps)
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);

	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(m_clusterLightCount));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_CLUSTER_LIGHT_APPLY);
	rg.Pass("NativeCluster_Apply")
		.ReadSRV(posSrv)
		.ReadSRV(colorSrv)
		.ReadSRV(m_clusterLightsSrv)
		.ReadSRV(m_clusterGridSrv)
		.ReadSRV(m_clusterIndicesSrv)
		.WriteRTV(sceneRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[5] = { posSrv, colorSrv, m_clusterLightsSrv, m_clusterGridSrv, m_clusterIndicesSrv };
			ID3D11SamplerState* smps[1] = { m_smpPointClamp };
			DrawFullscreenPass(ctx, sceneRtv, m_vsFullscreen, ps, m_cb,
				srvs, 5, smps, 1, m_blendAdd, m_rsNoCull, m_dsDisable, width, height);
		});
}

void CNativeLighting::ApplyPOMReliefToScene(
	CRenderGraph& rg,
	ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	ID3D11ShaderResourceView* hizSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!ps_r4_native_graphics || !ps_r4_native_pom || ps_r4_native_pom_strength <= 0.001f)
		return;
	if (!sceneRtv || !posSrv || !colorSrv || !hizSrv || !EnsureShaders())
		return;

	ID3D11PixelShader* ps = m_psPomRelief[msaa ? 1 : 0];
	if (!ps)
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	if (!vc.bSunActive)
		return;

	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSunDirView.set(-vc.vSunDirView.x, -vc.vSunDirView.y, -vc.vSunDirView.z, 1.0f);
	// Clear-sky attenuation factor in vSunColor.w: overcast/rain suppresses direct sun GGX & backlit foliage glow
	const float clearSkyFactor = clampr(1.0f - vc.fRainDensity * 1.4f, 0.0f, 1.0f) * clampr(vc.fSunIntensity * 1.25f, 0.0f, 1.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, clearSkyFactor);
	cb.vPbrParams.set(0.0f, 0.0f, ps_r4_native_pom_strength, 45.0f);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_POM_RELIEF);
	rg.Pass("NativePOM_Relief")
		.ReadSRV(posSrv)
		.ReadSRV(colorSrv)
		.ReadSRV(hizSrv)
		.WriteRTV(sceneRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[3] = { posSrv, colorSrv, hizSrv };
			ID3D11SamplerState* smps[1] = { m_smpLinearClamp };
			DrawFullscreenPass(ctx, sceneRtv, m_vsFullscreen, ps, m_cb,
				srvs, 3, smps, 1, m_blendMul, m_rsNoCull, m_dsDisable, width, height);
		});
}

bool CNativeLighting::ApplyFusedSceneComposite(
	CRenderGraph& rg,
	ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	ID3D11ShaderResourceView* contactSrv,
	ID3D11ShaderResourceView* ssrSrv,
	ID3D11ShaderResourceView* gtaoSrv,
	ID3D11ShaderResourceView* puddleMaskSrv,
	bool enablePBR,
	bool enableClustered,
	bool enablePOM,
	u32 width, u32 height,
	bool msaa)
{
	if (!ps_r4_native_graphics || !sceneRtv || !posSrv || !colorSrv || !EnsureShaders())
		return false;

	ID3D11PixelShader* ps = m_psSceneComposite[msaa ? 1 : 0];
	if (!ps || !m_blendComposite)
		return false;

	const SRenderViewContext& vc = rg.GetViewContext();
	const bool wantSSR = (ssrSrv != nullptr);
	const bool wantPBR = enablePBR && vc.bSunActive && (ps_r4_native_pbr_lighting || ps_r4_native_foliage_sss > 0.001f);
	const bool wantCluster = enableClustered && m_clustersBuiltThisFrame && m_clusterLightCount > 0 &&
		m_clusterLightsSrv && m_clusterGridSrv && m_clusterIndicesSrv;
	const bool wantPOM = enablePOM && vc.bSunActive && ps_r4_native_pom && ps_r4_native_pom_strength > 0.001f;
	const bool wantNightContact = (!vc.bSunActive && contactSrv != nullptr && !vc.isSVP);
	const bool wantShadowedPBR = (!vc.isSVP && m_shadowedBatchCount > 0 && m_shadowedSpecSrv != nullptr && ps_r4_native_pbr_lighting);

	if (!wantSSR && !wantPBR && !wantCluster && !wantPOM && !wantNightContact && !wantShadowedPBR)
		return true;

	ID3D11ShaderResourceView* pcssSrv = m_pcssBuiltThisFrame ? m_pcssResolvedSrv : nullptr;

	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);
	const float clearSkyFactor = clampr(1.0f - vc.fRainDensity * 1.4f, 0.0f, 1.0f) * clampr(vc.fSunIntensity * 1.25f, 0.0f, 1.0f);

	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSunDirView.set(-vc.vSunDirView.x, -vc.vSunDirView.y, -vc.vSunDirView.z, vc.bSunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, clearSkyFactor);
	cb.vPcssParams.set(0.0f, 0.0f, wantShadowedPBR ? 1.0f : 0.0f, 0.0f);
	cb.vPcssExtra.set(0.0f, 0.0f, puddleMaskSrv ? 1.0f : 0.0f, gtaoSrv ? 1.0f : 0.0f);
	cb.vPbrParams.set(ps_r4_native_pbr_lighting ? 1.0f : 0.0f, ps_r4_native_foliage_sss, ps_r4_native_pom_strength, 45.0f);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(m_clusterLightCount));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);
	cb.vMisc.set(vc.isSVP ? 1.0f : 0.0f, msaa ? 1.0f : 0.0f, contactSrv ? 1.0f : 0.0f, pcssSrv ? 1.0f : 0.0f);
	cb.vCompositeFlags.set(wantSSR ? 1.0f : 0.0f, wantPBR ? 1.0f : 0.0f, wantCluster ? 1.0f : 0.0f, (wantPOM || wantNightContact) ? 1.0f : 0.0f);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_SCENE_COMPOSITE_FUSED);
	rg.Pass("NativeSceneComposite_Fused")
		.ReadSRV(posSrv)
		.ReadSRV(colorSrv)
		.ReadSRV(pcssSrv)
		.ReadSRV(contactSrv)
		.ReadSRV(wantCluster ? m_clusterLightsSrv : nullptr)
		.ReadSRV(wantCluster ? m_clusterGridSrv : nullptr)
		.ReadSRV(wantCluster ? m_clusterIndicesSrv : nullptr)
		.ReadSRV(ssrSrv)
		.ReadSRV(gtaoSrv)
		.ReadSRV(wantShadowedPBR ? m_shadowedSpecSrv : nullptr)
		.ReadSRV(puddleMaskSrv)
		.WriteRTV(sceneRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[11] = {
				posSrv,
				colorSrv,
				pcssSrv,
				contactSrv,
				wantCluster ? m_clusterLightsSrv : nullptr,
				wantCluster ? m_clusterGridSrv : nullptr,
				wantCluster ? m_clusterIndicesSrv : nullptr,
				ssrSrv,
				gtaoSrv,
				wantShadowedPBR ? m_shadowedSpecSrv : nullptr,
				puddleMaskSrv
			};
			ID3D11SamplerState* smps[1] = { m_smpLinearClamp };
			DrawFullscreenPass(ctx, sceneRtv, m_vsFullscreen, ps, m_cb,
				srvs, 11, smps, 1, m_blendComposite, m_rsNoCull, m_dsDisable, width, height);
		});

	return true;
}

void CNativeLighting::ApplyForwardParticleLighting(
	CRenderGraph& rg,
	ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* preForwardSrv,
	ID3D11ShaderResourceView* postForwardSrv,
	u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !ps_r4_clustered_lights || !m_clustersBuiltThisFrame || m_clusterLightCount == 0)
		return;
	if (!sceneRtv || !posSrv || !preForwardSrv || !postForwardSrv || !m_psForwardLights ||
		!m_clusterLightsSrv || !m_clusterGridSrv || !m_clusterIndicesSrv)
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);

	SNativeLightingCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(m_clusterLightCount));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);
	UpdateCB(cb);

	PIX_EVENT(NATIVE_FORWARD_PARTICLE_LIGHTS);
	rg.Pass("NativeForward_Particles")
		.ReadSRV(posSrv)
		.ReadSRV(preForwardSrv)
		.ReadSRV(postForwardSrv)
		.ReadSRV(m_clusterLightsSrv)
		.ReadSRV(m_clusterGridSrv)
		.ReadSRV(m_clusterIndicesSrv)
		.WriteRTV(sceneRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ID3D11ShaderResourceView* srvs[6] = {
				posSrv, preForwardSrv, postForwardSrv,
				m_clusterLightsSrv, m_clusterGridSrv, m_clusterIndicesSrv
			};
			ID3D11SamplerState* smps[1] = { m_smpPointClamp };
			DrawFullscreenPass(ctx, sceneRtv, m_vsFullscreen, m_psForwardLights, m_cb,
				srvs, 6, smps, 1, m_blendAdd, m_rsNoCull, m_dsDisable, width, height);
		});
}
