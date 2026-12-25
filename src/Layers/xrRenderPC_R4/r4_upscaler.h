#pragma once

#if defined(USE_DX11)

#include <d3d11.h>
#include "r4_native_graphics.h"
#include "r4_streamline.h"
#include "r4_fsr3.h"
#include "../xrRender/xrRender_console.h"

enum ENativeUpscalerBackend : int
{
	UPSCALER_OFF = 0,
	UPSCALER_NATIVE_TAA = 1,
	UPSCALER_DLSS_RUNTIME = 2,
	UPSCALER_FSR2_RUNTIME = 3,
};

enum ENativeUpscalerQuality : int
{
	UPSCALER_QUALITY_NATIVE = 0,            // 1.00x (DLAA / Native AA)
	UPSCALER_QUALITY_QUALITY = 1,           // 0.67x (Quality, 1.5x per axis)
	UPSCALER_QUALITY_BALANCED = 2,          // 0.58x (Balanced, 1.7x per axis)
	UPSCALER_QUALITY_PERFORMANCE = 3,       // 0.50x (Performance, 2.0x per axis)
	UPSCALER_QUALITY_ULTRA_PERFORMANCE = 4, // 0.33x (Ultra Performance, 3.0x per axis)
};

struct SNativeUpscalerInputs
{
	ID3D11Texture2D*          colorInputTex = nullptr;
	ID3D11ShaderResourceView* colorSrv = nullptr;
	ID3D11RenderTargetView*   colorRtv = nullptr;
	ID3D11Texture2D*          depthTex = nullptr;
	ID3D11ShaderResourceView* posSrv = nullptr;
	ID3D11ShaderResourceView* motionVecSrv = nullptr;
	ID3D11ShaderResourceView* exposureSrv = nullptr;
	ID3D11ShaderResourceView* rawLensSrv = nullptr;

	u32 frameIndex = 0;
	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	int dlssPreset = 0;
	float sharpness = 0.45f;

	bool msaa = false;
	bool isSVP = false;
	bool isHDR = false;
	bool resetHistory = false;
};

