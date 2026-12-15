#include "stdafx.h"
#include "r4_native_lighting.h"
#include "r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"
#include <d3dcompiler.h>

extern int ps_r4_native_graphics;
extern int ps_r4_clustered_lights;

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

	bool CompileShaderFromGamedata(LPCSTR relPath, LPCSTR target, ID3DBlob** outBlob)
	{
		return CDX11ShaderCache::Instance().CompileOrLoadFromFile(
			relPath, "main", target, nullptr, CDX11ShaderCache::kNativeFastFlags, outBlob, "NativeLighting");
	}

	ID3D11ComputeShader* CreateCS(LPCSTR relPath)
	{
		ID3DBlob* blob = nullptr;
		if (!CompileShaderFromGamedata(relPath, "cs_5_0", &blob))
			return nullptr;
		ID3D11ComputeShader* cs = nullptr;
		HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs);
		SafeRelease(blob);
		return cs;
	}

	ID3D11PixelShader* CreatePS(LPCSTR relPath)
	{
		ID3DBlob* blob = nullptr;
		if (!CompileShaderFromGamedata(relPath, "ps_5_0", &blob))
			return nullptr;
		ID3D11PixelShader* ps = nullptr;
		HW.pDevice->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps);
		SafeRelease(blob);
		return ps;
	}

	ID3D11VertexShader* CreateVS(LPCSTR relPath)
	{
		ID3DBlob* blob = nullptr;
		if (!CompileShaderFromGamedata(relPath, "vs_5_0", &blob))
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
	m_clustersBuiltThisFrame = false;
	m_clusterLightCount = 0;
}

void CNativeLighting::DestroyShaders()
{
	SafeRelease(m_vsFullscreen);
	SafeRelease(m_csLightCull);
	SafeRelease(m_psForwardLights);

	SafeRelease(m_cb);
	SafeRelease(m_clusterForwardCb);
	SafeRelease(m_smpPointClamp);
	SafeRelease(m_blendAdd);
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

	m_shadersAttempted = false;
	m_shadersReady = false;
}

void CNativeLighting::Destroy()
{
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
	m_csLightCull = CreateCS("r3\\native_light_cull.cs");
	m_psForwardLights = CreatePS("r3\\native_forward_lights.ps");

	m_shadersReady = (m_vsFullscreen && m_csLightCull && m_psForwardLights);
	if (m_shadersReady)
		Msg("* [NativeLighting] DX11 Compute Clustered / Forward+ Particle Lighting initialized.");
	return m_shadersReady;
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
