#pragma once

#include "r5_native_common.h"

struct SNativeClusterLightGPU
{
	Fvector4 posRange;
	Fvector4 colorType;
	Fvector4 dirCone;
	Fvector4 spotExtra;
};

// ============================================================================
// Native DX12 Compute Clustered & Forward+ Particle Lighting (CNativeLighting)
//   - Clustered Light Grid (16x9x24) feeding World GI & Forward+ Particles
//   - Forward+ Dynamic Lighting on World Smoke, Gunsmoke & Campfire Plumes
// ============================================================================
class CNativeLighting
{
public:
	static constexpr u32 CLUSTER_GRID_X = 16;
	static constexpr u32 CLUSTER_GRID_Y = 9;
	static constexpr u32 CLUSTER_GRID_Z = 24;
	static constexpr u32 CLUSTER_COUNT = CLUSTER_GRID_X * CLUSTER_GRID_Y * CLUSTER_GRID_Z;
	static constexpr u32 MAX_CLUSTER_LIGHTS = 256;
	static constexpr u32 MAX_LIGHTS_PER_CLUSTER = 64;

	CNativeLighting() = default;
	~CNativeLighting() { Destroy(); }

	void Destroy();
	void BeginFrame();

	void BuildLightClusters(
		const SR5ViewContext& vc,
		const SNativeClusterLightGPU* lights,
		u32 lightCount,
		u32 width, u32 height);

	void ApplyForwardParticleLighting(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* sceneRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* preForwardRt,
		xrDX12::CDx12RenderTarget* postForwardRt,
		u32 width, u32 height);

	bool HasClustersThisFrame() const { return m_clustersBuiltThisFrame && m_clusterLightCount > 0; }
	u32  GetClusterLightCount() const { return m_clusterLightCount; }

	xrDX12::NativePass::SSrvBind GetClusterLightSrvBind()
	{
		return (m_clustersBuiltThisFrame && m_clusterLightsBuf.IsValid())
			? xrDX12::NativePass::SSrvBind::FromBuffer(m_clusterLightsBuf)
			: xrDX12::NativePass::SSrvBind::Null();
	}

private:
	struct SNativeLightingCB
	{
		Fmatrix  mView;
		Fmatrix  mInvView;
		Fmatrix  mProj;

		Fvector4 vScreenParams;
		Fvector4 vProjParams;
		Fvector4 vClusterParams;
		Fvector4 vClusterDepth;
	};

	bool EnsureShaders();
	bool EnsureClusterResources();

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_clustersBuiltThisFrame = false;
	u32  m_clusterLightCount = 0;

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_vsFullscreen;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csLightCull;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psForwardLights;

	xrDX12::CDx12NativeBuffer m_clusterLightsBuf;
	xrDX12::CDx12NativeBuffer m_clusterGridBuf;
	xrDX12::CDx12NativeBuffer m_clusterIndicesBuf;
};
