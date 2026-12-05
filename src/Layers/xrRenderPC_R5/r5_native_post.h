#pragma once

#include "r5_native_common.h"

// ============================================================================
// Native DX12 Compute Post-Processing (CNativePost)
//   1. Native Separable Bokeh ADS Depth of Field (r4_native_dof)
//   2. McGuire Tile-Max / Neighbor-Max Motion Blur (r4_native_mblur)
//   3. Native Refractive Visor / Gasmask Raindrops (r4_native_visor_rain)
// ============================================================================
class CNativePost
{
public:
	CNativePost() = default;
	~CNativePost() { Destroy(); }

	void Destroy();

	bool ExecutePostPasses(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* sceneRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D& stbnTex,
		u32 width, u32 height,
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

	u32 m_width = 0;
	u32 m_height = 0;
	DXGI_FORMAT m_sceneFmt = DXGI_FORMAT_UNKNOWN;
	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	float m_visorWetness = 0.0f;

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csDofCoc;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csDofBlur;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csMblurTile;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csMblurApply;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csVisorRain;

	xrDX12::CDx12NativeTexture2D m_cocTex;
	xrDX12::CDx12NativeTexture2D m_tileMaxTex;
	xrDX12::CDx12NativeTexture2D m_scratchTex;
};
