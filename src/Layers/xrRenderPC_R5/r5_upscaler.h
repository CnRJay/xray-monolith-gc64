#pragma once

#if defined(USE_DX12)

#include <d3d12.h>
#include "r5_native_graphics.h"
#include "r5_streamline.h"
#include "r5_fsr3.h"
#include "r5_dxr.h"
#include "r5_console.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRender/xrRender_console.h"

extern void GetUpscalerHalton16Px(u32 frameIndex, float& outJx, float& outJy);

enum ENativeUpscalerBackend : int
{
	UPSCALER_OFF = 0,
	UPSCALER_NATIVE_TAA = 1,
	UPSCALER_DLSS_RUNTIME = 2,
	UPSCALER_FSR2_RUNTIME = 3,
};

enum ENativeUpscalerQuality : int
{
	UPSCALER_QUALITY_NATIVE = 0,
	UPSCALER_QUALITY_QUALITY = 1,
	UPSCALER_QUALITY_BALANCED = 2,
	UPSCALER_QUALITY_PERFORMANCE = 3,
	UPSCALER_QUALITY_ULTRA_PERFORMANCE = 4,
};

struct SNativeUpscalerInputs
{
	xrDX12::CDx12RenderTarget* colorInputRt = nullptr;
	xrDX12::CDx12RenderTarget* colorOutputRt = nullptr; // Target RTV for final RCAS output (rt_scene_aa or rt_Generic_0)
	xrDX12::CDx12RenderTarget* posRt = nullptr;
	xrDX12::CDx12RenderTarget* colRt = nullptr;         // G-Buffer albedo/gloss RT (for DLSS Ray Reconstruction guides)
	xrDX12::CDx12RenderTarget* mvRt = nullptr;
	xrDX12::CDx12RenderTarget* rawLensRt = nullptr;
	xrDX12::CDx12RenderTarget* depthRt = nullptr;       // Scaled depth RT if scaled, nullptr if swapchain main depth
	ID3D12Resource*            depthRes = nullptr;      // Hardware depth ID3D12Resource*

	u32 frameIndex = 0;
	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	int dlssPreset = 0;
	float sharpness = 0.45f;

	bool isSVP = false;
	bool isHDR = false;
	bool resetHistory = false;
};

// Unified DX12 Upscaler & Temporal Reconstruction Manager.
// Supports Native Compute TAA + RCAS, NVIDIA Streamline DX12 DLSS 4.5 + DLSS-FG,
// and AMD FidelityFX FSR 3.1.2 DX12 behind one shared dynamic-resolution seam.
class CNativeUpscalerManager
{
public:
	static CNativeUpscalerManager& Instance()
	{
		static CNativeUpscalerManager s_instance;
		return s_instance;
	}

	static float GetQualityScale(int quality)
	{
		static constexpr float kScales[5] = { 1.00f, 0.6666667f, 0.5882353f, 0.50f, 0.3333333f };
		return kScales[clampr(quality, 0, 4)];
	}

	static void ComputeRenderExtent(u32 displayW, u32 displayH, int quality, u32& outW, u32& outH)
	{
		const float scale = GetQualityScale(quality);
		if (scale >= 0.999f)
		{
			outW = displayW;
			outH = displayH;
			return;
		}
		outW = _min(displayW, _max(320u, (u32(float(displayW) * scale + 0.5f) + 1u) & ~1u));
		outH = _min(displayH, _max(180u, (u32(float(displayH) * scale + 0.5f) + 1u) & ~1u));
	}

	bool ComputeOptimalRenderExtent(int upscalerMode, int qualityMode, u32 displayW, u32 displayH, u32& outW, u32& outH)
	{
		outW = displayW;
		outH = displayH;

		const int mode = clampr(upscalerMode, int(UPSCALER_OFF), int(UPSCALER_FSR2_RUNTIME));
		const int qual = clampr(qualityMode, 0, 4);

		if (mode == UPSCALER_DLSS_RUNTIME && CStreamlineManager::Instance().IsDlssSupported())
		{
			if (qual == UPSCALER_QUALITY_NATIVE)
				return true;
			u32 optW = displayW, optH = displayH;
			if (CStreamlineManager::Instance().GetOptimalSettings(displayW, displayH, qual, optW, optH))
			{
				outW = _min(displayW, _max(320u, optW & ~1u));
				outH = _min(displayH, _max(180u, optH & ~1u));
				return true;
			}
			ComputeRenderExtent(displayW, displayH, qual, outW, outH);
			return true;
		}

		if (mode == UPSCALER_FSR2_RUNTIME && IsFsrRuntimeAvailable())
		{
			if (qual == UPSCALER_QUALITY_NATIVE)
				return true;
			u32 optW = displayW, optH = displayH;
			if (CFsr3Manager::Instance().GetOptimalRenderExtent(displayW, displayH, qual, optW, optH))
			{
				outW = _min(displayW, _max(320u, optW & ~1u));
				outH = _min(displayH, _max(180u, optH & ~1u));
				return true;
			}
			ComputeRenderExtent(displayW, displayH, qual, outW, outH);
			return true;
		}

		return false;
	}

