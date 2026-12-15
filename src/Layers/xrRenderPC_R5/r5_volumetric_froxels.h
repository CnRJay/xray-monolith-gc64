#pragma once

#include "r5_native_common.h"

class light;

// ============================================================================
// Native DX12 Compute 3D Froxel Volumetric Fog & Lighting (CVolumetricFroxels)
// ============================================================================
class CVolumetricFroxels
{
public:
	static constexpr u32 MAX_DYNAMIC_LIGHTS = 64;
	static constexpr u32 MAX_SHADOW_SPOTS = 16;

	CVolumetricFroxels() { m_collectedLights.reserve(MAX_DYNAMIC_LIGHTS); }
	~CVolumetricFroxels() { Destroy(); }

	void Destroy();
	bool IsReady() const { return m_shadersReady && m_gridW > 0; }
	bool HasVolumeThisFrame() const { return m_volumeReadyThisFrame; }
	void InvalidateHistory() { m_historyValid = false; }

	void BeginFrame(const SR5ViewContext& vc, bool sunEnabled);

	void EvaluateSunCascade(u32 cascadeIdx, xrDX12::CDx12RenderTarget* smapRt,
		const Fmatrix& cascadeXform, float zMin, float zMax, float smapSize, float depthBias);

	void AccumulateShadowedSpots(const xr_vector<light*>& spots, xrDX12::CDx12RenderTarget* atlasRt);

	void CollectDynamicLights(const xr_vector<light*>& points, const xr_vector<light*>& spots);

	void DispatchVolumePasses(
		const xrDX12::NativePass::SSrvBind& windFieldSrv = xrDX12::NativePass::SSrvBind::Null(),
		const Fvector4& windOriginParams = Fvector4{ 0.f, 0.f, 128.f, 0.f },
		bool allowAsyncCompute = false);

	void ApplyToScene(
		xrDX12::CDx12RenderTarget* targetRt,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* tonemapRt,
		u32 width, u32 height,
		const Fmatrix* svpInvViewProj = nullptr,
		const Fvector* svpCamPos = nullptr,
		const Fvector* svpCamDir = nullptr);

private:
	struct SFroxelFrameCB
	{
		Fmatrix  mInvViewProj;
		Fmatrix  mViewProj;
		Fmatrix  mPrevViewProj;
		Fmatrix  mSunCascadeXform;

		Fvector4 vCameraPos;
		Fvector4 vCameraDir;
		Fvector4 vGridParams;
		Fvector4 vInvGridParams;

		Fvector4 vSunDir;
		Fvector4 vSunColor;
		Fvector4 vFogColor;
		Fvector4 vFogParams;

		Fvector4 vAmbientColor;
		Fvector4 vHemiColor;
		Fvector4 vWindAndJitter;
		Fvector4 vCascadeAndLights;
		Fvector4 vScreenParams;
		Fvector4 vSunCascadeUVClip;
		Fvector4 vFroxelV2;
		Fvector4 vWindFieldOrigin;
	};

	struct SFroxelLightGPU
	{
		Fvector4 posRange;
		Fvector4 colorVol;
		Fvector4 dirCone;
		Fvector4 spotParams;
	};

	struct SFroxelShadowSpotGPU
	{
		Fmatrix  mWorldToShadow;
		Fvector4 posRange;
		Fvector4 colorVol;
		Fvector4 dirCone;
		Fvector4 atlasBounds;
	};

	bool EnsureShaders();
	bool EnsureVolumeResources(int quality);
	void ReleaseVolumeResources();

	bool m_initAttempted = false;
	bool m_shadersReady = false;
	bool m_frameActive = false;
	bool m_volumeReadyThisFrame = false;
	bool m_historyValid = false;

	int m_currentQuality = -1;
	u32 m_gridW = 0, m_gridH = 0, m_gridD = 0;
	u32 m_historyIndex = 0;
	u32 m_frameCounter = 0;

	Fmatrix m_prevViewProj = Fidentity;
	Fvector m_prevCamPos{ 0.f, 0.f, 0.f };
	SFroxelFrameCB m_cbData{};
	xr_vector<SFroxelLightGPU> m_collectedLights;

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csSunShadow;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csSpotShadow;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csInject;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csLight;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csIntegrate;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_vsApply;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_psApply;

	xrDX12::CDx12NativeTexture3D m_mediaTex;
	xrDX12::CDx12NativeTexture3D m_sunVisTex;
	xrDX12::CDx12NativeTexture3D m_spotAccumTex;
	xrDX12::CDx12NativeTexture3D m_lightTex[2];
	xrDX12::CDx12NativeTexture3D m_integratedTex;

	xrDX12::CDx12NativeBuffer m_lightBuf;
	xrDX12::CDx12NativeBuffer m_shadowSpotBuf;
};
