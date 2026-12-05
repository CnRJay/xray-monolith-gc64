#pragma once

// ============================================================================
// xrRenderPC_R5 — Core Native DX12 Compute Graphics Module (1:1 DX11 Port)
// ============================================================================
// Implements:
//  - Tier 0: Hardware-Depth HUD Mask Stamp, 12-Mip Hi-Z Depth Pyramid, 32x32x64 STBN Blue Noise
//  - Tier 2: Intel XeGTAO + Bent Normals, Hi-Z Sun & Night Dynamic-Light Contact Shadows,
//            Half-Res Hi-Z SSGI + SVGF-Lite Temporal & A-Trous Denoiser
//  - Tier 3: Stochastic Hi-Z GGX SSR + World GI Specular IBL Fallback,
//            PBR Porosity Wetness/Puddles + 512x512 Rain Occlusion,
//            Native PBR Water (512x512 Trochoidal Waves/Caustics + Refraction + Beer-Lambert + SSR)
//  - Tier 4: 6-Mip Karis Dual-Kawase Native Bloom, Native Compute TAA + AMD FidelityFX RCAS
//  - Tier 5: Physically-Based Sky Atmosphere, 3D Volumetric Clouds + Moving Cloud Shadows,
//            256-Bin Log-Luminance Histogram Auto-Exposure & AgX Filmic Tonemapping

#include "r5_native_common.h"
#include "../xrRender/SH_RT.h"

#include <memory>

class light;

class CNativeGraphics
{
public:
	static constexpr u32 MAX_HIZ_MIPS = 12;
	static constexpr u32 RAIN_OCC_RES = 512;
	static constexpr u32 BLOOM_MIPS = 6;
	static constexpr u32 CLOUD_NOISE_RES = 64;
	static constexpr u32 CLOUD_SHADOW_RES = 256;
	static constexpr u32 WATER_WAVE_RES = 512;

	CNativeGraphics();
	~CNativeGraphics();

	void Destroy();
	void InvalidateHistory()
	{
		m_prevViewProjValid = false;
		m_historyValid = false;
		m_ssgiHistoryValid = false;
		m_ssrHistoryValid = false;
		m_taaHistoryValid = false;
		m_cloudHistoryValid = false;
	}

	bool IsReady() const { return m_shadersReady && m_width > 0 && m_height > 0; }
	bool HasHiZThisFrame() const { return m_hizBuiltThisFrame; }
	bool HasGtaoThisFrame() const { return m_gtaoBuiltThisFrame; }
	bool HasContactShadowsThisFrame() const { return m_contactBuiltThisFrame; }
	bool HasSsgiThisFrame() const { return m_ssgiBuiltThisFrame; }
	bool HasSsrThisFrame() const { return m_ssrBuiltThisFrame; }
	bool HasWetnessThisFrame() const { return m_wetnessBuiltThisFrame; }
	bool HasCloudsThisFrame() const { return m_cloudsBuiltThisFrame; }
	bool HasCloudShadowThisFrame() const { return m_cloudShadowBuiltThisFrame; }

	// Tier 0 shared SRV bindings for downstream native compute passes
	xrDX12::NativePass::SSrvBind GetHiZSrvBind();
	xrDX12::NativePass::SSrvBind GetSTBNBlueNoiseSrvBind();
	xrDX12::CDx12NativeTexture3D* GetSTBNTex() { return m_shared ? &m_shared->stbnTex : nullptr; }
	xrDX12::NativePass::SSrvBind GetGtaoSrvBind();
	xrDX12::NativePass::SSrvBind GetContactShadowSrvBind();
	xrDX12::NativePass::SSrvBind GetSsgiSrvBind();
	xrDX12::NativePass::SSrvBind GetSsrSrvBind();
	xrDX12::NativePass::SSrvBind GetRainOccSrvBind();
	xrDX12::NativePass::SSrvBind GetCloudShadowSrvBind();

	bool HasPrevHiZ() const { return m_prevViewProjValid && m_hizTex.IsValid() && m_width > 0 && m_height > 0 && m_hizMipCount > 0; }
	const Fmatrix& GetPrevView() const { return m_prevView; }
	const Fmatrix& GetPrevProj() const { return m_prevProj; }
	const Fmatrix& GetPrevViewProj() const { return m_prevViewProj; }

	ID3DDepthStencilView* EnsureRainOcclusionTarget();
	void SetRainOcclusionState(const Fmatrix& viewProj, bool valid);
	bool HasRainOcclusion() const { return m_rainOccValid && m_rainOccRT != nullptr; }
	const Fmatrix& GetRainOcclusionViewProj() const { return m_rainOccViewProj; }

