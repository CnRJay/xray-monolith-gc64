#pragma once

#if defined(USE_DX12)

#include "r5_native_common.h"
#include "r5_native_world_gi.h"
#include "../xrRenderDX12/dx12_native_rhi.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_rt.h"

#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include <mutex>

// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery & DLSS-RR Guide Manager (CDxrManagerDX12)
// ============================================================================
// Builds compacted static level BLAS + TLAS on level_Load and executes SM 6.6
// Inline RayQuery compute shaders with SVGF temporal/spatial denoising:
//   - Hardware Ray-Traced Contact-Hardening Soft Sun Shadows (r5_dxr_shadows)
//   - Hardware Ray-Traced Hemisphere AO + Bent Normals       (r5_dxr_ao)
//   - Hardware Hybrid Ray-Traced Reflections + Hit Distance  (r5_dxr_reflections)
//   - Hardware Hybrid Path-Traced Global Illumination        (r5_dxr_gi)
//   - NVIDIA DLSS Ray Reconstruction G-Buffer Guide Packer   (r5_dlss_rr)

class CDxrManagerDX12
{
public:
	static CDxrManagerDX12& Instance();

	// Builds compacted static level BLAS + single-instance TLAS from flattened opaque world triangles
	bool BuildStaticLevelAS(const Fvector* positions, u32 posCount, const u32* indices, u32 idxCount);

	void UnloadLevel();
	void Destroy();

	void InvalidateHistory()
	{
		m_shadowHistValid = false;
		m_aoHistValid = false;
		m_reflHistValid = false;
		m_giHistValid = false;
	}

	// Pre-allocates viewport-sized DXR/SVGF textures on the main thread before any worker command lists run
	bool PrepareFrame(u32 width, u32 height) { return EnsureSizeResources(width, height); }

