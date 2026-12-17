#pragma once

#if defined(USE_DX12)

#include "r5_native_common.h"
#include "../xrRenderDX12/dx12_native_rhi.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_rt.h"

#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include <mutex>

// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery Manager (CDxrManagerDX12)
// ============================================================================
// Builds static level Bottom-Level + Top-Level Acceleration Structures (BLAS/TLAS)
// on level_Load and executes SM 6.6 Inline RayQuery compute shaders for:
//   - Hardware Ray-Traced Soft Sun Shadows (r5_dxr_shadows)
//   - Hardware Ray-Traced Hemisphere Ambient Occlusion (r5_dxr_ao)

class CDxrManagerDX12
{
public:
	static CDxrManagerDX12& Instance();

	// Builds static level BLAS + single-instance TLAS from flattened opaque world triangles
	bool BuildStaticLevelAS(const Fvector* positions, u32 posCount, const u32* indices, u32 idxCount);

	void UnloadLevel();
	void Destroy();

	bool DispatchRayTracedShadows(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		u32 width,
		u32 height,
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	bool DispatchRayTracedAO(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		u32 width,
		u32 height,
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	bool IsReady() const { return m_asReady && m_shadersReady && m_tlasSrv.IsValid(); }
	bool HasShadowsThisFrame() const { return m_shadowsBuiltThisFrame && m_shadowOutTex.IsValid(); }
	bool HasAoThisFrame() const { return m_aoBuiltThisFrame && m_aoOutTex.IsValid(); }

	xrDX12::NativePass::SSrvBind GetShadowSrvBind();
	xrDX12::NativePass::SSrvBind GetAoSrvBind();

	void ResetFrameFlags()
	{
		m_shadowsBuiltThisFrame = false;
		m_aoBuiltThisFrame = false;
	}

	void GetTelemetry(
		bool& outReady,
		u32& outTriCount,
		uint64_t& outAsBytes,
		u32& outShadowDispatches,
		u32& outAoDispatches) const;

private:
	CDxrManagerDX12() = default;
	~CDxrManagerDX12() { Destroy(); }

	bool EnsureShaders();
	bool EnsureSizeResources(u32 width, u32 height);
	void ReleaseSizeResources();

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_asReady = false;
	bool m_shadowsBuiltThisFrame = false;
	bool m_aoBuiltThisFrame = false;

	u32      m_width = 0;
	u32      m_height = 0;
	u32      m_triCount = 0;
	uint64_t m_asTotalBytes = 0;
	u32      m_shadowDispatches = 0;
	u32      m_aoDispatches = 0;

	// Acceleration structures & static geometry buffers
	Microsoft::WRL::ComPtr<ID3D12Resource> m_blasRes;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_tlasRes;
	xrDX12::SDescriptorIndex               m_tlasSrv{};

	// SM 6.6 DXIL Inline RayQuery compute shaders & PSOs
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadows;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadowsDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csAo;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csAoDenoise;
	ID3D12PipelineState*                       m_psoShadows = nullptr;
	ID3D12PipelineState*                       m_psoShadowsDenoise = nullptr;
	ID3D12PipelineState*                       m_psoAo = nullptr;
	ID3D12PipelineState*                       m_psoAoDenoise = nullptr;

	// Viewport-sized RT outputs
	std::mutex                   m_resMutex;
	xrDX12::CDx12NativeTexture2D m_shadowRawTex;
	xrDX12::CDx12NativeTexture2D m_shadowOutTex;
	xrDX12::CDx12NativeTexture2D m_aoRawTex;
	xrDX12::CDx12NativeTexture2D m_aoOutTex;
};

#endif // USE_DX12
