#pragma once

#if defined(USE_DX11)

#include <d3d11.h>

struct SFsr3DispatchInputs
{
	ID3D11Texture2D* colorInputTex = nullptr;
	ID3D11Texture2D* colorOutputTex = nullptr;
	ID3D11Texture2D* depthTex = nullptr;
	ID3D11Texture2D* motionVecTex = nullptr;
	ID3D11Texture2D* reactiveMaskTex = nullptr;
	ID3D11Texture2D* transparencyAndCompositionTex = nullptr;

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

// Native AMD FidelityFX FSR 3.1.2 DX11 upscaler manager (built from MIT source, zero external DLLs).
class CFsr3Manager
{
public:
	static CFsr3Manager& Instance();

	bool Init(ID3D11Device* device);
	void Shutdown();
	void ReleaseContext();

	bool IsAvailable() const { return m_device != nullptr; }
	bool EvaluateFSR3(ID3D11DeviceContext* ctx, const SFsr3DispatchInputs& in);

private:
	CFsr3Manager() = default;
	~CFsr3Manager() = default;

	bool EnsureContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR);
	void ReleaseSharedTextures();

	ID3D11Device* m_device = nullptr;
	void* m_scratchBuf = nullptr;
	void* m_contextMem = nullptr; // FfxFsr3UpscalerContext*
	bool m_contextReady = false;

	u32 m_ctxMaxRenderW = 0;
	u32 m_ctxMaxRenderH = 0;
	u32 m_ctxDisplayW = 0;
	u32 m_ctxDisplayH = 0;
	bool m_ctxHdr = false;

	bool m_failedCreate = false;
	u32 m_failedRenderW = 0;
	u32 m_failedRenderH = 0;
	u32 m_failedDisplayW = 0;
	u32 m_failedDisplayH = 0;
	bool m_failedHdr = false;

	// FSR 3.1.2 shared internal dilation buffers (render resolution)
	ID3D11Texture2D* m_dilatedDepthTex = nullptr;
	ID3D11Texture2D* m_dilatedMvTex = nullptr;
	ID3D11Texture2D* m_reconstructedDepthTex = nullptr;
};

#endif
