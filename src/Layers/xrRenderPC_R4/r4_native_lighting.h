#pragma once

#include "r4_render_graph.h"

// ============================================================================
// Native DX11 Compute Clustered & Forward+ Particle Lighting (CNativeLighting)
// ============================================================================
// Modular per-viewport clustered light grid (16x9x24) feeding World-Space 3D GI
// and Forward+ dynamic lighting on world smoke, gunsmoke, campfire plumes & particles.

struct SNativeClusterLightGPU
{
	Fvector4 posRange;   // xyz = view-space position, w = range
	Fvector4 colorType;  // xyz = linear RGB * intensity, w = type (0=point, 1=spot)
	Fvector4 dirCone;    // xyz = view-space spot dir, w = cos(outerCone)
	Fvector4 spotExtra;  // x = invCosDelta, y = volumetricScale, z = specularScale, w = flags (1=shadowed)
};

class CNativeLighting
{
public:
	static constexpr u32 CLUSTER_GRID_X = 16;
	static constexpr u32 CLUSTER_GRID_Y = 9;
	static constexpr u32 CLUSTER_GRID_Z = 24;
	static constexpr u32 CLUSTER_COUNT = CLUSTER_GRID_X * CLUSTER_GRID_Y * CLUSTER_GRID_Z;
	static constexpr u32 MAX_CLUSTER_LIGHTS = 256;
	static constexpr u32 MAX_LIGHTS_PER_CLUSTER = 64;

	CNativeLighting();
	~CNativeLighting();

	void Destroy();
	void BeginFrame();

	// Upload active point/spot lights & cull into 16x9x24 frustum grid
	void BuildLightClusters(
		CRenderGraph& rg,
		const SNativeClusterLightGPU* lights,
		u32 lightCount,
		u32 width, u32 height);

	// Forward+ Clustered Dynamic Lighting for World Smoke, Gunsmoke, Campfire Plumes & Particles
	void ApplyForwardParticleLighting(
		CRenderGraph& rg,
		ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* preForwardSrv,
		ID3D11ShaderResourceView* postForwardSrv,
		u32 width, u32 height);

	bool HasClustersThisFrame() const { return m_clustersBuiltThisFrame && m_clusterLightCount > 0; }

	ID3D11ShaderResourceView* GetClusterLightSrv() const { return m_clusterLightsSrv; }
	ID3D11ShaderResourceView* GetClusterGridSrv() const { return m_clusterGridSrv; }
	ID3D11ShaderResourceView* GetClusterIndexSrv() const { return m_clusterIndicesSrv; }
	ID3D11Buffer* GetClusterForwardCB() const { return m_clusterForwardCb; }
	u32 GetClusterLightCount() const { return m_clusterLightCount; }

private:
	struct SNativeLightingCB
	{
		Fmatrix mView;
		Fmatrix mInvView;
		Fmatrix mProj;

		Fvector4 vScreenParams;
		Fvector4 vProjParams;
		Fvector4 vClusterParams;
		Fvector4 vClusterDepth;
	};

	bool EnsureShaders();
	bool EnsureClusterResources();
	void DestroyShaders();
	void UpdateCB(const SNativeLightingCB& cb);

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_clustersBuiltThisFrame = false;
	u32 m_clusterLightCount = 0;

	ID3D11Buffer* m_cb = nullptr;
	ID3D11Buffer* m_clusterForwardCb = nullptr;
	ID3D11SamplerState* m_smpPointClamp = nullptr;
	ID3D11BlendState* m_blendAdd = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;
	ID3D11DepthStencilState* m_dsDisable = nullptr;

	ID3D11VertexShader* m_vsFullscreen = nullptr;
	ID3D11ComputeShader* m_csLightCull = nullptr;
	ID3D11PixelShader* m_psForwardLights = nullptr;

	// Clustered lighting GPU buffers
	ID3D11Buffer* m_clusterLightsBuf = nullptr;
	ID3D11ShaderResourceView* m_clusterLightsSrv = nullptr;

	ID3D11Buffer* m_clusterGridBuf = nullptr;
	ID3D11ShaderResourceView* m_clusterGridSrv = nullptr;
	ID3D11UnorderedAccessView* m_clusterGridUav = nullptr;

	ID3D11Buffer* m_clusterIndicesBuf = nullptr;
	ID3D11ShaderResourceView* m_clusterIndicesSrv = nullptr;
	ID3D11UnorderedAccessView* m_clusterIndicesUav = nullptr;
};
