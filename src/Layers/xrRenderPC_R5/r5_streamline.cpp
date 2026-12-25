#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_streamline.h"
#include "../xrRenderDX12/dx12_device.h"

#pragma comment(lib, "version.lib")

#define ID3D11Resource SL_ID3D11Resource
#define ID3D11Buffer SL_ID3D11Buffer
#define ID3D11Texture2D SL_ID3D11Texture2D
#include "../../3rd party/streamline/include/sl.h"
#include "../../3rd party/streamline/include/sl_dlss.h"
#include "../../3rd party/streamline/include/sl_dlss_d.h"
#include "../../3rd party/streamline/include/sl_dlss_g.h"
#include "../../3rd party/streamline/include/sl_reflex.h"
#include "../../3rd party/streamline/include/sl_pcl.h"
#include "../../3rd party/streamline/include/sl_matrix_helpers.h"
#undef ID3D11Resource
#undef ID3D11Buffer
#undef ID3D11Texture2D

namespace
{
	void SL_LogCallbackDX12(sl::LogType type, const char* msg)
	{
		if (!msg || !msg[0])
			return;
		xr_string s(msg);
		while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
			s.pop_back();
		if (s.empty())
			return;

		if (type == sl::LogType::eError)
			Msg("! [SL DX12] %s", s.c_str());
		else if (type == sl::LogType::eWarn)
			Msg("~ [SL DX12] %s", s.c_str());
		else
			Msg("* [SL DX12] %s", s.c_str());
	}

	uint64_t QueryInterposerSdkVersionDX12(const wchar_t* dllPath)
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

	sl::DLSSMode MapQualityToDlssModeDX12(int qualityMode)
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

	sl::DLSSPreset MapIntToDlssPresetDX12(int preset)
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

	sl::float4x4 ToSlMatrixDX12(const Fmatrix& m)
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

bool CStreamlineManager::InitInterposer(const DXGI_ADAPTER_DESC3& adapterDesc)
{
	if (m_slInited)
		return true;
	if (m_initAttempted)
		return false;
	m_initAttempted = true;

	if (adapterDesc.VendorId != 0x10DEu)
	{
		Msg("* [SL DX12] Non-NVIDIA adapter (0x%04X); NVIDIA Streamline disabled.", adapterDesc.VendorId);
		return false;
	}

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
		Msg("* [SL DX12] sl.interposer.dll not found in bin/; NVIDIA DLSS/DLSS-FG disabled (using Native TAA+RCAS / FSR 3.1.2).");
		return false;
	}

	m_fnInit = GetProcAddress(m_hInterposer, "slInit");
	m_fnShutdown = GetProcAddress(m_hInterposer, "slShutdown");
	m_fnSetD3DDevice = GetProcAddress(m_hInterposer, "slSetD3DDevice");
	m_fnUpgradeInterface = GetProcAddress(m_hInterposer, "slUpgradeInterface");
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
		Msg("! [SL DX12] sl.interposer.dll is missing required core exports.");
		FreeLibrary(m_hInterposer);
		m_hInterposer = nullptr;
		return false;
	}

	const wchar_t* pluginPaths[1] = { binDir.c_str() };
	const sl::Feature features[5] = { sl::kFeatureDLSS, sl::kFeatureDLSS_RR, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };

	sl::Preferences pref{};
	pref.showConsole = false;
	pref.logLevel = sl::LogLevel::eDefault;
	pref.pathsToPlugins = pluginPaths;
	pref.numPathsToPlugins = 1;
	pref.pathToLogsAndData = nullptr;
	pref.logMessageCallback = SL_LogCallbackDX12;
	pref.flags =
		sl::PreferenceFlags::eDisableCLStateTracking |
		sl::PreferenceFlags::eUseManualHooking |
		sl::PreferenceFlags::eUseFrameBasedResourceTagging;
	pref.featuresToLoad = features;
	pref.numFeaturesToLoad = 5;
	pref.applicationId = 231313132;
	pref.engine = sl::EngineType::eCustom;
	// Leave projectId and engineVersion null so Streamline v2.14+ selects ApplicationId mode
	// instead of ProjectId mode (which fails NGX 0xBAD00005 in sl.dlss_d when projectId is empty).
	pref.projectId = nullptr;
	pref.engineVersion = nullptr;
	pref.renderAPI = sl::RenderAPI::eD3D12;

	const uint64_t sdkVer = QueryInterposerSdkVersionDX12(interposerPath.c_str());
	auto fnInit = reinterpret_cast<PFun_slInit*>(m_fnInit);
	sl::Result res = fnInit(pref, sdkVer);
	if (res != sl::Result::eOk && sdkVer != sl::kSDKVersion)
		res = fnInit(pref, sl::kSDKVersion);

	if (res != sl::Result::eOk)
	{
		Msg("! [SL DX12] slInit failed (result=%d).", int(res));
		FreeLibrary(m_hInterposer);
		m_hInterposer = nullptr;
		return false;
	}

	m_slInited = true;
	return true;
}

bool CStreamlineManager::UpgradeInterface(void** ppInterface)
{
	if (!m_slInited || !m_fnUpgradeInterface || !ppInterface || !*ppInterface)
		return false;
	auto fnUpgrade = reinterpret_cast<PFun_slUpgradeInterface*>(m_fnUpgradeInterface);
	return fnUpgrade(ppInterface) == sl::Result::eOk;
}