	u32 GetWidth() const { return m_width; }
	u32 GetHeight() const { return m_height; }
	u32 GetHiZMipCount() const { return m_hizMipCount; }
	const SR5ViewContext& GetViewContext() const { return m_viewCtx; }

	// Tier 0: Stamp exact hardware-depth HUD mask (rmNear z <= 0.02) into rt_ssfx_motion_vectors.b
	void StampHudMask(xrDX12::CDx12RenderTarget* mvRt, ID3DDepthStencilView* depthDsv, u32 width, u32 height);

	// Tier 0: Build full min/max linear view-Z Hi-Z depth pyramid immediately after G-buffer fill
	void BuildHiZPyramid(xrDX12::CDx12RenderTarget* posRt, u32 width, u32 height, bool isSVP);

	// Tier 2: Hi-Z Screen-Space Sun, Night Dynamic-Light & HUD Weapon Contact Shadows
	void ResetDominantDynamicLight() { m_hasDomDynLight = false; m_domDynLightScore = 0.0f; }
	void ConsiderDynamicLightList(const xr_vector<light*>& list, float weightBoost);
	void DispatchContactShadows(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt,
		bool sunEnabled, bool isSVP);
	void ExportContactShadows(xrDX12::CDx12RenderTarget* dstRt, u32 width, u32 height);
	void ApplyContactShadowsToAccumulator(xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height);

	// Tier 2: Intel XeGTAO + Bent Normals
	void DispatchGTAO(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt, bool isSVP);
	void ExportGTAO(xrDX12::CDx12RenderTarget* dstRt, u32 width, u32 height);
	void ApplyGTAOStandalone(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* diffuseRt, xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height);

	// Tier 2: Half-Res Hi-Z SSGI + SVGF-Lite Spatiotemporal Denoiser
	void DispatchSSGI(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12RenderTarget* diffuseRt, xrDX12::CDx12RenderTarget* mvRt, bool isSVP);
	void ApplySSGIToAccumulator(xrDX12::CDx12RenderTarget* accumRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* diffuseRt, u32 width, u32 height);

	// Tier 3: Tile-Classified Stochastic Hi-Z GGX SSR + World-Space Local Specular IBL Fallback
	void DispatchSSR(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* diffuseRt,
		xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* mvRt,
		const xrDX12::NativePass::SSrvBind& env0Bind, const xrDX12::NativePass::SSrvBind& env1Bind,
		xrDX12::CDx12RenderTarget* tonemapRt, bool isSVP,
		xrDX12::NativePass::SCbvSlice wgiSpecCb = {},
		const xrDX12::NativePass::SSrvBind& wgiClip0Bind = {},
		const xrDX12::NativePass::SSrvBind& wgiClip1Bind = {});
	void ApplySSRToScene(xrDX12::CDx12RenderTarget* sceneRt, u32 width, u32 height);

	// Tier 3: Native PBR Porosity Wetness, Dynamic Puddles & Procedural Raindrop Ripples
	void DispatchAndApplyWetness(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* diffuseRt,
		xrDX12::CDx12RenderTarget* mvRt,
		const xrDX12::NativePass::SSrvBind& rainOccBind, const Fmatrix& rainOccVp, bool rainOccValid,
		u32 width, u32 height, bool isSVP);

	// Tier 3: Native DX12 PBR Water (512x512 Compute Waves + Refraction + Beer-Lambert + Hi-Z SSR + Rain Ripples)
	bool RenderWater(xrDX12::CDx12RenderTarget* sceneRt, ID3DDepthStencilView* depthDsv,
		xrDX12::CDx12RenderTarget* posRt,
		const xrDX12::NativePass::SSrvBind& env0Bind, const xrDX12::NativePass::SSrvBind& env1Bind,
		xrDX12::CDx12RenderTarget* tonemapRt,
		const xrDX12::NativePass::SSrvBind& rainOccBind, const Fmatrix& rainOccVp, bool rainOccValid,
		u32 width, u32 height, bool isSVP, bool clearGraph);

	// Tier 4: Native Compute TAA + AMD FidelityFX RCAS
	void DispatchAndApplyTAA(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt, u32 width, u32 height, bool isSVP, bool seedHistory);

	// Tier 4: Native Compute 6-Mip Karis Dual-Kawase Bloom composited additively onto scene
	void DispatchAndExportBloom(xrDX12::CDx12RenderTarget* sceneRt, u32 dstWidth, u32 dstHeight, bool isSVP);

