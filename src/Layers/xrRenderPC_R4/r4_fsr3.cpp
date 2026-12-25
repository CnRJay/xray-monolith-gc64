#include "stdafx.h"
#pragma hdrstop

#if defined(USE_DX11)

#include "r4_fsr3.h"
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/host/backends/dx11/ffx_dx11.h>

namespace
{
	void FfxLogCallback(FfxMsgType type, const wchar_t* message)
	{
		if (!message) return;
		char buf[512]{};
		WideCharToMultiByte(CP_UTF8, 0, message, -1, buf, sizeof(buf) - 1, nullptr, nullptr);
		if (type == FFX_MESSAGE_TYPE_ERROR)
			Msg("! [FSR3] %s", buf);
		else
			Msg("* [FSR3] %s", buf);
	}

	ID3D11Texture2D* CreateSharedTex2D(ID3D11Device* dev, u32 w, u32 h, DXGI_FORMAT fmt)
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = w;
		td.Height = h;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = fmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		ID3D11Texture2D* tex = nullptr;
		if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)))
			return nullptr;
		return tex;
	}
}

CFsr3Manager& CFsr3Manager::Instance()
{
	static CFsr3Manager s_instance;
	return s_instance;
}

bool CFsr3Manager::Init(ID3D11Device* device)
{
	if (!device)
		return false;
	m_device = device;
	Msg("* [FSR3] AMD FidelityFX FSR 3.1.2 DX11 backend ready.");
	return true;
}

void CFsr3Manager::ReleaseSharedTextures()
{
	_RELEASE(m_dilatedDepthTex);
	_RELEASE(m_dilatedMvTex);
	_RELEASE(m_reconstructedDepthTex);
}