bool CStreamlineManager::AttachDeviceAndSwapChain(ID3D12Device* device, const DXGI_ADAPTER_DESC3& adapterDesc,
	void** swapChainPtr, void** commandQueuePtr)
{
	if (m_initialized)
		return true;
	if (!device)
		return false;
	if (!m_slInited && !InitInterposer(adapterDesc))
		return false;

	auto fnSetDev = reinterpret_cast<PFun_slSetD3DDevice*>(m_fnSetD3DDevice);
	const sl::Result res = fnSetDev(device);
	if (res != sl::Result::eOk)
	{
		Msg("! [SL DX12] slSetD3DDevice failed (result=%d).", int(res));
		Shutdown();
		return false;
	}

	// Note: under eUseManualHooking, Streamline upgrades IDXGISwapChain (below) and hooks via slSetD3DDevice;
	// ID3D12CommandQueue is not an upgradeable interface in slUpgradeInterface.
	(void)commandQueuePtr;

	sl::AdapterInfo adapterInfo{};
	LUID luid = adapterDesc.AdapterLuid;
	adapterInfo.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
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

	if (fnIsSupported(sl::kFeatureDLSS_RR, adapterInfo) == sl::Result::eOk)
	{
		void* fSetOpt = nullptr;
		void* fGetOpt = nullptr;
		if (fnGetFeatFn(sl::kFeatureDLSS_RR, "slDLSSDSetOptions", fSetOpt) == sl::Result::eOk && fSetOpt)
		{
			m_fnDlssRRSetOptions = fSetOpt;
			fnGetFeatFn(sl::kFeatureDLSS_RR, "slDLSSDGetOptimalSettings", fGetOpt);
			m_fnDlssRRGetOptimalSettings = fGetOpt;
			m_dlssRRSupported = true;
		}
	}

	if (fnIsSupported(sl::kFeatureDLSS_G, adapterInfo) == sl::Result::eOk)
	{
		void* fSetOpt = nullptr;
		void* fGetState = nullptr;
		if (fnGetFeatFn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fSetOpt) == sl::Result::eOk &&
			fnGetFeatFn(sl::kFeatureDLSS_G, "slDLSSGGetState", fGetState) == sl::Result::eOk &&
			fSetOpt && fGetState)
		{
			if (swapChainPtr && *swapChainPtr && UpgradeInterface(swapChainPtr))
			{
				m_fnDlssGSetOptions = fSetOpt;
				m_fnDlssGGetState = fGetState;
				m_dlssGSupported = true;
				Msg("* [SL DX12] Upgraded DXGI swapchain for Streamline presentCommon() & DLSS-G.");
			}
			else
			{
				Msg("~ [SL DX12] DXGI swapchain upgrade failed; DLSS-G disabled.");
			}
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
	Msg("* [SL DX12] NVIDIA Streamline DX12 initialized: DLSS [%s], DLSS-RR [%s], DLSS-FG [%s, max=%ux], Reflex [%s], PCL [%s].",
		m_dlssSupported ? "Ready" : "Unsupported",
		m_dlssRRSupported ? "Ready" : "Unsupported",
		m_dlssGSupported ? "Ready" : "Unsupported", m_dlssGMaxFrames + 1u,
		m_reflexSupported ? "Ready" : "Unsupported",
		m_pclSupported ? "Ready" : "Unsupported");
	return true;
}

void CStreamlineManager::ReleaseDeviceResources()
{
	if (!m_initialized)
		return;

	DisableFrameGeneration(true);
	FreeViewportResources(0);
	FreeViewportResources(1);
	m_initialized = false;
	m_dlssRRActive.store(false, std::memory_order_release);
}

void CStreamlineManager::Shutdown()
{
	if (!m_slInited && !m_initialized)
		return;

	if (m_initialized)
		ReleaseDeviceResources();

	if (m_fnShutdown && m_slInited)
		reinterpret_cast<PFun_slShutdown*>(m_fnShutdown)();

	m_initialized = false;
	m_slInited = false;
	m_initAttempted = false;
	m_dlssSupported = false;
	m_dlssRRSupported = false;
	m_dlssRRActive = false;
	m_dlssGSupported = false;
	m_reflexSupported = false;
	m_pclSupported = false;
	m_appliedReflexMode = -1;
	m_appliedReflexLimitUs = 0;
	m_dlssGAppliedMode = 0;
	m_dlssGAppliedW = 0;
	m_dlssGAppliedH = 0;
	m_simFrameIndex = 0;
	m_renderFrameIndex = 0;
	m_simFrameToken = nullptr;
	m_renderFrameToken = nullptr;
	m_renderTokenFresh = false;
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
	opts.mode = MapQualityToDlssModeDX12(qualityMode);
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

	sl::FrameToken* simTok = nullptr;
	int appliedMode = 0;
	{
		std::lock_guard<std::mutex> lock(m_slMutex);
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
		simTok = reinterpret_cast<sl::FrameToken*>(m_simFrameToken);

		if (m_reflexSupported && m_fnReflexSetOptions)
		{
			const int mode = clampr(reflexMode, 0, 2);
			const u32 targetLimitUs = (mode > 0) ? frameLimitUs : 0u;
			const int prevMode = m_appliedReflexMode.load(std::memory_order_relaxed);
			const u32 prevLimit = m_appliedReflexLimitUs.load(std::memory_order_relaxed);
			if (mode != prevMode || targetLimitUs != prevLimit)
			{
				sl::ReflexOptions ropts{};
				ropts.mode = (mode == 2) ? sl::ReflexMode::eLowLatencyWithBoost :
					((mode == 1) ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff);
				ropts.frameLimitUs = targetLimitUs;
				ropts.useMarkersToOptimize = (mode > 0 && m_pclSupported);
				auto fnSetReflex = reinterpret_cast<PFun_slReflexSetOptions*>(m_fnReflexSetOptions);
				if (fnSetReflex(ropts) == sl::Result::eOk)
				{
					const bool modeChanged = (mode != prevMode);
					m_appliedReflexMode.store(mode, std::memory_order_release);
					m_appliedReflexLimitUs.store(targetLimitUs, std::memory_order_release);
					if (modeChanged)
					{
						static const char* kNames[3] = { "Off", "On", "On + Boost" };
						Msg("* [SL DX12] Streamline Reflex set to %s.", kNames[mode]);
					}
				}
			}
		}
		appliedMode = m_appliedReflexMode.load(std::memory_order_acquire);
	}

	if (m_reflexSupported && appliedMode > 0 && m_fnReflexSleep && simTok)
	{
		auto fnSleep = reinterpret_cast<PFun_slReflexSleep*>(m_fnReflexSleep);
		fnSleep(*simTok);
	}

	if (m_pclSupported && appliedMode > 0 && m_fnPclSetMarker && simTok)
	{
		std::lock_guard<std::mutex> lock(m_slMutex);
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		fnMarker(sl::PCLMarker::eSimulationStart, *simTok);
	}
}

void CStreamlineManager::OnSimulationEnd()
{
	if (!m_initialized)
		return;

	std::lock_guard<std::mutex> lock(m_slMutex);
	if (m_pclSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnPclSetMarker && m_simFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		fnMarker(sl::PCLMarker::eSimulationEnd, *reinterpret_cast<sl::FrameToken*>(m_simFrameToken));
	}

	if (m_simFrameToken)
	{
		m_pendingRenderFrameToken = m_simFrameToken;
		m_renderFrameIndex.store(m_simFrameIndex.load(std::memory_order_acquire), std::memory_order_release);
		m_simFrameToken = nullptr;
		m_renderTokenFresh = true;
	}
}

void CStreamlineManager::OnRenderSubmitBegin()
{
	if (!m_initialized)
		return;

	std::lock_guard<std::mutex> lock(m_slMutex);
	if (m_renderTokenFresh && m_pendingRenderFrameToken)
	{
		m_renderFrameToken = m_pendingRenderFrameToken;
		m_pendingRenderFrameToken = nullptr;
		m_renderTokenFresh = false;
	}
	else if (m_fnGetNewFrameToken)
	{
		u32 renIdx = std::max(m_renderFrameIndex.load(std::memory_order_relaxed),
			m_simFrameIndex.load(std::memory_order_acquire)) + 1u;
		m_renderFrameIndex.store(renIdx, std::memory_order_release);
		sl::FrameToken* token = nullptr;
		auto fnToken = reinterpret_cast<PFun_slGetNewFrameToken*>(m_fnGetNewFrameToken);
		if (fnToken(token, &renIdx) == sl::Result::eOk && token)
			m_renderFrameToken = token;
	}
	m_constantsSubmittedToken = nullptr;

	if (m_pclSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0 && m_fnPclSetMarker && m_renderFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		fnMarker(sl::PCLMarker::eRenderSubmitStart, *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken));
	}
}

