#include "stdafx.h"
#include "r5_native_lighting.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRender/xrRender_console.h"
#include <cmath>

extern int ps_r4_native_graphics;
extern int ps_r4_clustered_lights;

void CNativeLighting::Destroy()
{
	m_clusterLightsBuf.Destroy();
	m_clusterGridBuf.Destroy();
	m_clusterIndicesBuf.Destroy();

	m_vsFullscreen.reset();
	m_csLightCull.reset();
	m_psForwardLights.reset();

	m_shadersAttempted = false;
	m_shadersReady = false;
	BeginFrame();
}

void CNativeLighting::BeginFrame()
{
	m_clustersBuiltThisFrame = false;
	m_clusterLightCount = 0;
}

bool CNativeLighting::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted)
		return false;
	m_shadersAttempted = true;

	using xrDX12::EShaderStage;
	using xrDX12::NativePass::CompileShader;
	m_vsFullscreen    = CompileShader("native_apply.vs", EShaderStage::Vertex);
	m_csLightCull     = CompileShader("native_light_cull.cs", EShaderStage::Compute);
	m_psForwardLights = CompileShader("native_forward_lights.ps", EShaderStage::Pixel);

	m_shadersReady = (m_vsFullscreen && m_csLightCull && m_psForwardLights);
	if (m_shadersReady)
		Msg("* [DX12 NativeLighting] Compute Clustered & Forward+ Particle Lighting initialized.");
	return m_shadersReady;
}

bool CNativeLighting::EnsureClusterResources()
{
	if (m_clusterLightsBuf.IsValid() && m_clusterGridBuf.IsValid() && m_clusterIndicesBuf.IsValid())
		return true;

	return m_clusterLightsBuf.CreateStructured("r5_cl_lights", MAX_CLUSTER_LIGHTS, sizeof(SNativeClusterLightGPU), false) &&
		m_clusterGridBuf.CreateStructured("r5_cl_grid", CLUSTER_COUNT, sizeof(u32) * 2, true) &&
		m_clusterIndicesBuf.CreateStructured("r5_cl_idx", CLUSTER_COUNT * MAX_LIGHTS_PER_CLUSTER, sizeof(u32), true);
}

void CNativeLighting::BuildLightClusters(
	const SR5ViewContext& vc, const SNativeClusterLightGPU* lights, u32 lightCount, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_CLUSTER_LIGHT_CULL);
	m_clustersBuiltThisFrame = false;
	m_clusterLightCount = 0;

	if (!ps_r4_native_graphics || !ps_r4_clustered_lights || !lights || lightCount == 0)
		return;
	if (!EnsureShaders() || !m_csLightCull || !EnsureClusterResources())
		return;

	const u32 count = std::min(lightCount, MAX_CLUSTER_LIGHTS);
	auto& dev = xrDX12::CDx12Device::Instance();
	m_clusterLightsBuf.UploadData(dev.GetCommandList(), dev.GetFrameIndex(), lights, sizeof(SNativeClusterLightGPU) * count);

	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);

	SNativeLightingCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(count));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[1] = { SSrvBind::FromBuffer(m_clusterLightsBuf) };
	const SUavBind uavs[2] = { SUavBind::FromBuffer(m_clusterGridBuf), SUavBind::FromBuffer(m_clusterIndicesBuf) };
	DispatchCS(m_csLightCull.get(), cbSlice, {}, srvs, 1, uavs, 2, nullptr, 0,
		CLUSTER_GRID_X / 4u, (CLUSTER_GRID_Y + 3u) / 4u, CLUSTER_GRID_Z / 4u);

	m_clusterLightCount = count;
	m_clustersBuiltThisFrame = true;
}

void CNativeLighting::ApplyForwardParticleLighting(
	const SR5ViewContext& vc,
	xrDX12::CDx12RenderTarget* sceneRt,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* preForwardRt,
	xrDX12::CDx12RenderTarget* postForwardRt,
	u32 width, u32 height)
{
	PIX_EVENT(NATIVE_FORWARD_PARTICLE_LIGHTS);
	if (!ps_r4_native_graphics || !ps_r4_clustered_lights || !m_clustersBuiltThisFrame || m_clusterLightCount == 0)
		return;
	if (!sceneRt || !posRt || !preForwardRt || !postForwardRt || !m_psForwardLights || !m_clusterLightsBuf.IsValid())
		return;

	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);

	SNativeLightingCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(m_clusterLightCount));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[6] = {
		SSrvBind::FromRT(posRt),
		SSrvBind::FromRT(preForwardRt),
		SSrvBind::FromRT(postForwardRt),
		SSrvBind::FromBuffer(m_clusterLightsBuf),
		SSrvBind::FromBuffer(m_clusterGridBuf),
		SSrvBind::FromBuffer(m_clusterIndicesBuf)
	};
	const xrDX12::SDescriptorIndex smps[1] = { SmpPointClamp() };
	xrDX12::CDx12RenderTarget* rts[1] = { sceneRt };
	DrawFullscreenPS(m_vsFullscreen.get(), m_psForwardLights.get(), cbSlice, {}, rts, 1, nullptr,
		width, height, srvs, 6, smps, 1, EBlendMode::Additive);
}
