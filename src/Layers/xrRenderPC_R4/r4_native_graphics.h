#pragma once

class CNativeGraphics
{
public:
	static constexpr u32 MAX_HIZ_MIPS = 12;

	CNativeGraphics();
	~CNativeGraphics();

	void Destroy();
	void InvalidateHistory() { m_historyValid = false; }

	bool IsReady() const { return m_shadersReady && m_width > 0 && m_height > 0; }
	bool HasHiZThisFrame() const { return m_hizBuiltThisFrame; }
	bool HasGtaoThisFrame() const { return m_gtaoBuiltThisFrame; }
	bool HasContactShadowsThisFrame() const { return m_contactBuiltThisFrame; }

	// Tier 0 shared resources for downstream native compute passes (SSGI, SSR, Water, Froxels)
	ID3D11ShaderResourceView* GetHiZSrv() const { return m_hizSrv; }
	ID3D11ShaderResourceView* GetSTBNBlueNoiseSrv() const { return m_stbnSrv; }
	ID3D11ShaderResourceView* GetGtaoSrv() const { return m_gtaoResolvedSrv[m_gtaoCurrentIdx]; }
	ID3D11ShaderResourceView* GetContactShadowSrv() const { return m_contactResolvedSrv; }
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
	};

	bool EnsureShaders();
	bool EnsureSTBN();
	bool EnsureSizeResources(u32 width, u32 height);
	void ReleaseSizeResources();
	void UploadFrameCB();
	void DrawFullscreenApply(ID3D11RenderTargetView* targetRtv, ID3D11ShaderResourceView* srcSrv,
		ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
		ID3D11ShaderResourceView* accumSrv, u32 width, u32 height, int mode, bool multiplicative, bool msaa);

	bool m_initAttempted = false;
	bool m_shadersReady = false;
	bool m_hizBuiltThisFrame = false;
	bool m_gtaoBuiltThisFrame = false;
	bool m_contactBuiltThisFrame = false;
	bool m_historyValid = false;

	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_hizMipCount = 0;
	u32 m_gtaoCurrentIdx = 0;
	u32 m_frameCounter = 0;

	Fmatrix m_prevViewProj = Fidentity;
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

	// Constant buffer & pipeline states
	ID3D11Buffer* m_cbFrame = nullptr;
	ID3D11SamplerState* m_smpPointClamp = nullptr;
	ID3D11SamplerState* m_smpLinearClamp = nullptr;
	ID3D11BlendState* m_blendReplace = nullptr;
	ID3D11BlendState* m_blendMultiply = nullptr;
	ID3D11DepthStencilState* m_dsDisabled = nullptr;
	ID3D11RasterizerState* m_rsNoCull = nullptr;

	// Tier 0: Spatiotemporal Blue Noise 3D texture (32x32x64 RGBA8)
	ID3D11Texture3D* m_stbnTex = nullptr;
	ID3D11ShaderResourceView* m_stbnSrv = nullptr;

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
};