void CStreamlineManager::OnPrePresent()
{
	if (!m_initialized || !m_pclSupported || m_appliedReflexMode.load(std::memory_order_acquire) <= 0 || !m_fnPclSetMarker)
		return;
	std::lock_guard<std::mutex> lock(m_slMutex);
	if (!m_renderFrameToken)
		return;
	auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
	const auto& tok = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	fnMarker(sl::PCLMarker::eRenderSubmitEnd, tok);
	fnMarker(sl::PCLMarker::ePresentStart, tok);
}

void CStreamlineManager::OnPostPresent()
{
	if (!m_initialized || !m_pclSupported || m_appliedReflexMode.load(std::memory_order_acquire) <= 0 || !m_fnPclSetMarker)
		return;
	std::lock_guard<std::mutex> lock(m_slMutex);
	if (m_renderFrameToken)
	{
		auto fnMarker = reinterpret_cast<PFun_slPCLSetMarker*>(m_fnPclSetMarker);
		fnMarker(sl::PCLMarker::ePresentEnd, *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken));
	}
}

void CStreamlineManager::DisableFrameGeneration(bool freeResources)
{
	if (!m_initialized || !m_dlssGSupported || !m_fnDlssGSetOptions)
		return;
	sl::ViewportHandle vp(0);
	if (m_dlssGAppliedMode.load(std::memory_order_acquire) != 0)
	{
		sl::DLSSGOptions opts{};
		opts.mode = sl::DLSSGMode::eOff;
		reinterpret_cast<PFun_slDLSSGSetOptions*>(m_fnDlssGSetOptions)(vp, opts);
		m_dlssGAppliedMode.store(0, std::memory_order_release);
		m_dlssGAppliedW = 0;
		m_dlssGAppliedH = 0;
	}
	if (freeResources && m_fnFreeResources)
	{
		// Per sl_core_api.h: command lists referencing Streamline features must finish on GPU before slFreeResources
		auto& dev = xrDX12::CDx12Device::Instance();
		if (dev.IsCreated())
			dev.FlushAllQueues();
		reinterpret_cast<PFun_slFreeResources*>(m_fnFreeResources)(sl::kFeatureDLSS_G, vp);
	}
}

