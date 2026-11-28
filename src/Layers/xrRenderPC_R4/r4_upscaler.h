#pragma once

#if defined(USE_DX11)

#include <d3d11.h>
#include "r4_native_graphics.h"

enum ENativeUpscalerBackend : int
{
	UPSCALER_OFF = 0,
	UPSCALER_NATIVE_TAA = 1,
	UPSCALER_DLSS_RUNTIME = 2,
	UPSCALER_FSR2_RUNTIME = 3,
};

enum ENativeUpscalerQuality : int
{
	UPSCALER_QUALITY_NATIVE = 0,      // 1.00x (Native AA / DLAA)
	UPSCALER_QUALITY_ULTRA = 1,       // 0.77x (Ultra Quality)
	UPSCALER_QUALITY_QUALITY = 2,     // 0.67x (Quality)
	UPSCALER_QUALITY_BALANCED = 3,    // 0.58x (Balanced)
	UPSCALER_QUALITY_PERFORMANCE = 4, // 0.50x (Performance)
};

struct SNativeUpscalerInputs
{
	ID3D11ShaderResourceView* colorSrv = nullptr;
	ID3D11RenderTargetView*   colorRtv = nullptr;
	ID3D11ShaderResourceView* posSrv = nullptr;
	ID3D11ShaderResourceView* motionVecSrv = nullptr;
	ID3D11ShaderResourceView* exposureSrv = nullptr;

	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	bool msaa = false;
	bool isSVP = false;
	bool isHDR = false;
	bool resetHistory = false;
};

// Unified DX11 Upscaler & Temporal Reconstruction Manager.
// Provides built-in Native Compute TAA + AMD FidelityFX RCAS across all GPU vendors,
// probes optional DX11 NVIDIA DLSS/DLAA (Streamline/NGX) and AMD FSR 2.2 runtime DLLs in bin/,
// and exposes a single clean seam ready for future DX12 FSR 4 and DLSS Frame Generation backends.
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
		static constexpr float kScales[5] = { 1.00f, 0.77f, 0.67f, 0.58f, 0.50f };
		return kScales[clampr(quality, 0, 4)];
	}

	static void ComputeRenderExtent(u32 displayW, u32 displayH, int quality, u32& outW, u32& outH)
	{
		const float scale = GetQualityScale(quality);
		outW = _max(320u, (u32(float(displayW) * scale) + 1u) & ~1u);
		outH = _max(180u, (u32(float(displayH) * scale) + 1u) & ~1u);
	}

	// Quality-driven raymarch/compute budget multiplier (1.0 at Native AA down to 0.55 at Performance)
	float GetComputeScaleBudget(int upscalerMode, int qualityMode) const
	{
		if (upscalerMode <= UPSCALER_OFF)
			return 1.0f;
		static constexpr float kBudgets[5] = { 1.00f, 0.88f, 0.75f, 0.65f, 0.55f };
		return kBudgets[clampr(qualityMode, 0, 4)];
	}

	void EnsureProbed(u32 gpuVendorId)
	{
		if (m_probed)
			return;
		m_probed = true;
		m_vendorId = gpuVendorId;

		// Probe optional DX11 NVIDIA DLSS/DLAA runtime DLLs (NVIDIA Streamline or NGX)
		if (gpuVendorId == 0x10DEu)
		{
			HMODULE hSl = GetModuleHandleA("sl.interposer.dll");
			HMODULE hDlss = GetModuleHandleA("nvngx_dlss.dll");
			if (!hSl)
			{
				hSl = LoadLibraryExA("sl.interposer.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
				if (hSl) FreeLibrary(hSl);
			}
			if (!hDlss)
			{
				hDlss = LoadLibraryExA("nvngx_dlss.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
				if (hDlss) FreeLibrary(hDlss);
			}
			m_dlssRuntimeFound = (hSl != nullptr && hDlss != nullptr);
		}

		// Probe optional DX11 AMD FSR 2.2 runtime DLL
		{
			HMODULE hFsr = GetModuleHandleA("ffx_fsr2_api_dx11_x64.dll");
			if (!hFsr)
			{
				hFsr = LoadLibraryExA("ffx_fsr2_api_dx11_x64.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
				if (hFsr) FreeLibrary(hFsr);
			}
			m_fsr2RuntimeFound = (hFsr != nullptr);
		}

		Msg("* [UPSCALER] Backends detected: Native Compute TAA+RCAS [Ready], NVIDIA DLSS/DLAA DX11 [%s], AMD FSR 2.2 DX11 [%s] (FSR 4 / DLSS-FG require DX12).",
			m_dlssRuntimeFound ? "Runtime DLLs Found" : "Not Installed -> Fallback to Native TAA+RCAS",
			m_fsr2RuntimeFound ? "Runtime DLL Found" : "Not Installed -> Fallback to Native TAA+RCAS");
	}

	bool IsDlssRuntimeAvailable() const { return m_dlssRuntimeFound; }
	bool IsFsr2RuntimeAvailable() const { return m_fsr2RuntimeFound; }

	bool Evaluate(CNativeGraphics* nativeGfx, int requestedBackend, int qualityMode, u32 gpuVendorId, const SNativeUpscalerInputs& in)
	{
		if (!nativeGfx || !nativeGfx->HasHiZThisFrame() || !in.colorSrv || !in.colorRtv || !in.posSrv)
			return false;

		EnsureProbed(gpuVendorId);

		const int mode = clampr(requestedBackend, int(UPSCALER_OFF), int(UPSCALER_FSR2_RUNTIME));
		if (mode == UPSCALER_OFF)
			return false;

		if (mode != m_lastLoggedMode || qualityMode != m_lastLoggedQuality)
		{
			m_lastLoggedMode = mode;
			m_lastLoggedQuality = qualityMode;

			if (mode == UPSCALER_DLSS_RUNTIME && !m_dlssRuntimeFound)
				Msg("! [UPSCALER] NVIDIA DLSS/DLAA selected but sl.interposer.dll + nvngx_dlss.dll were not found in bin/. Using Native Compute TAA+RCAS fallback.");
			else if (mode == UPSCALER_FSR2_RUNTIME && !m_fsr2RuntimeFound)
				Msg("! [UPSCALER] AMD FSR 2.2 selected but ffx_fsr2_api_dx11_x64.dll was not found in bin/. Using Native Compute TAA+RCAS fallback.");
		}

		// Built-in Native Compute TAA (Halton-16 + 5-tap Catmull-Rom + Karis YCoCg variance clipping) + AMD FidelityFX RCAS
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

private:
	bool m_probed = false;
	bool m_dlssRuntimeFound = false;
	bool m_fsr2RuntimeFound = false;
	u32  m_vendorId = 0;
	int  m_lastLoggedMode = -1;
	int  m_lastLoggedQuality = -1;
};

#endif
