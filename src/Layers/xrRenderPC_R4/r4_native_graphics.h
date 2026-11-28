#pragma once

class CNativeGraphics
{
public:
	static constexpr u32 MAX_HIZ_MIPS = 12;
	static constexpr u32 RAIN_OCC_RES = 512;
	static constexpr u32 BLOOM_MIPS = 6;

	CNativeGraphics();
	~CNativeGraphics();

	void Destroy();
	void InvalidateHistory() { m_historyValid = false; m_ssgiHistoryValid = false; m_ssrHistoryValid = false; m_taaHistoryValid = false; }

	bool IsReady() const { return m_shadersReady && m_width > 0 && m_height > 0; }
	bool HasHiZThisFrame() const { return m_hizBuiltThisFrame; }
	bool HasGtaoThisFrame() const { return m_gtaoBuiltThisFrame; }
	bool HasContactShadowsThisFrame() const { return m_contactBuiltThisFrame; }
	bool HasSsgiThisFrame() const { return m_ssgiBuiltThisFrame; }
	bool HasSsrThisFrame() const { return m_ssrBuiltThisFrame; }
	bool HasWetnessThisFrame() const { return m_wetnessBuiltThisFrame; }

	// Tier 0 shared resources for downstream native compute passes (SSGI, SSR, Water, Froxels)
	ID3D11ShaderResourceView* GetHiZSrv() const { return m_hizSrv; }
	ID3D11ShaderResourceView* GetSTBNBlueNoiseSrv() const { return m_stbnSrv; }
	ID3D11ShaderResourceView* GetGtaoSrv() const { return m_gtaoResolvedSrv[m_gtaoCurrentIdx]; }
	ID3D11ShaderResourceView* GetContactShadowSrv() const { return m_contactResolvedSrv; }
	ID3D11ShaderResourceView* GetSsgiSrv() const { return m_ssgiResolvedSrv[m_ssgiCurrentIdx]; }
	ID3D11ShaderResourceView* GetSsrSrv() const { return m_ssrResolvedSrv[m_ssrCurrentIdx]; }
	ID3D11ShaderResourceView* GetRainOccSrv() const { return m_rainOccSrv; }
	ID3D11DepthStencilView* EnsureRainOcclusionTarget();
	void SetRainOcclusionState(const Fmatrix& viewProj, bool valid);
	bool HasRainOcclusion() const { return m_rainOccValid && m_rainOccSrv != nullptr; }
	const Fmatrix& GetRainOcclusionViewProj() const { return m_rainOccViewProj; }
	u32 GetWidth() const { return m_width; }
	u32 GetHeight() const { return m_height; }
	u32 GetHiZMipCount() const { return m_hizMipCount; }