void CStreamlineManager::FreeViewportResources(u32 viewportId)
{
	if (!m_initialized || !m_fnFreeResources)
		return;
	const u32 slot = (viewportId == 0) ? 0u : 1u;
	if (m_vpCache[slot].configured)
	{
		auto& dev = xrDX12::CDx12Device::Instance();
		if (dev.IsCreated())
			dev.FlushAllQueues();
		sl::ViewportHandle vp(viewportId);
		reinterpret_cast<PFun_slFreeResources*>(m_fnFreeResources)(
			m_vpCache[slot].isRR ? sl::kFeatureDLSS_RR : sl::kFeatureDLSS, vp);
		m_vpCache[slot] = {};
		if (slot == 0)
			m_dlssRRActive.store(false, std::memory_order_release);
	}
}

bool CStreamlineManager::SubmitFrameConstants(const SStreamlineFrameConsts& fc, u32 viewportId)
{
	if (!m_renderFrameToken || !m_fnSetConstants)
		return false;

	const sl::FrameToken& frameToken = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	sl::ViewportHandle viewport(viewportId);

	const sl::float4x4 viewToClip = ToSlMatrixDX12(fc.proj);
	const sl::float4x4 prevViewToClip = ToSlMatrixDX12(fc.prevProj);
	sl::float4x4 clipToView{};
	sl::matrixFullInvert(clipToView, viewToClip);

	const sl::float4x4 worldToView = ToSlMatrixDX12(fc.view);
	const sl::float4x4 prevWorldToView = ToSlMatrixDX12(fc.prevView);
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

	sl::Constants consts{};
	consts.cameraViewToClip = viewToClip;
	consts.clipToCameraView = clipToView;
	consts.clipToPrevClip = clipToPrevClip;
	consts.prevClipToClip = prevClipToClip;
	consts.jitterOffset = sl::float2(fc.jitterPx.x, -fc.jitterPx.y);
	consts.mvecScale = sl::float2(-1.0f, -1.0f);
	consts.cameraPinholeOffset = sl::float2(0.0f, 0.0f);
	consts.cameraPos = sl::float3(fc.camPos.x, fc.camPos.y, fc.camPos.z);
	consts.cameraUp = sl::float3(fc.camUp.x, fc.camUp.y, fc.camUp.z);
	consts.cameraRight = sl::float3(fc.camRight.x, fc.camRight.y, fc.camRight.z);
	consts.cameraFwd = sl::float3(fc.camFwd.x, fc.camFwd.y, fc.camFwd.z);
	consts.cameraNear = fc.cameraNear;
	consts.cameraFar = fc.cameraFar;
	consts.cameraFOV = fc.cameraFovRad;
	consts.cameraAspectRatio = fc.cameraAspect;
	consts.motionVectorsInvalidValue = -FLT_MAX;
	consts.depthInverted = sl::Boolean::eFalse;
	consts.cameraMotionIncluded = sl::Boolean::eTrue;
	consts.motionVectors3D = sl::Boolean::eFalse;
	consts.reset = fc.resetHistory ? sl::Boolean::eTrue : sl::Boolean::eFalse;
	consts.orthographicProjection = sl::Boolean::eFalse;
	consts.motionVectorsDilated = sl::Boolean::eFalse;
	consts.motionVectorsJittered = sl::Boolean::eFalse;

	auto fnSetConsts = reinterpret_cast<PFun_slSetConstants*>(m_fnSetConstants);
	if (fnSetConsts(consts, frameToken, viewport) != sl::Result::eOk)
		return false;

	if (viewportId == 0)
		m_constantsSubmittedToken = m_renderFrameToken;
	return true;
}

