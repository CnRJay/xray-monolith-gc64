#pragma once

#include "r4_render_graph.h"

// ============================================================================
// World-Space 3D Radiance Clipmap Global Illumination & Specular IBL (CNativeWorldGI)
// ============================================================================
// Maintains two world-anchored toroidal 3D radiance + normal clipmaps around the player:
//   - Cascade 0 (Near / Interior): 64x32x64 @ (0.5m, 0.5m, 0.5m) -> 32m x 16m x 32m
//   - Cascade 1 (Mid / Outdoor):   64x32x64 @ (2.0m, 1.5m, 2.0m) -> 128m x 48m x 128m
// Injects visible G-Buffer surfels + off-screen live dynamic lights, performs anisotropic
// wall-leak-free 3D multi-bounce propagation, cone-traces view-independent diffuse GI,
// and exposes both 3D clipmaps as a world-space Local Specular IBL fallback for SSR.

class CNativeWorldGI
{
public:
	static constexpr u32 GRID_XZ = 64;
	static constexpr u32 GRID_Y  = 32;
	static constexpr float CLIP0_VOX_XZ = 0.5f;
	static constexpr float CLIP0_VOX_Y  = 0.5f;
	static constexpr float CLIP1_VOX_XZ = 2.0f;
	static constexpr float CLIP1_VOX_Y  = 1.5f;

	CNativeWorldGI();
	~CNativeWorldGI();

	void Destroy();
	void ResetHistory();

	// Inject surfels + off-screen dynamic lights, propagate 3D multi-bounce, and gather half-res diffuse GI
	void Dispatch(
		CRenderGraph& rg,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		ID3D11ShaderResourceView* accumSrv,
		ID3D11ShaderResourceView* mvSrv,
		ID3D11ShaderResourceView* stbnSrv,
		ID3D11ShaderResourceView* dynLightsSrv,
		u32 dynLightCount,
		u32 width, u32 height,
		bool msaa);

	// Joint-bilateral full-res upsample + XeGTAO-grounded additive HDR composite into rt_Accumulator
	void ApplyToAccumulator(
		CRenderGraph& rg,
		ID3D11RenderTargetView* accumRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		ID3D11ShaderResourceView* gtaoSrv,
		u32 width, u32 height,
		bool msaa);

	bool HasGIThisFrame() const { return m_builtThisFrame && m_ready && m_giHalfSrv[m_giCur] != nullptr; }
	bool HasClipmapValid() const { return m_ready && m_clipValid && m_radSrv[0][m_radCur[0]] && m_radSrv[1][m_radCur[1]]; }

	// Exposed to native_ssr_trace.cs for World-Space Local Specular IBL fallback
	ID3D11ShaderResourceView* GetClipmapRadSrv(u32 cascade) const
	{
		return (cascade < 2u) ? m_radSrv[cascade][m_radCur[cascade]] : nullptr;
	}
	ID3D11Buffer* GetSpecFallbackCB() const { return m_specFallbackCb; }

private:
	struct SWgiCB
	{
		Fmatrix mView;
		Fmatrix mInvView;
		Fmatrix mProj;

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

		Fmatrix mPrevViewProj;
		Fvector4 vTemporal;
	};

	struct SWgiSpecFallbackCB
	{
		Fvector4 vClip0Origin; // xyz = origin, w = voxelXZ (0.5)
		Fvector4 vClip0Extra;  // x = voxelY (0.5), y = enabled (0/1), z = intensity, w = pad
		Fvector4 vClip1Origin; // xyz = origin, w = voxelXZ (2.0)
		Fvector4 vClip1Extra;  // x = voxelY (1.5), y = pad, z = pad, w = pad
	};

	bool EnsureResources();
	bool EnsureSizeResources(u32 width, u32 height);
	void DestroySizeResources();
	void UpdateCB(const SWgiCB& cb);

	bool m_attempted = false;
	bool m_ready = false;
	bool m_clipValid = false;
	bool m_builtThisFrame = false;
	bool m_forceClearNext = true;

	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_halfW = 0;
	u32 m_halfH = 0;
	u32 m_frameCounter = 0;
	u32 m_giCur = 0;
	bool m_giHistoryValid = false;
	float m_clip1Dt = 0.0f; // time since cascade 1 was last updated
	Fmatrix m_prevViewProj = Fidentity;
	u32 m_radCur[2] = { 0, 0 };
	u32 m_normCur[2] = { 0, 0 };

	Fvector m_prevCamPos = { 0.f, 0.f, 0.f };
	Fvector m_prevOrigin[2] = { { 0.f, 0.f, 0.f }, { 0.f, 0.f, 0.f } };

	ID3D11Buffer* m_cb = nullptr;
	ID3D11Buffer* m_specFallbackCb = nullptr;
	ID3D11SamplerState* m_smpLinearWrap = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;
	ID3D11BlendState* m_blendAdd = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;
	ID3D11DepthStencilState* m_dsDisable = nullptr;

	// Shaders (index 0 = non-MSAA, 1 = MSAA)
	ID3D11VertexShader* m_vsFullscreen = nullptr;
	ID3D11ComputeShader* m_csDecay = nullptr;
	ID3D11ComputeShader* m_csInject[2]{};
	ID3D11ComputeShader* m_csPropagate = nullptr;
	ID3D11ComputeShader* m_csGather[2]{};
	ID3D11PixelShader* m_psApply[2]{};

	// Two 3D cascades x ping-pong radiance & normal volumes
	ID3D11Texture3D* m_radTex[2][2]{};
	ID3D11ShaderResourceView* m_radSrv[2][2]{};
	ID3D11UnorderedAccessView* m_radUav[2][2]{};

	ID3D11Texture3D* m_normTex[2][2]{};
	ID3D11ShaderResourceView* m_normSrv[2][2]{};
	ID3D11UnorderedAccessView* m_normUav[2][2]{};

	// Half-res gathered diffuse GI, double-buffered so each frame can accumulate onto the last
	ID3D11Texture2D* m_giHalfTex[2]{};
	ID3D11ShaderResourceView* m_giHalfSrv[2]{};
	ID3D11UnorderedAccessView* m_giHalfUav[2]{};
};
