#include "stdafx.h"

#if defined(USE_DX11)

#include "r4_streamline.h"

#pragma comment(lib, "version.lib")

#include "../../3rd party/streamline/include/sl.h"
#include "../../3rd party/streamline/include/sl_dlss.h"
#include "../../3rd party/streamline/include/sl_reflex.h"
#include "../../3rd party/streamline/include/sl_pcl.h"
#include "../../3rd party/streamline/include/sl_matrix_helpers.h"

namespace
{
	void SL_LogCallback(sl::LogType type, const char* msg)
	{
		if (!msg || !msg[0])
			return;
		// Trim trailing newlines
		xr_string s(msg);
		while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
			s.pop_back();
		if (s.empty())
			return;

		if (type == sl::LogType::eError)
			Msg("! [SL] %s", s.c_str());
		else if (type == sl::LogType::eWarn)
			Msg("~ [SL] %s", s.c_str());
		else
			Msg("* [SL] %s", s.c_str());
	}

	uint64_t QueryInterposerSdkVersion(const wchar_t* dllPath)
	{
		DWORD dummy = 0;
		const DWORD sz = GetFileVersionInfoSizeW(dllPath, &dummy);
		if (sz == 0)
			return sl::kSDKVersion;

		xr_vector<u8> buf(sz);
		if (!GetFileVersionInfoW(dllPath, 0, sz, buf.data()))
			return sl::kSDKVersion;

		VS_FIXEDFILEINFO* ffi = nullptr;
		UINT len = 0;
		if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi)
			return sl::kSDKVersion;

		const uint64_t major = HIWORD(ffi->dwFileVersionMS);
		const uint64_t minor = LOWORD(ffi->dwFileVersionMS);
		const uint64_t patch = HIWORD(ffi->dwFileVersionLS);
		if (major == 0)
			return sl::kSDKVersion;

		return (major << 48) | (minor << 32) | (patch << 16) | sl::kSDKVersionMagic;
	}

	sl::DLSSMode MapQualityToDlssMode(int qualityMode)
	{
		switch (qualityMode)
		{
		case 0:  return sl::DLSSMode::eDLAA;
		case 1:  return sl::DLSSMode::eMaxQuality;
		case 2:  return sl::DLSSMode::eBalanced;
		case 3:  return sl::DLSSMode::eMaxPerformance;
		case 4:  return sl::DLSSMode::eUltraPerformance;
		default: return sl::DLSSMode::eDLAA;
		}
	}

	sl::DLSSPreset MapIntToDlssPreset(int preset)
	{
		switch (preset)
		{
		case 5:  return sl::DLSSPreset::ePresetE;
		case 6:  return sl::DLSSPreset::ePresetF;
		case 10: return sl::DLSSPreset::ePresetJ;
		case 11: return sl::DLSSPreset::ePresetK;
		case 12: return sl::DLSSPreset::ePresetL;
		case 13: return sl::DLSSPreset::ePresetM;
		default: return sl::DLSSPreset::eDefault;
		}
	}

	bool ShouldPreferFastCnn(const DXGI_ADAPTER_DESC& desc)
	{
		// Only fall back to legacy CNN Preset E in Auto mode on Turing (RTX 20) or <= 6 GB GPUs
		// where the Transformer model's fixed Tensor-core overhead is disproportionately high.
		// Ampere/Ada/Blackwell (RTX 30/40/50) GPUs get Transformer Preset K for dramatically less ghosting.
		if (desc.DedicatedVideoMemory > 0 && desc.DedicatedVideoMemory <= (SIZE_T(6656) * 1024u * 1024u))
			return true;

		std::wstring name(desc.Description);
		for (wchar_t& ch : name)
			ch = towlower(ch);

		static const wchar_t* const kFastCnnTokens[] = {
			L"rtx 20", L"titan rtx", L"quadro rtx",
			L"2050", L"2060", L"2070", L"2080"
		};
		for (const wchar_t* tok : kFastCnnTokens)
		{
			if (name.find(tok) != std::wstring::npos)
				return true;
		}
		return false;
	}

	sl::float4x4 ToSlMatrix(const Fmatrix& m)
	{
		sl::float4x4 out;
		out[0] = sl::float4(m._11, m._12, m._13, m._14);
		out[1] = sl::float4(m._21, m._22, m._23, m._24);
		out[2] = sl::float4(m._31, m._32, m._33, m._34);
		out[3] = sl::float4(m._41, m._42, m._43, m._44);
		return out;
	}
}