bool CStreamlineManager::EvaluateDLSS(ID3D12GraphicsCommandList* cmd, const SStreamlineDlssInputs& in)
{
	if (!m_initialized || !m_dlssSupported || !cmd ||
		!in.colorInputRes || !in.colorOutputRes || !in.depthRes || !in.motionVecRes ||
		in.renderWidth == 0 || in.renderHeight == 0 || in.displayWidth == 0 || in.displayHeight == 0)
		return false;

	if (!m_renderFrameToken)
	{
		std::lock_guard<std::mutex> lock(m_slMutex);
		u32 idx = in.frameIndex;
		m_renderFrameIndex.store(idx, std::memory_order_release);
		sl::FrameToken* token = nullptr;
		auto fnToken = reinterpret_cast<PFun_slGetNewFrameToken*>(m_fnGetNewFrameToken);
		if (fnToken(token, &idx) != sl::Result::eOk || !token)
			return false;
		m_renderFrameToken = token;
	}

	const sl::FrameToken& frameToken = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	sl::ViewportHandle viewport(in.viewportId);
	const u32 slot = (in.viewportId == 0) ? 0u : 1u;

	auto& cache = m_vpCache[slot];
	if (cache.configured && cache.isRR)
		FreeViewportResources(in.viewportId);
	if (slot == 0)
		m_dlssRRActive.store(false, std::memory_order_release);

	const bool hasExposure = (in.exposureRes != nullptr);
	if (!cache.configured || cache.isRR || cache.mode != in.qualityMode || cache.preset != in.preset ||
		cache.outW != in.displayWidth || cache.outH != in.displayHeight || cache.hdr != in.isHDR ||
		cache.hasExposure != hasExposure)
	{
		sl::DLSSOptions opts{};
		opts.mode = MapQualityToDlssModeDX12(in.qualityMode);
		opts.outputWidth = in.displayWidth;
		opts.outputHeight = in.displayHeight;
		opts.colorBuffersHDR = in.isHDR ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		opts.preExposure = 1.0f;
		opts.exposureScale = 1.0f;
		// AutoExposure is intended for linear HDR inputs; SDR R8G8B8A8_UNORM is already tonemapped & exposed.
		opts.useAutoExposure = (in.isHDR && in.exposureRes == nullptr) ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		opts.alphaUpscalingEnabled = sl::Boolean::eFalse;

		if (in.preset == 0)
		{
			// Default Auto mode to DLSS 4 Transformer Preset K across quality tiers for crisp anti-ghosting.
			opts.dlaaPreset = sl::DLSSPreset::ePresetK;
			opts.ultraQualityPreset = sl::DLSSPreset::ePresetK;
			opts.qualityPreset = sl::DLSSPreset::ePresetK;
			opts.balancedPreset = sl::DLSSPreset::ePresetK;
			opts.performancePreset = sl::DLSSPreset::ePresetK;
			opts.ultraPerformancePreset = sl::DLSSPreset::ePresetK;
		}
		else if (in.preset == 1)
		{
			opts.dlaaPreset = sl::DLSSPreset::ePresetK;
			opts.qualityPreset = sl::DLSSPreset::ePresetK;
			opts.balancedPreset = sl::DLSSPreset::ePresetK;
			opts.performancePreset = sl::DLSSPreset::ePresetM;
			opts.ultraPerformancePreset = sl::DLSSPreset::ePresetL;
			opts.ultraQualityPreset = sl::DLSSPreset::ePresetK;
		}
		else
		{
			const sl::DLSSPreset p = MapIntToDlssPresetDX12(in.preset);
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
			opts.structVersion = sl::kStructVersion2;
			r = fnSetOpts(viewport, opts);
		}
		if (r != sl::Result::eOk)
		{
			Msg("! [SL DX12] slDLSSSetOptions failed (result=%d, mode=%d, out=%ux%u).", int(r), in.qualityMode, in.displayWidth, in.displayHeight);
			return false;
		}

		Msg("* [SL DX12] DLSS configured: quality=%d preset_mode=%d (%ux%u, hdr=%d, exposure=%d).",
			in.qualityMode, in.preset, in.displayWidth, in.displayHeight, in.isHDR ? 1 : 0, hasExposure ? 1 : 0);

		cache.mode = in.qualityMode;
		cache.preset = in.preset;
		cache.outW = in.displayWidth;
		cache.outH = in.displayHeight;
		cache.hdr = in.isHDR;
		cache.hasExposure = hasExposure;
		cache.isRR = false;
		cache.configured = true;
	}

	sl::Constants consts{};
	const sl::float4x4 viewToClip = ToSlMatrixDX12(in.proj);
	const sl::float4x4 prevViewToClip = ToSlMatrixDX12(in.prevProj);
	sl::float4x4 clipToView{};
	sl::matrixFullInvert(clipToView, viewToClip);

	const sl::float4x4 worldToView = ToSlMatrixDX12(in.view);
	const sl::float4x4 prevWorldToView = ToSlMatrixDX12(in.prevView);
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
	consts.jitterOffset = sl::float2(in.jitterPx.x, -in.jitterPx.y);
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
	if (in.viewportId == 0)
		m_constantsSubmittedToken = m_renderFrameToken;

	sl::Extent renderExt{ 0, 0, in.renderWidth, in.renderHeight };
	sl::Extent displayExt{ 0, 0, in.displayWidth, in.displayHeight };

	sl::Resource resColorIn(sl::ResourceType::eTex2d, in.colorInputRes, uint32_t(in.colorInputState));
	sl::Resource resColorOut(sl::ResourceType::eTex2d, in.colorOutputRes, uint32_t(in.colorOutputState));
	sl::Resource resDepth(sl::ResourceType::eTex2d, in.depthRes, uint32_t(in.depthState));
	sl::Resource resMvec(sl::ResourceType::eTex2d, in.motionVecRes, uint32_t(in.motionVecState));
	sl::Resource resReactive(sl::ResourceType::eTex2d, in.reactiveMaskRes, uint32_t(in.reactiveMaskState));
	sl::Resource resTransparency(sl::ResourceType::eTex2d, in.transparencyMaskRes, uint32_t(in.transparencyMaskState));
	sl::Resource resExposure(sl::ResourceType::eTex2d, in.exposureRes, uint32_t(in.exposureState));

	sl::ResourceTag tags[7];
	u32 numTags = 0;
	tags[numTags++] = sl::ResourceTag(&resColorIn, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resColorOut, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &displayExt);
	tags[numTags++] = sl::ResourceTag(&resDepth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resMvec, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.reactiveMaskRes)
		tags[numTags++] = sl::ResourceTag(&resReactive, sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.transparencyMaskRes)
		tags[numTags++] = sl::ResourceTag(&resTransparency, sl::kBufferTypeTransparencyAndCompositionMaskHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.exposureRes)
		tags[numTags++] = sl::ResourceTag(&resExposure, sl::kBufferTypeExposure, sl::ResourceLifecycle::eValidUntilEvaluate, nullptr);

	auto fnSetTag = reinterpret_cast<PFun_slSetTagForFrame*>(m_fnSetTagForFrame);
	if (fnSetTag(frameToken, viewport, tags, numTags, cmd) != sl::Result::eOk)
		return false;

	const sl::BaseStructure* inputs[1] = { &viewport };
	auto fnEval = reinterpret_cast<PFun_slEvaluateFeature*>(m_fnEvaluateFeature);
	const sl::Result evalRes = fnEval(sl::kFeatureDLSS, frameToken, inputs, 1, cmd);

	if (evalRes != sl::Result::eOk)
	{
		static u32 s_lastErrLog = 0;
		if (Device.dwTimeGlobal - s_lastErrLog > 2000)
		{
			s_lastErrLog = Device.dwTimeGlobal;
			Msg("! [SL DX12] slEvaluateFeature(DLSS) failed (result=%d).", int(evalRes));
		}
		return false;
	}
	return true;
}