	float GetComputeScaleBudget(int upscalerMode, int qualityMode) const
	{
		if (upscalerMode <= UPSCALER_OFF)
			return 1.0f;
		static constexpr float kBudgets[5] = { 1.00f, 0.85f, 0.75f, 0.65f, 0.55f };
		return kBudgets[clampr(qualityMode, 0, 4)];
	}

	void EnsureProbed(u32 gpuVendorId)
	{
		if (m_probed)
			return;
		m_probed = true;
		m_vendorId = gpuVendorId;

		m_dlssRuntimeFound = CStreamlineManager::Instance().IsDlssSupported();
		m_fsrRuntimeFound = CFsr3Manager::Instance().IsAvailable();

		Msg("* [UPSCALER DX12] Backends ready: Native Compute TAA+RCAS [Ready], NVIDIA Streamline DLSS 4.5 [%s], DLSS-RR [%s], DLSS-FG [%s], AMD %s [%s], FSR-FG [%s].",
			m_dlssRuntimeFound ? "Active" : "Unavailable -> Fallback",
			CStreamlineManager::Instance().IsDlssRRSupported() ? "Ready" : "Unavailable",
			CStreamlineManager::Instance().IsDlssGSupported() ? "Ready" : "Unavailable",
			CFsr3Manager::Instance().GetActiveUpscalerVersion(),
			m_fsrRuntimeFound ? "Active" : "Unavailable -> Fallback",
			CFsr3Manager::Instance().IsFrameGenSupported() ? CFsr3Manager::Instance().GetActiveFrameGenVersion() : "Unavailable");
	}

	bool IsDlssRuntimeAvailable() const { return CStreamlineManager::Instance().IsDlssSupported(); }
	bool IsFsrRuntimeAvailable() const { return CFsr3Manager::Instance().IsAvailable(); }

	bool IsHardwareUpscalerActive(int requestedBackend) const
	{
		if (requestedBackend == UPSCALER_DLSS_RUNTIME && IsDlssRuntimeAvailable())
			return true;
		if (requestedBackend == UPSCALER_FSR2_RUNTIME && IsFsrRuntimeAvailable())
			return true;
		return false;
	}

	// Prepared MV / depth resources from the latest hardware upscaler run (for DLSS-G Frame Generation tagging)
	xrDX12::CDx12NativeTexture2D* GetLastPreparedMvTex() const { return m_lastPreparedMvTex; }

