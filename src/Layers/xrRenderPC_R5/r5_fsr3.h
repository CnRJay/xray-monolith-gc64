#pragma once

#if defined(USE_DX12)

#include <d3d12.h>
#include <dxgi1_6.h>
#include "../xrRenderDX12/dx12_native_rhi.h"

struct SFsr3DispatchInputs
{
	ID3D12Resource* colorInputRes = nullptr;
	ID3D12Resource* colorOutputRes = nullptr;
	ID3D12Resource* depthRes = nullptr;
	ID3D12Resource* motionVecRes = nullptr;
	ID3D12Resource* reactiveMaskRes = nullptr;
	ID3D12Resource* transparencyAndCompositionRes = nullptr;

	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	Fvector2 jitterPx;
	float frameTimeDeltaMs = 16.666f;
	float cameraNear = 0.2f;
	float cameraFar = 1000.0f;
	float cameraFovVerticalRad = 1.0f;

	bool isHDR = false;
	bool resetHistory = false;
};

struct SFsrFrameGenInputs
{
	ID3D12Resource* hudLessRes = nullptr;
	ID3D12Resource* depthRes = nullptr;
	ID3D12Resource* motionVecRes = nullptr;

	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;
	DXGI_FORMAT backbufferFmt = DXGI_FORMAT_R8G8B8A8_UNORM;

	Fvector2 jitterPx;
	float frameTimeDeltaMs = 16.666f;
	float cameraNear = 0.2f;
	float cameraFar = 1000.0f;
	float cameraFovVerticalRad = 1.0f;
	Fvector camPos;
	Fvector camUp;
	Fvector camRight;
	Fvector camFwd;

	bool allowAsyncCompute = true;
	bool resetHistory = false;
};

// Unified DX12 AMD FidelityFX Super Resolution Manager:
//   - Tier 1 (Latest AMD FSR SDK v2.4.0 via dynamic amd_fidelityfx_loader_dx12.dll):
//       FSR 4.1.2 ML (RDNA 4) / FSR 3.1.5+ Upscaler + FSR Frame Generation 4.0.2 (all DX12 GPUs).
//   - Tier 2 (Zero-DLL built-in fallback):
//       Source-compiled MIT AMD FidelityFX FSR 3.1.2 DX12 Upscaler.
class CFsr3Manager
{
public:
	static CFsr3Manager& Instance();

	bool Init(ID3D12Device* device);
	// Optional swapchain wrap for FSR Frame Generation (called in CDx12Device::Create when Streamline FG is not active)
	bool AttachSwapChain(ID3D12Device* device, IDXGISwapChain4** ppSwapChain, ID3D12CommandQueue* directQueue);
	void PreResize();
	void ReleaseDeviceResources();
	void Shutdown();
	void ReleaseContext();

	bool IsAvailable() const { return m_device != nullptr; }
	bool IsFfxApiLoaded() const { return m_ffxApiUpscaleSupported; }
	bool IsFrameGenSupported() const { return m_ffxApiFgSupported && m_fgSwapChainContext != nullptr; }
	bool IsFrameGenActive() const { return IsFrameGenSupported() && m_fgEnabled; }
	const char* GetActiveUpscalerVersion() const { return m_upscaleVersionName; }
	const char* GetActiveFrameGenVersion() const { return m_fgVersionName; }

	bool GetOptimalRenderExtent(u32 displayW, u32 displayH, int qualityMode, u32& outRenderW, u32& outRenderH) const;
	bool EvaluateFSR3(ID3D12GraphicsCommandList* cmd, const SFsr3DispatchInputs& in);

	void UpdateFrameGeneration(ID3D12GraphicsCommandList* cmd, bool enableFg, const SFsrFrameGenInputs& in);
	void DisableFrameGeneration();

private:
	CFsr3Manager() = default;
	~CFsr3Manager() = default;

	bool LoadFfxApiLoader(ID3D12Device* device);
	void UnloadFfxApiLoader();

	bool EnsureFfxApiUpscaleContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR);
	void ReleaseFfxApiUpscaleContext();

	bool EnsureFfxApiFgContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, DXGI_FORMAT bbFmt, DXGI_FORMAT hudLessFmt, bool allowAsync);
	void ReleaseFfxApiFgContext();

	bool EnsureLegacyContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR);
	void ReleaseLegacyContext();
	void ReleaseSharedTextures();

	ID3D12Device*    m_device = nullptr;
	IDXGISwapChain4* m_wrappedSwapChain = nullptr;

	// Tier 1: AMD FidelityFX SDK v2.4.0 dynamic loader (FSR 4.1.2 / FSR 3.1.5+ / FSR FG 4.0.2)
	HMODULE m_hFfxLoader = nullptr;
	bool    m_ffxApiAttempted = false;
	bool    m_ffxApiUpscaleSupported = false;
	bool    m_ffxApiFgSupported = false;
	void*   m_fnCreateContext = nullptr;
	void*   m_fnDestroyContext = nullptr;
	void*   m_fnConfigure = nullptr;
	void*   m_fnQuery = nullptr;
	void*   m_fnDispatch = nullptr;

	void*   m_apiUpscaleContext = nullptr;
	u32     m_apiUpRenderW = 0;
	u32     m_apiUpRenderH = 0;
	u32     m_apiUpDisplayW = 0;
	u32     m_apiUpDisplayH = 0;
	bool    m_apiUpHdr = false;
	bool    m_apiUpFailed = false;

	void*   m_fgSwapChainContext = nullptr;
	void*   m_fgContext = nullptr;
	u32     m_fgRenderW = 0;
	u32     m_fgRenderH = 0;
	u32     m_fgDisplayW = 0;
	u32     m_fgDisplayH = 0;
	DXGI_FORMAT m_fgBbFmt = DXGI_FORMAT_UNKNOWN;
	DXGI_FORMAT m_fgHudLessFmt = DXGI_FORMAT_UNKNOWN;
	bool    m_fgAllowAsync = false;
	bool    m_fgEnabled = false;
	u64     m_fgFrameId = 0;

	char    m_upscaleVersionName[64] = "FSR 3.1.2 (Built-in)";
	char    m_fgVersionName[64] = "Unavailable";

	// Tier 2: Built-in zero-DLL MIT FSR 3.1.2 DX12 fallback
	void* m_scratchBuf = nullptr;
	void* m_contextMem = nullptr;
	bool  m_contextReady = false;

	u32  m_ctxMaxRenderW = 0;
	u32  m_ctxMaxRenderH = 0;
	u32  m_ctxDisplayW = 0;
	u32  m_ctxDisplayH = 0;
	bool m_ctxHdr = false;

	bool m_failedCreate = false;
	u32  m_failedRenderW = 0;
	u32  m_failedRenderH = 0;
	u32  m_failedDisplayW = 0;
	u32  m_failedDisplayH = 0;
	bool m_failedHdr = false;

	xrDX12::CDx12NativeTexture2D m_dilatedDepthTex;
	xrDX12::CDx12NativeTexture2D m_dilatedMvTex;
	xrDX12::CDx12NativeTexture2D m_reconstructedDepthTex;
};

#endif
