#pragma once

#include "r4_render_graph.h"

class light;

class CNativeGraphics
{
public:
	static constexpr u32 MAX_HIZ_MIPS = 12;
	static constexpr u32 BLOOM_MIPS = 6;
	static constexpr u32 SKY_MAPS = 32;
	static constexpr u32 SKY_MAP_RES = 512;

	// Depth maps drawn from the sky, owned by the main viewport. xform._44 is 0 until a map is drawn.
	struct SSkyMaps
	{
		ID3D11Texture2D* tex = nullptr;
		ID3D11ShaderResourceView* srv = nullptr;
		ID3D11DepthStencilView* dsv[SKY_MAPS]{};
		ID3D11Buffer* cb = nullptr;
		Fmatrix xform[SKY_MAPS]{};
		Fvector center[SKY_MAPS]{};
		u32 last = 0;
	} m_sky;

	CNativeGraphics();
	~CNativeGraphics();

	void Destroy();
	void InvalidateHistory(bool cameraCut = false)
	{
		m_prevViewProjValid = false;
		m_historyValid = false;
		m_contactHistoryValid = false;
		m_ssrHistoryValid = false;
		m_taaHistoryValid = false;
		ZeroMemory(m_sky.xform, sizeof(m_sky.xform));
		if (cameraCut)
			m_cameraCutThisFrame = true;
	}
	float GetCameraJumpDistSq(const Fvector& camPos) const { return m_prevViewProjValid ? m_prevCamPos.distance_to_sqr(camPos) : 0.0f; }
	bool ConsumeCameraCut() { const bool cut = m_cameraCutThisFrame; m_cameraCutThisFrame = false; return cut; }

	bool IsReady() const { return m_shadersReady && m_width > 0 && m_height > 0; }
	bool HasHiZThisFrame() const { return m_hizBuiltThisFrame; }
	bool HasGtaoThisFrame() const { return m_gtaoBuiltThisFrame; }
	bool HasContactShadowsThisFrame() const { return m_contactBuiltThisFrame; }
	bool HasSsrThisFrame() const { return m_ssrBuiltThisFrame; }

	// Tier 0 shared resources for downstream native compute passes (SSR, World GI, Froxels)
	ID3D11ShaderResourceView* GetHiZSrv() const { return m_hizSrv; }
	bool HasPrevHiZ() const { return m_prevViewProjValid && m_hizSrv != nullptr && m_width > 0 && m_height > 0 && m_hizMipCount > 0; }
	const Fmatrix& GetPrevView() const { return m_prevView; }
	const Fmatrix& GetPrevProj() const { return m_prevProj; }
	const Fmatrix& GetPrevViewProj() const { return m_prevViewProj; }
	ID3D11ShaderResourceView* GetSTBNBlueNoiseSrv() const { return m_stbnSrv; }
	ID3D11ShaderResourceView* GetGtaoSrv() const { return m_gtaoResolvedSrv[m_gtaoCurrentIdx]; }
	ID3D11ShaderResourceView* GetContactShadowSrv() const { return m_contactResolvedSrv[m_contactCurrentIdx]; }
	ID3D11ShaderResourceView* GetSsrSrv() const { return m_ssrResolvedSrv[m_ssrCurrentIdx]; }
	u32 GetWidth() const { return m_width; }
	u32 GetHeight() const { return m_height; }
	u32 GetHiZMipCount() const { return m_hizMipCount; }
	CRenderGraph& GetRenderGraph() { return m_renderGraph; }
	const SRenderViewContext& GetViewContext() const { return m_viewCtx; }

	// Inspect active r3\gbuffer_stage.h once via VFS to detect stereographic normals & sqrt-encoded hemi (e.g. Atmospherics v2.69)
	static void DetectGBufferEncoding(bool& outStereoNormals, bool& outSqrtHemi);

	// Tier 0: Stamp exact hardware-depth HUD mask (rmNear z <= 0.02) into rt_ssfx_motion_vectors.b
	// so every downstream native shader distinguishes HUD weapons from close world geometry without a viewZ cutoff
	void StampHudMask(ID3D11RenderTargetView* mvRtv, ID3D11DepthStencilView* depthDsv, u32 width, u32 height);

	// Tier 0: Build full min/max linear view-Z Hi-Z depth pyramid immediately after G-buffer fill (HUD-excluded)
	void BuildHiZPyramid(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv, u32 width, u32 height, bool msaa, bool isSVP);

	// Tier 2: Hi-Z Screen-Space Sun, Night Dynamic-Light & HUD Weapon Contact Shadows (compute + bilateral denoise)
	void ResetDominantDynamicLight() { m_hasDomDynLight = false; m_domDynLightScore = 0.0f; }
	void ConsiderDynamicLightList(const xr_vector<light*>& list, float weightBoost);
	void DispatchContactShadows(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
		bool sunEnabled, bool msaa, bool isSVP);

