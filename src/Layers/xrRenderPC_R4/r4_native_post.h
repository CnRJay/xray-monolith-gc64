#pragma once

#include "r4_render_graph.h"

// ============================================================================
// Native DX11 Compute Post-Processing (CNativePost)
// ============================================================================
// Per-viewport modular post-processing passes built on SRenderViewContext + CRenderGraph:
//   1. Native Separable Bokeh ADS Depth of Field (r4_native_dof)
//   2. McGuire Tile-Max / Neighbor-Max Motion Blur (r4_native_mblur)
//   3. Native Refractive Visor / Gasmask Raindrops (r4_native_visor_rain)

class CNativePost
{
public:
	CNativePost();
	~CNativePost();

	void Destroy();

	// Runs enabled post-process passes in sequence (DoF -> Motion Blur -> Visor Rain)
	// directly onto sceneTex/sceneSrv via scratch UAV + CopyResource back to sceneTex.
	// Returns true if any pass modified sceneTex.
	bool ExecutePostPasses(
		CRenderGraph& rg,
		ID3D11Texture2D* sceneTex,
		ID3D11ShaderResourceView* sceneSrv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* motionVecSrv,
		ID3D11ShaderResourceView* stbnSrv,
		u32 width, u32 height,
		bool msaa,
		bool isSVP,
		bool isPipActive,
		bool isIndoors);

private:
	struct SNativePostCB
	{
		Fvector4 vScreenParams;
		Fvector4 vTileParams;
		Fvector4 vDofParams1;
		Fvector4 vDofParams2;
		Fvector4 vMblurParams;
		Fvector4 vVisorParams;
		Fvector4 vVisorEnv;
	};

	bool EnsureShaders();
	bool EnsureSizeResources(u32 width, u32 height, DXGI_FORMAT sceneFmt);
	void DestroySizeResources();
	void DestroyShaders();
	void UpdateCB(const SNativePostCB& cb);

	u32 m_width = 0;
	u32 m_height = 0;
	DXGI_FORMAT m_sceneFmt = DXGI_FORMAT_UNKNOWN;
	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	float m_visorWetness = 0.0f;

	ID3D11Buffer* m_cb = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;

	ID3D11ComputeShader* m_csDofCoc[2]{};
	ID3D11ComputeShader* m_csDofBlur = nullptr;
	ID3D11ComputeShader* m_csMblurTile = nullptr;
	ID3D11ComputeShader* m_csMblurApply[2]{};
	ID3D11ComputeShader* m_csVisorRain = nullptr;

	// Intermediate UAV-capable textures
	ID3D11Texture2D* m_cocTex = nullptr;
	ID3D11ShaderResourceView* m_cocSrv = nullptr;
	ID3D11UnorderedAccessView* m_cocUav = nullptr;

	ID3D11Texture2D* m_tileMaxTex = nullptr;
	ID3D11ShaderResourceView* m_tileMaxSrv = nullptr;
	ID3D11UnorderedAccessView* m_tileMaxUav = nullptr;

	ID3D11Texture2D* m_scratchTex = nullptr;
	ID3D11ShaderResourceView* m_scratchSrv = nullptr;
	ID3D11UnorderedAccessView* m_scratchUav = nullptr;
};
