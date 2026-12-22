#include "stdafx.h"
#include "r5_volumetric_froxels.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRender/light.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include <algorithm>

void CVolumetricFroxels::ReleaseVolumeResources()
{
	m_mediaTex.Destroy();
	m_sunVisTex.Destroy();
	m_spotAccumTex.Destroy();
	m_lightTex[0].Destroy();
	m_lightTex[1].Destroy();
	m_integratedTex.Destroy();
	m_gridW = m_gridH = m_gridD = 0;
	m_currentQuality = -1;
	m_historyValid = false;
}

void CVolumetricFroxels::Destroy()
{
	ReleaseVolumeResources();
	m_csSunShadow.reset();
	m_csSpotShadow.reset();
	m_csInject.reset();
	m_csLight.reset();
	m_csIntegrate.reset();
	m_vsApply.reset();
	m_psApply.reset();
	m_lightBuf.Destroy();
	m_shadowSpotBuf.Destroy();
	m_shadersReady = false;
	m_initAttempted = false;
	m_frameActive = false;
	m_volumeReadyThisFrame = false;
}

bool CVolumetricFroxels::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_initAttempted)
		return false;
	m_initAttempted = true;

	using xrDX12::EShaderStage;
	using xrDX12::NativePass::CompileShader;
	m_csSunShadow  = CompileShader("froxel_sun_shadow.cs", EShaderStage::Compute);
	m_csSpotShadow = CompileShader("froxel_spot_shadow.cs", EShaderStage::Compute);
	m_csInject     = CompileShader("froxel_inject.cs", EShaderStage::Compute);
	m_csLight      = CompileShader("froxel_light.cs", EShaderStage::Compute);
	m_csIntegrate  = CompileShader("froxel_integrate.cs", EShaderStage::Compute);
	m_vsApply      = CompileShader("froxel_apply.vs", EShaderStage::Vertex);
	m_psApply      = CompileShader("froxel_apply.ps", EShaderStage::Pixel);

	if (!m_csSunShadow || !m_csSpotShadow || !m_csInject || !m_csLight || !m_csIntegrate || !m_vsApply || !m_psApply)
		return false;

	if (!m_lightBuf.CreateStructured("r5_froxel_lights", MAX_DYNAMIC_LIGHTS, sizeof(SFroxelLightGPU), false) ||
		!m_shadowSpotBuf.CreateStructured("r5_froxel_spots", MAX_SHADOW_SPOTS, sizeof(SFroxelShadowSpotGPU), false))
		return false;

	m_shadersReady = true;
	Msg("* [DX12 FROXEL] Native Compute 3D Froxel Volumetric Fog initialized.");
	return true;
}