// Unified DX11 Upscaler & Temporal Reconstruction Manager.
// Supports Native Compute TAA + RCAS, NVIDIA Streamline 2.11+ DLSS 4.5 / DLAA,
// and AMD FidelityFX FSR 3.1 DX11 behind one shared dynamic-resolution seam.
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
				// Round down to even so we never exceed DLSS's optimal creation width (avoids NGX dynamic-res realloc)
				outW = _min(displayW, _max(320u, optW & ~1u));
				outH = _min(displayH, _max(180u, optH & ~1u));
				return true;
			}
			ComputeRenderExtent(displayW, displayH, qual, outW, outH);
			return true;
		}

		if (mode == UPSCALER_FSR2_RUNTIME && IsFsrRuntimeAvailable())
		{
			ComputeRenderExtent(displayW, displayH, qual, outW, outH);
			return true;
		}

		return false;
	}

	// Quality-driven raymarch/compute budget multiplier (1.0 at Native AA down to 0.55 at Ultra Performance)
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

		Msg("* [UPSCALER] Backends ready: Native Compute TAA+RCAS [Ready], NVIDIA Streamline DLSS 4.5 [%s], AMD FidelityFX FSR 3.1.2 DX11 [%s].",
			m_dlssRuntimeFound ? "Active" : "Unavailable -> Fallback",
			m_fsrRuntimeFound ? "Active" : "Unavailable -> Fallback");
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

	bool Evaluate(CNativeGraphics* nativeGfx, int requestedBackend, int qualityMode, u32 gpuVendorId, const SNativeUpscalerInputs& in)
	{
		if (!nativeGfx || !in.colorSrv || !in.colorRtv || !in.posSrv)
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
				Msg("! [UPSCALER] NVIDIA DLSS selected but Streamline/DLSS is unavailable on this GPU or missing DLLs in bin/. Falling back to Native Compute TAA+RCAS.");
			else if (mode == UPSCALER_FSR2_RUNTIME && !IsFsrRuntimeAvailable())
				Msg("! [UPSCALER] AMD FSR 3.1 selected but FSR runtime is unavailable. Falling back to Native Compute TAA+RCAS.");
			else
				Msg("* [UPSCALER] Active mode=%d quality=%d (%ux%u -> %ux%u)",
					mode, qualityMode, in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight);
		}

		// 1. Real NVIDIA Streamline DLSS 4.5 / DLAA (Main viewport, non-MSAA)
		if (mode == UPSCALER_DLSS_RUNTIME && IsDlssRuntimeAvailable() && !in.isSVP && !in.msaa &&
			in.colorInputTex && in.depthTex)
		{
			ID3D11Texture2D* mvTex = nullptr;
			ID3D11Texture2D* reactTex = nullptr;
			ID3D11Texture2D* outTex = nullptr;
			ID3D11ShaderResourceView* outSrv = nullptr;

			if (nativeGfx->PrepareUpscalerMotionVectors(in.posSrv, in.motionVecSrv, in.renderWidth, in.renderHeight, in.msaa, &mvTex, &reactTex) &&
				nativeGfx->EnsureUpscaleOutput(in.displayWidth, in.displayHeight, in.isHDR, &outTex, &outSrv))
			{
				const auto& RV = Device.m_rt_view;
				float jx = 0.0f, jy = 0.0f;
				GetUpscalerHalton16Px(in.frameIndex, jx, jy);

				SStreamlineDlssInputs dlss{};
				dlss.colorInputTex = in.colorInputTex;
				dlss.colorOutputTex = outTex;
				dlss.depthTex = in.depthTex;
				dlss.motionVecTex = mvTex;
				dlss.reactiveMaskTex = reactTex;
				// Exposure texture is only meaningful for linear HDR buffers when native histogram exposure updates it;
				// otherwise pass nullptr so DLSS enables its own auto-exposure instead of sampling frozen 1.0f.
				dlss.exposureTex = (in.isHDR && ps_r4_native_graphics && ps_r4_native_exposure)
					? nativeGfx->GetExposureTex() : nullptr;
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

				// Unbind RTVs/SRVs before Streamline evaluates DLSS compute/NGX pass
				ID3D11RenderTargetView* nullRtvs[8]{};
				HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

				const bool ok = CStreamlineManager::Instance().EvaluateDLSS(HW.pContext, dlss);
				// Streamline mutates D3D11 immediate context bindings; invalidate X-Ray's backend cache
				// without clearing textureOverrides so r4_post_pingpong's $user$generic0 swap stays intact.
				RCache.Invalidate(false);

				if (ok)
				{
					const float jitterU = jx / float(_max(in.renderWidth, 1u));
					const float jitterV = -jy / float(_max(in.renderHeight, 1u));
					nativeGfx->ApplyUpscaledColorWithRCAS(outSrv, in.motionVecSrv, in.colorRtv,
						in.displayWidth, in.displayHeight, in.sharpness, in.msaa,
						in.rawLensSrv, jitterU, jitterV);
					return true;
				}
			}
		}

		// 1b. Real AMD FidelityFX FSR 3.1.2 DX11 (Main viewport, non-MSAA, all GPU vendors)
		if (mode == UPSCALER_FSR2_RUNTIME && IsFsrRuntimeAvailable() && !in.isSVP && !in.msaa &&
			in.colorInputTex && in.depthTex)
		{
			ID3D11Texture2D* mvTex = nullptr;
			ID3D11Texture2D* reactTex = nullptr;
			ID3D11Texture2D* compTex = nullptr;
			ID3D11Texture2D* outTex = nullptr;
			ID3D11ShaderResourceView* outSrv = nullptr;

			if (nativeGfx->PrepareUpscalerMotionVectors(in.posSrv, in.motionVecSrv, in.renderWidth, in.renderHeight, in.msaa, &mvTex, &reactTex, &compTex) &&
				nativeGfx->EnsureUpscaleOutput(in.displayWidth, in.displayHeight, in.isHDR, &outTex, &outSrv))
			{
				const auto& RV = Device.m_rt_view;
				float jx = 0.0f, jy = 0.0f;
				GetFsr3JitterPx(in.frameIndex, in.renderWidth, in.displayWidth, jx, jy);

				SFsr3DispatchInputs fsr{};
				fsr.colorInputTex = in.colorInputTex;
				fsr.colorOutputTex = outTex;
				fsr.depthTex = in.depthTex;
				fsr.motionVecTex = mvTex;
				fsr.reactiveMaskTex = reactTex;
				fsr.transparencyAndCompositionTex = compTex;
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

				ID3D11RenderTargetView* nullRtvs[8]{};
				ID3D11ShaderResourceView* nullSrvs[16]{};
				ID3D11UnorderedAccessView* nullUavs[8]{};
				HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);
				HW.pContext->PSSetShaderResources(0, 16, nullSrvs);
				HW.pContext->CSSetShaderResources(0, 16, nullSrvs);
				HW.pContext->CSSetUnorderedAccessViews(0, 8, nullUavs, nullptr);

				const bool ok = CFsr3Manager::Instance().EvaluateFSR3(HW.pContext, fsr);
				RCache.Invalidate(false);

				if (ok)
				{
					const float jitterU = jx / float(_max(in.renderWidth, 1u));
					const float jitterV = -jy / float(_max(in.renderHeight, 1u));
					nativeGfx->ApplyUpscaledColorWithRCAS(outSrv, in.motionVecSrv, in.colorRtv,
						in.displayWidth, in.displayHeight, in.sharpness, in.msaa,
						in.rawLensSrv, jitterU, jitterV);
					return true;
				}
			}
		}

		// 2. Native Compute TAA + AMD FidelityFX RCAS fallback / default mode
		if (nativeGfx->HasHiZThisFrame() && in.renderWidth == in.displayWidth && in.renderHeight == in.displayHeight)
		{
			nativeGfx->DispatchAndApplyTAA(
				in.colorSrv,
				in.colorRtv,
				in.posSrv,
				in.motionVecSrv,
				in.displayWidth,
				in.displayHeight,
				in.msaa,
				in.isSVP,
				in.resetHistory);
			return true;
		}

		// 3. Last-resort scaled copy + RCAS if dynamic resolution was active and hardware upscaler failed
		if (in.renderWidth != in.displayWidth || in.renderHeight != in.displayHeight)
		{
			nativeGfx->ApplyUpscaledColorWithRCAS(in.colorSrv, in.motionVecSrv, in.colorRtv,
				in.displayWidth, in.displayHeight, in.sharpness, in.msaa);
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
};

#endif
