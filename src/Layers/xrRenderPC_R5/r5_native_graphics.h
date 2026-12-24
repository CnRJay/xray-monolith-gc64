#pragma once

// ============================================================================
// xrRenderPC_R5 — Core Native DX12 Compute Graphics Module (1:1 DX11 Port)
// ============================================================================
// Implements:
//  - Tier 0: Hardware-Depth HUD Mask Stamp, 12-Mip Hi-Z Depth Pyramid, 32x32x64 STBN Blue Noise
//  - Tier 2: Intel XeGTAO + Bent Normals, Hi-Z Sun & Night Dynamic-Light Contact Shadows
//  - Tier 3: Stochastic Hi-Z GGX SSR + World GI Specular IBL Fallback
//  - Tier 4: 6-Mip Karis Dual-Kawase Native Bloom, Native Compute TAA + AMD FidelityFX RCAS
//  - Tier 5: 256-Bin Log-Luminance Histogram Auto-Exposure

#include "r5_native_common.h"
#include "../xrRender/SH_RT.h"

#include <memory>

class light;

class CNativeGraphics
{
public:
	static constexpr u32 MAX_HIZ_MIPS = 12;
	static constexpr u32 BLOOM_MIPS = 6;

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
		if (cameraCut)
			m_cameraCutThisFrame = true;
	}
	bool ConsumeCameraCut() { const bool cut = m_cameraCutThisFrame; m_cameraCutThisFrame = false; return cut; }

	bool IsReady() const { return m_shadersReady && m_width > 0 && m_height > 0; }
	bool HasHiZThisFrame() const { return m_hizBuiltThisFrame; }
	bool HasGtaoThisFrame() const { return m_gtaoBuiltThisFrame; }
	bool HasContactShadowsThisFrame() const { return m_contactBuiltThisFrame; }
	bool HasSsrThisFrame() const { return m_ssrBuiltThisFrame; }

	// Tier 0 shared SRV bindings for downstream native compute passes
	xrDX12::NativePass::SSrvBind GetHiZSrvBind();
	xrDX12::CDx12NativeTexture2D* GetHiZTex() { return m_hizTex.IsValid() ? &m_hizTex : nullptr; }
	xrDX12::NativePass::SSrvBind GetSTBNBlueNoiseSrvBind();
	xrDX12::CDx12NativeTexture3D* GetSTBNTex() { return m_shared ? &m_shared->stbnTex : nullptr; }
	xrDX12::NativePass::SSrvBind GetGtaoSrvBind();
	xrDX12::NativePass::SSrvBind GetContactShadowSrvBind();
	xrDX12::NativePass::SSrvBind GetSsrSrvBind();

	bool HasPrevHiZ() const { return m_prevViewProjValid && m_hizTex.IsValid() && m_width > 0 && m_height > 0 && m_hizMipCount > 0; }
	const Fmatrix& GetPrevView() const { return m_prevView; }
	const Fmatrix& GetPrevProj() const { return m_prevProj; }
	const Fmatrix& GetPrevViewProj() const { return m_prevViewProj; }

	u32 GetWidth() const { return m_width; }
	u32 GetHeight() const { return m_height; }
	u32 GetHiZMipCount() const { return m_hizMipCount; }
	const SR5ViewContext& GetViewContext() const { return m_viewCtx; }

	// Tier 0: Stamp exact hardware-depth HUD mask (rmNear z <= 0.02) into rt_ssfx_motion_vectors.b
	void StampHudMask(xrDX12::CDx12RenderTarget* mvRt, ID3DDepthStencilView* depthDsv, u32 width, u32 height);

	// Tier 0: Build full min/max linear view-Z Hi-Z depth pyramid immediately after G-buffer fill
	void BuildHiZPyramid(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt, u32 width, u32 height, bool isSVP);

	// Tier 2: Hi-Z Screen-Space Sun, Night Dynamic-Light & HUD Weapon Contact Shadows
	void ResetDominantDynamicLight() { m_hasDomDynLight = false; m_domDynLightScore = 0.0f; }
	void ConsiderDynamicLightList(const xr_vector<light*>& list, float weightBoost);
	void DispatchContactShadows(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt,
		bool sunEnabled, bool isSVP);
	void ExportContactShadows(xrDX12::CDx12RenderTarget* dstRt, u32 width, u32 height);
	void ApplyContactShadowsToAccumulator(xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height);
	void ExportExternalContactShadow(xrDX12::CDx12RenderTarget* dstRt, const xrDX12::NativePass::SSrvBind& srcBind, u32 width, u32 height);
	void ApplyExternalContactShadowToAccumulator(xrDX12::CDx12RenderTarget* accumRt, const xrDX12::NativePass::SSrvBind& srcBind, u32 width, u32 height);
	void ApplyNightContactShadowsToScene(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		u32 width, u32 height);

	// Dim surfaces that see little sky (multiplicative blend onto scene)
	void ApplyInteriorDarkness(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height);

	// Tier 2: Intel XeGTAO + Bent Normals
	void PrepareAsyncGTAO(ID3D12GraphicsCommandList* directCmd);
	void DispatchGTAO(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* mvRt, bool isSVP, ID3D12GraphicsCommandList* asyncCmd = nullptr);
	void ExportGTAO(xrDX12::CDx12RenderTarget* dstRt, u32 width, u32 height);
	void ExportExternalAO(xrDX12::CDx12RenderTarget* dstRt, const xrDX12::NativePass::SSrvBind& srcBind, u32 width, u32 height);
	void ApplyExternalAOStandalone(xrDX12::CDx12RenderTarget* sceneRt, const xrDX12::NativePass::SSrvBind& srcBind,
		xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* diffuseRt, xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height);
	void ApplyGTAOStandalone(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* diffuseRt, xrDX12::CDx12RenderTarget* accumRt, u32 width, u32 height);

	// Tier 3: Tile-Classified Stochastic Hi-Z GGX SSR + World-Space Local Specular IBL Fallback
	void DispatchSSR(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* diffuseRt,
		xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* mvRt,
		const xrDX12::NativePass::SSrvBind& env0Bind, const xrDX12::NativePass::SSrvBind& env1Bind,
		xrDX12::CDx12RenderTarget* tonemapRt, bool isSVP,
		xrDX12::NativePass::SCbvSlice wgiSpecCb = {},
		const xrDX12::NativePass::SSrvBind& wgiClip0Bind = {},
		const xrDX12::NativePass::SSrvBind& wgiClip1Bind = {});
	void ApplySSRToScene(xrDX12::CDx12RenderTarget* sceneRt, u32 width, u32 height);
	void ApplyExternalSSRToScene(xrDX12::CDx12RenderTarget* sceneRt, const xrDX12::NativePass::SSrvBind& srcBind, u32 width, u32 height);

	// Tier 4: Native Compute TAA + AMD FidelityFX RCAS
	void DispatchAndApplyTAA(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt, u32 width, u32 height, bool isSVP, bool seedHistory);

	// Tier 4: Hardware Upscaler Helpers (DLSS 4.5 / FSR 3.1.2 DX12 — works even when r4_native_graphics == 0)
	void AccumulateUpscalerReactiveDelta(xrDX12::CDx12RenderTarget* preRt, xrDX12::CDx12RenderTarget* postRt,
		u32 renderW, u32 renderH, float threshold, float scale, float maxCap, bool accumulate);
	bool PrepareUpscalerMotionVectors(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* rawMvRt,
		u32 renderW, u32 renderH,
		xrDX12::CDx12NativeTexture2D** outMvTex, xrDX12::CDx12NativeTexture2D** outReactTex,
		xrDX12::CDx12NativeTexture2D** outCompTex = nullptr);
	bool EnsureUpscaleOutput(u32 displayW, u32 displayH, bool isHDR,
		xrDX12::CDx12NativeTexture2D** outTex);
	void ApplyUpscaledColorWithRCAS(const xrDX12::NativePass::SSrvBind& srcBind, xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12RenderTarget* dstRt, u32 displayW, u32 displayH, float sharpness,
		xrDX12::CDx12RenderTarget* rawLensRt = nullptr, float jitterU = 0.0f, float jitterV = 0.0f);
	void UpscalePosAndHeat(xrDX12::CDx12RenderTarget* posRt, xrDX12::CDx12RenderTarget* heatRt,
		xrDX12::CDx12RenderTarget* dstPosRt, xrDX12::CDx12RenderTarget* dstHeatRt,
		u32 displayW, u32 displayH);
	void CopyTextureToRtv(xrDX12::CDx12RenderTarget* dstRt, const xrDX12::NativePass::SSrvBind& srcBind,
		u32 width, u32 height);
	void CopyDepthToDsv(xrDX12::CDx12RenderTarget* srcDepthRt, ID3DDepthStencilView* dstDsv, u32 width, u32 height);
	xrDX12::CDx12NativeTexture2D* GetExposureTex() { return m_exposureOutTex.IsValid() ? &m_exposureOutTex : nullptr; }

	// Tier 4: Native Compute 6-Mip Karis Dual-Kawase Bloom composited additively onto scene
	void DispatchAndExportBloom(xrDX12::CDx12RenderTarget* sceneRt, xrDX12::CDx12RenderTarget* emissiveRt,
		xrDX12::CDx12RenderTarget* mvRt, u32 dstWidth, u32 dstHeight, bool isSVP);

	// Tier 5: 256-Bin Log-Luminance Histogram Auto-Exposure
	bool DispatchAndExportHistogramExposure(xrDX12::CDx12RenderTarget* bloomLumRt,
		xrDX12::CDx12RenderTarget* prevLumRt, xrDX12::CDx12RenderTarget* dstLumRt,
		float middleGray, float lowLum, float adaptDt, float tonemapAmount);