	// Copy resolved contact shadow into an existing RT (e.g. rt_ssfx_sss)
	void ExportContactShadows(ID3D11RenderTargetView* dstRtv, u32 width, u32 height);

	// Standalone multiplicative apply of contact shadows directly onto the direct sun accumulator
	void ApplyContactShadowsToAccumulator(ID3D11RenderTargetView* accumRtv, u32 width, u32 height);

	// Night / Underground dominant dynamic-light contact shadow grounding (multiplicative blend onto scene)
	void ApplyNightContactShadowsToScene(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
		u32 width, u32 height, bool msaa);

	// Dim surfaces that see little sky (multiplicative blend onto scene)
	void ApplyInteriorDarkness(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* accumSrv, u32 width, u32 height, bool msaa);

	// Swap the baked sky visibility in the G-buffer for the one seen by the sky depth maps
	bool EnsureSkyMaps();
	void ApplySkyShadows(const SSkyMaps& sky, ID3D11Texture2D* posTex, ID3D11RenderTargetView* posRtv,
		ID3D11ShaderResourceView* motionVecSrv, u32 width, u32 height);

	// Tier 2: Intel XeGTAO (Hi-Z horizon search + bilateral/temporal denoise)
	void DispatchGTAO(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
		bool msaa, bool isSVP);

	// Export scalar XeGTAO visibility into an AO target (e.g. rt_ssfx_temp / rt_ssfx_ao / rt_ssao_temp)
	void ExportGTAO(ID3D11RenderTargetView* dstRtv, u32 width, u32 height);

	// Standalone Jimenez multi-bounce colored AO composite onto scene color (ambient-weighted)
	void ApplyGTAOStandalone(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
		ID3D11ShaderResourceView* diffuseSrv, ID3D11ShaderResourceView* accumSrv,
		u32 width, u32 height, bool msaa);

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
		ID3D11RenderTargetView* dstRtv, u32 displayW, u32 displayH, float sharpness, bool msaa,
		ID3D11ShaderResourceView* rawLensSrv = nullptr, float jitterU = 0.0f, float jitterV = 0.0f);
	void UpscalePosAndHeat(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* heatSrv,
		ID3D11RenderTargetView* dstPosRtv, ID3D11RenderTargetView* dstHeatRtv,
		u32 displayW, u32 displayH, bool msaa);
	void CopyTextureToRtv(ID3D11RenderTargetView* dstRtv, ID3D11ShaderResourceView* srcSrv, u32 width, u32 height);
	void CopyDepthToDsv(ID3D11ShaderResourceView* depthSrv, ID3D11DepthStencilView* dstDsv, u32 width, u32 height);
	ID3D11Texture2D* GetExposureTex() const { return m_exposureOutTex; }

	// Tier 4: Native Compute 6-Mip Karis Dual-Kawase Bloom exported onto scene RT
	// emissiveSrv / motionVecSrv are optional and must be single-sampled
	void DispatchAndExportBloom(ID3D11ShaderResourceView* sceneSrv, ID3D11ShaderResourceView* emissiveSrv,
		ID3D11ShaderResourceView* motionVecSrv, ID3D11RenderTargetView* bloomDstRtv,
		u32 dstWidth, u32 dstHeight, bool isSVP);

	// Tier 5: 256-Bin Compute Log-Luminance Histogram Auto-Exposure
	bool DispatchAndExportHistogramExposure(ID3D11ShaderResourceView* bloomLumSrv,
		ID3D11ShaderResourceView* prevLumSrv, ID3D11RenderTargetView* dstLumRtv,
		float middleGray, float lowLum, float adaptDt, float tonemapAmount);

