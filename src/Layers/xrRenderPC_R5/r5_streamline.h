#pragma once

#if defined(USE_DX12)

#include <d3d12.h>
#include <dxgi1_6.h>
#include <atomic>
#include <mutex>

struct SStreamlineFrameConsts
{
	Fmatrix view;
	Fmatrix proj;
	Fmatrix prevView;
	Fmatrix prevProj;
	Fvector2 jitterPx;
	float cameraNear = 0.2f;
	float cameraFar = 1000.0f;
	float cameraFovRad = 1.0f;
	float cameraAspect = 1.777f;
	Fvector camPos;
	Fvector camUp;
	Fvector camRight;
	Fvector camFwd;
	bool resetHistory = false;
};

struct SStreamlineDlssInputs
{
	ID3D12Resource* colorInputRes = nullptr;
	ID3D12Resource* colorOutputRes = nullptr;
	ID3D12Resource* depthRes = nullptr;
	ID3D12Resource* motionVecRes = nullptr;
	ID3D12Resource* reactiveMaskRes = nullptr;
	ID3D12Resource* transparencyMaskRes = nullptr;
	ID3D12Resource* exposureRes = nullptr;
	ID3D12Resource* diffuseAlbedoRes = nullptr;
	ID3D12Resource* specularAlbedoRes = nullptr;
	ID3D12Resource* normalRoughnessRes = nullptr;
	ID3D12Resource* specularHitDistRes = nullptr;

	D3D12_RESOURCE_STATES colorInputState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES colorOutputState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	D3D12_RESOURCE_STATES depthState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES motionVecState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES reactiveMaskState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES transparencyMaskState = D3D12_RESOURCE_STATE_COMMON;
	D3D12_RESOURCE_STATES exposureState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	D3D12_RESOURCE_STATES diffuseAlbedoState = D3D12_RESOURCE_STATE_COMMON;
	D3D12_RESOURCE_STATES specularAlbedoState = D3D12_RESOURCE_STATE_COMMON;
	D3D12_RESOURCE_STATES normalRoughnessState = D3D12_RESOURCE_STATE_COMMON;
	D3D12_RESOURCE_STATES specularHitDistState = D3D12_RESOURCE_STATE_COMMON;

	u32 viewportId = 0;      // 0 = Main, 1 = SVP
	u32 frameIndex = 0;
	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	int qualityMode = 0;     // 0=DLAA, 1=Quality, 2=Balanced, 3=Performance, 4=UltraPerformance
	int preset = 0;          // 0=Auto, 1=DLSS4.5 K/M/L, 5=E, 6=F, 10=J, 11=K, 12=L, 13=M
	bool isHDR = false;
	bool resetHistory = false;

	Fmatrix view;
	Fmatrix proj;
	Fmatrix prevView;
	Fmatrix prevProj;

	Fvector2 jitterPx;
	float cameraNear = 0.2f;
	float cameraFar = 1000.0f;
	float cameraFovRad = 1.0f;
	float cameraAspect = 1.777f;
	Fvector camPos;
	Fvector camUp;
	Fvector camRight;
	Fvector camFwd;
};

// Native DX12 NVIDIA Streamline 2.11+ Manager: DLSS 4.5 Super Resolution + DLSS-G Frame Generation + Reflex + PCL
class CStreamlineManager
{
public:
	static CStreamlineManager& Instance();

	// Step 1 (optional, called before device/swapchain creation): loads sl.interposer.dll and calls slInit(eD3D12)
	bool InitInterposer(const DXGI_ADAPTER_DESC3& adapterDesc);
	// Step 2: binds D3D12 device, upgrades DXGI/D3D12 interfaces for DLSS-G / Reflex Present hooks, queries features
	bool AttachDeviceAndSwapChain(ID3D12Device* device, const DXGI_ADAPTER_DESC3& adapterDesc,
		void** swapChainPtr = nullptr, void** commandQueuePtr = nullptr);
	// Helper to upgrade any DXGI/D3D12 COM interface via slUpgradeInterface when interposer is loaded
	bool UpgradeInterface(void** ppInterface);
	// Release Streamline per-viewport / FG GPU resources while D3D12 device is still alive
	void ReleaseDeviceResources();
	void Shutdown();

	bool IsInitialized() const { return m_initialized; }
	bool IsInterposerLoaded() const { return m_slInited; }
	bool IsDlssSupported() const { return m_dlssSupported; }
	bool IsDlssRRSupported() const { return m_dlssRRSupported; }
	bool IsDlssRRActive() const { return m_initialized && m_dlssRRSupported && m_dlssRRActive.load(std::memory_order_acquire); }
	bool IsDlssGSupported() const { return m_dlssGSupported; }
	bool IsDlssGActive() const { return m_initialized && m_dlssGSupported && m_dlssGAppliedMode.load(std::memory_order_acquire) > 0; }
	bool IsReflexSupported() const { return m_reflexSupported; }

