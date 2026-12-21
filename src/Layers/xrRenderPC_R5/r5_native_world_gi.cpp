#include "stdafx.h"
#include "r5_native_world_gi.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRender/xrRender_console.h"

extern int   ps_r4_native_graphics;
extern int   ps_r4_native_world_gi;
extern float ps_r4_native_world_gi_intensity;
extern int   ps_ssfx_is_underground;

void CNativeWorldGI::ResetHistory()
{
	m_clipValid = false;
	m_builtThisFrame = false;
	m_forceClearNext = true;
	m_giHistoryValid = false;
}

void CNativeWorldGI::DestroySizeResources()
{
	m_giHalfTex[0].Destroy();
	m_giHalfTex[1].Destroy();
	m_giHistoryValid = false;
	m_width = m_height = m_halfW = m_halfH = 0;
}

void CNativeWorldGI::Destroy()
{
	DestroySizeResources();
	for (int c = 0; c < 2; ++c)
	{
		for (int p = 0; p < 2; ++p)
		{
			m_radTex[c][p].Destroy();
			m_normTex[c][p].Destroy();
		}
	}
	m_vsFullscreen.reset();
	m_csDecay.reset();
	m_csInject.reset();
	m_csPropagate.reset();
	m_csGather.reset();
	m_psApply.reset();
	m_attempted = false;
	m_ready = false;
	ResetHistory();
}

