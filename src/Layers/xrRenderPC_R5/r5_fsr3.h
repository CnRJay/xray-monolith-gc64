#pragma once

#if defined(USE_DX12)

#include <d3d12.h>
#include "../xrRenderDX12/dx12_native_rhi.h"

struct SFsr3DispatchInputs
{
	ID3D12Resource* colorInputRes = nullptr;
	ID3D12Resource* colorOutputRes = nullptr;
	ID3D12Resource* depthRes = nullptr;
	ID3D12Resource* motionVecRes = nullptr;
	ID3D12Resource* reactiveMaskRes = nullptr;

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

// Native AMD FidelityFX FSR 3.1.2 DX12 upscaler manager (built from MIT source, zero external DLLs).
class CFsr3Manager
{
public:
	static CFsr3Manager& Instance();

	bool Init(ID3D12Device* device);
	void Shutdown();
	void ReleaseContext();

	bool IsAvailable() const { return m_device != nullptr; }
	bool EvaluateFSR3(ID3D12GraphicsCommandList* cmd, const SFsr3DispatchInputs& in);

private:
	CFsr3Manager() = default;
	~CFsr3Manager() = default;

	bool EnsureContext(u32 maxRenderW, u32 maxRenderH, u32 displayW, u32 displayH, bool isHDR);
	void ReleaseSharedTextures();

	ID3D12Device* m_device = nullptr;
	void* m_scratchBuf = nullptr;
	void* m_contextMem = nullptr;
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

	xrDX12::CDx12NativeTexture2D m_dilatedDepthTex;
	xrDX12::CDx12NativeTexture2D m_dilatedMvTex;
	xrDX12::CDx12NativeTexture2D m_reconstructedDepthTex;
};

#endif