bool CStreamlineManager::EvaluateDLSSRR(ID3D12GraphicsCommandList* cmd, const SStreamlineDlssInputs& in)
{
	if (!m_initialized || !m_dlssRRSupported || !m_fnDlssRRSetOptions || !cmd ||
		!in.colorInputRes || !in.colorOutputRes || !in.depthRes || !in.motionVecRes ||
		!in.diffuseAlbedoRes || !in.specularAlbedoRes || !in.normalRoughnessRes ||
		in.renderWidth == 0 || in.renderHeight == 0 || in.displayWidth == 0 || in.displayHeight == 0)
		return false;

	if (!m_renderFrameToken)
	{
		std::lock_guard<std::mutex> lock(m_slMutex);
		u32 idx = in.frameIndex;
		m_renderFrameIndex.store(idx, std::memory_order_release);
		sl::FrameToken* token = nullptr;
		auto fnToken = reinterpret_cast<PFun_slGetNewFrameToken*>(m_fnGetNewFrameToken);
		if (fnToken(token, &idx) != sl::Result::eOk || !token)
			return false;
		m_renderFrameToken = token;
	}

	const sl::FrameToken& frameToken = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	sl::ViewportHandle viewport(in.viewportId);
	const u32 slot = (in.viewportId == 0) ? 0u : 1u;

	auto& cache = m_vpCache[slot];
	if (cache.configured && !cache.isRR)
		FreeViewportResources(in.viewportId);

	const sl::float4x4 viewToClip = ToSlMatrixDX12(in.proj);
	const sl::float4x4 prevViewToClip = ToSlMatrixDX12(in.prevProj);
	sl::float4x4 clipToView{};
	sl::matrixFullInvert(clipToView, viewToClip);

	const sl::float4x4 worldToView = ToSlMatrixDX12(in.view);
	const sl::float4x4 prevWorldToView = ToSlMatrixDX12(in.prevView);
	sl::float4x4 camToWorld{};
	sl::float4x4 prevCamToWorld{};
	sl::matrixFullInvert(camToWorld, worldToView);
	sl::matrixFullInvert(prevCamToWorld, prevWorldToView);

	// DLSSDOptions carries per-frame world<->view matrices, so update cleanly every frame
	{
		sl::DLSSDOptions opts{};
		opts.mode = MapQualityToDlssModeDX12(in.qualityMode);
		opts.outputWidth = in.displayWidth;
		opts.outputHeight = in.displayHeight;
		opts.sharpness = 0.0f;
		opts.preExposure = 1.0f;
		opts.exposureScale = 1.0f;
		// Match actual color space of rt_Generic_0: SDR in RGBA8 mode, linear HDR in FP16 HDR10 mode.
		const bool rrUseHdr = in.isHDR;
		opts.colorBuffersHDR = rrUseHdr ? sl::Boolean::eTrue : sl::Boolean::eFalse;
		opts.normalRoughnessMode = sl::DLSSDNormalRoughnessMode::ePacked;
		opts.worldToCameraView = worldToView;
		opts.cameraViewToWorld = camToWorld;
		opts.alphaUpscalingEnabled = sl::Boolean::eFalse;
		opts.dlaaPreset = sl::DLSSDPreset::ePresetF;
		opts.qualityPreset = sl::DLSSDPreset::ePresetF;
		opts.balancedPreset = sl::DLSSDPreset::ePresetF;
		opts.performancePreset = sl::DLSSDPreset::ePresetF;
		opts.ultraPerformancePreset = sl::DLSSDPreset::ePresetF;
		opts.ultraQualityPreset = sl::DLSSDPreset::ePresetF;

		auto fnSetOpts = reinterpret_cast<PFun_slDLSSDSetOptions*>(m_fnDlssRRSetOptions);
		sl::Result r = fnSetOpts(viewport, opts);
		if (r != sl::Result::eOk)
		{
			opts.structVersion = sl::kStructVersion2;
			r = fnSetOpts(viewport, opts);
		}
		if (r != sl::Result::eOk)
		{
			static u32 s_lastErrLog = 0;
			if (Device.dwTimeGlobal - s_lastErrLog > 2000)
			{
				s_lastErrLog = Device.dwTimeGlobal;
				Msg("! [SL DX12] slDLSSDSetOptions failed (result=%d, mode=%d, out=%ux%u).", int(r), in.qualityMode, in.displayWidth, in.displayHeight);
			}
			return false;
		}

		const bool rrHasExposure = (in.exposureRes != nullptr);
		if (!cache.configured || !cache.isRR || cache.mode != in.qualityMode ||
			cache.outW != in.displayWidth || cache.outH != in.displayHeight || cache.hdr != rrUseHdr ||
			cache.hasExposure != rrHasExposure)
		{
			Msg("* [SL DX12] DLSS Ray Reconstruction (Transformer Preset F) active: quality=%d (%ux%u -> %ux%u, hdr=%d, exposure=%d).",
				in.qualityMode, in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight, rrUseHdr ? 1 : 0, rrHasExposure ? 1 : 0);
			cache.mode = in.qualityMode;
			cache.preset = in.preset;
			cache.outW = in.displayWidth;
			cache.outH = in.displayHeight;
			cache.hdr = rrUseHdr;
			cache.hasExposure = rrHasExposure;
			cache.isRR = true;
			cache.configured = true;
		}
	}

	sl::float4x4 camToPrevCam{};
	sl::calcCameraToPrevCamera(camToPrevCam, camToWorld, prevCamToWorld);
	sl::float4x4 clipToPrevCam{};
	sl::matrixMul(clipToPrevCam, clipToView, camToPrevCam);
	sl::float4x4 clipToPrevClip{};
	sl::matrixMul(clipToPrevClip, clipToPrevCam, prevViewToClip);
	sl::float4x4 prevClipToClip{};
	sl::matrixFullInvert(prevClipToClip, clipToPrevClip);

	sl::Constants consts{};
	consts.cameraViewToClip = viewToClip;
	consts.clipToCameraView = clipToView;
	consts.clipToPrevClip = clipToPrevClip;
	consts.prevClipToClip = prevClipToClip;
	consts.jitterOffset = sl::float2(in.jitterPx.x, -in.jitterPx.y);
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
	if (in.viewportId == 0)
		m_constantsSubmittedToken = m_renderFrameToken;

	sl::Extent renderExt{ 0, 0, in.renderWidth, in.renderHeight };
	sl::Extent displayExt{ 0, 0, in.displayWidth, in.displayHeight };

	sl::Resource resColorIn(sl::ResourceType::eTex2d, in.colorInputRes, uint32_t(in.colorInputState));
	sl::Resource resColorOut(sl::ResourceType::eTex2d, in.colorOutputRes, uint32_t(in.colorOutputState));
	sl::Resource resDepth(sl::ResourceType::eTex2d, in.depthRes, uint32_t(in.depthState));
	sl::Resource resMvec(sl::ResourceType::eTex2d, in.motionVecRes, uint32_t(in.motionVecState));
	sl::Resource resDiffAlbedo(sl::ResourceType::eTex2d, in.diffuseAlbedoRes, uint32_t(in.diffuseAlbedoState));
	sl::Resource resSpecAlbedo(sl::ResourceType::eTex2d, in.specularAlbedoRes, uint32_t(in.specularAlbedoState));
	sl::Resource resNormRough(sl::ResourceType::eTex2d, in.normalRoughnessRes, uint32_t(in.normalRoughnessState));
	sl::Resource resSpecHitDist(sl::ResourceType::eTex2d, in.specularHitDistRes, uint32_t(in.specularHitDistState));
	sl::Resource resReactive(sl::ResourceType::eTex2d, in.reactiveMaskRes, uint32_t(in.reactiveMaskState));
	sl::Resource resTransparency(sl::ResourceType::eTex2d, in.transparencyMaskRes, uint32_t(in.transparencyMaskState));
	sl::Resource resExposure(sl::ResourceType::eTex2d, in.exposureRes, uint32_t(in.exposureState));

	sl::ResourceTag tags[11];
	u32 numTags = 0;
	tags[numTags++] = sl::ResourceTag(&resColorIn, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resColorOut, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &displayExt);
	tags[numTags++] = sl::ResourceTag(&resDepth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resMvec, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resDiffAlbedo, sl::kBufferTypeAlbedo, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resSpecAlbedo, sl::kBufferTypeSpecularAlbedo, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	tags[numTags++] = sl::ResourceTag(&resNormRough, sl::kBufferTypeNormalRoughness, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.specularHitDistRes)
		tags[numTags++] = sl::ResourceTag(&resSpecHitDist, sl::kBufferTypeSpecularHitDistance, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.reactiveMaskRes)
		tags[numTags++] = sl::ResourceTag(&resReactive, sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.transparencyMaskRes)
		tags[numTags++] = sl::ResourceTag(&resTransparency, sl::kBufferTypeTransparencyAndCompositionMaskHint, sl::ResourceLifecycle::eValidUntilEvaluate, &renderExt);
	if (in.exposureRes)
		tags[numTags++] = sl::ResourceTag(&resExposure, sl::kBufferTypeExposure, sl::ResourceLifecycle::eValidUntilEvaluate, nullptr);

	auto fnSetTag = reinterpret_cast<PFun_slSetTagForFrame*>(m_fnSetTagForFrame);
	if (fnSetTag(frameToken, viewport, tags, numTags, cmd) != sl::Result::eOk)
		return false;

	const sl::BaseStructure* inputs[1] = { &viewport };
	auto fnEval = reinterpret_cast<PFun_slEvaluateFeature*>(m_fnEvaluateFeature);
	const sl::Result evalRes = fnEval(sl::kFeatureDLSS_RR, frameToken, inputs, 1, cmd);

	if (evalRes != sl::Result::eOk)
	{
		static u32 s_lastErrLog = 0;
		if (Device.dwTimeGlobal - s_lastErrLog > 2000)
		{
			s_lastErrLog = Device.dwTimeGlobal;
			Msg("! [SL DX12] slEvaluateFeature(DLSS_RR) failed (result=%d); falling back to DLSS SR.", int(evalRes));
		}
		if (slot == 0)
			m_dlssRRActive.store(false, std::memory_order_release);
		return false;
	}

	if (slot == 0)
		m_dlssRRActive.store(true, std::memory_order_release);
	return true;
}

void CStreamlineManager::UpdateFrameGeneration(ID3D12GraphicsCommandList* cmd, int requestedFgMode,
	ID3D12Resource* hudLessRes, D3D12_RESOURCE_STATES hudLessState,
	ID3D12Resource* depthRes, D3D12_RESOURCE_STATES depthState,
	ID3D12Resource* mvRes, D3D12_RESOURCE_STATES mvState,
	u32 renderW, u32 renderH, u32 displayW, u32 displayH,
	DXGI_FORMAT backbufferFmt, u32 numBackBuffers,
	const SStreamlineFrameConsts* frameConsts)
{
	if (!m_initialized || !m_dlssGSupported || !m_fnDlssGSetOptions || !cmd)
		return;

	// DLSS-G strictly requires Reflex active at runtime
	const int effectiveMode = (requestedFgMode > 0 && IsReflexActive()) ? clampr(requestedFgMode, 0, 4) : 0;
	if (effectiveMode == 0)
	{
		DisableFrameGeneration(false);
		return;
	}

	if (effectiveMode != m_dlssGAppliedMode.load(std::memory_order_acquire) || displayW != m_dlssGAppliedW || displayH != m_dlssGAppliedH)
	{
		sl::ViewportHandle vp(0);
		if (m_fnDlssGGetState && m_dlssGAppliedMode.load(std::memory_order_acquire) == 0)
		{
			sl::DLSSGState st{};
			if (reinterpret_cast<PFun_slDLSSGGetState*>(m_fnDlssGGetState)(vp, st, nullptr) == sl::Result::eOk && st.numFramesToGenerateMax > 0)
				m_dlssGMaxFrames = st.numFramesToGenerateMax;
		}
		sl::DLSSGOptions opts{};
		opts.mode = (effectiveMode == 2) ? sl::DLSSGMode::eAuto : sl::DLSSGMode::eOn;
		const u32 reqGen = (effectiveMode >= 3) ? u32(effectiveMode - 1) : 1u;
		opts.numFramesToGenerate = std::min(reqGen, std::max(m_dlssGMaxFrames, 1u));
		opts.numBackBuffers = numBackBuffers;
		opts.colorWidth = displayW;
		opts.colorHeight = displayH;
		opts.mvecDepthWidth = renderW;
		opts.mvecDepthHeight = renderH;
		opts.colorBufferFormat = uint32_t(backbufferFmt);
		opts.mvecBufferFormat = uint32_t(DXGI_FORMAT_R16G16_FLOAT);
		opts.depthBufferFormat = depthRes ? uint32_t(depthRes->GetDesc().Format) : uint32_t(DXGI_FORMAT_R24G8_TYPELESS);
		opts.hudLessBufferFormat = hudLessRes ? uint32_t(hudLessRes->GetDesc().Format) : 0u;
		opts.flags = sl::DLSSGFlags::eEnableFullscreenMenuDetection;

		auto fnSetFg = reinterpret_cast<PFun_slDLSSGSetOptions*>(m_fnDlssGSetOptions);
		if (fnSetFg(vp, opts) == sl::Result::eOk)
		{
			m_dlssGAppliedMode.store(effectiveMode, std::memory_order_release);
			m_dlssGAppliedW = displayW;
			m_dlssGAppliedH = displayH;
			Msg("* [SL DX12] DLSS Frame Generation active (mode=%d, gen=%ux, %ux%u).",
				effectiveMode, opts.numFramesToGenerate + 1u, displayW, displayH);
		}
		else
		{
			return;
		}
	}

	if (!m_renderFrameToken || !m_fnSetTagForFrame)
		return;

	// Submit per-frame camera/reprojection constants when DLSS SR/RR did not run this frame (e.g. Native TAA / Off / FSR)
	if (m_constantsSubmittedToken != m_renderFrameToken && frameConsts)
		SubmitFrameConstants(*frameConsts, 0);

	const sl::FrameToken& frameToken = *reinterpret_cast<sl::FrameToken*>(m_renderFrameToken);
	sl::ViewportHandle vp(0);
	sl::Extent renderExt{ 0, 0, renderW, renderH };
	sl::Extent displayExt{ 0, 0, displayW, displayH };

	sl::Resource resHudLess(sl::ResourceType::eTex2d, hudLessRes, uint32_t(hudLessState));
	sl::Resource resDepth(sl::ResourceType::eTex2d, depthRes, uint32_t(depthState));
	sl::Resource resMv(sl::ResourceType::eTex2d, mvRes, uint32_t(mvState));

	// Use eOnlyValidNow so Streamline snapshots resources on the command list before X-Ray transitions/reuses them
	sl::ResourceTag tags[3];
	u32 numTags = 0;
	if (hudLessRes)
		tags[numTags++] = sl::ResourceTag(&resHudLess, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eOnlyValidNow, &displayExt);
	if (depthRes)
		tags[numTags++] = sl::ResourceTag(&resDepth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &renderExt);
	if (mvRes)
		tags[numTags++] = sl::ResourceTag(&resMv, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &renderExt);

	if (numTags > 0)
		reinterpret_cast<PFun_slSetTagForFrame*>(m_fnSetTagForFrame)(frameToken, vp, tags, numTags, cmd);
}

#endif
