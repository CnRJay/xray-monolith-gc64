#pragma once

#include "r4_render_graph.h"

// ============================================================================
// Native DX11 Compute Lighting & Material Pipeline (CNativeLighting)
// ============================================================================
// Modular per-viewport lighting controller consuming SRenderViewContext and
// CRenderGraph (isolated between TargetMain and TargetSVP):
//   - PCSS Variable-Penumbra Soft Shadows + STBN-Dithered Cascade Blending
//   - Energy-Conserving Deferred GGX Specular + Foliage Subsurface Translucency
//   - Clustered Deferred + Forward+ Light Grid (16x9x24)
//   - Silhouette-Safe Micro-Relief POM + Self-Shadowing

struct SNativeClusterLightGPU
{
	Fvector4 posRange;   // xyz = view-space position, w = range
	Fvector4 colorType;  // xyz = linear RGB * intensity, w = type (0=point, 1=spot)
	Fvector4 dirCone;    // xyz = view-space spot dir, w = cos(outerCone)
	Fvector4 spotExtra;  // x = invCosDelta, y = volumetricScale, z = specularScale, w = flags (1=shadowed)
};

struct SNativeShadowedLightGPU
{
	Fmatrix mWorldToShadow; // world-space -> shadow atlas UVZ
	Fvector4 posRange;      // xyz = view-space position, w = range
	Fvector4 colorType;     // xyz = linear RGB * intensity, w = type (0=omnipart, 1=spot)
	Fvector4 dirCone;       // xyz = view-space spot dir, w = cos(outerCone)
	Fvector4 atlasBounds;   // xy = minUV, zw = maxUV
	Fvector4 extra;         // x = invCosDelta, y = invSmapSize, z = filterRadiusUV, w = depthBias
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
	static constexpr u32 MAX_SHADOWED_LIGHTS_PER_BATCH = 16;

	CNativeLighting();
	~CNativeLighting();

	void Destroy();

	// Per-frame reset
	void BeginFrame();

	// Stage A: Accumulate a single sun cascade (0/1/2) into PCSS visibility buffer
	void AccumulateSunCascadePCSS(
		CRenderGraph& rg,
		u32 cascadeIdx,
		ID3D11ShaderResourceView* smapSrv,
		u32 smapSize,
		const Fmatrix& mShadowViewToUVZ,
		const Fmatrix& mShadowPrevViewToUVZ,
		float cascadeBias,
		float cascadeWorldSize,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* stbnSrv,
		u32 width, u32 height,
		bool msaa);

	// Stage B: 3x3 depth/normal bilateral denoise of accumulated PCSS cascades
	void FinalizePCSS(
		CRenderGraph& rg,
		ID3D11ShaderResourceView* posSrv,
		u32 width, u32 height,
		bool msaa);

	// Stage C: Multiplicative soft penumbra apply onto rt_Accumulator
	void ApplyPCSSToAccumulator(
		CRenderGraph& rg,
		ID3D11RenderTargetView* accumRtv,
		u32 width, u32 height);

	// Stage D: Additive GGX specular refinement + Foliage Subsurface Backlight Translucency
	void ApplyPBRLightingToScene(
		CRenderGraph& rg,
		ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		ID3D11ShaderResourceView* contactSrv,
		u32 width, u32 height,
		bool msaa);

	// Stage E (Clustered Lighting): Upload active point/spot lights & cull into 16x9x24 frustum grid
	void BuildLightClusters(
		CRenderGraph& rg,
		const SNativeClusterLightGPU* lights,
		u32 lightCount,
		u32 width, u32 height);

	// Stage E2 (Shadowed Dynamic Lights PBR): Shadow-atlas-tested soft GGX + skin SSS per shadowed batch
	void AccumulateShadowedLightsPBR(
		CRenderGraph& rg,
		const SNativeShadowedLightGPU* lights,
		u32 lightCount,
		ID3D11ShaderResourceView* atlasSrv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		ID3D11ShaderResourceView* stbnSrv,
		u32 width, u32 height,
		bool msaa);

	// Stage F (Clustered Lighting): Evaluate all clustered non-shadowed point/spot lights onto scene
	void ApplyClusteredLightingToScene(
		CRenderGraph& rg,
		ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		u32 width, u32 height,
		bool msaa);