void CFsr3Manager::ReleaseContext()
{
	if (m_contextReady && m_contextMem)
	{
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

void CFsr3Manager::Shutdown()
{
	ReleaseContext();
	m_device = nullptr;
}

bool CFsr3Manager::EnsureContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR)
{
	if (!m_device || maxRenderW == 0 || maxRenderH == 0 || displayW == 0 || displayH == 0)
		return false;

	if (m_contextReady &&
		m_ctxMaxRenderW == maxRenderW && m_ctxMaxRenderH == maxRenderH &&
		m_ctxDisplayW == displayW && m_ctxDisplayH == displayH &&
		m_ctxHdr == isHDR)
	{
		return true;
	}

	if (m_failedCreate &&
		m_failedRenderW == maxRenderW && m_failedRenderH == maxRenderH &&
		m_failedDisplayW == displayW && m_failedDisplayH == displayH &&
		m_failedHdr == isHDR)
	{
		return false;
	}

	ReleaseContext();

	const size_t scratchSize = ffxGetScratchMemorySizeDX11(2);
	m_scratchBuf = xr_malloc(scratchSize);
	if (!m_scratchBuf)
		return false;
	ZeroMemory(m_scratchBuf, scratchSize);

	m_contextMem = xr_malloc(sizeof(FfxFsr3UpscalerContext));
	if (!m_contextMem)
	{
		ReleaseContext();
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
	desc.fpMessage = FfxLogCallback;

	FfxErrorCode err = FFX_ERROR_BACKEND_API_ERROR;
	try
	{
		err = ffxGetInterfaceDX11(&desc.backendInterface, ffxGetDeviceDX11(m_device), m_scratchBuf, scratchSize, 2);
	}
	catch (...)
	{
		Msg("! [FSR3] Exception inside ffxGetInterfaceDX11.");
		err = FFX_ERROR_BACKEND_API_ERROR;
	}
	if (err != FFX_OK)
	{
		Msg("! [FSR3] ffxGetInterfaceDX11 failed (%d).", int(err));
		ReleaseContext();
		m_failedCreate = true;
		m_failedRenderW = maxRenderW; m_failedRenderH = maxRenderH;
		m_failedDisplayW = displayW; m_failedDisplayH = displayH; m_failedHdr = isHDR;
		return false;
	}

	try
	{
		err = ffxFsr3UpscalerContextCreate(static_cast<FfxFsr3UpscalerContext*>(m_contextMem), &desc);
	}
	catch (...)
	{
		Msg("! [FSR3] Exception inside ffxFsr3UpscalerContextCreate.");
		err = FFX_ERROR_BACKEND_API_ERROR;
	}
	if (err != FFX_OK)
	{
		Msg("! [FSR3] ffxFsr3UpscalerContextCreate failed (%d).", int(err));
		ReleaseContext();
		m_failedCreate = true;
		m_failedRenderW = maxRenderW; m_failedRenderH = maxRenderH;
		m_failedDisplayW = displayW; m_failedDisplayH = displayH; m_failedHdr = isHDR;
		return false;
	}

	// Mark context created immediately so ReleaseContext() properly calls ffxFsr3UpscalerContextDestroy
	// if any subsequent shared-texture allocation fails.
	m_contextReady = true;

	m_dilatedDepthTex = CreateSharedTex2D(m_device, maxRenderW, maxRenderH, DXGI_FORMAT_R32_FLOAT);
	m_dilatedMvTex = CreateSharedTex2D(m_device, maxRenderW, maxRenderH, DXGI_FORMAT_R16G16_FLOAT);
	m_reconstructedDepthTex = CreateSharedTex2D(m_device, maxRenderW, maxRenderH, DXGI_FORMAT_R32_UINT);
	if (!m_dilatedDepthTex || !m_dilatedMvTex || !m_reconstructedDepthTex)
	{
		Msg("! [FSR3] Failed to allocate FSR 3.1.2 shared dilation textures.");
		ReleaseContext();
		m_failedCreate = true;
		m_failedRenderW = maxRenderW; m_failedRenderH = maxRenderH;
		m_failedDisplayW = displayW; m_failedDisplayH = displayH; m_failedHdr = isHDR;
		return false;
	}

	m_ctxMaxRenderW = maxRenderW;
	m_ctxMaxRenderH = maxRenderH;
	m_ctxDisplayW = displayW;
	m_ctxDisplayH = displayH;
	m_ctxHdr = isHDR;

	Msg("* [FSR3] Created AMD FSR 3.1.2 DX11 context (%ux%u -> %ux%u, hdr=%d).",
		maxRenderW, maxRenderH, displayW, displayH, isHDR ? 1 : 0);
	return true;
}

bool CFsr3Manager::EvaluateFSR3(ID3D11DeviceContext* ctx, const SFsr3DispatchInputs& in)
{
	if (!m_device || !ctx || !in.colorInputTex || !in.colorOutputTex || !in.depthTex || !in.motionVecTex)
		return false;

	if (!EnsureContext(in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight, in.isHDR))
		return false;

	auto wrapTex = [](ID3D11Texture2D* tex, const wchar_t* name, FfxResourceStates state, DXGI_FORMAT overrideFmt = DXGI_FORMAT_UNKNOWN) -> FfxResource
	{
		if (!tex)
			return FfxResource{};
		FfxResourceDescription rd = GetFfxResourceDescriptionDX11(tex);
		if (overrideFmt != DXGI_FORMAT_UNKNOWN)
			rd.format = ffxGetSurfaceFormatDX11(overrideFmt);
		return ffxGetResourceDX11(tex, rd, name, state);
	};

	FfxFsr3UpscalerDispatchDescription dd{};
	dd.commandList = ffxGetCommandListDX11(ctx);
	dd.color = wrapTex(in.colorInputTex, L"FSR3_InputColor", FFX_RESOURCE_STATE_COMPUTE_READ);
	// Hardware depth buffer is R24G8_TYPELESS; expose its R24_UNORM_X8_TYPELESS depth channel to FSR 3.1.2
	dd.depth = wrapTex(in.depthTex, L"FSR3_InputDepth", FFX_RESOURCE_STATE_COMPUTE_READ, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
	dd.motionVectors = wrapTex(in.motionVecTex, L"FSR3_InputMotionVectors", FFX_RESOURCE_STATE_COMPUTE_READ);
	dd.reactive = wrapTex(in.reactiveMaskTex, L"FSR3_InputReactiveMask", FFX_RESOURCE_STATE_COMPUTE_READ);
	dd.transparencyAndComposition = wrapTex(in.transparencyAndCompositionTex, L"FSR3_InputTransparencyAndComposition", FFX_RESOURCE_STATE_COMPUTE_READ);
	dd.dilatedDepth = wrapTex(m_dilatedDepthTex, L"FSR3_DilatedDepth", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	dd.dilatedMotionVectors = wrapTex(m_dilatedMvTex, L"FSR3_DilatedMV", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	dd.reconstructedPrevNearestDepth = wrapTex(m_reconstructedDepthTex, L"FSR3_ReconstructedDepth", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	dd.output = wrapTex(in.colorOutputTex, L"FSR3_OutputColor", FFX_RESOURCE_STATE_UNORDERED_ACCESS);

	// ssfx_jitter = (+2*jx/W, +2*jy/H) shifts rasterized DX11 UVs by (+jx/W, -jy/H);
	// FSR 3.1 computes fLrUvJittered = fHrUv + Jitter() / RenderSize(), so it expects (+jx, -jy).
	dd.jitterOffset.x = in.jitterPx.x;
	dd.jitterOffset.y = -in.jitterPx.y;
	// native_mv_prepare.cs writes UV-space (curUV - prevUV); FSR expects pixel-space (prevPx - curPx)
	dd.motionVectorScale.x = -float(in.renderWidth);
	dd.motionVectorScale.y = -float(in.renderHeight);
	dd.renderSize.width = in.renderWidth;
	dd.renderSize.height = in.renderHeight;
	dd.upscaleSize.width = in.displayWidth;
	dd.upscaleSize.height = in.displayHeight;
	dd.enableSharpening = false; // Applied downstream with True PIP lens-mask protection
	dd.sharpness = 0.0f;
	dd.frameTimeDelta = clampr(in.frameTimeDeltaMs, 0.5f, 250.0f);
	dd.preExposure = 1.0f;
	dd.reset = in.resetHistory;
	dd.cameraNear = _max(in.cameraNear, 0.01f);
	dd.cameraFar = _max(in.cameraFar, dd.cameraNear + 1.0f);
	dd.cameraFovAngleVertical = clampr(in.cameraFovVerticalRad, 0.05f, 3.0f);
	dd.viewSpaceToMetersFactor = 1.0f;

	FfxErrorCode err = FFX_ERROR_BACKEND_API_ERROR;
	try
	{
		err = ffxFsr3UpscalerContextDispatch(static_cast<FfxFsr3UpscalerContext*>(m_contextMem), &dd);
	}
	catch (...)
	{
		Msg("! [FSR3] Exception inside ffxFsr3UpscalerContextDispatch.");
		err = FFX_ERROR_BACKEND_API_ERROR;
	}
	if (err != FFX_OK)
	{
		static u32 s_errCount = 0;
		if (s_errCount < 3)
			Msg("! [FSR3] ffxFsr3UpscalerContextDispatch failed (%d).", int(err));
		++s_errCount;
		return false;
	}
	return true;
}

#endif