private:
	struct SNativeFrameCB
	{
		Fmatrix mView;
		Fmatrix mInvView;
		Fmatrix mProj;
		Fmatrix mPrevViewProj;

		Fvector4 vScreenParams;
		Fvector4 vProjParams;
		Fvector4 vSunDirView;
		Fvector4 vGtaoParams;
		Fvector4 vGtaoExtra;
		Fvector4 vContactParams;
		Fvector4 vHiZParams;
		Fvector4 vMisc;
		Fvector4 vHalfScreenParams;
		Fvector4 vSsrParams;
		Fvector4 vSsrConfig;
		Fvector4 vSsrEnv;
		Fvector4 vSsrFog;
		Fvector4 vSsrExtra;
		Fvector4 vSkyColor;
		Fvector4 vFogColorWorld;
		Fvector4 vTaaParams;
		Fvector4 vBloomParams;
		Fvector4 vBloomPass;
		Fvector4 vExposureParams;
	};

	bool EnsureShaders();
	bool ShareImmutableFrom(const CNativeGraphics* master);
	bool EnsureSTBN();
	bool EnsureExposureResources();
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
	bool m_ssrBuiltThisFrame = false;
	bool m_prevViewProjValid = false;
	bool m_historyValid = false;
	bool m_contactHistoryValid = false;
	bool m_ssrHistoryValid = false;
	bool m_taaHistoryValid = false;
	bool m_cameraCutThisFrame = false;

	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_halfWidth = 0;
	u32 m_halfHeight = 0;
	u32 m_hizMipCount = 0;
	u32 m_gtaoCurrentIdx = 0;
	u32 m_contactCurrentIdx = 0;
	u32 m_ssrCurrentIdx = 0;
	u32 m_taaCurrentIdx = 0;
	u32 m_frameCounter = 0;
	u32 m_bloomW[BLOOM_MIPS]{};
	u32 m_bloomH[BLOOM_MIPS]{};

	Fmatrix m_prevView = Fidentity;
	Fmatrix m_prevProj = Fidentity;
	Fmatrix m_prevViewProj = Fidentity;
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
	ID3D11PixelShader* m_psSkyShadows = nullptr;

	ID3D11ComputeShader* m_csSsrTrace = nullptr;
	ID3D11ComputeShader* m_csSsrTraceMsaa = nullptr;
	ID3D11ComputeShader* m_csSsrResolve = nullptr;
	ID3D11ComputeShader* m_csSsrResolveMsaa = nullptr;
	ID3D11PixelShader* m_psSsrApply = nullptr;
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

	ID3D11ComputeShader* m_csHistBuild = nullptr;
	ID3D11ComputeShader* m_csHistAdapt = nullptr;
	ID3D11PixelShader* m_psExposureExport = nullptr;

	// Constant buffer & pipeline states
	ID3D11Buffer* m_cbFrame = nullptr;
	ID3D11SamplerState* m_smpPointClamp = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;
	ID3D11SamplerState* m_smpLinearWrap = nullptr;
	ID3D11BlendState* m_blendReplace = nullptr;
	ID3D11BlendState* m_blendMultiply = nullptr;
	ID3D11BlendState* m_blendAddRgb = nullptr;
	ID3D11BlendState* m_blendAlpha = nullptr;
	ID3D11BlendState* m_blendWriteBlue = nullptr;
	ID3D11BlendState* m_blendWriteAlpha = nullptr;
	ID3D11DepthStencilState* m_dsDisabled = nullptr;
	ID3D11DepthStencilState* m_dsDepthWriteAlways = nullptr;
	ID3D11DepthStencilState* m_dsHudStamp = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;
	ID3D11RasterizerState* m_rsHudStamp = nullptr;

	// Tier 0: Spatiotemporal Blue Noise 3D texture (32x32x64 RGBA8)
	ID3D11Texture3D* m_stbnTex = nullptr;
	ID3D11ShaderResourceView* m_stbnSrv = nullptr;

	// Tier 5: 256-Bin Log-Luminance Histogram buffer & 1x1 adapted exposure output
	ID3D11Buffer* m_histBuf = nullptr;
	ID3D11UnorderedAccessView* m_histUav = nullptr;
	ID3D11Texture2D* m_exposureOutTex = nullptr;
	ID3D11ShaderResourceView* m_exposureOutSrv = nullptr;
	ID3D11UnorderedAccessView* m_exposureOutUav = nullptr;

	// Tier 0: Hi-Z Depth Pyramid (R16G16_FLOAT, full mip chain)
	ID3D11Texture2D* m_hizTex = nullptr;
	ID3D11ShaderResourceView* m_hizSrv = nullptr;
	ID3D11ShaderResourceView* m_hizMipSrvs[MAX_HIZ_MIPS]{};
	ID3D11UnorderedAccessView* m_hizMipUavs[MAX_HIZ_MIPS]{};

	// Copy of the G-buffer position target, read while its hemi is rewritten
	ID3D11Texture2D* m_posCopyTex = nullptr;
	ID3D11ShaderResourceView* m_posCopySrv = nullptr;

	// Tier 2: XeGTAO buffers (raw R16_FLOAT visibility + double-buffered RGBA16F signed depth / visibility history)
	ID3D11Texture2D* m_gtaoRawTex = nullptr;
	ID3D11ShaderResourceView* m_gtaoRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_gtaoRawUav = nullptr;

	ID3D11Texture2D* m_gtaoResolvedTex[2]{};
	ID3D11ShaderResourceView* m_gtaoResolvedSrv[2]{};
	ID3D11UnorderedAccessView* m_gtaoResolvedUav[2]{};

	// Tier 2: Hi-Z Contact Shadows buffers (raw R8_UNORM + double-buffered R16G16_FLOAT shadow + signed depth history)
	ID3D11Texture2D* m_contactRawTex = nullptr;
	ID3D11ShaderResourceView* m_contactRawSrv = nullptr;
	ID3D11UnorderedAccessView* m_contactRawUav = nullptr;

	ID3D11Texture2D* m_contactResolvedTex[2]{};
	ID3D11ShaderResourceView* m_contactResolvedSrv[2]{};
	ID3D11UnorderedAccessView* m_contactResolvedUav[2]{};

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

	// DX12-ready per-viewport view snapshot & declarative render graph
	SRenderViewContext m_viewCtx;
	CRenderGraph m_renderGraph;
};