private:
	// Layout MUST match gamedata/shaders/r3/native_common.hlsli (cbuffer NativeFrameCB : register(b0)) 1:1
	struct alignas(16) SNativeFrameCB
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

		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsrTrace;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csSsrResolve;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psSsrApply;

		std::unique_ptr<xrDX12::CDx12ShaderModule> psHudStamp;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csTaa;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csMvPrepare;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csReactiveDelta;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psRcasApply;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psPosHeatUpscale;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psDepthUpscale;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csBloomDown;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csBloomUp;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psBloomExport;

		std::unique_ptr<xrDX12::CDx12ShaderModule> csHistBuild;
		std::unique_ptr<xrDX12::CDx12ShaderModule> csHistAdapt;
		std::unique_ptr<xrDX12::CDx12ShaderModule> psExposureExport;

		xrDX12::CDx12NativeTexture3D stbnTex;
	};

	bool EnsureShaders();
	bool EnsureSTBN(SSharedState& st);
	bool EnsureExposureResources();
	bool EnsureSizeResources(u32 width, u32 height);
	void ReleaseSizeResources();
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
	SR5ViewContext m_viewCtx{};

	std::shared_ptr<SSharedState> m_shared;

	// Per-target fixed-size resources
	xrDX12::CDx12NativeBuffer    m_histBuf;
	xrDX12::CDx12NativeTexture2D m_exposureOutTex;

	// Per-target viewport-sized resources
	xrDX12::CDx12TransientHeap   m_scratchTransientHeap;
	xrDX12::CDx12NativeTexture2D m_hizTex;
	xrDX12::CDx12NativeTexture2D m_gtaoRawTex;
	xrDX12::CDx12NativeTexture2D m_gtaoResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_contactRawTex;
	xrDX12::CDx12NativeTexture2D m_contactResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_ssrRawTex;
	xrDX12::CDx12NativeTexture2D m_ssrMetaTex;
	xrDX12::CDx12NativeTexture2D m_ssrResolvedTex[2];
	xrDX12::CDx12NativeTexture2D m_taaHistoryTex[2];
	xrDX12::CDx12NativeTexture2D m_bloomDownTex[BLOOM_MIPS];
	xrDX12::CDx12NativeTexture2D m_bloomUpTex[BLOOM_MIPS - 1];

	// Tier 4: Hardware Upscaler intermediate buffers (allocated on-demand, works even if r4_native_graphics == 0)
	u32                          m_upscaleInW = 0;
	u32                          m_upscaleInH = 0;
	u32                          m_upscaleOutW = 0;
	u32                          m_upscaleOutH = 0;
	DXGI_FORMAT                  m_upscaleOutFmt = DXGI_FORMAT_UNKNOWN;
	xrDX12::CDx12NativeTexture2D m_upscaleMvTex;
	xrDX12::CDx12NativeTexture2D m_upscaleReactTex;
	xrDX12::CDx12NativeTexture2D m_upscaleCompTex;
	xrDX12::CDx12NativeTexture2D m_upscaleDeltaTex;
	bool                         m_upscaleDeltaValidThisFrame = false;
	xrDX12::CDx12NativeTexture2D m_upscaleOutTex;
};
