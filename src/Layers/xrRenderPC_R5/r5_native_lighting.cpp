#include "stdafx.h"
#include "r5_native_lighting.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRender/xrRender_console.h"
#include <cmath>

extern int   ps_r4_native_graphics;
extern int   ps_r4_native_pcss;
extern float ps_r4_native_pcss_softness;
extern int   ps_r4_native_far_shadows;
extern int   ps_r4_native_pbr_lighting;
extern float ps_r4_native_foliage_sss;
extern int   ps_r4_native_pom;
extern float ps_r4_native_pom_strength;
extern int   ps_r4_clustered_lights;

void CNativeLighting::DestroySizeResources()
{
	m_pcssAccumTex.Destroy();
	m_pcssResolvedTex.Destroy();
	m_shadowedSpecTex.Destroy();
	m_width = m_height = 0;
}

void CNativeLighting::Destroy()
{
	DestroySizeResources();
	m_shadowedLightsBuf.Destroy();
	m_clusterLightsBuf.Destroy();
	m_clusterGridBuf.Destroy();
	m_clusterIndicesBuf.Destroy();

	m_vsFullscreen.reset();
	m_csPcssSun.reset();
	m_csPcssDenoise.reset();
	m_psPcssApply.reset();
	m_csLightCull.reset();
	m_psSceneComposite.reset();
	m_psForwardLights.reset();
	m_csShadowedLightsPbr.reset();

	m_shadersAttempted = false;
	m_shadersReady = false;
	BeginFrame();
}

void CNativeLighting::BeginFrame()
{
	m_pcssAnyCascade = false;
	m_pcssBuiltThisFrame = false;
	m_clustersBuiltThisFrame = false;
	m_clusterLightCount = 0;
	m_shadowedBatchCount = 0;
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
	m_vsFullscreen        = CompileShader("native_apply.vs", EShaderStage::Vertex);
	m_csPcssSun           = CompileShader("native_pcss_sun.cs", EShaderStage::Compute);
	m_csPcssDenoise       = CompileShader("native_pcss_denoise.cs", EShaderStage::Compute);
	m_psPcssApply         = CompileShader("native_pcss_apply.ps", EShaderStage::Pixel);
	m_csLightCull         = CompileShader("native_light_cull.cs", EShaderStage::Compute);
	m_psSceneComposite    = CompileShader("native_scene_composite.ps", EShaderStage::Pixel);
	m_psForwardLights     = CompileShader("native_forward_lights.ps", EShaderStage::Pixel);
	m_csShadowedLightsPbr = CompileShader("native_shadowed_lights_pbr.cs", EShaderStage::Compute);

	m_shadersReady = (m_vsFullscreen && m_csPcssSun && m_csPcssDenoise && m_psPcssApply && m_psSceneComposite);
	if (m_shadersReady)
		Msg("* [DX12 NativeLighting] Compute PCSS / GGX / Foliage / Clustered / Shadowed PBR initialized.");
	return m_shadersReady;
}

