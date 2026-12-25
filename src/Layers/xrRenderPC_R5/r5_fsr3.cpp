#include "stdafx.h"
#pragma hdrstop

#if defined(USE_DX12)

#include "r5_fsr3.h"
#include "../xrRenderDX12/dx12_device.h"

// Tier 1: Official AMD FidelityFX FSR SDK v2.4.0 C API headers (FSR 4.1.2 + FSR 3.1.5+ + FSR FG 4.0.2)
#include <api/include/ffx_api.h>
#include <api/include/dx12/ffx_api_dx12.h>
#include <upscalers/include/ffx_upscale.h>
#include <framegeneration/include/ffx_framegeneration.h>
#include <framegeneration/include/dx12/ffx_api_framegeneration_dx12.h>

// Tier 2: Built-in zero-DLL MIT FSR 3.1.2 DX12 headers (isolate overlapping legacy struct name)
#define FfxFrameGenerationConfig FfxLegacy312FrameGenerationConfig
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#undef FfxFrameGenerationConfig

namespace
{
	void FfxLogCallbackDX12(FfxMsgType type, const wchar_t* message)
	{
		if (!message) return;
		char buf[512]{};
		WideCharToMultiByte(CP_UTF8, 0, message, -1, buf, sizeof(buf) - 1, nullptr, nullptr);
		if (type == FFX_MESSAGE_TYPE_ERROR)
			Msg("! [FSR3 DX12] %s", buf);
		else
			Msg("* [FSR3 DX12] %s", buf);
	}

	void FfxApiLogCallbackDX12(uint32_t type, const wchar_t* message)
	{
		if (!message) return;
		char buf[512]{};
		WideCharToMultiByte(CP_UTF8, 0, message, -1, buf, sizeof(buf) - 1, nullptr, nullptr);
		if (type == FFX_API_MESSAGE_TYPE_ERROR)
			Msg("! [FSR v2.4 DX12] %s", buf);
		else
			Msg("* [FSR v2.4 DX12] %s", buf);
	}

	uint32_t MapQualityModeToFfxApi(int qualityMode)
	{
		switch (clampr(qualityMode, 0, 4))
		{
		case 0: return FFX_UPSCALE_QUALITY_MODE_NATIVEAA;
		case 1: return FFX_UPSCALE_QUALITY_MODE_QUALITY;
		case 2: return FFX_UPSCALE_QUALITY_MODE_BALANCED;
		case 3: return FFX_UPSCALE_QUALITY_MODE_PERFORMANCE;
		case 4: return FFX_UPSCALE_QUALITY_MODE_ULTRA_PERFORMANCE;
		default: return FFX_UPSCALE_QUALITY_MODE_QUALITY;
		}
	}

	HMODULE TryLoadFfxLoaderDll()
	{
		wchar_t exePath[MAX_PATH]{};
		GetModuleFileNameW(nullptr, exePath, MAX_PATH);
		std::wstring dir(exePath);
		const size_t slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos)
			dir.resize(slash + 1);

		const std::wstring candidates[3] = {
			dir + L"amd_fidelityfx_loader_dx12.dll",
			dir + L"fsr\\amd_fidelityfx_loader_dx12.dll",
			L"amd_fidelityfx_loader_dx12.dll"
		};

		for (const auto& c : candidates)
		{
			HMODULE h = LoadLibraryExW(c.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
			if (!h)
				h = LoadLibraryW(c.c_str());
			if (h)
				return h;
		}
		return nullptr;
	}

	struct SFgDispatchCallbackCtx
	{
		PfnFfxDispatch fnDispatch = nullptr;
		ffxContext*    fgContextPtr = nullptr;
	};
	SFgDispatchCallbackCtx g_fgDispatchCtx{};

	ffxReturnCode_t FfxApiFgDispatchCallback(ffxDispatchDescFrameGeneration* params, void* pUserCtx)
	{
		auto* ctx = static_cast<SFgDispatchCallbackCtx*>(pUserCtx);
		if (!ctx || !ctx->fnDispatch || !ctx->fgContextPtr || !*ctx->fgContextPtr || !params)
			return FFX_API_RETURN_ERROR_PARAMETER;
		return ctx->fnDispatch(ctx->fgContextPtr, &params->header);
	}
}

CFsr3Manager& CFsr3Manager::Instance()
{
	static CFsr3Manager s_instance;
	return s_instance;
}