	bool GetOptimalSettings(u32 displayW, u32 displayH, int qualityMode, u32& outRenderW, u32& outRenderH);

	// Frame token + Streamline Reflex / PCL latency pacing
	void BeginSimulationFrame(u32 frameIndex, int reflexMode, u32 frameLimitUs);
	void OnSimulationEnd();
	void OnRenderSubmitBegin();
	void OnPrePresent();
	void OnPostPresent();
	bool IsReflexActive() const { return m_initialized && m_reflexSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0; }
	bool IsReflexFrameLimitActive() const { return IsReflexActive() && m_appliedReflexLimitUs.load(std::memory_order_acquire) > 0; }

	// Evaluate DLSS Super Resolution / DLAA on DX12 command list
	bool EvaluateDLSS(ID3D12GraphicsCommandList* cmd, const SStreamlineDlssInputs& in);
	// Evaluate DLSS Ray Reconstruction (kFeatureDLSS_RR, Transformer denoiser + upscaler)
	bool EvaluateDLSSRR(ID3D12GraphicsCommandList* cmd, const SStreamlineDlssInputs& in);

	// Configure and tag DLSS-G Frame Generation for current frame (requires Reflex active + upgraded swapchain)
	void UpdateFrameGeneration(ID3D12GraphicsCommandList* cmd, int requestedFgMode,
		ID3D12Resource* hudLessRes, D3D12_RESOURCE_STATES hudLessState,
		ID3D12Resource* depthRes, D3D12_RESOURCE_STATES depthState,
		ID3D12Resource* mvRes, D3D12_RESOURCE_STATES mvState,
		u32 renderW, u32 renderH, u32 displayW, u32 displayH,
		DXGI_FORMAT backbufferFmt, u32 numBackBuffers,
		const SStreamlineFrameConsts* frameConsts = nullptr);
	void DisableFrameGeneration(bool freeResources = false);

	void FreeViewportResources(u32 viewportId);

private:
	CStreamlineManager() = default;
	~CStreamlineManager() = default;

	bool SubmitFrameConstants(const SStreamlineFrameConsts& fc, u32 viewportId);

	HMODULE m_hInterposer = nullptr;
	bool m_initAttempted = false;
	bool m_slInited = false;
	bool m_initialized = false;
	bool m_dlssSupported = false;
	bool m_dlssRRSupported = false;
	std::atomic<bool> m_dlssRRActive{ false };
	bool m_dlssGSupported = false;
	bool m_reflexSupported = false;
	bool m_pclSupported = false;
	u32  m_dlssGMaxFrames = 1;

	std::mutex m_slMutex;
	std::atomic<int> m_appliedReflexMode{ -1 };
	std::atomic<u32> m_appliedReflexLimitUs{ 0 };
	std::atomic<int> m_dlssGAppliedMode{ 0 };
	u32 m_dlssGAppliedW = 0;
	u32 m_dlssGAppliedH = 0;

	std::atomic<u32> m_simFrameIndex{ 0 };
	std::atomic<u32> m_renderFrameIndex{ 0 };
	void* m_simFrameToken = nullptr;
	void* m_pendingRenderFrameToken = nullptr;
	void* m_renderFrameToken = nullptr;
	void* m_constantsSubmittedToken = nullptr;
	bool m_renderTokenFresh = false;

	struct SVpCache
	{
		int mode = -1;
		int preset = -1;
		u32 outW = 0;
		u32 outH = 0;
		bool hdr = false;
		bool hasExposure = false;
		bool isRR = false;
		bool configured = false;
	};
	SVpCache m_vpCache[2];

	void* m_fnInit = nullptr;
	void* m_fnShutdown = nullptr;
	void* m_fnSetD3DDevice = nullptr;
	void* m_fnUpgradeInterface = nullptr;
	void* m_fnIsFeatureSupported = nullptr;
	void* m_fnGetFeatureFunction = nullptr;
	void* m_fnGetNewFrameToken = nullptr;
	void* m_fnSetConstants = nullptr;
	void* m_fnSetTagForFrame = nullptr;
	void* m_fnEvaluateFeature = nullptr;
	void* m_fnFreeResources = nullptr;

	void* m_fnDlssSetOptions = nullptr;
	void* m_fnDlssGetOptimalSettings = nullptr;
	void* m_fnDlssRRSetOptions = nullptr;
	void* m_fnDlssRRGetOptimalSettings = nullptr;
	void* m_fnDlssGSetOptions = nullptr;
	void* m_fnDlssGGetState = nullptr;
	void* m_fnReflexSetOptions = nullptr;
	void* m_fnReflexSleep = nullptr;
	void* m_fnPclSetMarker = nullptr;
};

#endif