	// Stage G (POM Micro-Relief): Screen/world-space micro-relief & sun self-shadowing pass
	void ApplyPOMReliefToScene(
		CRenderGraph& rg,
		ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		ID3D11ShaderResourceView* hizSrv,
		u32 width, u32 height,
		bool msaa);

	// Fused 4-in-1 Scene Composite (SSR + Sun GGX/Foliage SSS/Skin SSS + Clustered GGX + Lagarde SO + POM/Night Contact Shadows)
	// Returns true if fused composite executed; false if caller should fall back to individual passes.
	bool ApplyFusedSceneComposite(
		CRenderGraph& rg,
		ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* colorSrv,
		ID3D11ShaderResourceView* contactSrv,
		ID3D11ShaderResourceView* ssrSrv,
		ID3D11ShaderResourceView* gtaoSrv,
		ID3D11ShaderResourceView* puddleMaskSrv,
		bool enablePBR,
		bool enableClustered,
		bool enablePOM,
		u32 width, u32 height,
		bool msaa);

	// Forward+ Clustered Dynamic Lighting for World Smoke, Gunsmoke, Campfire Plumes & Particles
	void ApplyForwardParticleLighting(
		CRenderGraph& rg,
		ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* preForwardSrv,
		ID3D11ShaderResourceView* postForwardSrv,
		u32 width, u32 height);

	bool HasPCSSThisFrame() const { return m_pcssBuiltThisFrame && m_pcssResolvedSrv != nullptr; }
	bool HasClustersThisFrame() const { return m_clustersBuiltThisFrame && m_clusterLightCount > 0; }

	ID3D11ShaderResourceView* GetPCSSSrv() const { return m_pcssResolvedSrv; }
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
		Fmatrix mShadow;
		Fmatrix mShadowPrev;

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
	void DestroyShaders();
	void UpdateCB(const SNativeLightingCB& cb);

	u32 m_width = 0;
	u32 m_height = 0;
	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_pcssAnyCascade = false;
	bool m_pcssBuiltThisFrame = false;
	bool m_clustersBuiltThisFrame = false;
	u32 m_clusterLightCount = 0;
	u32 m_shadowedBatchCount = 0;

	ID3D11Buffer* m_cb = nullptr;
	ID3D11Buffer* m_clusterForwardCb = nullptr;
	ID3D11SamplerState* m_smpPointClamp = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;
	ID3D11SamplerState* m_smpShadowCmp = nullptr;
	ID3D11BlendState* m_blendMul = nullptr;
	ID3D11BlendState* m_blendAdd = nullptr;
	ID3D11BlendState* m_blendComposite = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;
	ID3D11DepthStencilState* m_dsDisable = nullptr;

	// Shaders (0 = non-MSAA, 1 = MSAA where needed)
	ID3D11VertexShader* m_vsFullscreen = nullptr;
	ID3D11ComputeShader* m_csPcssSun[2]{};
	ID3D11ComputeShader* m_csPcssDenoise[2]{};
	ID3D11PixelShader* m_psPcssApply = nullptr;
	ID3D11PixelShader* m_psPbrLighting[2]{};
	ID3D11ComputeShader* m_csLightCull = nullptr;
	ID3D11PixelShader* m_psClusteredLighting[2]{};
	ID3D11PixelShader* m_psPomRelief[2]{};
	ID3D11PixelShader* m_psSceneComposite[2]{};
	ID3D11PixelShader* m_psForwardLights = nullptr;
	ID3D11ComputeShader* m_csShadowedLightsPbr[2]{};

	// Size-dependent PCSS & shadowed dynamic-light PBR textures
	ID3D11Texture2D* m_pcssAccumTex = nullptr;
	ID3D11ShaderResourceView* m_pcssAccumSrv = nullptr;
	ID3D11UnorderedAccessView* m_pcssAccumUav = nullptr;

	ID3D11Texture2D* m_pcssResolvedTex = nullptr;
	ID3D11ShaderResourceView* m_pcssResolvedSrv = nullptr;
	ID3D11UnorderedAccessView* m_pcssResolvedUav = nullptr;

	ID3D11Texture2D* m_shadowedSpecTex = nullptr;
	ID3D11ShaderResourceView* m_shadowedSpecSrv = nullptr;
	ID3D11UnorderedAccessView* m_shadowedSpecUav = nullptr;

	ID3D11Buffer* m_shadowedLightsBuf = nullptr;
	ID3D11ShaderResourceView* m_shadowedLightsSrv = nullptr;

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