bool CFsr3Manager::LoadFfxApiLoader(ID3D12Device* device)
{
	if (m_ffxApiAttempted)
		return m_ffxApiUpscaleSupported || m_ffxApiFgSupported;
	m_ffxApiAttempted = true;

	m_hFfxLoader = TryLoadFfxLoaderDll();
	if (!m_hFfxLoader)
		return false;

	m_fnCreateContext  = reinterpret_cast<void*>(GetProcAddress(m_hFfxLoader, "ffxCreateContext"));
	m_fnDestroyContext = reinterpret_cast<void*>(GetProcAddress(m_hFfxLoader, "ffxDestroyContext"));
	m_fnConfigure      = reinterpret_cast<void*>(GetProcAddress(m_hFfxLoader, "ffxConfigure"));
	m_fnQuery          = reinterpret_cast<void*>(GetProcAddress(m_hFfxLoader, "ffxQuery"));
	m_fnDispatch       = reinterpret_cast<void*>(GetProcAddress(m_hFfxLoader, "ffxDispatch"));

	if (!m_fnCreateContext || !m_fnDestroyContext || !m_fnConfigure || !m_fnQuery || !m_fnDispatch)
	{
		Msg("! [FSR v2.4 DX12] amd_fidelityfx_loader_dx12.dll missing required exports; using built-in FSR 3.1.2.");
		UnloadFfxApiLoader();
		return false;
	}

	auto fnQuery = reinterpret_cast<PfnFfxQuery>(m_fnQuery);

	// Probe Upscaler providers (FSR 4.1.2 ML on RDNA 4, FSR 3.1.5+ on all other DX12 GPUs)
	{
		uint64_t verCount = 0;
		ffxQueryDescGetVersions q{};
		q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
		q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
		q.device = device;
		q.outputCount = &verCount;
		if (fnQuery(nullptr, &q.header) == FFX_API_RETURN_OK && verCount > 0)
		{
			std::vector<uint64_t> ids(size_t(verCount), 0);
			std::vector<const char*> names(size_t(verCount), nullptr);
			q.versionIds = ids.data();
			q.versionNames = names.data();
			if (fnQuery(nullptr, &q.header) == FFX_API_RETURN_OK && verCount > 0)
			{
				m_ffxApiUpscaleSupported = true;
				if (names[0] && names[0][0])
					xr_sprintf(m_upscaleVersionName, "FSR %s (SDK v2.4)", names[0]);
				else
					xr_strcpy(m_upscaleVersionName, "FSR SDK v2.4");
				Msg("* [FSR v2.4 DX12] Upscaler provider ready: %s (%llu provider(s) available)",
					m_upscaleVersionName, static_cast<unsigned long long>(verCount));
			}
		}
	}

	// Probe Frame Generation providers (FSR 4.0.2 ML FG / FSR 3.1.5+ FG)
	{
		uint64_t verCount = 0;
		ffxQueryDescGetVersions q{};
		q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
		q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
		q.device = device;
		q.outputCount = &verCount;
		if (fnQuery(nullptr, &q.header) == FFX_API_RETURN_OK && verCount > 0)
		{
			std::vector<uint64_t> ids(size_t(verCount), 0);
			std::vector<const char*> names(size_t(verCount), nullptr);
			q.versionIds = ids.data();
			q.versionNames = names.data();
			if (fnQuery(nullptr, &q.header) == FFX_API_RETURN_OK && verCount > 0)
			{
				m_ffxApiFgSupported = true;
				if (names[0] && names[0][0])
					xr_sprintf(m_fgVersionName, "FSR FG %s", names[0]);
				else
					xr_strcpy(m_fgVersionName, "FSR FG v2.4");
				Msg("* [FSR v2.4 DX12] Frame Generation provider ready: %s", m_fgVersionName);
			}
		}
	}

	return m_ffxApiUpscaleSupported || m_ffxApiFgSupported;
}

void CFsr3Manager::UnloadFfxApiLoader()
{
	if (m_hFfxLoader)
	{
		FreeLibrary(m_hFfxLoader);
		m_hFfxLoader = nullptr;
	}
	m_fnCreateContext = nullptr;
	m_fnDestroyContext = nullptr;
	m_fnConfigure = nullptr;
	m_fnQuery = nullptr;
	m_fnDispatch = nullptr;
	m_ffxApiUpscaleSupported = false;
	m_ffxApiFgSupported = false;
	m_ffxApiAttempted = false;
}

bool CFsr3Manager::Init(ID3D12Device* device)
{
	if (!device)
		return false;
	m_device = device;
	LoadFfxApiLoader(device);
	Msg("* [FSR DX12] Active upscaler: %s | FrameGen: %s", m_upscaleVersionName, m_fgVersionName);
	return true;
}