	bool Evaluate(CNativeGraphics* nativeGfx, int requestedBackend, int qualityMode, u32 gpuVendorId, const SNativeUpscalerInputs& in)
	{
		m_lastPreparedMvTex = nullptr;
		if (!nativeGfx || !in.colorInputRt || !in.colorOutputRt || !in.posRt)
			return false;

		auto& dev = xrDX12::CDx12Device::Instance();
		if (!dev.IsFrameActive())
			return false;
		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		if (!cmd)
			return false;

		EnsureProbed(gpuVendorId);

		const int mode = clampr(requestedBackend, int(UPSCALER_OFF), int(UPSCALER_FSR2_RUNTIME));
		if (mode == UPSCALER_OFF)
			return false;

		if (mode != m_lastLoggedMode || qualityMode != m_lastLoggedQuality)
		{
			m_lastLoggedMode = mode;
			m_lastLoggedQuality = qualityMode;
			if (mode == UPSCALER_DLSS_RUNTIME && !IsDlssRuntimeAvailable())
				Msg("! [UPSCALER DX12] NVIDIA DLSS selected but Streamline/DLSS is unavailable. Falling back to Native Compute TAA+RCAS.");
			else if (mode == UPSCALER_FSR2_RUNTIME && !IsFsrRuntimeAvailable())
				Msg("! [UPSCALER DX12] AMD FSR 3.1.2 selected but FSR runtime is unavailable. Falling back to Native Compute TAA+RCAS.");
			else
				Msg("* [UPSCALER DX12] Active mode=%d quality=%d (%ux%u -> %ux%u)",
					mode, qualityMode, in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight);
		}

		auto restoreEngineHeapsAndState = [&]()
		{
			ID3D12DescriptorHeap* heaps[2] = {
				dev.GetSrvUavHeap().GetHeap(),
				dev.GetSamplerHeap().GetHeap()
			};
			cmd->SetDescriptorHeaps(2, heaps);
			xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
			RCache.Invalidate(false);
			RCache.MarkRTDirty();
		};

		auto transitionDepthToCommon = [&]()
		{
			if (in.depthRt)
			{
				in.depthRt->TransitionTo(cmd, xrDX12::EResourceState::Undefined);
			}
			else if (in.depthRes)
			{
				dev.QueueTransition(cmd, in.depthRes, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON, false, true);
			}
		};
		auto restoreDepthFromCommon = [&]()
		{
			if (in.depthRt)
			{
				in.depthRt->TransitionTo(cmd, xrDX12::EResourceState::DepthWrite);
			}
			else if (in.depthRes)
			{
				dev.QueueTransition(cmd, in.depthRes, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE, false, true);
			}
			dev.FlushBarriers(cmd);
		};

		// 1. NVIDIA Streamline DX12 DLSS 4.5 / DLSS Ray Reconstruction / DLAA
		if (mode == UPSCALER_DLSS_RUNTIME && IsDlssRuntimeAvailable() && !in.isSVP && in.depthRes)
		{
			xrDX12::CDx12NativeTexture2D* mvTex = nullptr;
			xrDX12::CDx12NativeTexture2D* reactTex = nullptr;
			xrDX12::CDx12NativeTexture2D* compTex = nullptr;
			xrDX12::CDx12NativeTexture2D* outTex = nullptr;

			if (nativeGfx->PrepareUpscalerMotionVectors(in.posRt, in.mvRt, in.renderWidth, in.renderHeight, &mvTex, &reactTex, &compTex) &&
				nativeGfx->EnsureUpscaleOutput(in.displayWidth, in.displayHeight, in.isHDR, &outTex))
			{
				m_lastPreparedMvTex = mvTex;
				const auto& RV = Device.m_rt_view;

				// Check if DLSS Ray Reconstruction (Transformer denoiser + upscaler) should run this frame
				auto& dxr = CDxrManagerDX12::Instance();
				const bool wantRR = CStreamlineManager::Instance().IsDlssRRSupported() &&
					in.colRt && in.mvRt &&
					(ps_r5_dlss_rr == 2 || (ps_r5_dlss_rr == 1 && dxr.IsAnyDxrPassActiveThisFrame()));
				const bool rrGuidesReady = wantRR &&
					dxr.DispatchDlssRRGuides(in.posRt, in.colRt, in.mvRt, RV.mInvView, in.renderWidth, in.renderHeight);

				xrDX12::CDx12Backend::Instance().SetRenderTargets(0, nullptr, nullptr);

				// Transition all resources to COMMON via Enhanced Barriers before handing them to
				// Streamline (which uses legacy ResourceBarrier internally and restores to declared state).
				in.colorInputRt->TransitionTo(cmd, xrDX12::EResourceState::Undefined);
				transitionDepthToCommon();
				mvTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				reactTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				if (compTex)
					compTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				outTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				auto* expTex = (in.isHDR && ps_r4_native_graphics && ps_r4_native_exposure) ? nativeGfx->GetExposureTex() : nullptr;
				if (expTex)
					expTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);

				auto* rrDiffTex = rrGuidesReady ? dxr.GetRrDiffAlbedoTex() : nullptr;
				auto* rrSpecTex = rrGuidesReady ? dxr.GetRrSpecAlbedoTex() : nullptr;
				auto* rrNrTex   = rrGuidesReady ? dxr.GetRrNormRoughTex()  : nullptr;
				auto* rrHitTex  = rrGuidesReady ? dxr.GetReflHitDistTex()  : nullptr;
				if (rrDiffTex) rrDiffTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				if (rrSpecTex) rrSpecTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				if (rrNrTex)   rrNrTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				if (rrHitTex)  rrHitTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				dev.FlushBarriers(cmd);

				float jx = 0.0f, jy = 0.0f;
				GetUpscalerHalton16Px(in.frameIndex, jx, jy);

				SStreamlineDlssInputs dlss{};
				dlss.colorInputRes = in.colorInputRt->GetResource();
				dlss.colorOutputRes = outTex->GetResource();
				dlss.depthRes = in.depthRes;
				dlss.motionVecRes = mvTex->GetResource();
				dlss.reactiveMaskRes = reactTex->GetResource();
				dlss.transparencyMaskRes = compTex ? compTex->GetResource() : nullptr;
				dlss.exposureRes = expTex ? expTex->GetResource() : nullptr;
				dlss.diffuseAlbedoRes = rrDiffTex ? rrDiffTex->GetResource() : nullptr;
				dlss.specularAlbedoRes = rrSpecTex ? rrSpecTex->GetResource() : nullptr;
				dlss.normalRoughnessRes = rrNrTex ? rrNrTex->GetResource() : nullptr;
				dlss.specularHitDistRes = rrHitTex ? rrHitTex->GetResource() : nullptr;
				dlss.colorInputState = D3D12_RESOURCE_STATE_COMMON;
				dlss.colorOutputState = D3D12_RESOURCE_STATE_COMMON;
				dlss.depthState = D3D12_RESOURCE_STATE_COMMON;
				dlss.motionVecState = D3D12_RESOURCE_STATE_COMMON;
				dlss.reactiveMaskState = D3D12_RESOURCE_STATE_COMMON;
				dlss.transparencyMaskState = D3D12_RESOURCE_STATE_COMMON;
				dlss.exposureState = D3D12_RESOURCE_STATE_COMMON;
				dlss.diffuseAlbedoState = D3D12_RESOURCE_STATE_COMMON;
				dlss.specularAlbedoState = D3D12_RESOURCE_STATE_COMMON;
				dlss.normalRoughnessState = D3D12_RESOURCE_STATE_COMMON;
				dlss.specularHitDistState = D3D12_RESOURCE_STATE_COMMON;
				dlss.viewportId = in.isSVP ? 1u : 0u;
				dlss.frameIndex = in.frameIndex;
				dlss.renderWidth = in.renderWidth;
				dlss.renderHeight = in.renderHeight;
				dlss.displayWidth = in.displayWidth;
				dlss.displayHeight = in.displayHeight;
				dlss.qualityMode = clampr(qualityMode, 0, 4);
				dlss.preset = in.dlssPreset;
				dlss.isHDR = in.isHDR;
				dlss.resetHistory = in.resetHistory;
				dlss.view = RV.mView;
				dlss.proj = RV.mProject;
				dlss.prevView = RV.mView_prev;
				dlss.prevProj = RV.mProject_prev;
				dlss.jitterPx.set(jx, jy);
				dlss.cameraNear = VIEWPORT_NEAR;
				dlss.cameraFar = Device.m_rt_env.valid ? Device.m_rt_env.far_plane :
					(g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv ? g_pGamePersistent->Environment().CurrentEnv->far_plane : 1000.0f);
				dlss.cameraFovRad = deg2rad(RV.fFOV);
				dlss.cameraAspect = float(in.displayWidth) / float(_max(in.displayHeight, 1u));
				dlss.camPos = RV.vCameraPosition;
				dlss.camUp = RV.vCameraTop;
				dlss.camRight = RV.vCameraRight;
				dlss.camFwd = RV.vCameraDirection;

				bool ok = false;
				if (rrGuidesReady)
					ok = CStreamlineManager::Instance().EvaluateDLSSRR(cmd, dlss);
				if (!ok)
					ok = CStreamlineManager::Instance().EvaluateDLSS(cmd, dlss);
				restoreDepthFromCommon();
				restoreEngineHeapsAndState();

				if (ok)
				{
					const float jitterU = jx / float(_max(in.renderWidth, 1u));
					const float jitterV = -jy / float(_max(in.renderHeight, 1u));
					nativeGfx->ApplyUpscaledColorWithRCAS(
						xrDX12::NativePass::SSrvBind::FromTex2D(*outTex), in.mvRt, in.colorOutputRt,
						in.displayWidth, in.displayHeight, in.sharpness,
						in.rawLensRt, jitterU, jitterV);
					return true;
				}
			}
		}