	bool DispatchRayTracedShadows(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height,
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	bool DispatchRayTracedAO(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height,
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	bool DispatchRayTracedReflections(
		xrDX12::CDx12NativeTexture2D* hizTex,
		u32 hizMipCount,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* sceneRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const xrDX12::NativePass::SSrvBind& env0Bind,
		const xrDX12::NativePass::SSrvBind& env1Bind,
		xrDX12::CDx12RenderTarget* tonemapRt,
		const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb,
		const xrDX12::NativePass::SSrvBind& wgiClip0Bind,
		const xrDX12::NativePass::SSrvBind& wgiClip1Bind,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height);

	bool DispatchRayTracedGI(
		xrDX12::CDx12NativeTexture2D* hizTex,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb,
		const xrDX12::NativePass::SSrvBind& wgiClip0Bind,
		const xrDX12::NativePass::SSrvBind& wgiClip1Bind,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height);

	// Packs G-Buffer into Diffuse Albedo, Specular Albedo, and World Normal + Roughness for DLSS-RR
	bool DispatchDlssRRGuides(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* mvRt,
		const Fmatrix& invView,
		u32 width,
		u32 height);

	bool IsReady() const { return m_asReady && m_shadersReady && m_tlasSrv.IsValid(); }
	bool HasShadowsThisFrame() const { return m_shadowsBuiltThisFrame && m_shadowOutTex.IsValid(); }
	bool HasAoThisFrame() const { return m_aoBuiltThisFrame && m_aoHistTex[m_aoCurIdx].IsValid(); }
	bool HasReflectionsThisFrame() const { return m_reflBuiltThisFrame && m_reflHistTex[m_reflCurIdx].IsValid(); }
	bool HasGiThisFrame() const { return m_giBuiltThisFrame && m_giHistTex[m_giCurIdx].IsValid(); }
	bool HasRrGuidesThisFrame() const { return m_rrGuidesBuiltThisFrame && m_rrDiffAlbedoTex.IsValid(); }
	bool IsAnyDxrPassActiveThisFrame() const
	{
		return m_shadowsBuiltThisFrame || m_aoBuiltThisFrame || m_reflBuiltThisFrame || m_giBuiltThisFrame;
	}

	xrDX12::NativePass::SSrvBind GetShadowSrvBind();
	xrDX12::NativePass::SSrvBind GetAoSrvBind();
	xrDX12::NativePass::SSrvBind GetReflSrvBind();
	xrDX12::NativePass::SSrvBind GetGiSrvBind();

	xrDX12::CDx12NativeTexture2D* GetReflHitDistTex() { return (m_reflBuiltThisFrame && m_reflHitDistTex.IsValid()) ? &m_reflHitDistTex : nullptr; }
	xrDX12::CDx12NativeTexture2D* GetRrDiffAlbedoTex() { return (m_rrGuidesBuiltThisFrame && m_rrDiffAlbedoTex.IsValid()) ? &m_rrDiffAlbedoTex : nullptr; }
	xrDX12::CDx12NativeTexture2D* GetRrSpecAlbedoTex() { return (m_rrGuidesBuiltThisFrame && m_rrSpecAlbedoTex.IsValid()) ? &m_rrSpecAlbedoTex : nullptr; }
	xrDX12::CDx12NativeTexture2D* GetRrNormRoughTex()  { return (m_rrGuidesBuiltThisFrame && m_rrNormRoughTex.IsValid())  ? &m_rrNormRoughTex  : nullptr; }

	void ResetFrameFlags()
	{
		m_shadowsBuiltThisFrame = false;
		m_aoBuiltThisFrame = false;
		m_reflBuiltThisFrame = false;
		m_giBuiltThisFrame = false;
		m_rrGuidesBuiltThisFrame = false;
	}

	void GetTelemetry(
		bool& outReady,
		u32& outTriCount,
		uint64_t& outAsBytes,
		u32& outShadowDispatches,
		u32& outAoDispatches,
		u32* outReflDispatches = nullptr,
		u32* outGiDispatches = nullptr) const;

private:
	CDxrManagerDX12() = default;
	~CDxrManagerDX12() { Destroy(); }

	bool EnsureShaders();
	bool EnsureGuideShader();
	bool EnsureSizeResources(u32 width, u32 height);
	bool EnsureGuideResources(u32 width, u32 height);
	void ReleaseSizeResources();
	void ReleaseGuideResources();
	void CheckCameraCut(const Fvector& camPos);

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_guideShaderAttempted = false;
	bool m_guideShaderReady = false;
	bool m_asReady = false;

	bool m_shadowsBuiltThisFrame = false;
	bool m_aoBuiltThisFrame = false;
	bool m_reflBuiltThisFrame = false;
	bool m_giBuiltThisFrame = false;
	bool m_rrGuidesBuiltThisFrame = false;

	bool m_shadowHistValid = false;
	bool m_aoHistValid = false;
	bool m_reflHistValid = false;
	bool m_giHistValid = false;

	u32 m_shadowCurIdx = 0;
	u32 m_aoCurIdx = 0;
	u32 m_reflCurIdx = 0;
	u32 m_giCurIdx = 0;

	Fvector m_prevCamPos{ 0.f, 0.f, 0.f };
	bool    m_prevCamPosValid = false;

	u32      m_width = 0;
	u32      m_height = 0;
	u32      m_halfW = 0;
	u32      m_halfH = 0;
	u32      m_guideW = 0;
	u32      m_guideH = 0;
	u32      m_triCount = 0;
	uint64_t m_asTotalBytes = 0;
	u32      m_shadowDispatches = 0;
	u32      m_aoDispatches = 0;
	u32      m_reflDispatches = 0;
	u32      m_giDispatches = 0;

	// Acceleration structures
	Microsoft::WRL::ComPtr<ID3D12Resource> m_blasRes;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_tlasRes;
	xrDX12::SDescriptorIndex               m_tlasSrv{};

	// SM 6.6 DXIL Inline RayQuery compute shaders & PSOs
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadows;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadowsTemporal;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadowsDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csAo;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csAoDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csRefl;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csReflResolve;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGi;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGiDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csRrGuides;

	ID3D12PipelineState* m_psoShadows = nullptr;
	ID3D12PipelineState* m_psoShadowsTemporal = nullptr;
	ID3D12PipelineState* m_psoShadowsDenoise = nullptr;
	ID3D12PipelineState* m_psoAo = nullptr;
	ID3D12PipelineState* m_psoAoDenoise = nullptr;
	ID3D12PipelineState* m_psoRefl = nullptr;
	ID3D12PipelineState* m_psoReflResolve = nullptr;
	ID3D12PipelineState* m_psoGi = nullptr;
	ID3D12PipelineState* m_psoGiDenoise = nullptr;
	ID3D12PipelineState* m_psoRrGuides = nullptr;

	// Viewport-sized DXR outputs & SVGF ping-pong history buffers
	std::mutex                   m_resMutex;
	xrDX12::CDx12NativeTexture2D m_shadowRawTex;
	xrDX12::CDx12NativeTexture2D m_shadowHistTex[2];
	xrDX12::CDx12NativeTexture2D m_shadowOutTex;

	xrDX12::CDx12NativeTexture2D m_aoRawTex;
	xrDX12::CDx12NativeTexture2D m_aoHistTex[2];

	xrDX12::CDx12NativeTexture2D m_reflRawTex;
	xrDX12::CDx12NativeTexture2D m_reflMetaTex;
	xrDX12::CDx12NativeTexture2D m_reflHitDistTex;
	xrDX12::CDx12NativeTexture2D m_reflHistTex[2];

	xrDX12::CDx12NativeTexture2D m_giRawTex;
	xrDX12::CDx12NativeTexture2D m_giHistTex[2];

	// DLSS Ray Reconstruction guide buffers (allocated on demand even without DXR BLAS!)
	xrDX12::CDx12NativeTexture2D m_rrDiffAlbedoTex;
	xrDX12::CDx12NativeTexture2D m_rrSpecAlbedoTex;
	xrDX12::CDx12NativeTexture2D m_rrNormRoughTex;
};

#endif // USE_DX12