bool CFsr3Manager::AttachSwapChain(ID3D12Device* device, IDXGISwapChain4** ppSwapChain, ID3D12CommandQueue* directQueue)
{
	if (!device || !ppSwapChain || !*ppSwapChain || !directQueue)
		return false;

	m_device = device;
	LoadFfxApiLoader(device);

	if (!m_ffxApiFgSupported || !m_fnCreateContext)
		return false;

	if (m_fgSwapChainContext)
		return true;

	ffxCreateContextDescFrameGenerationSwapChainVersionDX12 verDesc{};
	verDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
	verDesc.header.pNext = nullptr;
	verDesc.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;

	ffxCreateContextDescFrameGenerationSwapChainWrapDX12 wrapDesc{};
	wrapDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WRAP_DX12;
	wrapDesc.header.pNext = &verDesc.header;
	wrapDesc.swapchain = ppSwapChain;
	wrapDesc.gameQueue = directQueue;

	auto fnCreate = reinterpret_cast<PfnFfxCreateContext>(m_fnCreateContext);
	const ffxReturnCode_t rc = fnCreate(&m_fgSwapChainContext, &wrapDesc.header, nullptr);
	if (rc != FFX_API_RETURN_OK || !m_fgSwapChainContext)
	{
		Msg("! [FSR v2.4 DX12] FrameGeneration SwapChain wrap failed (rc=%u); FSR FG disabled.", rc);
		m_fgSwapChainContext = nullptr;
		return false;
	}

	m_wrappedSwapChain = *ppSwapChain;
	Msg("* [FSR v2.4 DX12] Wrapped DXGI swapchain for AMD FSR Frame Generation (%s).", m_fgVersionName);
	return true;
}

void CFsr3Manager::PreResize()
{
	DisableFrameGeneration();
	if (m_fgSwapChainContext && m_fnDispatch)
	{
		ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 waitDesc{};
		waitDesc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
		reinterpret_cast<PfnFfxDispatch>(m_fnDispatch)(&m_fgSwapChainContext, &waitDesc.header);
	}
	ReleaseFfxApiFgContext();
	ReleaseContext();
}

void CFsr3Manager::ReleaseSharedTextures()
{
	m_dilatedDepthTex.Destroy();
	m_dilatedMvTex.Destroy();
	m_reconstructedDepthTex.Destroy();
}

void CFsr3Manager::ReleaseFfxApiUpscaleContext()
{
	if (m_apiUpscaleContext && m_fnDestroyContext)
	{
		xrDX12::CDx12Device::Instance().FlushAllQueues();
		reinterpret_cast<PfnFfxDestroyContext>(m_fnDestroyContext)(&m_apiUpscaleContext, nullptr);
		m_apiUpscaleContext = nullptr;
	}
	m_apiUpRenderW = m_apiUpRenderH = 0;
	m_apiUpDisplayW = m_apiUpDisplayH = 0;
	m_apiUpFailed = false;
}

void CFsr3Manager::ReleaseFfxApiFgContext()
{
	DisableFrameGeneration();
	if (m_fgSwapChainContext && m_fnDispatch)
	{
		ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 waitDesc{};
		waitDesc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
		reinterpret_cast<PfnFfxDispatch>(m_fnDispatch)(&m_fgSwapChainContext, &waitDesc.header);
	}
	if (m_fgContext && m_fnDestroyContext)
	{
		xrDX12::CDx12Device::Instance().FlushAllQueues();
		reinterpret_cast<PfnFfxDestroyContext>(m_fnDestroyContext)(&m_fgContext, nullptr);
		m_fgContext = nullptr;
	}
	m_fgRenderW = m_fgRenderH = 0;
	m_fgDisplayW = m_fgDisplayH = 0;
	m_fgBbFmt = DXGI_FORMAT_UNKNOWN;
	m_fgHudLessFmt = DXGI_FORMAT_UNKNOWN;
	m_fgEnabled = false;
	m_fgFrameId = 0;
}

void CFsr3Manager::ReleaseLegacyContext()
{
	if (m_contextReady && m_contextMem)
	{
		xrDX12::CDx12Device::Instance().FlushAllQueues();
		ffxFsr3UpscalerContextDestroy(static_cast<FfxFsr3UpscalerContext*>(m_contextMem));
		m_contextReady = false;
	}
	ReleaseSharedTextures();
	if (m_contextMem)
	{
		xr_free(m_contextMem);
		m_contextMem = nullptr;
	}
	if (m_scratchBuf)
	{
		xr_free(m_scratchBuf);
		m_scratchBuf = nullptr;
	}
	m_ctxMaxRenderW = m_ctxMaxRenderH = 0;
	m_ctxDisplayW = m_ctxDisplayH = 0;
	m_failedCreate = false;
}

void CFsr3Manager::ReleaseContext()
{
	ReleaseFfxApiUpscaleContext();
	ReleaseLegacyContext();
}

void CFsr3Manager::ReleaseDeviceResources()
{
	ReleaseFfxApiFgContext();
	ReleaseContext();
}

void CFsr3Manager::Shutdown()
{
	ReleaseDeviceResources();

	if (m_fgSwapChainContext && m_fnDestroyContext)
	{
		if (m_fnDispatch)
		{
			ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 waitDesc{};
			waitDesc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
			reinterpret_cast<PfnFfxDispatch>(m_fnDispatch)(&m_fgSwapChainContext, &waitDesc.header);
		}
		reinterpret_cast<PfnFfxDestroyContext>(m_fnDestroyContext)(&m_fgSwapChainContext, nullptr);
		m_fgSwapChainContext = nullptr;
	}

	m_wrappedSwapChain = nullptr;
	UnloadFfxApiLoader();
	m_device = nullptr;
}