bool CNativeWorldGI::EnsureResources()
{
	if (m_ready)
		return true;
	if (m_attempted)
		return false;
	m_attempted = true;

	for (int c = 0; c < 2; ++c)
	{
		for (int p = 0; p < 2; ++p)
		{
			char rname[32], nname[32];
			xr_sprintf(rname, "r5_wgi_rad_%d_%d", c, p);
			xr_sprintf(nname, "r5_wgi_nrm_%d_%d", c, p);
			if (!m_radTex[c][p].Create(rname, GRID_XZ, GRID_Y, GRID_XZ, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
				!m_normTex[c][p].Create(nname, GRID_XZ, GRID_Y, GRID_XZ, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
				return false;
		}
	}

	using xrDX12::EShaderStage;
	using xrDX12::NativePass::CompileShader;
	m_vsFullscreen = CompileShader("native_apply.vs", EShaderStage::Vertex);
	m_csDecay      = CompileShader("native_gi_decay.cs", EShaderStage::Compute);
	m_csPropagate  = CompileShader("native_gi_propagate.cs", EShaderStage::Compute);
	m_csInject     = CompileShader("native_gi_inject.cs", EShaderStage::Compute);
	m_csGather     = CompileShader("native_gi_gather.cs", EShaderStage::Compute);
	m_psApply      = CompileShader("native_gi_apply.ps", EShaderStage::Pixel);

	m_ready = (m_vsFullscreen && m_csDecay && m_csPropagate && m_csInject && m_csGather && m_psApply);
	if (m_ready)
		Msg("* [DX12 NativeWorldGI] 2-Cascade 64x32x64 World-Space Radiance Clipmap GI initialized.");
	return m_ready;
}

bool CNativeWorldGI::EnsureSizeResources(u32 width, u32 height)
{
	if (width == 0 || height == 0)
		return false;
	const u32 halfW = std::max(width / 2u, 1u);
	const u32 halfH = std::max(height / 2u, 1u);
	if (m_width == width && m_height == height && m_giHalfTex[1].IsValid())
		return true;

	DestroySizeResources();
	if (!m_giHalfTex[0].Create("r5_wgi_half0", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_giHalfTex[1].Create("r5_wgi_half1", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
	{
		DestroySizeResources();
		return false;
	}

	m_width = width;
	m_height = height;
	m_halfW = halfW;
	m_halfH = halfH;
	return true;
}

void CNativeWorldGI::FillViewCB(SWgiCB& cb, const SR5ViewContext& vc) const
{
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(m_width), float(m_height), 1.0f / float(m_width), 1.0f / float(m_height));
	cb.vHalfParams.set(float(m_halfW), float(m_halfH), 1.0f / float(m_halfW), 1.0f / float(m_halfH));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.mPrevViewProj = m_prevViewProj;
	cb.vTemporal.set(m_giHistoryValid ? 0.90f : 0.0f, m_giHistoryValid ? float(m_frameCounter & 63u) : 0.0f, 0.0f, 0.0f);
}

void CNativeWorldGI::RecordGather(const SWgiCB& cb, xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D& stbnTex, ID3D12GraphicsCommandList* asyncCmd)
{
	using namespace xrDX12::NativePass;
	const auto bind = [asyncCmd](const SSrvBind& b) { return asyncCmd ? b.ReadOnly() : b; };
	const u32 giPrev = m_giCur;
	const u32 giNext = 1u - giPrev;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[6] = {
		SSrvBind::FromRT(posRt), SSrvBind::FromRT(mvRt),
		bind(SSrvBind::FromTex3D(m_radTex[0][m_radCur[0]])),
		bind(SSrvBind::FromTex3D(m_radTex[1][m_radCur[1]])),
		bind(SSrvBind::FromTex3D(stbnTex)),
		bind(SSrvBind::FromTex2D(m_giHalfTex[giPrev]))
	};
	const SUavBind uavs[1] = { SUavBind::FromTex2D(m_giHalfTex[giNext]) };
	const xrDX12::SDescriptorIndex smp[1] = { SmpLinearWrap() };
	DispatchCS(m_csGather.get(), cbSlice, {}, srvs, 6, uavs, 1, smp, 1, (m_halfW + 7u) / 8u, (m_halfH + 7u) / 8u, 1u, asyncCmd);
	m_giCur = giNext;
	m_giHistoryValid = true;
}

bool CNativeWorldGI::PrepareEarlyGather(ID3D12GraphicsCommandList* directCmd, const SR5ViewContext& vc, u32 width, u32 height)
{
	if (!m_ready || !m_clipValid || m_forceClearNext || !m_giHistoryValid || vc.isSVP || m_width != width || m_height != height)
		return false;
	// Dispatch() clears the volumes after a jump like this, so last frame's light is for another place
	if (vc.vCameraPos.distance_to(m_prevCamPos) > 24.0f)
		return false;

	const D3D12_RESOURCE_STATES srvAll = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	m_radTex[0][m_radCur[0]].TransitionTo(directCmd, srvAll);
	m_radTex[1][m_radCur[1]].TransitionTo(directCmd, srvAll);
	m_giHalfTex[m_giCur].TransitionTo(directCmd, srvAll);
	m_giHalfTex[1u - m_giCur].TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
	return true;
}

void CNativeWorldGI::DispatchEarlyGather(
	const SR5ViewContext& vc,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D& stbnTex,
	ID3D12GraphicsCommandList* asyncCmd)
{
	SWgiCB cb{};
	FillViewCB(cb, vc);
	// The volumes still sit where last frame built them
	cb.vClip0Origin.set(m_prevOrigin[0].x, m_prevOrigin[0].y, m_prevOrigin[0].z, CLIP0_VOX_XZ);
	cb.vClip0Prev.set(m_prevOrigin[0].x, m_prevOrigin[0].y, m_prevOrigin[0].z, CLIP0_VOX_Y);
	cb.vClip1Origin.set(m_prevOrigin[1].x, m_prevOrigin[1].y, m_prevOrigin[1].z, CLIP1_VOX_XZ);
	cb.vClip1Prev.set(m_prevOrigin[1].x, m_prevOrigin[1].y, m_prevOrigin[1].z, CLIP1_VOX_Y);

	RecordGather(cb, posRt, mvRt, stbnTex, asyncCmd);
	m_giHalfTex[m_giCur].TransitionTo(asyncCmd, D3D12_RESOURCE_STATE_COMMON);
	m_earlyGatherFrame = Device.m_rt_view.dwFrame;
}

void CNativeWorldGI::Dispatch(
	const SR5ViewContext& vc,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colorRt,
	xrDX12::CDx12RenderTarget* accumRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D& stbnTex,
	const xrDX12::NativePass::SSrvBind& dynLightsSrv,
	u32 dynLightCount,
	u32 width, u32 height,
	bool skipGather)
{
	m_builtThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_world_gi || ps_r4_native_world_gi_intensity <= 0.001f || vc.isSVP)
		return;
	if (!posRt || !colorRt || !accumRt || !mvRt || !stbnTex.IsValid())
		return;
	if (!EnsureResources() || !EnsureSizeResources(width, height))
		return;

	if (!m_clipValid || vc.vCameraPos.distance_to(m_prevCamPos) > 24.0f)
		m_forceClearNext = true;
	m_prevCamPos = vc.vCameraPos;

	auto snapOrigin = [](const Fvector& pos, float voxXZ, float voxY) -> Fvector {
		return Fvector{
			floorf(pos.x / voxXZ + 0.5f) * voxXZ,
			floorf(pos.y / voxY + 0.5f) * voxY,
			floorf(pos.z / voxXZ + 0.5f) * voxXZ
		};
	};

	// Cascade 1 covers mid-distance bounce and changes slowly, so it updates every other frame.
	// Skipped frames keep the origin its contents were built with.
	const bool updateClip1 = m_forceClearNext || (m_frameCounter & 1u) == 0u;

	const Fvector curOrigin[2] = {
		snapOrigin(vc.vCameraPos, CLIP0_VOX_XZ, CLIP0_VOX_Y),
		updateClip1 ? snapOrigin(vc.vCameraPos, CLIP1_VOX_XZ, CLIP1_VOX_Y) : m_prevOrigin[1]
	};
	if (m_forceClearNext)
	{
		m_prevOrigin[0] = curOrigin[0];
		m_prevOrigin[1] = curOrigin[1];
		m_giHistoryValid = false;
	}

	// Fade by elapsed time, not per frame, so light memory lasts the same at any frame rate
	const float frameDt = clampr(vc.fDeltaTime, 0.0f, 0.1f);
	m_clip1Dt = _min(m_clip1Dt + frameDt, 0.2f);
	const float clipDt[2] = { frameDt, m_clip1Dt };
	constexpr float RADIANCE_FADE_SEC = 0.8f;
	constexpr float OCCUPANCY_FADE_SEC = 3.0f;

	SWgiCB cb{};
	FillViewCB(cb, vc);
	cb.vClip0Origin.set(curOrigin[0].x, curOrigin[0].y, curOrigin[0].z, CLIP0_VOX_XZ);
	cb.vClip0Prev.set(m_prevOrigin[0].x, m_prevOrigin[0].y, m_prevOrigin[0].z, CLIP0_VOX_Y);
	cb.vClip1Origin.set(curOrigin[1].x, curOrigin[1].y, curOrigin[1].z, CLIP1_VOX_XZ);
	cb.vClip1Prev.set(m_prevOrigin[1].x, m_prevOrigin[1].y, m_prevOrigin[1].z, CLIP1_VOX_Y);
	cb.vSunDirWorld.set(-vc.vSunDir.x, -vc.vSunDir.y, -vc.vSunDir.z, vc.sunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, vc.fRainDensity);
	cb.vSkyColor.set(vc.vHemiColor.x, vc.vHemiColor.y, vc.vHemiColor.z, ps_ssfx_is_underground ? 1.0f : 0.0f);
	cb.vParams.set(
		clampr(ps_r4_native_world_gi_intensity, 0.0f, 3.0f),
		float(m_frameCounter & 15u),
		float(dynLightsSrv.srv.IsValid() ? std::min(dynLightCount, 48u) : 0u),
		updateClip1 ? 1.0f : 0.0f);

	using namespace xrDX12::NativePass;
	const u32 volGX = GRID_XZ / 4u;
	const u32 volGY = GRID_Y / 4u;
	const u32 volGZ = GRID_XZ / 4u;

	// Pass 1A: Toroidal Eviction + Temporal Decay + Dynamic Light Injection
	u32 decayedRad[2]{}, decayedNorm[2]{};
	for (u32 c = 0; c < 2; ++c)
	{
		if (c == 1u && !updateClip1)
		{
			decayedRad[c] = m_radCur[c];
			decayedNorm[c] = m_normCur[c];
			continue;
		}

		const u32 prevR = m_radCur[c], nextR = 1u - prevR;
		const u32 prevN = m_normCur[c], nextN = 1u - prevN;
		cb.vCascadeSel.set(float(c), m_forceClearNext ? 1.0f : 0.0f,
			expf(-clipDt[c] / OCCUPANCY_FADE_SEC), expf(-clipDt[c] / RADIANCE_FADE_SEC));
		const auto cbSlice = UploadCB(&cb, sizeof(cb));

		const SSrvBind srvs[3] = {
			SSrvBind::FromTex3D(m_radTex[c][prevR]),
			SSrvBind::FromTex3D(m_normTex[c][prevN]),
			dynLightsSrv
		};
		const SUavBind uavs[2] = {
			SUavBind::FromTex3D(m_radTex[c][nextR]),
			SUavBind::FromTex3D(m_normTex[c][nextN])
		};
		DispatchCS(m_csDecay.get(), cbSlice, {}, srvs, 3, uavs, 2, nullptr, 0, volGX, volGY, volGZ);

		decayedRad[c] = nextR;
		decayedNorm[c] = nextN;
		m_normCur[c] = nextN;
	}

	// Pass 1B: Quarter-Res Screen-Space Surfel Injection into Both Cascades
	{
		const u32 qW = (width + 3u) / 4u;
		const u32 qH = (height + 3u) / 4u;
		const auto cbSlice = UploadCB(&cb, sizeof(cb));
		const SSrvBind srvs[4] = {
			SSrvBind::FromRT(posRt), SSrvBind::FromRT(colorRt),
			SSrvBind::FromRT(accumRt), SSrvBind::FromRT(mvRt)
		};
		const SUavBind uavs[4] = {
			SUavBind::FromTex3D(m_radTex[0][decayedRad[0]]), SUavBind::FromTex3D(m_normTex[0][decayedNorm[0]]),
			SUavBind::FromTex3D(m_radTex[1][decayedRad[1]]), SUavBind::FromTex3D(m_normTex[1][decayedNorm[1]])
		};
		DispatchCS(m_csInject.get(), cbSlice, {}, srvs, 4, uavs, 4, nullptr, 0, (qW + 7u) / 8u, (qH + 7u) / 8u, 1u);
	}

	// Pass 2: Anisotropic Wall-Leak-Free 3D Multi-Bounce Radiance Propagation
	for (u32 c = 0; c < (updateClip1 ? 2u : 1u); ++c)
	{
		const u32 srcR = decayedRad[c], dstR = 1u - srcR;
		cb.vCascadeSel.set(float(c), 0.0f, (c == 0u) ? 0.74f : 0.70f, 0.95f);
		const auto cbSlice = UploadCB(&cb, sizeof(cb));
		const SSrvBind srvs[2] = {
			SSrvBind::FromTex3D(m_radTex[c][srcR]),
			SSrvBind::FromTex3D(m_normTex[c][m_normCur[c]])
		};
		const SUavBind uavs[1] = { SUavBind::FromTex3D(m_radTex[c][dstR]) };
		DispatchCS(m_csPropagate.get(), cbSlice, {}, srvs, 2, uavs, 1, nullptr, 0, volGX, volGY, volGZ);
		m_radCur[c] = dstR;
	}

	// Pass 3: Half-Res World-Space Diffuse GI Cone Raymarch + Temporal Accumulation (skipped when DXR Hybrid RTGI owns gather)
	const bool gatheredEarly = (m_earlyGatherFrame == Device.m_rt_view.dwFrame);
	if (!skipGather && !gatheredEarly)
	{
		RecordGather(cb, posRt, mvRt, stbnTex, nullptr);
	}
	else if (skipGather)
	{
		m_giHistoryValid = false;
	}

	m_lastCb = cb;
	m_specFallbackData.vClip0Origin.set(curOrigin[0].x, curOrigin[0].y, curOrigin[0].z, CLIP0_VOX_XZ);
	m_specFallbackData.vClip0Extra.set(CLIP0_VOX_Y, 1.0f, clampr(ps_r4_native_world_gi_intensity, 0.25f, 2.5f), 0.0f);
	m_specFallbackData.vClip1Origin.set(curOrigin[1].x, curOrigin[1].y, curOrigin[1].z, CLIP1_VOX_XZ);
	m_specFallbackData.vClip1Extra.set(CLIP1_VOX_Y, 0.0f, 0.0f, 0.0f);

	m_prevOrigin[0] = curOrigin[0];
	m_prevOrigin[1] = curOrigin[1];
	if (updateClip1)
		m_clip1Dt = 0.0f;
	m_prevViewProj = vc.mViewProj;
	m_forceClearNext = false;
	m_clipValid = true;
	m_builtThisFrame = !skipGather;
	++m_frameCounter;
}

void CNativeWorldGI::ApplyToAccumulator(
	xrDX12::CDx12RenderTarget* accumRt,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colorRt,
	const xrDX12::NativePass::SSrvBind& gtaoSrv,
	u32 width, u32 height)
{
	if (!m_builtThisFrame || !m_giHalfTex[m_giCur].IsValid())
		return;
	ApplyExternalGIToAccumulator(accumRt, xrDX12::NativePass::SSrvBind::FromTex2D(m_giHalfTex[m_giCur]),
		posRt, colorRt, gtaoSrv, width, height);
}

void CNativeWorldGI::ApplyExternalGIToAccumulator(
	xrDX12::CDx12RenderTarget* accumRt,
	const xrDX12::NativePass::SSrvBind& extGiHalfSrv,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colorRt,
	const xrDX12::NativePass::SSrvBind& gtaoSrv,
	u32 width, u32 height)
{
	if (!m_ready || !accumRt || !posRt || !colorRt || !extGiHalfSrv.srv.IsValid() || !m_psApply || !m_vsFullscreen)
		return;

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&m_lastCb, sizeof(m_lastCb));
	const SSrvBind srvs[4] = {
		extGiHalfSrv,
		SSrvBind::FromRT(posRt),
		SSrvBind::FromRT(colorRt),
		gtaoSrv
	};
	const xrDX12::SDescriptorIndex smp[1] = { SmpLinearClamp() };
	xrDX12::CDx12RenderTarget* rts[1] = { accumRt };
	DrawFullscreenPS(m_vsFullscreen.get(), m_psApply.get(), cbSlice, {}, rts, 1, nullptr,
		width, height, srvs, 4, smp, 1, EBlendMode::Additive);
}
