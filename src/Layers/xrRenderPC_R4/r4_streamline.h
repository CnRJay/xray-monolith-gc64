#pragma once

#if defined(USE_DX11)

#include <atomic>
#include <mutex>
#include <d3d11.h>
#include <dxgi.h>

struct SStreamlineDlssInputs
{
	ID3D11Texture2D* colorInputTex = nullptr;   // Render-resolution jittered scene color (SRV-capable)
	ID3D11Texture2D* colorOutputTex = nullptr;  // Display-resolution UAV-capable output (R16G16B16A16_FLOAT)
	ID3D11Texture2D* depthTex = nullptr;        // Render-resolution hardware depth (R24G8_TYPELESS / D24S8)
	ID3D11Texture2D* motionVecTex = nullptr;    // Render-resolution UV-space MVs (cur - prev)
	ID3D11Texture2D* reactiveMaskTex = nullptr; // Optional render-resolution R8_UNORM reactive mask
	ID3D11Texture2D* exposureTex = nullptr;     // Optional 1x1 R32_FLOAT exposure texture

	u32 viewportId = 0;      // 0 = Main, 1 = SVP
	u32 frameIndex = 0;
	u32 renderWidth = 0;
	u32 renderHeight = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	int qualityMode = 0;     // 0=DLAA, 1=Quality, 2=Balanced, 3=Performance, 4=UltraPerformance
	int preset = 0;          // 0=Default, 6=F, 10=J, 11=K, 12=L, 13=M
	bool isHDR = false;
	bool resetHistory = false;

	Fmatrix view;
	Fmatrix proj;            // Unjittered projection
	Fmatrix prevView;
	Fmatrix prevProj;

	Fvector2 jitterPx;       // Sub-pixel jitter in pixels [-0.5, +0.5]
	float cameraNear = 0.2f;
	float cameraFar = 1000.0f;
	float cameraFovRad = 1.0f;
	float cameraAspect = 1.777f;
	Fvector camPos;
	Fvector camUp;
	Fvector camRight;
	Fvector camFwd;
};

class CStreamlineManager
{
public:
	static CStreamlineManager& Instance();

	// Initialize Streamline dynamically from sl.interposer.dll in bin/ (no hard link dependency).
	// Safe to call on any GPU; gracefully disables on non-NVIDIA hardware or missing DLLs.
	// When swapChainPtr is provided, upgrades the DXGI swapchain via slUpgradeInterface so Present invokes presentCommon().
	bool Init(ID3D11Device* device, IDXGIAdapter* adapter, void** swapChainPtr = nullptr);
	void Shutdown();

	bool IsInitialized() const { return m_initialized; }
	bool IsDlssSupported() const { return m_dlssSupported; }
	bool IsReflexSupported() const { return m_reflexSupported; }

	bool GetOptimalSettings(u32 displayW, u32 displayH, int qualityMode, u32& outRenderW, u32& outRenderH);

	// Frame token + Streamline Reflex / PCL latency pacing (decoupled Main/Render thread safe)
	void BeginSimulationFrame(u32 frameIndex, int reflexMode, u32 frameLimitUs);
	void OnSimulationEnd();
	void OnRenderSubmitBegin();
	void OnPrePresent();
	void OnPostPresent();
	bool IsReflexActive() const { return m_initialized && m_reflexSupported && m_appliedReflexMode.load(std::memory_order_acquire) > 0; }
	bool IsReflexFrameLimitActive() const { return IsReflexActive() && m_appliedReflexLimitUs.load(std::memory_order_acquire) > 0; }

	// Evaluate DLSS Super Resolution / DLAA for the given viewport
	bool EvaluateDLSS(ID3D11DeviceContext* ctx, const SStreamlineDlssInputs& in);
	void FreeViewportResources(u32 viewportId);

private:
	CStreamlineManager() = default;
	~CStreamlineManager() = default;

	HMODULE m_hInterposer = nullptr;
	bool m_initAttempted = false;
	bool m_initialized = false;
	bool m_dlssSupported = false;
	bool m_reflexSupported = false;
	bool m_pclSupported = false;
	bool m_preferFastCnn = false; // Turing/Ampere/mobile/<=8GB GPUs where Transformer overhead outweighs scaled-res savings

	std::mutex m_reflexMutex;
	std::atomic<int> m_appliedReflexMode{ -1 };
	std::atomic<u32> m_appliedReflexLimitUs{ 0 };
	std::atomic<u32> m_simFrameIndex{ 0 };
	std::atomic<u32> m_renderFrameIndex{ 0 };
	void* m_simFrameToken = nullptr;    // sl::FrameToken* owned by Main Thread (Simulation stage)
	void* m_renderFrameToken = nullptr; // sl::FrameToken* latched for Render Thread (Submit/DLSS/Present stage)
	std::atomic<bool> m_renderTokenFresh{ false };    // True once latched for current render frame; cleared after Present

	// Cached per-viewport DLSS config to avoid redundant slDLSSSetOptions calls
	struct SVpCache
	{
		int mode = -1;
		int preset = -1;
		u32 outW = 0;
		u32 outH = 0;
		bool hdr = false;
		bool hasExposure = false;
		bool configured = false;
	};
	SVpCache m_vpCache[2];

	// Dynamically resolved Streamline function pointers (opaque void* to keep header lightweight)
	void* m_fnInit = nullptr;
	void* m_fnShutdown = nullptr;
	void* m_fnSetD3DDevice = nullptr;
	void* m_fnIsFeatureSupported = nullptr;
	void* m_fnGetFeatureFunction = nullptr;
	void* m_fnGetNewFrameToken = nullptr;
	void* m_fnSetConstants = nullptr;
	void* m_fnSetTagForFrame = nullptr;
	void* m_fnEvaluateFeature = nullptr;
	void* m_fnFreeResources = nullptr;

	void* m_fnDlssSetOptions = nullptr;
	void* m_fnDlssGetOptimalSettings = nullptr;
	void* m_fnReflexSetOptions = nullptr;
	void* m_fnReflexSleep = nullptr;
	void* m_fnPclSetMarker = nullptr;
};

#endif