bool CFsr3Manager::GetOptimalRenderExtent(u32 displayW, u32 displayH, int qualityMode, u32& outRenderW, u32& outRenderH) const
{
	if (!m_ffxApiUpscaleSupported || !m_fnQuery || displayW == 0 || displayH == 0)
		return false;

	uint32_t rw = displayW, rh = displayH;
	ffxQueryDescUpscaleGetRenderResolutionFromQualityMode q{};
	q.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE;
	q.displayWidth = displayW;
	q.displayHeight = displayH;
	q.qualityMode = MapQualityModeToFfxApi(qualityMode);
	q.pOutRenderWidth = &rw;
	q.pOutRenderHeight = &rh;

	auto fnQuery = reinterpret_cast<PfnFfxQuery>(m_fnQuery);
	if (fnQuery(nullptr, &q.header) == FFX_API_RETURN_OK && rw >= 320u && rh >= 180u)
	{
		outRenderW = _min(displayW, rw & ~1u);
		outRenderH = _min(displayH, rh & ~1u);
		return true;
	}
	return false;
}

bool CFsr3Manager::EnsureFfxApiUpscaleContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR)
{
	if (!m_ffxApiUpscaleSupported || !m_fnCreateContext || !m_device)
		return false;

	if (m_apiUpscaleContext &&
		m_apiUpRenderW == maxRenderW && m_apiUpRenderH == maxRenderH &&
		m_apiUpDisplayW == displayW && m_apiUpDisplayH == displayH &&
		m_apiUpHdr == isHDR)
		return true;

	if (m_apiUpFailed &&
		m_apiUpRenderW == maxRenderW && m_apiUpRenderH == maxRenderH &&
		m_apiUpDisplayW == displayW && m_apiUpDisplayH == displayH &&
		m_apiUpHdr == isHDR)
		return false;

	ReleaseFfxApiUpscaleContext();

	ffxCreateBackendDX12Desc backendDesc{};
	backendDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
	backendDesc.header.pNext = nullptr;
	backendDesc.device = m_device;

	ffxCreateContextDescUpscaleVersion verDesc{};
	verDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
	verDesc.header.pNext = &backendDesc.header;
	verDesc.version = FFX_UPSCALER_VERSION;

	ffxCreateContextDescUpscale upDesc{};
	upDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	upDesc.header.pNext = &verDesc.header;
	// Only enable auto-exposure for linear HDR buffers; SDR R8G8B8A8_UNORM is already tonemapped and exposed.
	upDesc.flags = isHDR ? (FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE) : 0u;
	upDesc.maxRenderSize = { maxRenderW, maxRenderH };
	upDesc.maxUpscaleSize = { displayW, displayH };
	upDesc.fpMessage = FfxApiLogCallbackDX12;

	auto fnCreate = reinterpret_cast<PfnFfxCreateContext>(m_fnCreateContext);
	ffxReturnCode_t rc = fnCreate(&m_apiUpscaleContext, &upDesc.header, nullptr);
	if (rc == FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE || rc == FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE)
	{
		// Older v2.0/v2.1 loader without UPSCALE_VERSION chain -> retry without version struct
		upDesc.header.pNext = &backendDesc.header;
		rc = fnCreate(&m_apiUpscaleContext, &upDesc.header, nullptr);
	}

	if (rc != FFX_API_RETURN_OK || !m_apiUpscaleContext)
	{
		Msg("! [FSR v2.4 DX12] Upscaler context create failed (rc=%u); falling back to built-in FSR 3.1.2.", rc);
		m_apiUpscaleContext = nullptr;
		m_apiUpRenderW = maxRenderW; m_apiUpRenderH = maxRenderH;
		m_apiUpDisplayW = displayW; m_apiUpDisplayH = displayH; m_apiUpHdr = isHDR;
		m_apiUpFailed = true;
		return false;
	}

	// Query resolved runtime provider version string (e.g., 4.1.2 vs 3.1.5)
	if (m_fnQuery)
	{
		ffxQueryGetProviderVersion pv{};
		pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
		if (reinterpret_cast<PfnFfxQuery>(m_fnQuery)(&m_apiUpscaleContext, &pv.header) == FFX_API_RETURN_OK && pv.versionName)
			xr_sprintf(m_upscaleVersionName, "FSR %s", pv.versionName);
	}

	m_apiUpRenderW = maxRenderW;
	m_apiUpRenderH = maxRenderH;
	m_apiUpDisplayW = displayW;
	m_apiUpDisplayH = displayH;
	m_apiUpHdr = isHDR;
	m_apiUpFailed = false;

	Msg("* [FSR v2.4 DX12] Created %s DX12 context (%ux%u -> %ux%u, hdr=%d).",
		m_upscaleVersionName, maxRenderW, maxRenderH, displayW, displayH, isHDR ? 1 : 0);
	return true;
}