CStreamlineManager& CStreamlineManager::Instance()
{
	static CStreamlineManager s_instance;
	return s_instance;
}

bool CStreamlineManager::Init(ID3D11Device* device, IDXGIAdapter* adapter, void** swapChainPtr)
{
	if (m_initialized)
		return true;
	if (m_initAttempted || !device || !adapter)
		return false;
	m_initAttempted = true;

	DXGI_ADAPTER_DESC desc{};
	if (FAILED(adapter->GetDesc(&desc)))
		return false;

	// Streamline DLSS / Reflex plugins only run on NVIDIA adapters
	if (desc.VendorId != 0x10DEu)
	{
		Msg("* [SL] Non-NVIDIA adapter (0x%04X); NVIDIA Streamline disabled.", desc.VendorId);
		return false;
	}

	m_preferFastCnn = ShouldPreferFastCnn(desc);

	// Resolve executable directory (bin\) so MO2 working directory never breaks plugin discovery
	wchar_t exePath[MAX_PATH] = {};
	if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0)
		return false;

	std::wstring binDir(exePath);
	const size_t slash = binDir.find_last_of(L"\\/");
	if (slash != std::wstring::npos)
		binDir.resize(slash);

	std::wstring interposerPath = binDir + L"\\sl.interposer.dll";
	m_hInterposer = LoadLibraryExW(interposerPath.c_str(), nullptr,
		LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!m_hInterposer)
		m_hInterposer = LoadLibraryW(L"sl.interposer.dll");

	if (!m_hInterposer)
	{
		Msg("* [SL] sl.interposer.dll not found in bin/; NVIDIA DLSS disabled (using Native TAA+RCAS / FSR).");
		return false;
	}

	m_fnInit = GetProcAddress(m_hInterposer, "slInit");
	m_fnShutdown = GetProcAddress(m_hInterposer, "slShutdown");
	m_fnSetD3DDevice = GetProcAddress(m_hInterposer, "slSetD3DDevice");
	m_fnIsFeatureSupported = GetProcAddress(m_hInterposer, "slIsFeatureSupported");
	m_fnGetFeatureFunction = GetProcAddress(m_hInterposer, "slGetFeatureFunction");
	m_fnGetNewFrameToken = GetProcAddress(m_hInterposer, "slGetNewFrameToken");
	m_fnSetConstants = GetProcAddress(m_hInterposer, "slSetConstants");
	m_fnSetTagForFrame = GetProcAddress(m_hInterposer, "slSetTagForFrame");
	m_fnEvaluateFeature = GetProcAddress(m_hInterposer, "slEvaluateFeature");
	m_fnFreeResources = GetProcAddress(m_hInterposer, "slFreeResources");

	if (!m_fnInit || !m_fnShutdown || !m_fnSetD3DDevice || !m_fnIsFeatureSupported ||
		!m_fnGetFeatureFunction || !m_fnGetNewFrameToken || !m_fnSetConstants ||
		!m_fnSetTagForFrame || !m_fnEvaluateFeature)
	{
		Msg("! [SL] sl.interposer.dll is missing required core exports.");
		FreeLibrary(m_hInterposer);
		m_hInterposer = nullptr;
		return false;
	}

	const wchar_t* pluginPaths[1] = { binDir.c_str() };
	const sl::Feature features[3] = { sl::kFeatureDLSS, sl::kFeatureReflex, sl::kFeaturePCL };

	sl::Preferences pref{};
	pref.showConsole = false;
	pref.logLevel = sl::LogLevel::eDefault;
	pref.pathsToPlugins = pluginPaths;
	pref.numPathsToPlugins = 1;
	pref.pathToLogsAndData = nullptr;
	pref.logMessageCallback = SL_LogCallback;
	pref.flags =
		sl::PreferenceFlags::eDisableCLStateTracking |
		sl::PreferenceFlags::eUseManualHooking |
		sl::PreferenceFlags::eUseFrameBasedResourceTagging;
	pref.featuresToLoad = features;
	pref.numFeaturesToLoad = 3;
	pref.applicationId = 231313132;
	pref.engine = sl::EngineType::eCustom;
	pref.engineVersion = "1.5.3";
	pref.renderAPI = sl::RenderAPI::eD3D11;

	const uint64_t sdkVer = QueryInterposerSdkVersion(interposerPath.c_str());
	auto fnInit = reinterpret_cast<PFun_slInit*>(m_fnInit);
	sl::Result res = fnInit(pref, sdkVer);
	if (res != sl::Result::eOk && sdkVer != sl::kSDKVersion)
		res = fnInit(pref, sl::kSDKVersion);

	if (res != sl::Result::eOk)
	{
		Msg("! [SL] slInit failed (result=%d).", int(res));
		FreeLibrary(m_hInterposer);
		m_hInterposer = nullptr;
		return false;
	}

	auto fnSetDev = reinterpret_cast<PFun_slSetD3DDevice*>(m_fnSetD3DDevice);
	res = fnSetDev(device);
	if (res != sl::Result::eOk)
	{
		Msg("! [SL] slSetD3DDevice failed (result=%d).", int(res));
		reinterpret_cast<PFun_slShutdown*>(m_fnShutdown)();
		FreeLibrary(m_hInterposer);
		m_hInterposer = nullptr;
		return false;
	}

	// Upgrade the DXGI swapchain so Present() routes through Streamline's sl.common presentCommon() hook
	if (swapChainPtr && *swapChainPtr)
	{
		if (auto* fnUpgrade = reinterpret_cast<PFun_slUpgradeInterface*>(GetProcAddress(m_hInterposer, "slUpgradeInterface")))
		{
			const sl::Result upRes = fnUpgrade(swapChainPtr);
			if (upRes == sl::Result::eOk)
				Msg("* [SL] Upgraded DXGI swapchain for Streamline presentCommon() lifecycle.");
			else
				Msg("~ [SL] slUpgradeInterface(swapchain) returned %d.", int(upRes));
		}
	}

	sl::AdapterInfo adapterInfo{};
	adapterInfo.deviceLUID = reinterpret_cast<uint8_t*>(&desc.AdapterLuid);
	adapterInfo.deviceLUIDSizeInBytes = sizeof(LUID);

	auto fnIsSupported = reinterpret_cast<PFun_slIsFeatureSupported*>(m_fnIsFeatureSupported);
	auto fnGetFeatFn = reinterpret_cast<PFun_slGetFeatureFunction*>(m_fnGetFeatureFunction);

	if (fnIsSupported(sl::kFeatureDLSS, adapterInfo) == sl::Result::eOk)
	{
		void* fSetOpt = nullptr;
		void* fGetOpt = nullptr;
		if (fnGetFeatFn(sl::kFeatureDLSS, "slDLSSSetOptions", fSetOpt) == sl::Result::eOk && fSetOpt)
		{
			m_fnDlssSetOptions = fSetOpt;
			fnGetFeatFn(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", fGetOpt);
			m_fnDlssGetOptimalSettings = fGetOpt;
			m_dlssSupported = true;
		}
	}

	if (fnIsSupported(sl::kFeatureReflex, adapterInfo) == sl::Result::eOk)
	{
		void* fSetOpt = nullptr;
		void* fSleep = nullptr;
		if (fnGetFeatFn(sl::kFeatureReflex, "slReflexSetOptions", fSetOpt) == sl::Result::eOk &&
			fnGetFeatFn(sl::kFeatureReflex, "slReflexSleep", fSleep) == sl::Result::eOk &&
			fSetOpt && fSleep)
		{
			m_fnReflexSetOptions = fSetOpt;
			m_fnReflexSleep = fSleep;
			m_reflexSupported = true;
		}
	}

	if (fnIsSupported(sl::kFeaturePCL, adapterInfo) == sl::Result::eOk)
	{
		void* fMarker = nullptr;
		if (fnGetFeatFn(sl::kFeaturePCL, "slPCLSetMarker", fMarker) == sl::Result::eOk && fMarker)
		{
			m_fnPclSetMarker = fMarker;
			m_pclSupported = true;
		}
	}

	m_initialized = true;
	Msg("* [SL] NVIDIA Streamline DX11 initialized: DLSS [%s], Reflex [%s], PCL [%s], AutoPreset [%s].",
		m_dlssSupported ? "Ready" : "Unsupported",
		m_reflexSupported ? "Ready" : "Unsupported",
		m_pclSupported ? "Ready" : "Unsupported",
		m_preferFastCnn ? "Fast-CNN (Preset E upscaled / K DLAA)" : "Transformer (Preset K / E UltraPerf)");
	return true;
}