	// Tier 0: Build full min/max linear view-Z Hi-Z depth pyramid immediately after G-buffer fill
	void BuildHiZPyramid(ID3D11ShaderResourceView* posSrv, u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 2: Hi-Z Screen-Space Sun & HUD Weapon Contact Shadows (compute + bilateral denoise)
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

	// Tier 3: Tile-Classified Stochastic Hi-Z GGX Screen-Space Reflections + Reflection-Parallax Temporal Resolve
	void DispatchSSR(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
		ID3D11ShaderResourceView* sceneSrv, ID3D11ShaderResourceView* motionVecSrv,
		ID3D11ShaderResourceView* env0Srv, ID3D11ShaderResourceView* env1Srv,
		ID3D11ShaderResourceView* tonemapSrv, bool msaa, bool isSVP);

	// Hardware alpha-blended SSR composite onto lit scene color
	void ApplySSRToScene(ID3D11RenderTargetView* sceneRtv, u32 width, u32 height);

	// Tier 3: Native PBR Porosity Wetness, Dynamic Puddles & Procedural Raindrop Ripples (in-place G-Buffer update)
	void DispatchAndApplyWetness(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
		ID3D11ShaderResourceView* motionVecSrv, ID3D11RenderTargetView* posRtv, ID3D11RenderTargetView* diffuseRtv,
		ID3D11ShaderResourceView* rainOccSrv, const Fmatrix& rainOccVp, bool rainOccValid,
		u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 3: Multi-Layer Volumetric Storm Rain Curtains + Ground Splash Mist (depth- & roof-occluded)
	bool RenderStormRain(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* rainOccSrv, const Fmatrix& rainOccVp, bool rainOccValid,
		u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 4: Native Compute TAA (5-tap Catmull-Rom + 3x3 Closest-Depth Dilation + YCoCg Variance Clipping) + AMD FidelityFX RCAS
	void DispatchAndApplyTAA(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* sceneRtv,
		ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
		u32 width, u32 height, bool msaa, bool isSVP, bool seedHistory);

	// Tier 4: Native Compute 6-Mip Karis Dual-Kawase Bloom exported into rt_ssfx_bloom1
	void DispatchAndExportBloom(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* bloomDstRtv,
		u32 dstWidth, u32 dstHeight, bool isSVP);

private:
	struct SNativeFrameCB
	{
		Fmatrix mView;
		Fmatrix mInvView;
		Fmatrix mProj;
		Fmatrix mPrevViewProj;
		Fmatrix mRainOccViewProj;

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
	};

	bool EnsureShaders();
	bool EnsureSTBN();
	bool EnsureSizeResources(u32 width, u32 height);
	void ReleaseSizeResources();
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
	bool m_rainOccValid = false;
	bool m_historyValid = false;
	bool m_ssgiHistoryValid = false;
	bool m_ssrHistoryValid = false;
	bool m_taaHistoryValid = false;

	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_halfWidth = 0;
	u32 m_halfHeight = 0;
	u32 m_hizMipCount = 0;
	u32 m_gtaoCurrentIdx = 0;
	u32 m_ssgiCurrentIdx = 0;
	u32 m_ssrCurrentIdx = 0;
	u32 m_taaCurrentIdx = 0;
	u32 m_frameCounter = 0;
	u32 m_bloomW[BLOOM_MIPS]{};
	u32 m_bloomH[BLOOM_MIPS]{};

	Fmatrix m_prevViewProj = Fidentity;
	Fmatrix m_rainOccViewProj = Fidentity;
	Fvector m_prevCamPos{ 0.f, 0.f, 0.f };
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
	ID3D11PixelShader* m_psRainStorm = nullptr;
	ID3D11PixelShader* m_psRainStormMsaa = nullptr;

	ID3D11ComputeShader* m_csTaa = nullptr;
	ID3D11ComputeShader* m_csTaaMsaa = nullptr;
	ID3D11PixelShader* m_psRcasApply = nullptr;
	ID3D11PixelShader* m_psRcasApplyMsaa = nullptr;

	ID3D11ComputeShader* m_csBloomDown = nullptr;
	ID3D11ComputeShader* m_csBloomUp = nullptr;
	ID3D11PixelShader* m_psBloomExport = nullptr;

	// Constant buffer & pipeline states
	ID3D11Buffer* m_cbFrame = nullptr;
	ID3D11SamplerState* m_smpPointClamp = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;
	ID3D11SamplerState* m_smpShadowCmp = nullptr;
	ID3D11BlendState* m_blendReplace = nullptr;
	ID3D11BlendState* m_blendMultiply = nullptr;
	ID3D11BlendState* m_blendAddRgb = nullptr;
	ID3D11BlendState* m_blendAlpha = nullptr;
	ID3D11BlendState* m_blendWetApply = nullptr;
	ID3D11DepthStencilState* m_dsDisabled = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;

	// Tier 0: Spatiotemporal Blue Noise 3D texture (32x32x64 RGBA8)
	ID3D11Texture3D* m_stbnTex = nullptr;
	ID3D11ShaderResourceView* m_stbnSrv = nullptr;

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
};