		// 1b. AMD FidelityFX FSR 3.1.2 DX12 (all GPU vendors)
		if (mode == UPSCALER_FSR2_RUNTIME && IsFsrRuntimeAvailable() && !in.isSVP && in.depthRes)
		{
			xrDX12::CDx12NativeTexture2D* mvTex = nullptr;
			xrDX12::CDx12NativeTexture2D* reactTex = nullptr;
			xrDX12::CDx12NativeTexture2D* compTex = nullptr;
			xrDX12::CDx12NativeTexture2D* outTex = nullptr;

			if (nativeGfx->PrepareUpscalerMotionVectors(in.posRt, in.mvRt, in.renderWidth, in.renderHeight, &mvTex, &reactTex, &compTex) &&
				nativeGfx->EnsureUpscaleOutput(in.displayWidth, in.displayHeight, in.isHDR, &outTex))
			{
				m_lastPreparedMvTex = mvTex;
				xrDX12::CDx12Backend::Instance().SetRenderTargets(0, nullptr, nullptr);

				// Transition all resources to COMMON via Enhanced Barriers before handing them to
				// FidelityFX FSR (which uses legacy ResourceBarrier internally and restores to declared state).
				in.colorInputRt->TransitionTo(cmd, xrDX12::EResourceState::Undefined);
				transitionDepthToCommon();
				mvTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				reactTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				if (compTex)
					compTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				outTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
				dev.FlushBarriers(cmd);

				const auto& RV = Device.m_rt_view;
				float jx = 0.0f, jy = 0.0f;
				GetFsr3JitterPx(in.frameIndex, in.renderWidth, in.displayWidth, jx, jy);

				SFsr3DispatchInputs fsr{};
				fsr.colorInputRes = in.colorInputRt->GetResource();
				fsr.colorOutputRes = outTex->GetResource();
				fsr.depthRes = in.depthRes;
				fsr.motionVecRes = mvTex->GetResource();
				fsr.reactiveMaskRes = reactTex->GetResource();
				fsr.transparencyAndCompositionRes = compTex ? compTex->GetResource() : nullptr;
				fsr.renderWidth = in.renderWidth;
				fsr.renderHeight = in.renderHeight;
				fsr.displayWidth = in.displayWidth;
				fsr.displayHeight = in.displayHeight;
				fsr.jitterPx.set(jx, jy);
				fsr.frameTimeDeltaMs = _max(RV.fTimeDelta * 1000.0f, 1.0f);
				fsr.cameraNear = VIEWPORT_NEAR;
				fsr.cameraFar = Device.m_rt_env.valid ? Device.m_rt_env.far_plane :
					(g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv ? g_pGamePersistent->Environment().CurrentEnv->far_plane : 1000.0f);
				fsr.cameraFovVerticalRad = deg2rad(RV.fFOV);
				fsr.isHDR = in.isHDR;
				fsr.resetHistory = in.resetHistory;

				const bool ok = CFsr3Manager::Instance().EvaluateFSR3(cmd, fsr);
				restoreDepthFromCommon();
				restoreEngineHeapsAndState();

				if (ok)
				{
					const float jitterU = jx / float(_max(in.renderWidth, 1u));
					const float jitterV = -jy / float(_max(in.renderHeight, 1u));
					nativeGfx->ApplyUpscaledColorWithRCAS(
						xrDX12::NativePass::SSrvBind::FromTex2D(*outTex), in.mvRt, in.colorOutputRt,
						in.displayWidth, in.displayHeight, in.sharpness,
						in.rawLensRt, jitterU, jitterV);
					return true;
				}
			}
		}

		// 2. Native Compute TAA + AMD FidelityFX RCAS fallback / default mode
		if (nativeGfx->HasHiZThisFrame() && in.renderWidth == in.displayWidth && in.renderHeight == in.displayHeight)
		{
			nativeGfx->DispatchAndApplyTAA(
				in.colorInputRt, in.posRt, in.mvRt,
				in.displayWidth, in.displayHeight, in.isSVP, in.resetHistory);
			return true;
		}

		// 3. Last-resort scaled copy + RCAS
		if (in.renderWidth != in.displayWidth || in.renderHeight != in.displayHeight)
		{
			nativeGfx->ApplyUpscaledColorWithRCAS(
				xrDX12::NativePass::SSrvBind::FromRT(in.colorInputRt), in.mvRt, in.colorOutputRt,
				in.displayWidth, in.displayHeight, in.sharpness);
			return true;
		}

		return false;
	}

private:
	bool m_probed = false;
	bool m_dlssRuntimeFound = false;
	bool m_fsrRuntimeFound = false;
	u32  m_vendorId = 0;
	int  m_lastLoggedMode = -1;
	int  m_lastLoggedQuality = -1;
	xrDX12::CDx12NativeTexture2D* m_lastPreparedMvTex = nullptr;
};

#endif