void CStreamlineManager::Shutdown()
{
	if (!m_initialized)
		return;

	FreeViewportResources(0);
	FreeViewportResources(1);

	if (m_fnShutdown)
		reinterpret_cast<PFun_slShutdown*>(m_fnShutdown)();

	m_initialized = false;
	m_initAttempted = false;
	m_dlssSupported = false;
	m_reflexSupported = false;
	m_pclSupported = false;
	m_preferFastCnn = false;
	m_appliedReflexMode.store(-1, std::memory_order_release);
	m_appliedReflexLimitUs.store(0, std::memory_order_release);
	m_simFrameIndex.store(0, std::memory_order_release);
	m_renderFrameIndex.store(0, std::memory_order_release);
	m_simFrameToken = nullptr;
	m_renderFrameToken = nullptr;
	m_renderTokenFresh.store(false, std::memory_order_release);
	m_vpCache[0] = {};
	m_vpCache[1] = {};

	if (m_hInterposer)
	{
		FreeLibrary(m_hInterposer);
		m_hInterposer = nullptr;
	}
}

bool CStreamlineManager::GetOptimalSettings(u32 displayW, u32 displayH, int qualityMode, u32& outRenderW, u32& outRenderH)
{
	if (!m_initialized || !m_dlssSupported || !m_fnDlssGetOptimalSettings || displayW == 0 || displayH == 0)
		return false;

	sl::DLSSOptions opts{};
	opts.mode = MapQualityToDlssMode(qualityMode);
	opts.outputWidth = displayW;
	opts.outputHeight = displayH;

	sl::DLSSOptimalSettings settings{};
	auto fnGetOpt = reinterpret_cast<PFun_slDLSSGetOptimalSettings*>(m_fnDlssGetOptimalSettings);
	if (fnGetOpt(opts, settings) != sl::Result::eOk || settings.optimalRenderWidth == 0 || settings.optimalRenderHeight == 0)
		return false;

	outRenderW = settings.optimalRenderWidth;
	outRenderH = settings.optimalRenderHeight;
	return true;
}

