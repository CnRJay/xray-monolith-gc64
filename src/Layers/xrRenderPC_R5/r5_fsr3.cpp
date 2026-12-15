#include "stdafx.h"
#pragma hdrstop

#if defined(USE_DX12)

#include "r5_fsr3.h"
#include "../xrRenderDX12/dx12_device.h"
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/host/backends/dx12/ffx_dx12.h>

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
}

CFsr3Manager& CFsr3Manager::Instance()
{
	static CFsr3Manager s_instance;
	return s_instance;
}

bool CFsr3Manager::Init(ID3D12Device* device)
{
	if (!device)
		return false;
	m_device = device;
	Msg("* [FSR3 DX12] AMD FidelityFX FSR 3.1.2 DX12 backend ready.");
	return true;
}

void CFsr3Manager::ReleaseSharedTextures()
{
	m_dilatedDepthTex.Destroy();
	m_dilatedMvTex.Destroy();
	m_reconstructedDepthTex.Destroy();
}

void CFsr3Manager::ReleaseContext()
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
		return true;

	if (m_failedCreate &&
		m_failedRenderW == maxRenderW && m_failedRenderH == maxRenderH &&
		m_failedDisplayW == displayW && m_failedDisplayH == displayH &&
		m_failedHdr == isHDR)
		return false;

	ReleaseContext();

	const size_t scratchSize = ffxGetScratchMemorySizeDX12(2);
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
	desc.flags = FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE;
	if (isHDR)
		desc.flags |= FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE;

	desc.maxRenderSize.width = maxRenderW;
	desc.maxRenderSize.height = maxRenderH;
	desc.maxUpscaleSize.width = displayW;
	desc.maxUpscaleSize.height = displayH;
	desc.fpMessage = FfxLogCallbackDX12;

	FfxErrorCode err = ffxGetInterfaceDX12(&desc.backendInterface, ffxGetDeviceDX12(m_device), m_scratchBuf, scratchSize, 2);
	if (err != FFX_OK)
	{
		Msg("! [FSR3 DX12] ffxGetInterfaceDX12 failed (%d).", int(err));
		ReleaseContext();
		m_failedCreate = true;
		m_failedRenderW = maxRenderW; m_failedRenderH = maxRenderH;
		m_failedDisplayW = displayW; m_failedDisplayH = displayH; m_failedHdr = isHDR;
		return false;
	}

	err = ffxFsr3UpscalerContextCreate(static_cast<FfxFsr3UpscalerContext*>(m_contextMem), &desc);
	if (err != FFX_OK)
	{
		Msg("! [FSR3 DX12] ffxFsr3UpscalerContextCreate failed (%d).", int(err));
		ReleaseContext();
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
		ReleaseContext();
		return false;
	}

	m_ctxMaxRenderW = maxRenderW;
	m_ctxMaxRenderH = maxRenderH;
	m_ctxDisplayW = displayW;
	m_ctxDisplayH = displayH;
	m_ctxHdr = isHDR;
	m_contextReady = true;

	Msg("* [FSR3 DX12] Created AMD FSR 3.1.2 DX12 context (%ux%u -> %ux%u, hdr=%d).",
		maxRenderW, maxRenderH, displayW, displayH, isHDR ? 1 : 0);
	return true;
}

bool CFsr3Manager::EvaluateFSR3(ID3D12GraphicsCommandList* cmd, const SFsr3DispatchInputs& in)
{
	if (!m_device || !cmd || !in.colorInputRes || !in.colorOutputRes || !in.depthRes || !in.motionVecRes)
		return false;

	if (!EnsureContext(in.renderWidth, in.renderHeight, in.displayWidth, in.displayHeight, in.isHDR))
		return false;

	m_dilatedDepthTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_dilatedMvTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_reconstructedDepthTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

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
	dd.color = wrapRes(in.colorInputRes, L"FSR3_InputColor", FFX_RESOURCE_STATE_COMPUTE_READ);
	dd.depth = wrapRes(in.depthRes, L"FSR3_InputDepth", FFX_RESOURCE_STATE_COMPUTE_READ, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
	dd.motionVectors = wrapRes(in.motionVecRes, L"FSR3_InputMotionVectors", FFX_RESOURCE_STATE_COMPUTE_READ);
	dd.reactive = wrapRes(in.reactiveMaskRes, L"FSR3_InputReactiveMask", FFX_RESOURCE_STATE_COMPUTE_READ);
	dd.dilatedDepth = wrapRes(m_dilatedDepthTex.GetResource(), L"FSR3_DilatedDepth", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	dd.dilatedMotionVectors = wrapRes(m_dilatedMvTex.GetResource(), L"FSR3_DilatedMV", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	dd.reconstructedPrevNearestDepth = wrapRes(m_reconstructedDepthTex.GetResource(), L"FSR3_ReconstructedDepth", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
	dd.output = wrapRes(in.colorOutputRes, L"FSR3_OutputColor", FFX_RESOURCE_STATE_UNORDERED_ACCESS);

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

#endif