bool CFsr3Manager::EnsureLegacyContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR)
{
	if (!m_device || maxRenderW == 0 || maxRenderH == 0 || displayW == 0 || displayH == 0)
		return false;

	if (m_contextReady &&
		m_ctxMaxRenderW == maxRenderW && m_ctxMaxRenderH == maxRenderH &&
		m_ctxDisplayW == displayW && m_ctxDisplayH == displayH &&
		m_ctxHdr == isHDR)
		return true;

	if (m_failedCreate &&
		m_failedRenderW == maxRenderW && m_failedRenderH == maxRenderH &&
		m_failedDisplayW == displayW && m_failedDisplayH == displayH &&
		m_failedHdr == isHDR)
		return false;

	ReleaseLegacyContext();

	const size_t scratchSize = ffxGetScratchMemorySizeDX12(2);
	m_scratchBuf = xr_malloc(scratchSize);
	if (!m_scratchBuf)
		return false;
	ZeroMemory(m_scratchBuf, scratchSize);

	m_contextMem = xr_malloc(sizeof(FfxFsr3UpscalerContext));
	if (!m_contextMem)
	{
		ReleaseLegacyContext();
		return false;
	}
	ZeroMemory(m_contextMem, sizeof(FfxFsr3UpscalerContext));

	FfxFsr3UpscalerContextDescription desc{};
	// Only enable auto-exposure for linear HDR buffers; SDR R8G8B8A8_UNORM is already tonemapped and exposed.
	desc.flags = isHDR ? (FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE | FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE) : 0u;

	desc.maxRenderSize.width = maxRenderW;
	desc.maxRenderSize.height = maxRenderH;
	desc.maxUpscaleSize.width = displayW;
	desc.maxUpscaleSize.height = displayH;
	desc.fpMessage = FfxLogCallbackDX12;

	FfxErrorCode err = ffxGetInterfaceDX12(&desc.backendInterface, ffxGetDeviceDX12(m_device), m_scratchBuf, scratchSize, 2);
	if (err != FFX_OK)
	{
		Msg("! [FSR3 DX12] ffxGetInterfaceDX12 failed (%d).", int(err));
		ReleaseLegacyContext();
		m_failedCreate = true;
		m_failedRenderW = maxRenderW; m_failedRenderH = maxRenderH;
		m_failedDisplayW = displayW; m_failedDisplayH = displayH; m_failedHdr = isHDR;
		return false;
	}

	err = ffxFsr3UpscalerContextCreate(static_cast<FfxFsr3UpscalerContext*>(m_contextMem), &desc);
	if (err != FFX_OK)
	{
		Msg("! [FSR3 DX12] ffxFsr3UpscalerContextCreate failed (%d).", int(err));
		ReleaseLegacyContext();
		m_failedCreate = true;
		m_failedRenderW = maxRenderW; m_failedRenderH = maxRenderH;
		m_failedDisplayW = displayW; m_failedDisplayH = displayH; m_failedHdr = isHDR;
		return false;
	}

	if (!m_dilatedDepthTex.Create("FSR3_DilatedDepth", maxRenderW, maxRenderH, DXGI_FORMAT_R32_FLOAT, 1, true) ||
		!m_dilatedMvTex.Create("FSR3_DilatedMV", maxRenderW, maxRenderH, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
		!m_reconstructedDepthTex.Create("FSR3_ReconstructedDepth", maxRenderW, maxRenderH, DXGI_FORMAT_R32_UINT, 1, true))
	{
		Msg("! [FSR3 DX12] Failed to allocate FSR 3.1.2 shared dilation textures.");
		ReleaseLegacyContext();
		return false;
	}

	m_ctxMaxRenderW = maxRenderW;
	m_ctxMaxRenderH = maxRenderH;
	m_ctxDisplayW = displayW;
	m_ctxDisplayH = displayH;
	m_ctxHdr = isHDR;
	m_contextReady = true;

	Msg("* [FSR3 DX12] Created built-in AMD FSR 3.1.2 DX12 context (%ux%u -> %ux%u, hdr=%d).",
		maxRenderW, maxRenderH, displayW, displayH, isHDR ? 1 : 0);
	return true;
}

bool CFsr3Manager::EvaluateFSR3(ID3D12GraphicsCommandList* cmd, const SFsr3DispatchInputs& in)
{
	if (!m_device || !cmd || !in.colorInputRes || !in.colorOutputRes || !in.depthRes || !in.motionVecRes)
		return false;

	// Tier 1: Latest AMD FSR SDK v2.4.0 (FSR 4.1.2 ML on RDNA 4 / FSR 3.1.5+ on all other GPUs)
	if (m_ffxApiUpscaleSupported && m_fnDispatch &&
		EnsureFfxApiUpscaleContext(in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight, in.isHDR))
	{
		ffxDispatchDescUpscale dd{};
		dd.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
		dd.commandList = cmd;
		dd.color = ffxApiGetResourceDX12(in.colorInputRes, FFX_API_RESOURCE_STATE_COMMON);
		dd.depth = ffxApiGetResourceDX12(in.depthRes, FFX_API_RESOURCE_STATE_COMMON,
			FFX_API_RESOURCE_USAGE_DEPTHTARGET | FFX_API_RESOURCE_USAGE_STENCILTARGET);
		dd.motionVectors = ffxApiGetResourceDX12(in.motionVecRes, FFX_API_RESOURCE_STATE_COMMON);
		dd.reactive = in.reactiveMaskRes
			? ffxApiGetResourceDX12(in.reactiveMaskRes, FFX_API_RESOURCE_STATE_COMMON)
			: FfxApiResource{};
		dd.transparencyAndComposition = in.transparencyAndCompositionRes
			? ffxApiGetResourceDX12(in.transparencyAndCompositionRes, FFX_API_RESOURCE_STATE_COMMON)
			: FfxApiResource{};
		dd.output = ffxApiGetResourceDX12(in.colorOutputRes, FFX_API_RESOURCE_STATE_COMMON);
		dd.jitterOffset = { in.jitterPx.x, -in.jitterPx.y };
		dd.motionVectorScale = { -float(in.renderWidth), -float(in.renderHeight) };
		dd.renderSize = { in.renderWidth, in.renderHeight };
		dd.upscaleSize = { in.displayWidth, in.displayHeight };
		dd.enableSharpening = false;
		dd.sharpness = 0.0f;
		dd.frameTimeDelta = clampr(in.frameTimeDeltaMs, 0.5f, 250.0f);
		dd.preExposure = 1.0f;
		dd.reset = in.resetHistory;
		dd.cameraNear = _max(in.cameraNear, 0.01f);
		dd.cameraFar = _max(in.cameraFar, dd.cameraNear + 1.0f);
		dd.cameraFovAngleVertical = clampr(in.cameraFovVerticalRad, 0.05f, 3.0f);
		dd.viewSpaceToMetersFactor = 1.0f;
		dd.flags = 0;

		const ffxReturnCode_t rc = reinterpret_cast<PfnFfxDispatch>(m_fnDispatch)(&m_apiUpscaleContext, &dd.header);
		if (rc == FFX_API_RETURN_OK)
			return true;

		static u32 s_apiErrCount = 0;
		if (s_apiErrCount < 3)
			Msg("! [FSR v2.4 DX12] ffxDispatch(Upscale) failed (rc=%u); falling back to built-in FSR 3.1.2.", rc);
		++s_apiErrCount;
	}

	// Tier 2: Zero-DLL built-in MIT FSR 3.1.2 DX12 fallback
	if (!EnsureLegacyContext(in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight, in.isHDR))
		return false;

	// All inputs & shared dilation textures enter/exit built-in FSR 3.1.2 in COMMON so its
	// internal legacy ResourceBarrier calls interop cleanly with our Enhanced Barriers.
	m_dilatedDepthTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
	m_dilatedMvTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
	m_reconstructedDepthTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
	xrDX12::CDx12Device::Instance().FlushBarriers(cmd);

	auto wrapRes = [](ID3D12Resource* res, const wchar_t* name, FfxResourceStates state, DXGI_FORMAT overrideFmt = DXGI_FORMAT_UNKNOWN) -> FfxResource
	{
		if (!res)
			return FfxResource{};
		FfxResourceDescription rd = ffxGetResourceDescriptionDX12(res);
		if (overrideFmt != DXGI_FORMAT_UNKNOWN)
			rd.format = ffxGetSurfaceFormatDX12(overrideFmt);
		return ffxGetResourceDX12(res, rd, name, state);
	};

	FfxFsr3UpscalerDispatchDescription dd{};
	dd.commandList = ffxGetCommandListDX12(cmd);
	dd.color = wrapRes(in.colorInputRes, L"FSR3_InputColor", FFX_RESOURCE_STATE_COMMON);
	dd.depth = wrapRes(in.depthRes, L"FSR3_InputDepth", FFX_RESOURCE_STATE_COMMON, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
	dd.motionVectors = wrapRes(in.motionVecRes, L"FSR3_InputMotionVectors", FFX_RESOURCE_STATE_COMMON);
	dd.reactive = wrapRes(in.reactiveMaskRes, L"FSR3_InputReactiveMask", FFX_RESOURCE_STATE_COMMON);
	dd.transparencyAndComposition = wrapRes(in.transparencyAndCompositionRes, L"FSR3_InputTransparencyAndComposition", FFX_RESOURCE_STATE_COMMON);
	dd.dilatedDepth = wrapRes(m_dilatedDepthTex.GetResource(), L"FSR3_DilatedDepth", FFX_RESOURCE_STATE_COMMON);
	dd.dilatedMotionVectors = wrapRes(m_dilatedMvTex.GetResource(), L"FSR3_DilatedMV", FFX_RESOURCE_STATE_COMMON);
	dd.reconstructedPrevNearestDepth = wrapRes(m_reconstructedDepthTex.GetResource(), L"FSR3_ReconstructedDepth", FFX_RESOURCE_STATE_COMMON);
	dd.output = wrapRes(in.colorOutputRes, L"FSR3_OutputColor", FFX_RESOURCE_STATE_COMMON);

	dd.jitterOffset.x = in.jitterPx.x;
	dd.jitterOffset.y = -in.jitterPx.y;
	dd.motionVectorScale.x = -float(in.renderWidth);
	dd.motionVectorScale.y = -float(in.renderHeight);
	dd.renderSize.width = in.renderWidth;
	dd.renderSize.height = in.renderHeight;
	dd.upscaleSize.width = in.displayWidth;
	dd.upscaleSize.height = in.displayHeight;
	dd.enableSharpening = false;
	dd.sharpness = 0.0f;
	dd.frameTimeDelta = clampr(in.frameTimeDeltaMs, 0.5f, 250.0f);
	dd.preExposure = 1.0f;
	dd.reset = in.resetHistory;
	dd.cameraNear = _max(in.cameraNear, 0.01f);
	dd.cameraFar = _max(in.cameraFar, dd.cameraNear + 1.0f);
	dd.cameraFovAngleVertical = clampr(in.cameraFovVerticalRad, 0.05f, 3.0f);
	dd.viewSpaceToMetersFactor = 1.0f;

	const FfxErrorCode err = ffxFsr3UpscalerContextDispatch(static_cast<FfxFsr3UpscalerContext*>(m_contextMem), &dd);
	if (err != FFX_OK)
	{
		static u32 s_errCount = 0;
		if (s_errCount < 3)
			Msg("! [FSR3 DX12] ffxFsr3UpscalerContextDispatch failed (%d).", int(err));
		++s_errCount;
		return false;
	}
	return true;
}

bool CFsr3Manager::EnsureFfxApiFgContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH,
	DXGI_FORMAT bbFmt, DXGI_FORMAT hudLessFmt, bool allowAsync)
{
	if (!IsFrameGenSupported() || !m_fnCreateContext || !m_device)
		return false;

	if (m_fgContext &&
		m_fgRenderW == maxRenderW && m_fgRenderH == maxRenderH &&
		m_fgDisplayW == displayW && m_fgDisplayH == displayH &&
		m_fgBbFmt == bbFmt && m_fgHudLessFmt == hudLessFmt && m_fgAllowAsync == allowAsync)
		return true;

	ReleaseFfxApiFgContext();

	ffxCreateBackendDX12Desc backendDesc{};
	backendDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
	backendDesc.header.pNext = nullptr;
	backendDesc.device = m_device;

	ffxCreateContextDescFrameGenerationHudless hudLessDesc{};
	hudLessDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
	hudLessDesc.header.pNext = &backendDesc.header;
	hudLessDesc.hudlessBackBufferFormat = ffxApiGetSurfaceFormatDX12(hudLessFmt);

	ffxCreateContextDescFrameGenerationVersion verDesc{};
	verDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
	verDesc.header.pNext = (hudLessFmt != DXGI_FORMAT_UNKNOWN && hudLessFmt != bbFmt) ? &hudLessDesc.header : &backendDesc.header;
	verDesc.version = FFX_FRAMEGENERATION_VERSION;

	ffxCreateContextDescFrameGeneration fgDesc{};
	fgDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
	fgDesc.header.pNext = &verDesc.header;
	fgDesc.flags = allowAsync ? FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT : 0u;
	fgDesc.displaySize = { displayW, displayH };
	fgDesc.maxRenderSize = { maxRenderW, maxRenderH };
	fgDesc.backBufferFormat = ffxApiGetSurfaceFormatDX12(bbFmt);

	auto fnCreate = reinterpret_cast<PfnFfxCreateContext>(m_fnCreateContext);
	ffxReturnCode_t rc = fnCreate(&m_fgContext, &fgDesc.header, nullptr);
	if (rc == FFX_API_RETURN_PROVIDER_NO_SUPPORT_NEW_DESCTYPE || rc == FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE)
	{
		fgDesc.header.pNext = &backendDesc.header;
		rc = fnCreate(&m_fgContext, &fgDesc.header, nullptr);
	}
	if (rc != FFX_API_RETURN_OK || !m_fgContext)
	{
		Msg("! [FSR v2.4 DX12] FrameGeneration context create failed (rc=%u).", rc);
		m_fgContext = nullptr;
		return false;
	}

	m_fgRenderW = maxRenderW;
	m_fgRenderH = maxRenderH;
	m_fgDisplayW = displayW;
	m_fgDisplayH = displayH;
	m_fgBbFmt = bbFmt;
	m_fgHudLessFmt = hudLessFmt;
	m_fgAllowAsync = allowAsync;
	m_fgFrameId = 0;

	Msg("* [FSR v2.4 DX12] Created %s context (%ux%u -> %ux%u, async=%d).",
		m_fgVersionName, maxRenderW, maxRenderH, displayW, displayH, allowAsync ? 1 : 0);
	return true;
}

void CFsr3Manager::DisableFrameGeneration()
{
	if (!m_fgContext || !m_fgEnabled || !m_fnConfigure)
		return;

	ffxConfigureDescFrameGeneration cfg{};
	cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
	cfg.swapChain = m_wrappedSwapChain;
	cfg.frameGenerationEnabled = false;
	cfg.frameID = m_fgFrameId;
	reinterpret_cast<PfnFfxConfigure>(m_fnConfigure)(&m_fgContext, &cfg.header);
	m_fgEnabled = false;
}

void CFsr3Manager::UpdateFrameGeneration(ID3D12GraphicsCommandList* cmd, bool enableFg, const SFsrFrameGenInputs& in)
{
	if (!IsFrameGenSupported() || !cmd || !m_fnConfigure || !m_fnDispatch)
		return;

	if (!enableFg || !in.depthRes || !in.motionVecRes)
	{
		DisableFrameGeneration();
		return;
	}

	const DXGI_FORMAT hudLessFmt = in.hudLessRes ? in.hudLessRes->GetDesc().Format : in.backbufferFmt;
	if (!EnsureFfxApiFgContext(in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight,
		in.backbufferFmt, hudLessFmt, in.allowAsyncCompute))
		return;

	++m_fgFrameId;

	g_fgDispatchCtx.fnDispatch = reinterpret_cast<PfnFfxDispatch>(m_fnDispatch);
	g_fgDispatchCtx.fgContextPtr = &m_fgContext;

	ffxConfigureDescFrameGeneration cfg{};
	cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
	cfg.swapChain = m_wrappedSwapChain;
	cfg.presentCallback = nullptr;
	cfg.presentCallbackUserContext = nullptr;
	cfg.frameGenerationCallback = &FfxApiFgDispatchCallback;
	cfg.frameGenerationCallbackUserContext = &g_fgDispatchCtx;
	cfg.frameGenerationEnabled = true;
	cfg.allowAsyncWorkloads = m_fgAllowAsync;
	cfg.HUDLessColor = in.hudLessRes
		? ffxApiGetResourceDX12(in.hudLessRes, FFX_API_RESOURCE_STATE_COMMON)
		: FfxApiResource{};
	cfg.flags = 0;
	cfg.onlyPresentGenerated = false;
	cfg.generationRect = { 0, 0, int32_t(in.displayWidth), int32_t(in.displayHeight) };
	cfg.frameID = m_fgFrameId;

	if (reinterpret_cast<PfnFfxConfigure>(m_fnConfigure)(&m_fgContext, &cfg.header) != FFX_API_RETURN_OK)
		return;

	m_fgEnabled = true;

	ffxDispatchDescFrameGenerationPrepareV2 prep{};
	prep.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
	prep.frameID = m_fgFrameId;
	prep.flags = 0;
	prep.commandList = cmd;
	prep.renderSize = { in.renderWidth, in.renderHeight };
	prep.jitterOffset = { in.jitterPx.x, -in.jitterPx.y };
	prep.motionVectorScale = { -float(in.renderWidth), -float(in.renderHeight) };
	prep.frameTimeDelta = clampr(in.frameTimeDeltaMs, 0.5f, 250.0f);
	prep.reset = in.resetHistory;
	prep.cameraNear = _max(in.cameraNear, 0.01f);
	prep.cameraFar = _max(in.cameraFar, prep.cameraNear + 1.0f);
	prep.cameraFovAngleVertical = clampr(in.cameraFovVerticalRad, 0.05f, 3.0f);
	prep.viewSpaceToMetersFactor = 1.0f;
	prep.depth = ffxApiGetResourceDX12(in.depthRes, FFX_API_RESOURCE_STATE_COMMON,
		FFX_API_RESOURCE_USAGE_DEPTHTARGET | FFX_API_RESOURCE_USAGE_STENCILTARGET);
	prep.motionVectors = ffxApiGetResourceDX12(in.motionVecRes, FFX_API_RESOURCE_STATE_COMMON);
	prep.cameraPosition[0] = in.camPos.x; prep.cameraPosition[1] = in.camPos.y; prep.cameraPosition[2] = in.camPos.z;
	prep.cameraUp[0] = in.camUp.x; prep.cameraUp[1] = in.camUp.y; prep.cameraUp[2] = in.camUp.z;
	prep.cameraRight[0] = in.camRight.x; prep.cameraRight[1] = in.camRight.y; prep.cameraRight[2] = in.camRight.z;
	prep.cameraForward[0] = in.camFwd.x; prep.cameraForward[1] = in.camFwd.y; prep.cameraForward[2] = in.camFwd.z;

	reinterpret_cast<PfnFfxDispatch>(m_fnDispatch)(&m_fgContext, &prep.header);
}

#endif