void CStreamlineManager::BeginSimulationFrame(u32 frameIndex, int reflexMode, u32 frameLimitUs)
{
	if (!m_initialized || !m_fnGetNewFrameToken)
		return;

	u32 simIdx = m_simFrameIndex.load(std::memory_order_relaxed);
	const u32 renIdx = m_renderFrameIndex.load(std::memory_order_acquire);
	simIdx = (frameIndex > simIdx) ? frameIndex : (simIdx + 1u);
	if (simIdx <= renIdx)
		simIdx = renIdx + 1u;
	m_simFrameIndex.store(simIdx, std::memory_order_release);

	sl::FrameToken* token = nullptr;
	auto fnToken = reinterpret_cast<PFun_slGetNewFrameToken*>(m_fnGetNewFrameToken);
	if (fnToken(token, &simIdx) == sl::Result::eOk && token)
		m_simFrameToken = token;

	if (m_reflexSupported && m_fnReflexSetOptions)
	{
		const int mode = clampr(reflexMode, 0, 2);
		const u32 targetLimitUs = (mode > 0) ? frameLimitUs : 0u;
		const int prevMode = m_appliedReflexMode.load(std::memory_order_acquire);
		const u32 prevLimit = m_appliedReflexLimitUs.load(std::memory_order_acquire);
		if (mode != prevMode || targetLimitUs != prevLimit)
		{
			sl::ReflexOptions ropts{};
			ropts.mode = (mode == 2) ? sl::ReflexMode::eLowLatencyWithBoost :
				((mode == 1) ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff);
			ropts.frameLimitUs = targetLimitUs;
			ropts.useMarkersToOptimize = (mode > 0 && m_pclSupported);
			auto fnSetReflex = reinterpret_cast<PFun_slReflexSetOptions*>(m_fnReflexSetOptions);
			std::lock_guard<std::mutex> lock(m_reflexMutex);
			if (fnSetReflex(ropts) == sl::Result::eOk)
			{
				const bool modeChanged = (mode != prevMode);
				m_appliedReflexMode.store(mode, std::memory_order_release);
				m_appliedReflexLimitUs.store(targetLimitUs, std::memory_order_release);
				if (modeChanged)
				{
					static const char* kNames[3] = { "Off", "On", "On + Boost" };
					Msg("* [SL] Streamline Reflex set to %s.", kNames[mode]);
				}
			}
		}

		if (m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnReflexSleep && m_simFrameToken)
		{
			PROF_EVENT("Streamline Reflex Sleep", PROF_CAT(Wait));
			auto fnSleep = reinterpret_cast<PFun_slReflexSleep*>(m_fnReflexSleep);
			fnSleep(*reinterpret_cast<sl::FrameToken*>(m_simFrameToken));
		}
	}

	if (m_pclSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnPclSetMarker && m_simFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		const auto& tok = *reinterpret_cast<sl::FrameToken*>(m_simFrameToken);
		fnMarker(sl::PCLMarker::eSimulationStart, tok);
	}
}