	// Tier 5: Physically-Based Sky Atmosphere, 3D Volumetric Clouds & Moving Cloud Shadows
	void DispatchCloudsAndShadows(bool sunEnabled, bool isSVP);
	void ApplyCloudShadowsToAccumulator(xrDX12::CDx12RenderTarget* accumRt, xrDX12::CDx12RenderTarget* posRt,
		const xrDX12::NativePass::SSrvBind& cloudShadowBind, u32 width, u32 height);
	void ApplySkyAndCloudsToScene(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* tonemapRt, u32 width, u32 height, bool isSVP);

	// Tier 5: 256-Bin Log-Luminance Histogram Auto-Exposure & AgX Filmic Tonemapping
	bool DispatchAndExportHistogramExposure(xrDX12::CDx12RenderTarget* bloomLumRt,
		xrDX12::CDx12RenderTarget* prevLumRt, xrDX12::CDx12RenderTarget* dstLumRt,
		float middleGray, float lowLum, float adaptDt, float tonemapAmount);
	void ApplyAgXTonemap(xrDX12::CDx12RenderTarget* dstRt, xrDX12::CDx12RenderTarget* srcRt,
		u32 width, u32 height, int mode, float exposureMult);

private:
	struct alignas(16) SNativeFrameCB
	{
		Fmatrix mView;
		Fmatrix mInvView;
		Fmatrix mProj;
		Fmatrix mPrevViewProj;
		Fmatrix mRainOccViewProj;
		Fmatrix mWaterWorld;

		Fvector4 vScreenParams;
		Fvector4 vProjParams;
		Fvector4 vSunDirView;
		Fvector4 vGtaoParams;
		Fvector4 vGtaoExtra;
		Fvector4 vContactParams;
		Fvector4 vHiZParams;
		Fvector4 vMisc;
		Fvector4 vSsgiParams;
		Fvector4 vSsgiConfig;
		Fvector4 vSsgiExtra;
		Fvector4 vSsrParams;
		Fvector4 vSsrConfig;
		Fvector4 vSsrEnv;
		Fvector4 vSsrFog;
		Fvector4 vWetParams;
		Fvector4 vRainWind;
		Fvector4 vRainColor;
		Fvector4 vTaaParams;
		Fvector4 vBloomParams;
		Fvector4 vBloomPass;
		Fvector4 vSkyParams;
		Fvector4 vSkyColor;
		Fvector4 vCloudParams;
		Fvector4 vCloudColor;
		Fvector4 vCloudWind;
		Fvector4 vCloudShadowParams;
		Fvector4 vSunDirWorld;
		Fvector4 vFogColorWorld;
		Fvector4 vExposureParams;
		Fvector4 vTonemapParams;
		Fvector4 vWaterParams1;
		Fvector4 vWaterParams2;
		Fvector4 vWaterAmbient;
		Fvector4 vWaterFog;
	};

	// Shared immutable shaders & GPU tables across TargetMain and TargetSVP (zero mid-ADS stutter)
	struct SSharedState
	{
		std::unique_ptr<xrDX12::CDx12ShaderModule> csHiZBuild;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csHiZReduce;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csGtao;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csGtaoDenoise;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csContact;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csContactDenoise;

		std::unique_ptr<xrDX12::CDx12ShaderModule> vsApply;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsgi;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsgiTemporal;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsgiAtrous;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psSsgiApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsrTrace;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsrResolve;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psSsrApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csWetness;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psWetnessApply;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psHudStamp;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csTaa;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psRcasApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csBloomDown;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csBloomUp;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psBloomExport;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csCloudNoise;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csClouds;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csCloudsTemporal;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csCloudShadow;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psSkyApply;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psCloudShadowApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csHistBuild;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csHistAdapt;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psExposureExport;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psAgxApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csWaterWaves;
		std::unique_ptr<xrDX12::CDx12ShaderModule> vsWater;
		std::unique_ptr<xrDX12::CDx12ShaderModule> vsWaterPosOnly;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psWater;

		xrDX12::CDx12NativeTexture3D stbnTex;
		xrDX12::CDx12NativeTexture3D cloudNoiseTex;
		xrDX12::CDx12NativeTexture2D waterWavesTex;
	};

