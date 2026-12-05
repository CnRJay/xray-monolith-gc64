#pragma once

#include "r5_native_common.h"

struct SNativeClusterLightGPU
{
	Fvector4 posRange;
	Fvector4 colorType;
	Fvector4 dirCone;
	Fvector4 spotExtra;
};

struct SNativeShadowedLightGPU
{
	Fmatrix  mWorldToShadow;
	Fvector4 posRange;
	Fvector4 colorType;
	Fvector4 dirCone;
	Fvector4 atlasBounds;
	Fvector4 extra;
};

// ============================================================================
// Native DX12 Compute Lighting & Material Pipeline (CNativeLighting)
//   - PCSS Variable-Penumbra Soft Shadows + Far Vista Cascade
//   - Energy-Conserving Deferred GGX Specular + Foliage & Skin SSS
//   - Clustered Deferred + Forward+ Light Grid (16x9x24)
//   - Shadowed Dynamic Light Soft PBR Specular
//   - Fused 4-in-1 Scene Composite + Forward+ Particle Lighting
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
	static constexpr u32 MAX_SHADOWED_LIGHTS_PER_BATCH = 16;

	CNativeLighting() = default;
	~CNativeLighting() { Destroy(); }

	void Destroy();
	void BeginFrame();

	void AccumulateSunCascadePCSS(
		const SR5ViewContext& vc,
		u32 cascadeIdx,
		xrDX12::CDx12RenderTarget* smapRt,
		u32 smapSize,
		const Fmatrix& mShadowViewToUVZ,
		const Fmatrix& mShadowPrevViewToUVZ,
		float cascadeBias,
		float cascadeWorldSize,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12NativeTexture3D& stbnTex,
		u32 width, u32 height);

	void FinalizePCSS(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* posRt,
		u32 width, u32 height);

	void ApplyPCSSToAccumulator(
		xrDX12::CDx12RenderTarget* accumRt,
		u32 width, u32 height);

	void BuildLightClusters(
		const SR5ViewContext& vc,
		const SNativeClusterLightGPU* lights,
		u32 lightCount,
		u32 width, u32 height);

	void AccumulateShadowedLightsPBR(
		const SR5ViewContext& vc,
		const SNativeShadowedLightGPU* lights,
		u32 lightCount,
		xrDX12::CDx12RenderTarget* atlasRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colorRt,
		xrDX12::CDx12NativeTexture3D& stbnTex,
		u32 width, u32 height);

	bool ApplyFusedSceneComposite(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* sceneRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colorRt,
		const xrDX12::NativePass::SSrvBind& contactSrv,
		const xrDX12::NativePass::SSrvBind& ssrSrv,
		const xrDX12::NativePass::SSrvBind& gtaoSrv,
		bool enablePBR,
		bool enableClustered,
		bool enablePOM,
		u32 width, u32 height);

	void ApplyForwardParticleLighting(
		const SR5ViewContext& vc,
		xrDX12::CDx12RenderTarget* sceneRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* preForwardRt,
		xrDX12::CDx12RenderTarget* postForwardRt,
		u32 width, u32 height);

	bool HasPCSSThisFrame() const { return m_pcssBuiltThisFrame && m_pcssResolvedTex.IsValid(); }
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
		Fmatrix  mShadow;
		Fmatrix  mShadowPrev;

		Fvector4 vScreenParams;
		Fvector4 vProjParams;
		Fvector4 vSunDirView;
		Fvector4 vSunColor;
		Fvector4 vPcssParams;
		Fvector4 vPcssExtra;
		Fvector4 vPbrParams;
		Fvector4 vClusterParams;
		Fvector4 vClusterDepth;
		Fvector4 vMisc;
		Fvector4 vCompositeFlags;
	};

	bool EnsureShaders();
	bool EnsureSizeResources(u32 width, u32 height);
	bool EnsureClusterResources();
	void DestroySizeResources();

	u32  m_width = 0, m_height = 0;
	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_pcssAnyCascade = false;
	bool m_pcssBuiltThisFrame = false;
	bool m_clustersBuiltThisFrame = false;
	u32  m_clusterLightCount = 0;
	u32  m_shadowedBatchCount = 0;

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_vsFullscreen;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csPcssSun;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csPcssDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psPcssApply;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csLightCull;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psSceneComposite;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psForwardLights;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadowedLightsPbr;

	xrDX12::CDx12NativeTexture2D m_pcssAccumTex;
	xrDX12::CDx12NativeTexture2D m_pcssResolvedTex;
	xrDX12::CDx12NativeTexture2D m_shadowedSpecTex;

	xrDX12::CDx12NativeBuffer m_shadowedLightsBuf;
	xrDX12::CDx12NativeBuffer m_clusterLightsBuf;
	xrDX12::CDx12NativeBuffer m_clusterGridBuf;
	xrDX12::CDx12NativeBuffer m_clusterIndicesBuf;
};