void CStreamlineManager::OnSimulationEnd()
{
	if (!m_initialized)
		return;

	if (m_pclSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnPclSetMarker && m_simFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		const auto& tok = *reinterpret_cast<sl::FrameToken*>(m_simFrameToken);
		fnMarker(sl::PCLMarker::eSimulationEnd, tok);
	}

	// Latch simulation frame token for the Render Thread at the quiescent sync boundary
	if (m_simFrameToken)
	{
		std::lock_guard<std::mutex> lock(m_reflexMutex);
		m_renderFrameToken = m_simFrameToken;
		m_renderFrameIndex.store(m_simFrameIndex.load(std::memory_order_acquire), std::memory_order_release);
		m_simFrameToken = nullptr;
		m_renderTokenFresh.store(true, std::memory_order_release);
	}
}

void CStreamlineManager::OnRenderSubmitBegin()
{
	if (!m_initialized)
		return;

	// If BeginSimulationFrame was skipped on this frame (e.g. dwPrecacheFrame > 0 or loading screen),
	// allocate a fresh FrameToken so Streamline never receives new constants on a stale frame token.
	if (!m_renderTokenFresh.load(std::memory_order_acquire) && m_fnGetNewFrameToken)
	{
		std::lock_guard<std::mutex> lock(m_reflexMutex);
		u32 nextRen = std::max(m_renderFrameIndex.load(std::memory_order_acquire), m_simFrameIndex.load(std::memory_order_acquire)) + 1u;
		sl::FrameToken* token = nullptr;
		auto fnToken = reinterpret_cast<PFun_slGetNewFrameToken*>(m_fnGetNewFrameToken);
		if (fnToken(token, &nextRen) == sl::Result::eOk && token)
		{
			m_renderFrameIndex.store(nextRen, std::memory_order_release);
			m_renderFrameToken = token;
			m_renderTokenFresh.store(true, std::memory_order_release);
		}
	}

	if (m_pclSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnPclSetMarker && m_renderFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		const auto& tok = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
		fnMarker(sl::PCLMarker::eRenderSubmitStart, tok);
	}
}

void CStreamlineManager::OnPrePresent()
{
	if (!m_initialized || !m_pclSupported || m_appliedReflexMode.load(std::memory_order_acquire) <= 0 || !m_fnPclSetMarker || !m_renderFrameToken)
		return;

	auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
	const auto& tok = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	fnMarker(sl::PCLMarker::eRenderSubmitEnd, tok);
	fnMarker(sl::PCLMarker::ePresentStart, tok);
}

void CStreamlineManager::OnPostPresent()
{
	if (m_initialized && m_pclSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnPclSetMarker && m_renderFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		const auto& tok = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
		fnMarker(sl::PCLMarker::ePresentEnd, tok);
	}
	m_renderTokenFresh.store(false, std::memory_order_release);
}

void CStreamlineManager::FreeViewportResources(u32 viewportId)
{
	if (!m_initialized || !m_fnFreeResources)
		return;

	const u32 slot = (viewportId == 0) ? 0u : 1u;
	if (m_vpCache[slot].configured)
	{
		sl::ViewportHandle vp(viewportId);
		reinterpret_cast<PFun_slFreeResources*>(m_fnFreeResources)(sl::kFeatureDLSS, vp);
		m_vpCache[slot] = {};
	}
}

