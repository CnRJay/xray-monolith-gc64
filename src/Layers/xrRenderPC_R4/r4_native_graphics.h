#pragma once

#include "r4_render_graph.h"

struct SDeclaration;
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
	void InvalidateHistory() { m_prevViewProjValid = false; m_historyValid = false; m_ssgiHistoryValid = false; m_ssrHistoryValid = false; m_taaHistoryValid = false; m_cloudHistoryValid = false; }

	bool IsReady() const { return m_shadersReady && m_width > 0 && m_height > 0; }
	bool HasHiZThisFrame() const { return m_hizBuiltThisFrame; }
	bool HasGtaoThisFrame() const { return m_gtaoBuiltThisFrame; }
	bool HasContactShadowsThisFrame() const { return m_contactBuiltThisFrame; }
	bool HasSsgiThisFrame() const { return m_ssgiBuiltThisFrame; }
	bool HasSsrThisFrame() const { return m_ssrBuiltThisFrame; }
	bool HasWetnessThisFrame() const { return m_wetnessBuiltThisFrame; }
	bool HasCloudsThisFrame() const { return m_cloudsBuiltThisFrame; }
	bool HasCloudShadowThisFrame() const { return m_cloudShadowBuiltThisFrame; }

	// Tier 0 shared resources for downstream native compute passes (SSGI, SSR, Water, Froxels)
	ID3D11ShaderResourceView* GetHiZSrv() const { return m_hizSrv; }
	bool HasPrevHiZ() const { return m_prevViewProjValid && m_hizSrv != nullptr && m_width > 0 && m_height > 0 && m_hizMipCount > 0; }
	const Fmatrix& GetPrevView() const { return m_prevView; }
	const Fmatrix& GetPrevProj() const { return m_prevProj; }
	const Fmatrix& GetPrevViewProj() const { return m_prevViewProj; }
	ID3D11ShaderResourceView* GetSTBNBlueNoiseSrv() const { return m_stbnSrv; }
	ID3D11ShaderResourceView* GetGtaoSrv() const { return m_gtaoResolvedSrv[m_gtaoCurrentIdx]; }
	ID3D11ShaderResourceView* GetContactShadowSrv() const { return m_contactResolvedSrv; }
	ID3D11ShaderResourceView* GetSsgiSrv() const { return m_ssgiResolvedSrv[m_ssgiCurrentIdx]; }
	ID3D11ShaderResourceView* GetSsrSrv() const { return m_ssrResolvedSrv[m_ssrCurrentIdx]; }
	ID3D11ShaderResourceView* GetPuddleMaskSrv() const { return m_wetnessBuiltThisFrame ? m_puddleMaskSrv : nullptr; }
	ID3D11ShaderResourceView* GetRainOccSrv() const { return m_rainOccSrv; }
	ID3D11ShaderResourceView* GetCloudShadowSrv() const { return m_cloudShadowSrv; }
	ID3D11DepthStencilView* EnsureRainOcclusionTarget();
	void SetRainOcclusionState(const Fmatrix& viewProj, bool valid);
	bool HasRainOcclusion() const { return m_rainOccValid && m_rainOccSrv != nullptr; }
	const Fmatrix& GetRainOcclusionViewProj() const { return m_rainOccViewProj; }
	u32 GetWidth() const { return m_width; }
	u32 GetHeight() const { return m_height; }
	u32 GetHiZMipCount() const { return m_hizMipCount; }
	CRenderGraph& GetRenderGraph() { return m_renderGraph; }
	const SRenderViewContext& GetViewContext() const { return m_viewCtx; }

	// Tier 0: Stamp exact hardware-depth HUD mask (rmNear z <= 0.02) into rt_ssfx_motion_vectors.b
	// so every downstream native shader distinguishes HUD weapons from close world geometry without a viewZ cutoff
	void StampHudMask(ID3D11RenderTargetView* mvRtv, ID3D11DepthStencilView* depthDsv, u32 width, u32 height);

	// Tier 0: Build full min/max linear view-Z Hi-Z depth pyramid immediately after G-buffer fill
	void BuildHiZPyramid(ID3D11ShaderResourceView* posSrv, u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 2: Hi-Z Screen-Space Sun, Night Dynamic-Light & HUD Weapon Contact Shadows (compute + bilateral denoise)
	void ResetDominantDynamicLight() { m_hasDomDynLight = false; m_domDynLightScore = 0.0f; }
	void ConsiderDynamicLightList(const xr_vector<light*>& list, float weightBoost);
	void DispatchContactShadows(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
		bool sunEnabled, bool msaa, bool isSVP);

	// Copy resolved contact shadow into an existing RT (e.g. rt_ssfx_sss)
	void ExportContactShadows(ID3D11RenderTargetView* dstRtv, u32 width, u32 height);

	// Standalone multiplicative apply of contact shadows directly onto the direct sun accumulator
	void ApplyContactShadowsToAccumulator(ID3D11RenderTargetView* accumRtv, u32 width, u32 height);

	// Tier 2: Intel XeGTAO + Bent Normals (Hi-Z horizon search + bilateral/temporal denoise)
	void DispatchGTAO(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
		bool msaa, bool isSVP);

	// Export scalar XeGTAO visibility into an AO target (e.g. rt_ssfx_temp / rt_ssfx_ao / rt_ssao_temp)
	void ExportGTAO(ID3D11RenderTargetView* dstRtv, u32 width, u32 height);

	// Standalone Jimenez multi-bounce colored AO composite onto scene color (ambient-weighted)
	void ApplyGTAOStandalone(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* diffuseSrv, ID3D11ShaderResourceView* accumSrv,
		u32 width, u32 height, bool msaa);

	// Tier 2: Half-Res Hi-Z Screen-Space Global Illumination + SVGF-Lite Spatiotemporal Denoiser
	void DispatchSSGI(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* accumSrv,
		ID3D11ShaderResourceView* diffuseSrv, ID3D11ShaderResourceView* motionVecSrv,
		bool msaa, bool isSVP);

	// Full-res joint-bilateral upsample & linear HDR additive composite directly into rt_Accumulator
	void ApplySSGIToAccumulator(ID3D11RenderTargetView* accumRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* diffuseSrv, u32 width, u32 height, bool msaa);

	// Tier 3: Tile-Classified Stochastic Hi-Z GGX Screen-Space Reflections + World-Space Local Specular IBL Fallback
	void DispatchSSR(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
		ID3D11ShaderResourceView* sceneSrv, ID3D11ShaderResourceView* motionVecSrv,
		ID3D11ShaderResourceView* env0Srv, ID3D11ShaderResourceView* env1Srv,
		ID3D11ShaderResourceView* tonemapSrv, bool msaa, bool isSVP,
		ID3D11Buffer* wgiSpecCb = nullptr,
		ID3D11ShaderResourceView* wgiClip0Srv = nullptr,
		ID3D11ShaderResourceView* wgiClip1Srv = nullptr);

	// Hardware alpha-blended SSR composite onto lit scene color
	void ApplySSRToScene(ID3D11RenderTargetView* sceneRtv, u32 width, u32 height);

	// Tier 3: Native PBR Porosity Wetness, Dynamic Puddles & Procedural Raindrop Ripples (in-place G-Buffer update)
	void DispatchAndApplyWetness(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
		ID3D11ShaderResourceView* motionVecSrv, ID3D11RenderTargetView* posRtv, ID3D11RenderTargetView* diffuseRtv,
		ID3D11ShaderResourceView* rainOccSrv, const Fmatrix& rainOccVp, bool rainOccValid,
		u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 3: Native DX11 PBR Water (512x512 Compute Waves & Caustics + Depth-Clamped Refraction + Beer-Lambert + Hi-Z SSR + Roof-Occluded Rain Ripples)
	bool RenderWater(ID3D11Texture2D* sceneTex, ID3D11RenderTargetView* sceneRtv,
		ID3D11DepthStencilView* depthDsv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* env0Srv, ID3D11ShaderResourceView* env1Srv,
		ID3D11ShaderResourceView* tonemapSrv, ID3D11ShaderResourceView* rainOccSrv,
		const Fmatrix& rainOccVp, bool rainOccValid,
		u32 width, u32 height, bool msaa, bool isSVP, bool clearGraph);

	// Tier 4: Native Compute TAA (5-tap Catmull-Rom + 3x3 Closest-Depth Dilation + YCoCg Variance Clipping) + AMD FidelityFX RCAS
	void DispatchAndApplyTAA(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
		u32 width, u32 height, bool msaa, bool isSVP, bool seedHistory);

	// Tier 4: Hardware Upscaler Helpers (DLSS 4.5 / FSR 3.1 DX11 — works even when r4_native_graphics == 0)
	bool PrepareUpscalerMotionVectors(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* rawMvSrv,
		u32 renderW, u32 renderH, bool msaa,
		ID3D11Texture2D** outMvTex, ID3D11Texture2D** outReactTex);
	bool EnsureUpscaleOutput(u32 displayW, u32 displayH, bool isHDR,
		ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv);
	void ApplyUpscaledColorWithRCAS(ID3D11ShaderResourceView* srcSrv, ID3D11ShaderResourceView* motionVecSrv,
		ID3D11RenderTargetView* dstRtv, u32 displayW, u32 displayH, float sharpness, bool msaa);
	void UpscalePosAndHeat(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* heatSrv,
		ID3D11RenderTargetView* dstPosRtv, ID3D11RenderTargetView* dstHeatRtv,
		u32 displayW, u32 displayH, bool msaa);
	void CopyTextureToRtv(ID3D11RenderTargetView* dstRtv, ID3D11ShaderResourceView* srcSrv, u32 width, u32 height);
	void CopyDepthToDsv(ID3D11ShaderResourceView* depthSrv, ID3D11DepthStencilView* dstDsv, u32 width, u32 height);
	ID3D11Texture2D* GetExposureTex() const { return m_exposureOutTex; }

	// Tier 4: Native Compute 6-Mip Karis Dual-Kawase Bloom exported into rt_ssfx_bloom1
	void DispatchAndExportBloom(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* bloomDstRtv,
		u32 dstWidth, u32 dstHeight, bool isSVP);

	// Tier 5: Physically-Based Sky Atmosphere, 3D Volumetric Clouds & World-Space Moving Cloud Shadows
	void DispatchCloudsAndShadows(bool sunEnabled, bool isSVP);
	void ApplyCloudShadowsToAccumulator(ID3D11RenderTargetView* accumRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* cloudShadowSrv, u32 width, u32 height, bool msaa);
	void ApplySkyAndCloudsToScene(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* tonemapSrv, u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 5: 256-Bin Compute Log-Luminance Histogram Auto-Exposure & AgX Filmic Tonemapping
	bool DispatchAndExportHistogramExposure(ID3D11ShaderResourceView* bloomLumSrv,
		ID3D11ShaderResourceView* prevLumSrv, ID3D11RenderTargetView* dstLumRtv,
		float middleGray, float lowLum, float adaptDt, float tonemapAmount);
	void ApplyAgXTonemap(ID3D11RenderTargetView* dstRtv, ID3D11ShaderResourceView* srcSrv,
		u32 width, u32 height, int mode, float exposureMult);

private:
	struct SNativeFrameCB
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
		Fvector4 vPuddleParams;
	};

	struct SWaterLayoutEntry
	{
		ID3D11InputLayout* layout = nullptr;
		bool posOnly = false;
	};

	bool EnsureShaders();
	bool ShareImmutableFrom(const CNativeGraphics* master);
	bool EnsureSTBN();
	bool EnsureCloudResources();
	bool EnsureExposureResources();
	bool EnsureWaterResources();
	bool EnsureWaterSceneCopy(ID3D11Texture2D* sceneTex);
	ID3D11InputLayout* GetWaterInputLayout(SDeclaration* dcl, bool& outPosOnly);
	bool EnsureSizeResources(u32 width, u32 height);
	void ReleaseSizeResources();
	void PopulateSkyCloudCB(bool sunEnabled, bool isSVP);
	void UploadFrameCB();
	void DrawFullscreenApply(ID3D11RenderTargetView* targetRtv, ID3D11ShaderResourceView* srcSrv,
		ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
		ID3D11ShaderResourceView* accumSrv, u32 width, u32 height, int mode, int blendMode, bool msaa);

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

	// Shaders (non-MSAA and MSAA variants where G-buffer is sampled)
	ID3D11ComputeShader* m_csHiZBuild = nullptr;
	ID3D11ComputeShader* m_csHiZBuildMsaa = nullptr;
	ID3D11ComputeShader* m_csHiZReduce = nullptr;

	ID3D11ComputeShader* m_csGtao = nullptr;
	ID3D11ComputeShader* m_csGtaoMsaa = nullptr;
	ID3D11ComputeShader* m_csGtaoDenoise = nullptr;
	ID3D11ComputeShader* m_csGtaoDenoiseMsaa = nullptr;

	ID3D11ComputeShader* m_csContact = nullptr;
	ID3D11ComputeShader* m_csContactMsaa = nullptr;
	ID3D11ComputeShader* m_csContactDenoise = nullptr;
	ID3D11ComputeShader* m_csContactDenoiseMsaa = nullptr;

	ID3D11VertexShader* m_vsApply = nullptr;
	ID3D11PixelShader* m_psApply = nullptr;
	ID3D11PixelShader* m_psApplyMsaa = nullptr;

	ID3D11ComputeShader* m_csSsgi = nullptr;
	ID3D11ComputeShader* m_csSsgiMsaa = nullptr;
	ID3D11ComputeShader* m_csSsgiTemporal = nullptr;
	ID3D11ComputeShader* m_csSsgiTemporalMsaa = nullptr;
	ID3D11ComputeShader* m_csSsgiAtrous = nullptr;
	ID3D11ComputeShader* m_csSsgiAtrousMsaa = nullptr;
	ID3D11PixelShader* m_psSsgiApply = nullptr;
	ID3D11PixelShader* m_psSsgiApplyMsaa = nullptr;

	ID3D11ComputeShader* m_csSsrTrace = nullptr;
	ID3D11ComputeShader* m_csSsrTraceMsaa = nullptr;
	ID3D11ComputeShader* m_csSsrResolve = nullptr;
	ID3D11ComputeShader* m_csSsrResolveMsaa = nullptr;
	ID3D11PixelShader* m_psSsrApply = nullptr;

	ID3D11ComputeShader* m_csWetness = nullptr;
	ID3D11ComputeShader* m_csWetnessMsaa = nullptr;
	ID3D11PixelShader* m_psWetnessApply = nullptr;
	ID3D11PixelShader* m_psHudStamp = nullptr;

	ID3D11ComputeShader* m_csTaa = nullptr;
	ID3D11ComputeShader* m_csTaaMsaa = nullptr;
	ID3D11ComputeShader* m_csMvPrepare = nullptr;
	ID3D11ComputeShader* m_csMvPrepareMsaa = nullptr;
	ID3D11PixelShader* m_psRcasApply = nullptr;
	ID3D11PixelShader* m_psRcasApplyMsaa = nullptr;
	ID3D11PixelShader* m_psPosHeatUpscale = nullptr;
	ID3D11PixelShader* m_psPosHeatUpscaleMsaa = nullptr;
	ID3D11PixelShader* m_psDepthUpscale = nullptr;

	ID3D11ComputeShader* m_csBloomDown = nullptr;
	ID3D11ComputeShader* m_csBloomUp = nullptr;
	ID3D11PixelShader* m_psBloomExport = nullptr;

	ID3D11ComputeShader* m_csCloudNoise = nullptr;
	ID3D11ComputeShader* m_csClouds = nullptr;
	ID3D11ComputeShader* m_csCloudsTemporal = nullptr;
	ID3D11ComputeShader* m_csCloudShadow = nullptr;
	ID3D11PixelShader* m_psSkyApply = nullptr;
	ID3D11PixelShader* m_psSkyApplyMsaa = nullptr;
	ID3D11PixelShader* m_psCloudShadowApply = nullptr;
	ID3D11PixelShader* m_psCloudShadowApplyMsaa = nullptr;

	ID3D11ComputeShader* m_csHistBuild = nullptr;
	ID3D11ComputeShader* m_csHistAdapt = nullptr;
	ID3D11PixelShader* m_psExposureExport = nullptr;
	ID3D11PixelShader* m_psAgxApply = nullptr;

	// Tier 3: Native PBR Water shaders & blobs (for dynamic InputLayout creation)
	ID3D11ComputeShader* m_csWaterWaves = nullptr;
	ID3D11VertexShader* m_vsWater = nullptr;
	ID3D11VertexShader* m_vsWaterPosOnly = nullptr;
	ID3DBlob* m_vsWaterBlob = nullptr;
	ID3DBlob* m_vsWaterPosOnlyBlob = nullptr;
	ID3D11PixelShader* m_psWater = nullptr;
	ID3D11PixelShader* m_psWaterMsaa = nullptr;

	// Constant buffer & pipeline states
	ID3D11Buffer* m_cbFrame = nullptr;
	ID3D11SamplerState* m_smpPointClamp = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;
	ID3D11SamplerState* m_smpLinearWrap = nullptr;
	ID3D11SamplerState* m_smpShadowCmp = nullptr;
	ID3D11BlendState* m_blendReplace = nullptr;
	ID3D11BlendState* m_blendMultiply = nullptr;
	ID3D11BlendState* m_blendAddRgb = nullptr;
	ID3D11BlendState* m_blendAlpha = nullptr;
	ID3D11BlendState* m_blendPremulTrans = nullptr;
	ID3D11BlendState* m_blendWetApply = nullptr;
	ID3D11BlendState* m_blendWriteBlue = nullptr;
	ID3D11DepthStencilState* m_dsDisabled = nullptr;
	ID3D11DepthStencilState* m_dsDepthReadOnly = nullptr;
	ID3D11DepthStencilState* m_dsDepthWriteAlways = nullptr;
	ID3D11DepthStencilState* m_dsHudStamp = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;
	ID3D11RasterizerState* m_rsWater = nullptr;

	// Tier 0: Spatiotemporal Blue Noise 3D texture (32x32x64 RGBA8)
	ID3D11Texture3D* m_stbnTex = nullptr;
	ID3D11ShaderResourceView* m_stbnSrv = nullptr;

	// Tier 5: GPU-generated tileable 64x64x64 3D Perlin-Worley cloud volume & 256x256 world cloud shadow map
	ID3D11Texture3D* m_cloudNoiseTex = nullptr;
	ID3D11ShaderResourceView* m_cloudNoiseSrv = nullptr;
	ID3D11UnorderedAccessView* m_cloudNoiseUav = nullptr;

	ID3D11Texture2D* m_cloudShadowTex = nullptr;
	ID3D11ShaderResourceView* m_cloudShadowSrv = nullptr;
	ID3D11UnorderedAccessView* m_cloudShadowUav = nullptr;

	// Tier 5: 256-Bin Log-Luminance Histogram buffer & 1x1 adapted exposure output
	ID3D11Buffer* m_histBuf = nullptr;
	ID3D11UnorderedAccessView* m_histUav = nullptr;
	ID3D11Texture2D* m_exposureOutTex = nullptr;
	ID3D11ShaderResourceView* m_exposureOutSrv = nullptr;
	ID3D11UnorderedAccessView* m_exposureOutUav = nullptr;

	// Tier 3: Cached Top-Down Orthographic Rain Occlusion Depth Map (512x512 D32_FLOAT / R32_FLOAT)
	ID3D11Texture2D* m_rainOccTex = nullptr;
	ID3D11DepthStencilView* m_rainOccDsv = nullptr;
	ID3D11ShaderResourceView* m_rainOccSrv = nullptr;

	// Tier 0: Hi-Z Depth Pyramid (R16G16_FLOAT, full mip chain)
	ID3D11Texture2D* m_hizTex = nullptr;
	ID3D11ShaderResourceView* m_hizSrv = nullptr;
	ID3D11ShaderResourceView* m_hizMipSrvs[MAX_HIZ_MIPS]{};
	ID3D11UnorderedAccessView* m_hizMipUavs[MAX_HIZ_MIPS]{};

	// Tier 2: XeGTAO + Bent Normals buffers (R16G16B16A16_FLOAT)
	ID3D11Texture2D* m_gtaoRawTex = nullptr;
	ID3D11ShaderResourceView* m_gtaoRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_gtaoRawUav = nullptr;

	ID3D11Texture2D* m_gtaoResolvedTex[2]{};
	ID3D11ShaderResourceView* m_gtaoResolvedSrv[2]{};
	ID3D11UnorderedAccessView* m_gtaoResolvedUav[2]{};

	// Tier 2: Hi-Z Contact Shadows buffers (R8_UNORM)
	ID3D11Texture2D* m_contactRawTex = nullptr;
	ID3D11ShaderResourceView* m_contactRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_contactRawUav = nullptr;

	ID3D11Texture2D* m_contactResolvedTex = nullptr;
	ID3D11ShaderResourceView* m_contactResolvedSrv = nullptr;
	ID3D11UnorderedAccessView* m_contactResolvedUav = nullptr;

	// Tier 2: Half-Res Hi-Z SSGI buffers (R16G16B16A16_FLOAT)
	ID3D11Texture2D* m_ssgiRawTex = nullptr;
	ID3D11ShaderResourceView* m_ssgiRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_ssgiRawUav = nullptr;

	ID3D11Texture2D* m_ssgiPingTex = nullptr;
	ID3D11ShaderResourceView* m_ssgiPingSrv = nullptr;
	ID3D11UnorderedAccessView* m_ssgiPingUav = nullptr;

	ID3D11Texture2D* m_ssgiResolvedTex[2]{};
	ID3D11ShaderResourceView* m_ssgiResolvedSrv[2]{};
	ID3D11UnorderedAccessView* m_ssgiResolvedUav[2]{};

	// Tier 3: Stochastic Hi-Z GGX SSR buffers
	ID3D11Texture2D* m_ssrRawTex = nullptr;
	ID3D11ShaderResourceView* m_ssrRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_ssrRawUav = nullptr;

	ID3D11Texture2D* m_ssrMetaTex = nullptr;
	ID3D11ShaderResourceView* m_ssrMetaSrv = nullptr;
	ID3D11UnorderedAccessView* m_ssrMetaUav = nullptr;

	ID3D11Texture2D* m_ssrResolvedTex[2]{};
	ID3D11ShaderResourceView* m_ssrResolvedSrv[2]{};
	ID3D11UnorderedAccessView* m_ssrResolvedUav[2]{};

	// Tier 3: Native PBR Wetness & Puddles scratch outputs
	ID3D11Texture2D* m_wetNormTex = nullptr;
	ID3D11ShaderResourceView* m_wetNormSrv = nullptr;
	ID3D11UnorderedAccessView* m_wetNormUav = nullptr;

	ID3D11Texture2D* m_wetColorTex = nullptr;
	ID3D11ShaderResourceView* m_wetColorSrv = nullptr;
	ID3D11UnorderedAccessView* m_wetColorUav = nullptr;

	ID3D11Texture2D* m_puddleMaskTex = nullptr;
	ID3D11ShaderResourceView* m_puddleMaskSrv = nullptr;
	ID3D11UnorderedAccessView* m_puddleMaskUav = nullptr;

	// Tier 4: Native Compute TAA double-buffered FP16 history (per viewport)
	ID3D11Texture2D* m_taaHistoryTex[2]{};
	ID3D11ShaderResourceView* m_taaHistorySrv[2]{};
	ID3D11UnorderedAccessView* m_taaHistoryUav[2]{};

	// Tier 4: Native Compute 6-Mip Karis Dual-Kawase Bloom pyramid
	ID3D11Texture2D* m_bloomDownTex[BLOOM_MIPS]{};
	ID3D11ShaderResourceView* m_bloomDownSrv[BLOOM_MIPS]{};
	ID3D11UnorderedAccessView* m_bloomDownUav[BLOOM_MIPS]{};

	ID3D11Texture2D* m_bloomUpTex[BLOOM_MIPS - 1]{};
	ID3D11ShaderResourceView* m_bloomUpSrv[BLOOM_MIPS - 1]{};
	ID3D11UnorderedAccessView* m_bloomUpUav[BLOOM_MIPS - 1]{};

	// Tier 5: Half-res 3D Volumetric Clouds raw checkerboard & double-buffered temporal history
	ID3D11Texture2D* m_cloudRawTex = nullptr;
	ID3D11ShaderResourceView* m_cloudRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_cloudRawUav = nullptr;

	ID3D11Texture2D* m_cloudResolvedTex[2]{};
	ID3D11ShaderResourceView* m_cloudResolvedSrv[2]{};
	ID3D11UnorderedAccessView* m_cloudResolvedUav[2]{};

	// Tier 4: Hardware Upscaler intermediate buffers (allocated on-demand, works even if r4_native_graphics == 0)
	u32 m_upscaleInW = 0;
	u32 m_upscaleInH = 0;
	u32 m_upscaleOutW = 0;
	u32 m_upscaleOutH = 0;
	DXGI_FORMAT m_upscaleOutFmt = DXGI_FORMAT_UNKNOWN;
	ID3D11Texture2D* m_upscaleMvTex = nullptr;
	ID3D11ShaderResourceView* m_upscaleMvSrv = nullptr;
	ID3D11UnorderedAccessView* m_upscaleMvUav = nullptr;

	ID3D11Texture2D* m_upscaleReactTex = nullptr;
	ID3D11ShaderResourceView* m_upscaleReactSrv = nullptr;
	ID3D11UnorderedAccessView* m_upscaleReactUav = nullptr;

	ID3D11Texture2D* m_upscaleOutTex = nullptr;
	ID3D11ShaderResourceView* m_upscaleOutSrv = nullptr;
	ID3D11UnorderedAccessView* m_upscaleOutUav = nullptr;

	// Tier 3: Native PBR Water shared 512x512 wave/caustic field + lazy per-viewport scene copy + InputLayout cache
	ID3D11Texture2D* m_waterWavesTex = nullptr;
	ID3D11ShaderResourceView* m_waterWavesSrv = nullptr;
	ID3D11UnorderedAccessView* m_waterWavesUav = nullptr;

	u32 m_waterSceneW = 0;
	u32 m_waterSceneH = 0;
	DXGI_FORMAT m_waterSceneFmt = DXGI_FORMAT_UNKNOWN;
	ID3D11Texture2D* m_waterSceneTex = nullptr;
	ID3D11ShaderResourceView* m_waterSceneSrv = nullptr;

	xr_vector<std::pair<ref_declaration, SWaterLayoutEntry>> m_waterLayouts;

	// DX12-ready per-viewport view snapshot & declarative render graph
	SRenderViewContext m_viewCtx;
	CRenderGraph m_renderGraph;
};
