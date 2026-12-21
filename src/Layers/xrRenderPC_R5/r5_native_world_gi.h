#pragma once

#include "r5_native_common.h"

// ============================================================================
// World-Space 3D Radiance Clipmap Global Illumination & Specular IBL (CNativeWorldGI)
// ============================================================================
class CNativeWorldGI
{
public:
	static constexpr u32   GRID_XZ = 64;
	static constexpr u32   GRID_Y  = 32;
	static constexpr float CLIP0_VOX_XZ = 0.5f;
	static constexpr float CLIP0_VOX_Y  = 0.5f;
	static constexpr float CLIP1_VOX_XZ = 2.0f;
	static constexpr float CLIP1_VOX_Y  = 1.5f;

	struct SWgiSpecFallbackCB
	{
		Fvector4 vClip0Origin;
		Fvector4 vClip0Extra;
		Fvector4 vClip1Origin;
		Fvector4 vClip1Extra;
	};

	CNativeWorldGI() = default;
	~CNativeWorldGI() { Destroy(); }

	void Destroy();
	void ResetHistory();

	void Dispatch(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colorRt,
		xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D& stbnTex,
		const xrDX12::NativePass::SSrvBind& dynLightsSrv,
		u32 dynLightCount,
		u32 width, u32 height,
		bool skipGather = false);

	// Gather on the async queue right after the G-buffer, from the light volumes as last frame left them.
	// Dispatch() then only updates the volumes. Prepare returns false when this frame has to gather in Dispatch().
	bool PrepareEarlyGather(ID3D12GraphicsCommandList* directCmd, const SR5ViewContext& vc, u32 width, u32 height);
	void DispatchEarlyGather(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D& stbnTex,
		ID3D12GraphicsCommandList* asyncCmd);

	void ApplyToAccumulator(
		xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colorRt,
		const xrDX12::NativePass::SSrvBind& gtaoSrv,
		u32 width, u32 height);

	void ApplyExternalGIToAccumulator(
		xrDX12::CDx12RenderTarget* accumRt,
		const xrDX12::NativePass::SSrvBind& extGiHalfSrv,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colorRt,
		const xrDX12::NativePass::SSrvBind& gtaoSrv,
		u32 width, u32 height);

	bool HasGIThisFrame() const { return m_builtThisFrame && m_ready && m_giHalfTex[m_giCur].IsValid(); }
	bool HasClipmapValid() const { return m_ready && m_clipValid && m_radTex[0][m_radCur[0]].IsValid() && m_radTex[1][m_radCur[1]].IsValid(); }

	xrDX12::NativePass::SSrvBind GetClipmapRadSrv(u32 cascade)
	{
		if (cascade < 2u && m_radTex[cascade][m_radCur[cascade]].IsValid())
			return xrDX12::NativePass::SSrvBind::FromTex3D(m_radTex[cascade][m_radCur[cascade]]);
		return xrDX12::NativePass::SSrvBind::Null();
	}
	const SWgiSpecFallbackCB& GetSpecFallbackCB() const { return m_specFallbackData; }

private:
	struct SWgiCB
	{
		Fmatrix  mView;
		Fmatrix  mInvView;
		Fmatrix  mProj;
		Fvector4 vScreenParams;
		Fvector4 vHalfParams;
		Fvector4 vProjParams;
		Fvector4 vClip0Origin;
		Fvector4 vClip0Prev;
		Fvector4 vClip1Origin;
		Fvector4 vClip1Prev;
		Fvector4 vSunDirWorld;
		Fvector4 vSunColor;
		Fvector4 vSkyColor;
		Fvector4 vParams;
		Fvector4 vCascadeSel;
		Fmatrix  mPrevViewProj;
		Fvector4 vTemporal;
	};

	void FillViewCB(SWgiCB& cb, const SR5ViewContext& vc) const;
	void RecordGather(const SWgiCB& cb, xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D& stbnTex, ID3D12GraphicsCommandList* asyncCmd);
	bool EnsureResources();
	bool EnsureSizeResources(u32 width, u32 height);
	void DestroySizeResources();

	bool m_attempted = false;
	bool m_ready = false;
	bool m_clipValid = false;
	bool m_builtThisFrame = false;
	bool m_forceClearNext = true;

	u32 m_width = 0, m_height = 0, m_halfW = 0, m_halfH = 0;
	u32 m_frameCounter = 0;
	u32 m_giCur = 0;
	bool m_giHistoryValid = false;
	u32 m_earlyGatherFrame = u32(-1);
	float m_clip1Dt = 0.0f; // time since cascade 1 was last updated
	Fmatrix m_prevViewProj = Fidentity;
	u32 m_radCur[2] = { 0, 0 };
	u32 m_normCur[2] = { 0, 0 };

	Fvector m_prevCamPos{ 0.f, 0.f, 0.f };
	Fvector m_prevOrigin[2] = { { 0.f, 0.f, 0.f }, { 0.f, 0.f, 0.f } };
	SWgiCB  m_lastCb{};
	SWgiSpecFallbackCB m_specFallbackData{};

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_vsFullscreen;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csDecay;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csInject;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csPropagate;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGather;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psApply;

	xrDX12::CDx12NativeTexture3D m_radTex[2][2];
	xrDX12::CDx12NativeTexture3D m_normTex[2][2];
	// Double-buffered so each frame can accumulate onto the last
	xrDX12::CDx12NativeTexture2D m_giHalfTex[2];
};