bool CStreamlineManager::EvaluateDLSS(ID3D11DeviceContext* ctx, const SStreamlineDlssInputs& in)
{
	if (!m_initialized || !m_dlssSupported || !ctx ||
		!in.colorInputTex || !in.colorOutputTex || !in.depthTex || !in.motionVecTex ||
		in.renderWidth == 0 || in.renderHeight == 0 || in.displayWidth == 0 || in.displayHeight == 0)
		return false;

	// Ensure we have a valid Render FrameToken for this frame
	if (!m_renderFrameToken)
	{
		std::lock_guard<std::mutex> lock(m_reflexMutex);
		u32 renIdx = in.frameIndex;
		sl::FrameToken* token = nullptr;
		auto fnToken = reinterpret_cast<PFun_slGetNewFrameToken*>(m_fnGetNewFrameToken);
		if (fnToken(token, &renIdx) != sl::Result::eOk || !token)
			return false;
		m_renderFrameIndex.store(renIdx, std::memory_order_release);
		m_renderFrameToken = token;
	}

	const sl::FrameToken& frameToken = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	sl::ViewportHandle viewport(in.viewportId);
	const u32 slot = (in.viewportId == 0) ? 0u : 1u;
	const bool hasExposure = (in.exposureTex != nullptr);

	// Configure DLSS options when mode/preset/output resolution/exposure state changes
	auto& cache = m_vpCache[slot];
	if (!cache.configured || cache.mode != in.qualityMode || cache.preset != in.preset ||
		cache.outW != in.displayWidth || cache.outH != in.displayHeight || cache.hdr != in.isHDR ||
		cache.hasExposure != hasExposure)
	{
		sl::DLSSOptions opts{};
		opts.mode = MapQualityToDlssMode(in.qualityMode);
		opts.outputWidth = in.displayWidth;
		opts.outputHeight = in.displayHeight;
		opts.colorBuffersHDR = in.isHDR ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		opts.preExposure = 1.0f;
		opts.exposureScale = 1.0f;
		// AutoExposure is intended for linear HDR inputs; SDR R8G8B8A8_UNORM is already tonemapped & exposed.
		opts.useAutoExposure = (in.isHDR && in.exposureTex == nullptr) ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		opts.alphaUpscalingEnabled = sl::Boolean::eFalse;

		if (in.preset == 0)
		{
			// Auto (Recommended): Adapt AI model to GPU tier so upscaled DLSS modes always beat Native AA.
			// Turing/Ampere/mobile/<=8GB GPUs use fast CNN (Preset E) on upscaled modes and Preset K for DLAA;
			// Ada/Blackwell desktop GPUs (>8GB) use Transformer Preset K (and Preset E for Ultra Performance).
			opts.dlaaPreset = sl::DLSSPreset::ePresetK;
			opts.ultraQualityPreset = sl::DLSSPreset::ePresetK;
			if (m_preferFastCnn)
			{
				opts.qualityPreset = sl::DLSSPreset::ePresetE;
				opts.balancedPreset = sl::DLSSPreset::ePresetE;
				opts.performancePreset = sl::DLSSPreset::ePresetE;
				opts.ultraPerformancePreset = sl::DLSSPreset::ePresetE;
			}
			else
			{
				opts.qualityPreset = sl::DLSSPreset::ePresetK;
				opts.balancedPreset = sl::DLSSPreset::ePresetK;
				opts.performancePreset = sl::DLSSPreset::ePresetK;
				opts.ultraPerformancePreset = sl::DLSSPreset::ePresetE;
			}
		}
		else if (in.preset == 1)
		{
			// Auto (DLSS 4.5 Quality - K/M/L): Per-quality DLSS 4.5 selection
			// (Preset K for DLAA/Quality/Balanced, 2nd-gen Preset M for Performance, Preset L for Ultra Performance).
			opts.dlaaPreset = sl::DLSSPreset::ePresetK;
			opts.qualityPreset = sl::DLSSPreset::ePresetK;
			opts.balancedPreset = sl::DLSSPreset::ePresetK;
			opts.performancePreset = sl::DLSSPreset::ePresetM;
			opts.ultraPerformancePreset = sl::DLSSPreset::ePresetL;
			opts.ultraQualityPreset = sl::DLSSPreset::ePresetK;
		}
		else
		{
			const sl::DLSSPreset p = MapIntToDlssPreset(in.preset);
			opts.dlaaPreset = p;
			opts.qualityPreset = p;
			opts.balancedPreset = p;
			opts.performancePreset = p;
			opts.ultraPerformancePreset = p;
			opts.ultraQualityPreset = p;
		}

		auto fnSetOpts = reinterpret_cast<PFun_slDLSSSetOptions*>(m_fnDlssSetOptions);
		sl::Result r = fnSetOpts(viewport, opts);
		if (r != sl::Result::eOk)
		{
			// Retry with kStructVersion2 for older Streamline plugins
			opts.structVersion = sl::kStructVersion2;
			r = fnSetOpts(viewport, opts);
		}
		if (r != sl::Result::eOk)
		{
			Msg("! [SL] slDLSSSetOptions failed (result=%d, mode=%d, out=%ux%u).", int(r), in.qualityMode, in.displayWidth, in.displayHeight);
			return false;
		}

		Msg("* [SL] DLSS configured: quality=%d preset_mode=%d (%ux%u, hdr=%d).",
			in.qualityMode, in.preset, in.displayWidth, in.displayHeight, in.isHDR ? 1 : 0);

		cache.mode = in.qualityMode;
		cache.preset = in.preset;
		cache.outW = in.displayWidth;
		cache.outH = in.displayHeight;
		cache.hdr = in.isHDR;
		cache.hasExposure = hasExposure;
		cache.configured = true;
	}

	// Build Streamline camera constants (row-major, row-vector matches X-Ray Fmatrix)
	sl::Constants consts{};
	const sl::float4x4 viewToClip = ToSlMatrix(in.proj);
	const sl::float4x4 prevViewToClip = ToSlMatrix(in.prevProj);
	sl::float4x4 clipToView{};
	sl::matrixFullInvert(clipToView, viewToClip);

	const sl::float4x4 worldToView = ToSlMatrix(in.view);
	const sl::float4x4 prevWorldToView = ToSlMatrix(in.prevView);
	sl::float4x4 camToWorld{};
	sl::float4x4 prevCamToWorld{};
	sl::matrixFullInvert(camToWorld, worldToView);
	sl::matrixFullInvert(prevCamToWorld, prevWorldToView);

	sl::float4x4 camToPrevCam{};
	sl::calcCameraToPrevCamera(camToPrevCam, camToWorld, prevCamToWorld);

	sl::float4x4 clipToPrevCam{};
	sl::matrixMul(clipToPrevCam, clipToView, camToPrevCam);
	sl::float4x4 clipToPrevClip{};
	sl::matrixMul(clipToPrevClip, clipToPrevCam, prevViewToClip);
	sl::float4x4 prevClipToClip{};
	sl::matrixFullInvert(prevClipToClip, clipToPrevClip);

	consts.cameraViewToClip = viewToClip;
	consts.clipToCameraView = clipToView;
	consts.clipToPrevClip = clipToPrevClip;
	consts.prevClipToClip = prevClipToClip;

	// ssfx_jitter = (+2*jx/W, +2*jy/H) shifts rasterized pixels by (+jx, -jy) in D3D screen space
	consts.jitterOffset = sl::float2(in.jitterPx.x, -in.jitterPx.y);
	// ssfx_mv_calc stores (currUV - prevUV); Streamline expects prevUV = currUV + mv * mvecScale
	consts.mvecScale = sl::float2(-1.0f, -1.0f);
	consts.cameraPinholeOffset = sl::float2(0.0f, 0.0f);
	consts.cameraPos = sl::float3(in.camPos.x, in.camPos.y, in.camPos.z);
	consts.cameraUp = sl::float3(in.camUp.x, in.camUp.y, in.camUp.z);
	consts.cameraRight = sl::float3(in.camRight.x, in.camRight.y, in.camRight.z);
	consts.cameraFwd = sl::float3(in.camFwd.x, in.camFwd.y, in.camFwd.z);

	consts.cameraNear = in.cameraNear;
	consts.cameraFar = in.cameraFar;
	consts.cameraFOV = in.cameraFovRad;
	consts.cameraAspectRatio = in.cameraAspect;
	consts.motionVectorsInvalidValue = -FLT_MAX;
	consts.depthInverted = sl::Boolean::eFalse;
	consts.cameraMotionIncluded = sl::Boolean::eTrue;
	consts.motionVectors3D = sl::Boolean::eFalse;
	consts.reset = in.resetHistory ? sl::Boolean::eTrue : sl::Boolean::eFalse;
	consts.orthographicProjection = sl::Boolean::eFalse;
	consts.motionVectorsDilated = sl::Boolean::eFalse;
	consts.motionVectorsJittered = sl::Boolean::eFalse;

	auto fnSetConsts = reinterpret_cast<PFun_slSetConstants*>(m_fnSetConstants);
	if (fnSetConsts(consts, frameToken, viewport) != sl::Result::eOk)
		return false;

	// Tag DX11 resources
	sl::Extent renderExt{ 0, 0, in.renderWidth, in.renderHeight };
	sl::Extent displayExt{ 0, 0, in.displayWidth, in.displayHeight };

	sl::Resource resColorIn(sl::ResourceType::eTex2d, in.colorInputTex, 0);
	sl::Resource resColorOut(sl::ResourceType::eTex2d, in.colorOutputTex, 0);
	sl::Resource resDepth(sl::ResourceType::eTex2d, in.depthTex, 0);
	sl::Resource resMvec(sl::ResourceType::eTex2d, in.motionVecTex, 0);
	sl::Resource resReactive(sl::ResourceType::eTex2d, in.reactiveMaskTex, 0);
	sl::Resource resExposure(sl::ResourceType::eTex2d, in.exposureTex, 0);

	sl::ResourceTag tags[6];
	u32 numTags = 0;
	tags[numTags++] = sl::ResourceTag(&resColorIn, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resColorOut, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &displayExt);
	tags[numTags++] = sl::ResourceTag(&resDepth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resMvec, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.reactiveMaskTex)
		tags[numTags++] = sl::ResourceTag(&resReactive, sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.exposureTex)
		tags[numTags++] = sl::ResourceTag(&resExposure, sl::kBufferTypeExposure, sl::ResourceLifecycle::eValidUntilEvaluate, nullptr);

	auto fnSetTag = reinterpret_cast<PFun_slSetTagForFrame*>(m_fnSetTagForFrame);
	if (fnSetTag(frameToken, viewport, tags, numTags, ctx) != sl::Result::eOk)
		return false;

	// Unbind RTV/DSV/SRVs/UAVs before Streamline dispatches its compute shaders
	ID3D11RenderTargetView* nullRtv[4] = {};
	ID3D11ShaderResourceView* nullSrv[8] = {};
	ID3D11UnorderedAccessView* nullUav[4] = {};
	ctx->OMSetRenderTargets(4, nullRtv, nullptr);
	ctx->PSSetShaderResources(0, 8, nullSrv);
	ctx->CSSetShaderResources(0, 8, nullSrv);
	ctx->CSSetUnorderedAccessViews(0, 4, nullUav, nullptr);
	RCache.InvalidatePSResources(8);
	RCache.InvalidateCSResources(8);

	const sl::BaseStructure* inputs[1] = { &viewport };
	auto fnEval = reinterpret_cast<PFun_slEvaluateFeature*>(m_fnEvaluateFeature);
	const sl::Result evalRes = fnEval(sl::kFeatureDLSS, frameToken, inputs, 1, ctx);

	// Clean up compute bindings so X-Ray's RCache starts clean after Invalidate()
	ctx->CSSetShader(nullptr, nullptr, 0);
	ctx->CSSetShaderResources(0, 8, nullSrv);
	ctx->CSSetUnorderedAccessViews(0, 4, nullUav, nullptr);

	if (evalRes != sl::Result::eOk)
	{
		static u32 s_lastErrLog = 0;
		if (Device.dwTimeGlobal - s_lastErrLog > 2000)
		{
			s_lastErrLog = Device.dwTimeGlobal;
			Msg("! [SL] slEvaluateFeature(DLSS) failed (result=%d).", int(evalRes));
		}
		return false;
	}

	return true;
}

#endif