	bool EnsureShaders();
	bool EnsureSTBN(SSharedState& st);
	bool EnsureCloudNoise(SSharedState& st);
	bool EnsureCloudShadow();
	bool EnsureExposureResources();
	bool EnsureWaterSceneCopy(xrDX12::CDx12RenderTarget* sceneRt);
	bool EnsureSizeResources(u32 width, u32 height);
	void ReleaseSizeResources();
	void PopulateSkyCloudCB(bool sunEnabled, bool isSVP);
	xrDX12::NativePass::SCbvSlice UploadFrameCB() const;
	void DrawFullscreenApply(xrDX12::CDx12RenderTarget* targetRt,
		const xrDX12::NativePass::SSrvBind& srcBind,
		const xrDX12::NativePass::SSrvBind& posBind,
		const xrDX12::NativePass::SSrvBind& diffuseBind,
		const xrDX12::NativePass::SSrvBind& accumBind,
		u32 width, u32 height, int mode, xrDX12::NativePass::EBlendMode blendMode);

	bool m_initAttempted = false;
	bool m_shadersReady = false;
	bool m_hizBuiltThisFrame = false;
	bool m_gtaoBuiltThisFrame = false;
	bool m_contactBuiltThisFrame = false;
	bool m_ssgiBuiltThisFrame = false;
	bool m_ssrBuiltThisFrame = false;
	bool m_wetnessBuiltThisFrame = false;
	bool m_cloudsBuiltThisFrame = false;
	bool m_cloudShadowBuiltThisFrame = false;
	bool m_rainOccValid = false;
	bool m_prevViewProjValid = false;
	bool m_historyValid = false;
	bool m_ssgiHistoryValid = false;
	bool m_ssrHistoryValid = false;
	bool m_taaHistoryValid = false;
	bool m_cloudHistoryValid = false;

	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_halfWidth = 0;
	u32 m_halfHeight = 0;
	u32 m_hizMipCount = 0;
	u32 m_gtaoCurrentIdx = 0;
	u32 m_ssgiCurrentIdx = 0;
	u32 m_ssrCurrentIdx = 0;
	u32 m_taaCurrentIdx = 0;
	u32 m_cloudCurrentIdx = 0;
	u32 m_frameCounter = 0;
	u32 m_bloomW[BLOOM_MIPS]{};
	u32 m_bloomH[BLOOM_MIPS]{};
	float m_cloudWindAccumX = 0.0f;
	float m_cloudWindAccumZ = 0.0f;
	float m_cloudLastTime = -1.0f;

	Fmatrix m_prevView = Fidentity;
	Fmatrix m_prevProj = Fidentity;
	Fmatrix m_prevViewProj = Fidentity;
	Fmatrix m_rainOccViewProj = Fidentity;
	Fvector m_prevCamPos{ 0.f, 0.f, 0.f };
	Fvector m_domDynLightPos{ 0.f, 0.f, 0.f };
	Fvector m_prevDomDynLightPos{ 0.f, 0.f, 0.f };
	float m_domDynLightScore = 0.0f;
	bool m_hasDomDynLight = false;
	bool m_hasPrevDomDynLight = false;

	SNativeFrameCB m_cbData{};
	SR5ViewContext m_viewCtx{};

	std::shared_ptr<SSharedState> m_shared;

	// Per-target fixed-size resources
	xrDX12::CDx12NativeTexture2D m_cloudShadowTex;
	xrDX12::CDx12NativeBuffer    m_histBuf;
	xrDX12::CDx12NativeTexture2D m_exposureOutTex;
	ref_rt                       m_rainOccRT;

	// Per-target viewport-sized resources
	xrDX12::CDx12NativeTexture2D m_hizTex;
	xrDX12::CDx12NativeTexture2D m_gtaoRawTex;
	xrDX12::CDx12NativeTexture2D m_gtaoResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_contactRawTex;
	xrDX12::CDx12NativeTexture2D m_contactResolvedTex;
	xrDX12::CDx12NativeTexture2D m_ssgiRawTex;
	xrDX12::CDx12NativeTexture2D m_ssgiPingTex;
	xrDX12::CDx12NativeTexture2D m_ssgiResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_ssrRawTex;
	xrDX12::CDx12NativeTexture2D m_ssrMetaTex;
	xrDX12::CDx12NativeTexture2D m_ssrResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_wetNormTex;
	xrDX12::CDx12NativeTexture2D m_wetColorTex;
	xrDX12::CDx12NativeTexture2D m_taaHistoryTex[2];
	xrDX12::CDx12NativeTexture2D m_bloomDownTex[BLOOM_MIPS];
	xrDX12::CDx12NativeTexture2D m_bloomUpTex[BLOOM_MIPS - 1];
	xrDX12::CDx12NativeTexture2D m_cloudRawTex;
	xrDX12::CDx12NativeTexture2D m_cloudResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_waterSceneTex;
};