bool CVolumetricFroxels::EnsureVolumeResources(int quality)
{
	quality = clampr(quality, 0, 2);
	if (m_currentQuality == quality && m_gridW > 0)
		return true;

	ReleaseVolumeResources();

	static const u32 kGridSizes[3][3] = {
		{ 128, 72, 48 },
		{ 160, 90, 64 },
		{ 240, 135, 96 },
	};

	const u32 w = kGridSizes[quality][0];
	const u32 h = kGridSizes[quality][1];
	const u32 d = kGridSizes[quality][2];

	if (!m_mediaTex.Create("r5_frx_media", w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
		!m_sunVisTex.Create("r5_frx_sunvis", w, h, d, DXGI_FORMAT_R8_UNORM, true) ||
		!m_spotAccumTex.Create("r5_frx_spot", w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
		!m_lightTex[0].Create("r5_frx_l0", w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
		!m_lightTex[1].Create("r5_frx_l1", w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
		!m_integratedTex.Create("r5_frx_int", w, h, d, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
	{
		ReleaseVolumeResources();
		return false;
	}

	if (auto* cmd = xrDX12::CDx12Device::Instance().GetCommandList())
	{
		m_mediaTex.ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
		m_sunVisTex.ClearUavFloat(cmd, 1.f, 1.f, 1.f, 1.f);
		m_spotAccumTex.ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
		m_lightTex[0].ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
		m_lightTex[1].ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
		m_integratedTex.ClearUavFloat(cmd, 0.f, 0.f, 0.f, 1.f);
	}

	m_gridW = w; m_gridH = h; m_gridD = d;
	m_currentQuality = quality;
	m_historyValid = false;
	Msg("* [DX12 FROXEL] Allocated 3D froxel grid %ux%ux%u (quality=%d).", w, h, d, quality);
	return true;
}

void CVolumetricFroxels::BeginFrame(const SR5ViewContext& vc, bool sunEnabled)
{
	m_frameActive = false;
	m_volumeReadyThisFrame = false;
	m_collectedLights.clear();

	if (!ps_r4_native_graphics || !ps_r4_volumetric_froxels || vc.isSVP)
		return;
	if (!EnsureShaders() || !EnsureVolumeResources(ps_r4_volumetric_quality))
		return;

	if (m_historyValid && m_prevCamPos.distance_to_sqr(vc.vCameraPos) > 625.0f)
		m_historyValid = false;
	m_prevCamPos = vc.vCameraPos;

	m_cbData.mViewProj = vc.mViewProj;
	m_cbData.mInvViewProj = vc.mInvViewProj;
	m_cbData.mPrevViewProj = m_historyValid ? m_prevViewProj : vc.mViewProj;
	m_cbData.mSunCascadeXform = Fidentity;

	const float zNear = 0.45f;
	const float zFar = clampr(ps_r4_volumetric_range, 30.0f, 250.0f);
	constexpr float depthPower = 2.15f;

	m_cbData.vCameraPos.set(vc.vCameraPos.x, vc.vCameraPos.y, vc.vCameraPos.z, zNear);
	m_cbData.vCameraDir.set(vc.vCameraDir.x, vc.vCameraDir.y, vc.vCameraDir.z, zFar);
	m_cbData.vGridParams.set(float(m_gridW), float(m_gridH), float(m_gridD), depthPower);

	const float temporal = m_historyValid ? clampr(ps_r4_volumetric_temporal, 0.0f, 0.96f) : 0.0f;
	m_cbData.vInvGridParams.set(1.0f / float(m_gridW), 1.0f / float(m_gridH), 1.0f / float(m_gridD), temporal);

	Fvector sunDir = vc.vSunDir;
	Fvector sunCol = vc.vSunColor;
	float sunActive = 0.0f;
	if (sunEnabled && vc.sunActive)
	{
		const float lum = sunCol.x * 0.3f + sunCol.y * 0.59f + sunCol.z * 0.11f;
		if (lum > 0.002f)
		{
			sunActive = 1.0f;
			if (lum > 1.6f)
			{
				const float excess = lum - 1.6f;
				const float compLum = 1.6f + excess / (1.0f + excess * 0.65f);
				sunCol.mul(compLum / lum);
			}
		}
	}
	m_cbData.vSunDir.set(sunDir.x, sunDir.y, sunDir.z, sunActive);
	m_cbData.vSunColor.set(sunCol.x, sunCol.y, sunCol.z, clampr(ps_r4_volumetric_anisotropy, -0.5f, 0.92f));

	Fvector3 fogCol = vc.vFogColor;
	float fogDens = 0.2f, fogNear = vc.fFogNear, fogFar = vc.fFogFar, rainDens = vc.fRainDensity;
	Fvector3 ambCol = vc.vAmbientColor;
	Fvector3 hemiCol = vc.vHemiColor;
	float windDir = vc.fWindDirection, windVel = vc.fWindStrength * 1000.0f;
	if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		fogDens = desc.fog_density;
		windVel = desc.wind_velocity;
	}

	m_cbData.vFogColor.set(fogCol.x, fogCol.y, fogCol.z, clampr(ps_r4_volumetric_density, 0.0f, 4.0f));
	m_cbData.vFogParams.set(fogDens, fogNear, fogFar, rainDens);
	m_cbData.vAmbientColor.set(ambCol.x, ambCol.y, ambCol.z, vc.fTimeSec);
	m_cbData.vHemiColor.set(hemiCol.x, hemiCol.y, hemiCol.z, windVel);
	m_cbData.vWindAndJitter.set(_sin(windDir), _cos(windDir), 0.5f, float(m_frameCounter & 63u));
	m_cbData.vCascadeAndLights.set(0.f, zFar, 0.f, 0.f);
	m_cbData.vScreenParams.set(float(vc.width), float(vc.height),
		vc.width ? 1.0f / float(vc.width) : 0.f, vc.height ? 1.0f / float(vc.height) : 0.f);
	const float skyFogRate = clampr(fogDens / _max(fogFar, 50.0f), 0.0f, 0.015f);
	const float skyVolScale = clampr(0.08f + skyFogRate * 14.0f + clampr(rainDens, 0.0f, 1.0f) * 0.14f, 0.08f, 0.26f);
	m_cbData.vSunCascadeUVClip.set(1.0f / float(_max(RImplementation.o.smapsize, 512)), 0.0008f, 0.f, skyVolScale);
	const float ssfxVolMult = (ps_ssfx_volumetric.x > 0.01f) ? clampr(ps_ssfx_volumetric.x, 0.35f, 2.5f) : 1.0f;
	const float ssfxFogMult = (ps_ssfx_fog_scattering > 0.01f) ? clampr(ps_ssfx_fog_scattering, 0.35f, 2.5f) : 1.0f;
	m_cbData.vFroxelV2.set(
		clampr(ps_r4_volumetric_multiscatter, 0.0f, 2.0f),
		clampr(ps_r4_volumetric_height_fog, 0.0f, 2.0f),
		ssfxVolMult, ssfxFogMult);

	if (auto* cmd = xrDX12::CDx12Device::Instance().GetCommandList())
	{
		if (sunActive > 0.5f) m_sunVisTex.ClearUavFloat(cmd, 1.f, 1.f, 1.f, 1.f);
		else                  m_sunVisTex.ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
		m_spotAccumTex.ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
	}

	m_frameActive = true;
}

void CVolumetricFroxels::EvaluateSunCascade(u32 cascadeIdx, xrDX12::CDx12RenderTarget* smapRt,
	const Fmatrix& cascadeXform, float zMin, float zMax, float smapSize, float depthBias)
{
	PIX_EVENT(FROXEL_SUN_CASCADE);
	if (!m_frameActive || !smapRt || m_cbData.vSunDir.w < 0.5f)
		return;

	Fmatrix mTexelAdjust = {
		0.5f, 0.0f, 0.0f, 0.0f,
		0.0f, -0.5f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.5f, 0.5f, 0.0f, 1.0f
	};
	m_cbData.mSunCascadeXform.mul(mTexelAdjust, cascadeXform);
	m_cbData.vCascadeAndLights.x = zMin;
	m_cbData.vCascadeAndLights.y = zMax;
	m_cbData.vSunCascadeUVClip.x = 1.0f / _max(smapSize, 256.0f);
	m_cbData.vSunCascadeUVClip.y = _max(depthBias, 0.0006f);
	m_cbData.vSunCascadeUVClip.z = float(cascadeIdx);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&m_cbData, sizeof(m_cbData));
	const SSrvBind srvs[1] = { SSrvBind::FromRT(smapRt) };
	const SUavBind uavs[1] = { SUavBind::FromTex3D(m_sunVisTex) };
	const xrDX12::SDescriptorIndex smp[1] = { SmpShadowCmp() };
	DispatchCS(m_csSunShadow.get(), cbSlice, {}, srvs, 1, uavs, 1, smp, 1,
		(m_gridW + 7u) / 8u, (m_gridH + 7u) / 8u, (m_gridD + 3u) / 4u);
}

void CVolumetricFroxels::AccumulateShadowedSpots(const xr_vector<light*>& spots, xrDX12::CDx12RenderTarget* atlasRt)
{
	PIX_EVENT(FROXEL_SPOT_SHADOW);
	if (!m_frameActive || !atlasRt || spots.empty())
		return;

	SFroxelShadowSpotGPU gpuSpots[MAX_SHADOW_SPOTS];
	u32 count = 0;

	const float smapSize = float(_max(RImplementation.o.smapsize, 512));
	const float fTexelOffs = 0.5f / smapSize;
	const Fvector& camPos = Device.m_rt_view.vCameraPosition;
	const float maxRange = m_cbData.vCameraDir.w;

	for (light* L : spots)
	{
		if (!L || count >= MAX_SHADOW_SPOTS) break;
		if (L->flags.bHudMode) continue;
		if (L->flags.type != IRender_Light::SPOT && L->flags.type != IRender_Light::OMNIPART) continue;
		if (L->X.S.size == 0) continue;
		const Fvector& lPos = L->rt_position();
		const float lRange = L->rt_range();
		if (camPos.distance_to(lPos) > maxRange + lRange) continue;

		const float volScale = L->flags.bVolumetric ? clampr(L->m_volumetric_intensity * 1.4f, 0.25f, 3.0f) : 0.32f;
		const float lod = L->get_LOD();
		if (lod <= 0.01f) continue;

		const float view_dim = float(L->X.S.size - 2) / smapSize;
		const float view_sx = float(L->X.S.posX + 1) / smapSize;
		const float view_sy = float(L->X.S.posY + 1) / smapSize;
		if (view_dim <= 0.0f) continue;

		Fmatrix mTexelAdjust = {
			view_dim * 0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, -view_dim * 0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f,
			view_dim * 0.5f + view_sx + fTexelOffs, view_dim * 0.5f + view_sy + fTexelOffs, 0.0f, 1.0f
		};
		Fmatrix xfProject;
		xfProject.mul(mTexelAdjust, L->rt_s_project());

		const Fcolor& lCol = L->rt_color();
		SFroxelShadowSpotGPU& dst = gpuSpots[count++];
		dst.mWorldToShadow.mul(xfProject, L->rt_s_view());
		const float effRange = _max(lRange, 0.5f);
		dst.posRange.set(lPos.x, lPos.y, lPos.z, 1.0f / (effRange * effRange));
		dst.colorVol.set(lCol.r * volScale * lod, lCol.g * volScale * lod, lCol.b * volScale * lod, effRange);
		Fvector dir = L->rt_direction();
		dir.normalize_safe();
		dst.dirCone.set(dir.x, dir.y, dir.z, _cos(L->rt_cone() * 0.5f));
		dst.atlasBounds.set(view_sx + fTexelOffs, view_sy + fTexelOffs,
			view_sx + view_dim - fTexelOffs, view_sy + view_dim - fTexelOffs);
	}

	if (count == 0)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	m_shadowSpotBuf.UploadData(dev.GetCommandList(), dev.GetFrameIndex(), gpuSpots, count * sizeof(SFroxelShadowSpotGPU));
	m_cbData.vCascadeAndLights.w = float(count);
	m_cbData.vSunCascadeUVClip.x = 1.0f / smapSize;

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&m_cbData, sizeof(m_cbData));
	const SSrvBind srvs[2] = { SSrvBind::FromRT(atlasRt), SSrvBind::FromBuffer(m_shadowSpotBuf) };
	const SUavBind uavs[1] = { SUavBind::FromTex3D(m_spotAccumTex) };
	const xrDX12::SDescriptorIndex smp[1] = { SmpShadowCmp() };
	DispatchCS(m_csSpotShadow.get(), cbSlice, {}, srvs, 2, uavs, 1, smp, 1,
		(m_gridW + 7u) / 8u, (m_gridH + 7u) / 8u, (m_gridD + 3u) / 4u);
}

void CVolumetricFroxels::CollectDynamicLights(const xr_vector<light*>& points, const xr_vector<light*>& spots)
{
	if (!m_frameActive)
		return;

	struct ScoredLight { float score; SFroxelLightGPU gpu; };
	xr_vector<ScoredLight> candidates;
	candidates.reserve(points.size() + spots.size());

	const Fvector& camPos = Device.m_rt_view.vCameraPosition;
	const float maxRange = m_cbData.vCameraDir.w;

	auto addLight = [&](light* L, bool isSpot)
	{
		if (!L || L->flags.bHudMode) return;
		const float r = L->rt_range();
		if (r < 0.5f) return;
		const Fvector& lPos = L->rt_position();
		const Fcolor& lCol = L->rt_color();
		const float distSq = camPos.distance_to_sqr(lPos);
		const float cullR = maxRange + r;
		if (distSq > cullR * cullR) return;

		const float lum = lCol.r * 0.3f + lCol.g * 0.59f + lCol.b * 0.11f;
		if (lum <= 0.01f) return;

		const float volScale = L->flags.bVolumetric ? clampr(L->m_volumetric_intensity * 1.2f, 0.3f, 2.5f) : (isSpot ? 0.55f : 0.45f);
		ScoredLight item;
		item.score = (lum * r * volScale) / (1.0f + distSq * 0.04f);

		item.gpu.posRange.set(lPos.x, lPos.y, lPos.z, 1.0f / (r * r));
		item.gpu.colorVol.set(lCol.r, lCol.g, lCol.b, r);
		if (isSpot)
		{
			Fvector dir = L->rt_direction();
			dir.normalize_safe();
			const float cone = L->rt_cone();
			const float outerCos = _cos(cone * 0.5f);
			const float innerCos = _cos(cone * 0.35f);
			item.gpu.dirCone.set(dir.x, dir.y, dir.z, outerCos);
			item.gpu.spotParams.set(1.0f / _max(innerCos - outerCos, 1e-3f), volScale * 1.6f, 1.0f, 0.0f);
		}
		else
		{
			item.gpu.dirCone.set(0.f, -1.f, 0.f, -2.0f);
			item.gpu.spotParams.set(1.0f, volScale * 2.4f, 0.0f, 0.0f);
		}
		candidates.push_back(item);
	};

	for (light* L : points) addLight(L, false);
	for (light* L : spots)  addLight(L, true);

	if (candidates.size() > MAX_DYNAMIC_LIGHTS)
	{
		std::nth_element(candidates.begin(), candidates.begin() + MAX_DYNAMIC_LIGHTS, candidates.end(),
			[](const ScoredLight& a, const ScoredLight& b) { return a.score > b.score; });
		candidates.resize(MAX_DYNAMIC_LIGHTS);
	}

	for (const auto& c : candidates)
	{
		if (m_collectedLights.size() >= MAX_DYNAMIC_LIGHTS) break;
		m_collectedLights.push_back(c.gpu);
	}
}

void CVolumetricFroxels::DispatchVolumePasses(
	const xrDX12::NativePass::SSrvBind& windFieldSrv, const Fvector4& windOriginParams, bool allowAsyncCompute)
{
	PIX_EVENT(FROXEL_VOLUMETRIC_SOLVE);
	if (!m_frameActive)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* directCmd = dev.GetCommandList();
	const u32 numLights = (u32)m_collectedLights.size();
	if (numLights > 0)
		m_lightBuf.UploadData(directCmd, dev.GetFrameIndex(), m_collectedLights.data(), numLights * sizeof(SFroxelLightGPU));

	m_cbData.vCascadeAndLights.z = float(numLights);
	if (windFieldSrv.srv.IsValid() && windOriginParams.z > 1.0f)
		m_cbData.vWindFieldOrigin.set(windOriginParams.x, windOriginParams.y, 1.0f / windOriginParams.z, 1.0f);
	else
		m_cbData.vWindFieldOrigin.set(0.0f, 0.0f, 1.0f / 128.0f, 0.0f);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&m_cbData, sizeof(m_cbData));
	const xrDX12::SDescriptorIndex smp[1] = { SmpLinearClamp() };
	const u32 gx = (m_gridW + 7u) / 8u;
	const u32 gy = (m_gridH + 7u) / 8u;
	const u32 gz = (m_gridD + 3u) / 4u;

	const u32 curIdx = m_historyIndex;
	const u32 prevIdx = 1u - curIdx;

	// Attempt hardware Async Compute overlap: Froxel Inject + Light + Integrate run on
	// EQueueType::AsyncCompute while Direct runs GTAO, Combine_1, Sky, Water, Forward & SSR!
	ID3D12GraphicsCommandList* execCmd = nullptr;
	if (allowAsyncCompute && dev.IsAsyncComputeAvailable() && directCmd)
	{
		// Transition all cross-queue resources to COMMON on Direct before signaling Direct -> AsyncCompute
		m_lightBuf.TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		m_mediaTex.TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		m_sunVisTex.TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		m_spotAccumTex.TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		m_lightTex[0].TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		m_lightTex[1].TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		m_integratedTex.TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
		if (windFieldSrv.res && windFieldSrv.statePtr && *windFieldSrv.statePtr != D3D12_RESOURCE_STATE_COMMON)
		{
			dev.QueueTransition(directCmd, windFieldSrv.res, *windFieldSrv.statePtr, D3D12_RESOURCE_STATE_COMMON,
				windFieldSrv.isBuffer, windFieldSrv.isDepth);
			*windFieldSrv.statePtr = D3D12_RESOURCE_STATE_COMMON;
		}
		execCmd = dev.BeginAsyncComputeFromDirect();
	}

	PIX_CONTEXT(execCmd ? execCmd : directCmd, execCmd ? ::Optick::GPU_QUEUE_COMPUTE : ::Optick::GPU_QUEUE_GRAPHICS);

	// Pass 1: Media injection
	{
		PIX_EVENT(FROXEL_INJECT);
		const SSrvBind srvs[2] = { windFieldSrv, SSrvBind::FromBuffer(m_lightBuf) };
		const SUavBind uavs[1] = { SUavBind::FromTex3D(m_mediaTex) };
		DispatchCS(m_csInject.get(), cbSlice, {}, srvs, 2, uavs, 1, smp, 1, gx, gy, gz, execCmd);
	}

	// Pass 2: Unified volumetric lighting + temporal reprojection
	{
		PIX_EVENT(FROXEL_LIGHT);
		const SSrvBind srvs[5] = {
			SSrvBind::FromTex3D(m_mediaTex),
			SSrvBind::FromTex3D(m_sunVisTex),
			SSrvBind::FromTex3D(m_spotAccumTex),
			SSrvBind::FromTex3D(m_lightTex[prevIdx]),
			SSrvBind::FromBuffer(m_lightBuf)
		};
		const SUavBind uavs[1] = { SUavBind::FromTex3D(m_lightTex[curIdx]) };
		DispatchCS(m_csLight.get(), cbSlice, {}, srvs, 5, uavs, 1, smp, 1, gx, gy, gz, execCmd);
	}

	// Pass 3: Front-to-back transmittance integration
	{
		PIX_EVENT(FROXEL_INTEGRATE);
		const SSrvBind srvs[1] = { SSrvBind::FromTex3D(m_lightTex[curIdx]) };
		const SUavBind uavs[1] = { SUavBind::FromTex3D(m_integratedTex) };
		DispatchCS(m_csIntegrate.get(), cbSlice, {}, srvs, 1, uavs, 1, nullptr, 0, gx, gy, 1u, execCmd);
	}

	if (execCmd)
	{
		// Transition all cross-queue resources back to COMMON before handing back to Direct queue
		m_lightBuf.TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_mediaTex.TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_sunVisTex.TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_spotAccumTex.TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_lightTex[0].TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_lightTex[1].TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_integratedTex.TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		if (windFieldSrv.res && windFieldSrv.statePtr && *windFieldSrv.statePtr != D3D12_RESOURCE_STATE_COMMON)
		{
			dev.QueueTransition(execCmd, windFieldSrv.res, *windFieldSrv.statePtr, D3D12_RESOURCE_STATE_COMMON,
				windFieldSrv.isBuffer, windFieldSrv.isDepth);
			*windFieldSrv.statePtr = D3D12_RESOURCE_STATE_COMMON;
		}
		dev.EndAsyncCompute();
	}

	m_prevViewProj = m_cbData.mViewProj;
	m_historyValid = true;
	m_historyIndex = prevIdx;
	m_frameCounter++;
	m_volumeReadyThisFrame = true;
}

void CVolumetricFroxels::ApplyToScene(
	xrDX12::CDx12RenderTarget* targetRt,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* tonemapRt,
	u32 width, u32 height,
	const Fmatrix* svpInvViewProj,
	const Fvector* svpCamPos,
	const Fvector* svpCamDir)
{
	PIX_EVENT(FROXEL_APPLY);
	if (!m_volumeReadyThisFrame || !targetRt || !posRt || !tonemapRt || !m_vsApply || !m_psApply)
		return;

	SFroxelFrameCB applyCb = m_cbData;
	applyCb.vScreenParams.set(float(width), float(height),
		width ? 1.0f / float(width) : 0.f, height ? 1.0f / float(height) : 0.f);
	if (svpInvViewProj && svpCamPos && svpCamDir)
	{
		applyCb.mSunCascadeXform = *svpInvViewProj;
		applyCb.vSunCascadeUVClip.z = 1.0f;
		applyCb.vWindFieldOrigin.set(svpCamPos->x, svpCamPos->y, svpCamPos->z, 1.0f);
		applyCb.vCascadeAndLights.set(svpCamDir->x, svpCamDir->y, svpCamDir->z, 0.0f);
	}
	else
	{
		applyCb.vSunCascadeUVClip.z = 0.0f;
	}

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&applyCb, sizeof(applyCb));
	const SSrvBind srvs[3] = {
		SSrvBind::FromTex3D(m_integratedTex),
		SSrvBind::FromRT(posRt),
		SSrvBind::FromRT(tonemapRt)
	};
	const xrDX12::SDescriptorIndex smp[1] = { SmpLinearClamp() };
	xrDX12::CDx12RenderTarget* rts[1] = { targetRt };
	DrawFullscreenPS(m_vsApply.get(), m_psApply.get(), cbSlice, {}, rts, 1, nullptr,
		width, height, srvs, 3, smp, 1, EBlendMode::BeerLambert);
}