bool CNativeLighting::EnsureSizeResources(u32 width, u32 height)
{
	if (width == 0 || height == 0)
		return false;
	if (m_width == width && m_height == height && m_pcssAccumTex.IsValid() && m_pcssResolvedTex.IsValid())
		return true;

	DestroySizeResources();
	if (!m_pcssAccumTex.Create("r5_pcss_accum", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_pcssResolvedTex.Create("r5_pcss_res", width, height, DXGI_FORMAT_R8G8_UNORM, 1, true) ||
		!m_shadowedSpecTex.Create("r5_sh_spec", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
		return false;

	if (!m_shadowedLightsBuf.IsValid())
		m_shadowedLightsBuf.CreateStructured("r5_sh_lights", MAX_SHADOWED_LIGHTS_PER_BATCH, sizeof(SNativeShadowedLightGPU), false);

	m_width = width;
	m_height = height;
	return true;
}

bool CNativeLighting::EnsureClusterResources()
{
	if (m_clusterLightsBuf.IsValid() && m_clusterGridBuf.IsValid() && m_clusterIndicesBuf.IsValid())
		return true;

	return m_clusterLightsBuf.CreateStructured("r5_cl_lights", MAX_CLUSTER_LIGHTS, sizeof(SNativeClusterLightGPU), false) &&
		m_clusterGridBuf.CreateStructured("r5_cl_grid", CLUSTER_COUNT, sizeof(u32) * 2, true) &&
		m_clusterIndicesBuf.CreateStructured("r5_cl_idx", CLUSTER_COUNT * MAX_LIGHTS_PER_CLUSTER, sizeof(u32), true);
}

void CNativeLighting::AccumulateSunCascadePCSS(
	const SR5ViewContext& vc, u32 cascadeIdx, xrDX12::CDx12RenderTarget* smapRt, u32 smapSize,
	const Fmatrix& mShadowViewToUVZ, const Fmatrix& mShadowPrevViewToUVZ,
	float cascadeBias, float cascadeWorldSize,
	xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12NativeTexture3D& stbnTex,
	u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !ps_r4_native_pcss || !smapRt || !posRt || !stbnTex.IsValid())
		return;
	if (!EnsureShaders() || !EnsureSizeResources(width, height))
		return;

	SNativeLightingCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.mShadow = mShadowViewToUVZ;
	cb.mShadowPrev = mShadowPrevViewToUVZ;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSunDirView.set(-vc.vSunDirView.x, -vc.vSunDirView.y, -vc.vSunDirView.z, vc.sunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, vc.fSunIntensity);
	cb.vPcssParams.set(float(cascadeIdx), float(smapSize), 1.15f, ps_r4_native_pcss_softness);
	const float vistaFlag = (cascadeIdx == 2u && ps_r4_native_far_shadows) ? 2.0f : (cascadeIdx > 0 ? 1.0f : 0.0f);
	cb.vPcssExtra.set(cascadeWorldSize, float(vc.frameIndex & 63u), vistaFlag, std::max(_abs(cascadeBias), 0.0008f));
	cb.vMisc.set(vc.isSVP ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[3] = { SSrvBind::FromRT(posRt), SSrvBind::FromRT(smapRt), SSrvBind::FromTex3D(stbnTex) };
	const SUavBind uavs[1] = { SUavBind::FromTex2D(m_pcssAccumTex) };
	const xrDX12::SDescriptorIndex smps[2] = { SmpPointClamp(), SmpShadowCmp() };
	DispatchCS(m_csPcssSun.get(), cbSlice, {}, srvs, 3, uavs, 1, smps, 2, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

	m_pcssAnyCascade = true;
}

void CNativeLighting::FinalizePCSS(const SR5ViewContext& vc, xrDX12::CDx12RenderTarget* posRt, u32 width, u32 height)
{
	if (!m_pcssAnyCascade || !posRt || !m_shadersReady || !m_pcssAccumTex.IsValid())
		return;

	SNativeLightingCB cb{};
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[2] = { SSrvBind::FromRT(posRt), SSrvBind::FromTex2D(m_pcssAccumTex) };
	const SUavBind uavs[1] = { SUavBind::FromTex2D(m_pcssResolvedTex) };
	DispatchCS(m_csPcssDenoise.get(), cbSlice, {}, srvs, 2, uavs, 1, nullptr, 0, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

	m_pcssBuiltThisFrame = true;
}

void CNativeLighting::ApplyPCSSToAccumulator(xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	if (!m_pcssBuiltThisFrame || !accumRt || !m_psPcssApply || !m_pcssResolvedTex.IsValid())
		return;

	SNativeLightingCB cb{};
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vPcssParams.set(0.0f, 2048.0f, 1.15f, ps_r4_native_pcss_softness);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[1] = { SSrvBind::FromTex2D(m_pcssResolvedTex) };
	const xrDX12::SDescriptorIndex smps[1] = { SmpLinearClamp() };
	xrDX12::CDx12RenderTarget* rts[1] = { accumRt };
	DrawFullscreenPS(m_vsFullscreen.get(), m_psPcssApply.get(), cbSlice, {}, rts, 1, nullptr,
		width, height, srvs, 1, smps, 1, EBlendMode::Multiply);
}

void CNativeLighting::BuildLightClusters(
	const SR5ViewContext& vc, const SNativeClusterLightGPU* lights, u32 lightCount, u32 width, u32 height)
{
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

void CNativeLighting::AccumulateShadowedLightsPBR(
	const SR5ViewContext& vc, const SNativeShadowedLightGPU* lights, u32 lightCount,
	xrDX12::CDx12RenderTarget* atlasRt, xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* colorRt,
	xrDX12::CDx12NativeTexture3D& stbnTex, u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !ps_r4_native_pbr_lighting || !lights || lightCount == 0)
		return;
	if (!atlasRt || !posRt || !colorRt || !stbnTex.IsValid())
		return;
	if (!EnsureShaders() || !m_csShadowedLightsPbr || !EnsureSizeResources(width, height))
		return;

	const u32 count = std::min(lightCount, MAX_SHADOWED_LIGHTS_PER_BATCH);
	auto& dev = xrDX12::CDx12Device::Instance();
	m_shadowedLightsBuf.UploadData(dev.GetCommandList(), dev.GetFrameIndex(), lights, sizeof(SNativeShadowedLightGPU) * count);

	SNativeLightingCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vPcssParams.set(float(m_shadowedBatchCount), float(RImplementation.o.smapsize), 1.0f, ps_r4_native_pcss_softness);
	cb.vPcssExtra.set(0.0f, float(vc.frameIndex & 63u), 0.0f, 0.0f);
	cb.vClusterParams.set(0.0f, 0.0f, 0.0f, float(count));

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[5] = {
		SSrvBind::FromRT(posRt), SSrvBind::FromRT(colorRt), SSrvBind::FromRT(atlasRt),
		SSrvBind::FromTex3D(stbnTex), SSrvBind::FromBuffer(m_shadowedLightsBuf)
	};
	const SUavBind uavs[1] = { SUavBind::FromTex2D(m_shadowedSpecTex) };
	const xrDX12::SDescriptorIndex smps[2] = { SmpPointClamp(), SmpShadowCmp() };
	DispatchCS(m_csShadowedLightsPbr.get(), cbSlice, {}, srvs, 5, uavs, 1, smps, 2, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

	++m_shadowedBatchCount;
}

bool CNativeLighting::ApplyFusedSceneComposite(
	const SR5ViewContext& vc,
	xrDX12::CDx12RenderTarget* sceneRt,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colorRt,
	const xrDX12::NativePass::SSrvBind& contactSrv,
	const xrDX12::NativePass::SSrvBind& ssrSrv,
	const xrDX12::NativePass::SSrvBind& gtaoSrv,
	bool enablePBR, bool enableClustered, bool enablePOM,
	u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !sceneRt || !posRt || !colorRt || !EnsureShaders() || !m_psSceneComposite)
		return false;

	const bool wantSSR = ssrSrv.srv.IsValid();
	const bool wantPBR = enablePBR && vc.sunActive && (ps_r4_native_pbr_lighting || ps_r4_native_foliage_sss > 0.001f);
	const bool wantCluster = enableClustered && m_clustersBuiltThisFrame && m_clusterLightCount > 0 && m_clusterLightsBuf.IsValid();
	const bool wantPOM = enablePOM && vc.sunActive && ps_r4_native_pom && ps_r4_native_pom_strength > 0.001f;
	const bool wantNightContact = (!vc.sunActive && contactSrv.srv.IsValid() && !vc.isSVP);
	const bool wantShadowedPBR = (!vc.isSVP && m_shadowedBatchCount > 0 && m_shadowedSpecTex.IsValid() && ps_r4_native_pbr_lighting);

	if (!wantSSR && !wantPBR && !wantCluster && !wantPOM && !wantNightContact && !wantShadowedPBR)
		return true;

	using namespace xrDX12::NativePass;
	const SSrvBind pcssSrv = m_pcssBuiltThisFrame ? SSrvBind::FromTex2D(m_pcssResolvedTex) : SSrvBind::Null();

	const float zNear = std::max(vc.zNear, 0.2f);
	const float zFar = 200.0f;
	const float logScale = float(CLUSTER_GRID_Z) / std::log(zFar / zNear);
	const float logBias = -float(CLUSTER_GRID_Z) * std::log(zNear) / std::log(zFar / zNear);
	const float clearSkyFactor = clampr(1.0f - vc.fRainDensity * 1.4f, 0.0f, 1.0f) * clampr(vc.fSunIntensity * 1.25f, 0.0f, 1.0f);

	SNativeLightingCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSunDirView.set(-vc.vSunDirView.x, -vc.vSunDirView.y, -vc.vSunDirView.z, vc.sunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, clearSkyFactor);
	cb.vPcssParams.set(0.0f, 0.0f, wantShadowedPBR ? 1.0f : 0.0f, 0.0f);
	cb.vPcssExtra.set(0.0f, 0.0f, 0.0f, gtaoSrv.srv.IsValid() ? 1.0f : 0.0f);
	cb.vPbrParams.set(ps_r4_native_pbr_lighting ? 1.0f : 0.0f, ps_r4_native_foliage_sss, ps_r4_native_pom_strength, 45.0f);
	cb.vClusterParams.set(float(CLUSTER_GRID_X), float(CLUSTER_GRID_Y), float(CLUSTER_GRID_Z), float(m_clusterLightCount));
	cb.vClusterDepth.set(zNear, zFar, logScale, logBias);
	cb.vMisc.set(vc.isSVP ? 1.0f : 0.0f, 0.0f, contactSrv.srv.IsValid() ? 1.0f : 0.0f, pcssSrv.srv.IsValid() ? 1.0f : 0.0f);
	cb.vCompositeFlags.set(wantSSR ? 1.0f : 0.0f, wantPBR ? 1.0f : 0.0f, wantCluster ? 1.0f : 0.0f, (wantPOM || wantNightContact) ? 1.0f : 0.0f);

	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[10] = {
		SSrvBind::FromRT(posRt),
		SSrvBind::FromRT(colorRt),
		pcssSrv,
		contactSrv,
		wantCluster ? SSrvBind::FromBuffer(m_clusterLightsBuf) : SSrvBind::Null(),
		wantCluster ? SSrvBind::FromBuffer(m_clusterGridBuf) : SSrvBind::Null(),
		wantCluster ? SSrvBind::FromBuffer(m_clusterIndicesBuf) : SSrvBind::Null(),
		ssrSrv,
		gtaoSrv,
		wantShadowedPBR ? SSrvBind::FromTex2D(m_shadowedSpecTex) : SSrvBind::Null()
	};
	const xrDX12::SDescriptorIndex smps[1] = { SmpLinearClamp() };
	xrDX12::CDx12RenderTarget* rts[1] = { sceneRt };
	DrawFullscreenPS(m_vsFullscreen.get(), m_psSceneComposite.get(), cbSlice, {}, rts, 1, nullptr,
		width, height, srvs, 10, smps, 1, EBlendMode::BeerLambert);
	return true;
}

void CNativeLighting::ApplyForwardParticleLighting(
	const SR5ViewContext& vc,
	xrDX12::CDx12RenderTarget* sceneRt,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* preForwardRt,
	xrDX12::CDx12RenderTarget* postForwardRt,
	u32 width, u32 height)
{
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
