#pragma once

#include "r5_native_common.h"

// ============================================================================
// World-Space 3D Radiance Clipmap for reflections and ray tracing (CNativeWorldGI)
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
		const xrDX12::NativePass::SSrvBind& dynLightsSrv,
		u32 dynLightCount,
		u32 width, u32 height);

	// Blends ray traced GI into the scene lighting
	void ApplyExternalGIToAccumulator(
		xrDX12::CDx12RenderTarget* accumRt,
		const xrDX12::NativePass::SSrvBind& extGiHalfSrv,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colorRt,
		const xrDX12::NativePass::SSrvBind& gtaoSrv,
		u32 width, u32 height);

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
	};

	bool EnsureResources();

	bool m_attempted = false;
	bool m_ready = false;
	bool m_clipValid = false;
	bool m_forceClearNext = true;

	u32 m_frameCounter = 0;
	float m_clip1Dt = 0.0f; // time since cascade 1 was last updated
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
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psApply;

	xrDX12::CDx12NativeTexture3D m_radTex[2][2];
	xrDX12::CDx12NativeTexture3D m_normTex[2][2];
};
