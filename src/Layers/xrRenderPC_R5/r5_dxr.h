#pragma once

#if defined(USE_DX12)

#include "r5_native_common.h"
#include "r5_native_world_gi.h"
#include "../xrRenderDX12/dx12_native_rhi.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_rt.h"
#include "../xrRender/SH_Texture.h"

#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

class CKinematics;
class CSkeletonX;
class dxRender_Visual;

// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery, SHARC & DLSS-RR Manager (CDxrManagerDX12)
// ============================================================================
// Builds compacted static opaque + alpha-tested foliage BLASes, hit-surface
// bindless material tables, posed skeleton BLASes, per-frame dynamic TLAS,
// and executes SM 6.6 Inline RayQuery compute shaders with SVGF + SHARC:
//   - Bindless Hit-Surface Material Shading + SHARC World Radiance Cache
//   - Dynamic TLAS (posed NPCs + dynamic props) + Alpha-Tested Foliage
//   - Hardware Ray-Traced Contact-Hardening Soft Sun Shadows (r5_dxr_shadows)
//   - Hardware Ray-Traced Dynamic Light Soft Shadows         (r5_dxr_dyn_lights)
//   - Hardware Ray-Traced Hemisphere AO + Bent Normals       (r5_dxr_ao)
//   - Hardware Hybrid Ray-Traced Reflections + Hit Distance  (r5_dxr_reflections)
//   - Hardware Hybrid Path-Traced Global Illumination        (r5_dxr_gi)
//   - NVIDIA DLSS Ray Reconstruction G-Buffer Guide Packer   (r5_dlss_rr)

class CDxrManagerDX12
{
public:
	static constexpr u32 kSharcCapacity    = 262144u;
	static constexpr u32 kMaxWorldLights   = 64u;
	static constexpr u32 kMaxRtDynLights   = 32u;
	static constexpr u32 kMaxDynInstances  = 256u; // NPCs and props, on top of the level and its trees
	static constexpr u32 kMaxTris          = 1u << 24; // InstanceID (24 bits) is the shape's first triangle in the shared index buffer
	// Room for posed skeletons, about 20 HD stalkers. The nearest ones win
	static constexpr u32 kMaxSkins         = 128u;
	static constexpr u32 kMaxSkinMeshes    = 16u;      // Materials per skeleton
	static constexpr u32 kSkinVerts        = 1500000u;
	static constexpr u32 kSkinTris         = 2000000u;
	static constexpr u64 kSkinBlasBytes    = 128ull << 20;
	static constexpr u64 kSkinScratchBytes = 16ull << 20;
	static constexpr u32 kInvalidSrv       = 0xFFFFFFFFu;

	// 32-byte DXR hit-surface vertex, in the space of its shape (matches DxrVertexGPU in HLSL)
	struct alignas(16) SDxrVertexGPU
	{
		Fvector  pos;
		u32      matId;
		Fvector2 uv;
		u32      packedNormal;
		u32      pad;
	};

	// 16-byte DXR bindless hit-surface material (matches DxrMaterialGPU in HLSL)
	struct alignas(16) SDxrMaterialGPU
	{
		u32   albedoSrvIdx;
		u32   flags;      // bit0=alphaTest, bit1=foliage, bit2=twoSided
		float alphaRef;
		float roughness;
	};

	// CPU-side material entry holding live ref_texture (refreshed for CTextureStreamer promotions)
	struct SDxrMaterialInit
	{
		ref_texture tex;
		u32         flags = 0u;
		float       alphaRef = 0.45f;
		float       roughness = 0.65f;
	};

	// 64-byte world-space dynamic light (matches DxrWorldLightGPU in HLSL)
	struct alignas(16) SDxrWorldLightGPU
	{
		Fvector4 posRange;   // xyz = worldPos, w = range
		Fvector4 colorType;  // rgb = color, w = type (0=point, 1=spot)
		Fvector4 dirCone;    // xyz = worldDir, w = outerCos
		Fvector4 extra;      // x = invConeDelta, y = sourceRadius (m), z = isShadowed, w = specScale
	};

	// A skeleton drawn this frame (stalker, mutant, door, prop) with the meshes it draws
	struct SDxrDynamicInstance
	{
		Fmatrix                       xform;
		CKinematics*                  skeleton = nullptr;
		float                         distSq = 0.0f;
		std::vector<dxRender_Visual*> meshes;
	};

	static CDxrManagerDX12& Instance();

	// The skinned mesh of a visual and its skeleton, null for anything else
	static CSkeletonX* SkinnedMesh(dxRender_Visual* v);
	static CKinematics* SkeletonOf(dxRender_Visual* v);

	// GPU timer slots after the frame timers in r5_R_render.cpp. Each pass has three: start, traced, denoised
	enum EDxrTimer : u32
	{
		TS_DxrScene       = 9,
		TS_DxrSun         = 12,
		TS_DxrLights      = 15,
		TS_DxrLightsScope = 18,
		TS_DxrRefl        = 21,
		TS_DxrAo          = 24,
		TS_DxrGi          = 27,
		TS_DxrCache       = 30, // light cache read by reflections and GI
	};

	// A range of the shared index buffer that gets its own bottom level shape
	struct SDxrModel
	{
		u32  firstIndex = 0;
		u32  indexCount = 0;
		bool opaque = true; // false = needs the alpha test
	};

	// A model placed in the level
	struct SDxrPlacement
	{
		Fmatrix xform;
		u32     model = 0;
	};

	// Level geometry waiting in system memory until ray tracing is first switched on
	struct SDxrLevelGeometry
	{
		std::vector<SDxrVertexGPU>    verts;
		std::vector<u32>              indices;
		std::vector<SDxrModel>        models;     // 0 = solid level geometry
		std::vector<SDxrPlacement>    placements; // 0 = solid level geometry
		std::vector<SDxrMaterialInit> materials;
	};

	// Builds one compacted BLAS per model and the bindless hit-surface tables
	bool BuildStaticLevelAS(const SDxrLevelGeometry& g);
	void SetLevelGeometry(SDxrLevelGeometry&& geometry);

	// Builds the acceleration structures if r5_dxr is on and they are missing. Main thread, between frames.
	void EnsureLevelAS();

	void UnloadLevel();
	void OnDeviceResetBegin();
	void ReleaseSizeResources();
	void ReleaseGuideResources();
	void Destroy();
	void CheckCameraCut(const Fvector& camPos);

	void InvalidateHistory()
	{
		m_shadowHistValid = false;
		m_aoHistValid = false;
		m_reflHistValid = false;
		m_giHistValid = false;
		m_dynLightHistValid = false;
		m_sharcNeedsClear = true;
	}

	// Pre-allocates viewport-sized DXR/SVGF textures + refreshes live bindless material SRVs on the main thread
	bool PrepareFrame(u32 width, u32 height, u32 frameIndex = 0u);

	// Rebuilds per-frame dynamic TLAS (when r5_dxr_dynamic_tlas != 0) or selects static TLAS. Sorts the list nearest first
	void UpdateDynamicTLAS(std::vector<SDxrDynamicInstance>& dynInstances, u32 frameIndex);

	// Uploads active world-space dynamic lights for off-screen DXR hit-surface shading & SHARC
	void UpdateWorldLights(const SDxrWorldLightGPU* lights, u32 lightCount);

	// Latches live Atmospherics/weather environment cubemaps & calibrated linear irradiance for RT Sky + SHARC
	void SetEnvironmentLighting(
		const xrDX12::NativePass::SSrvBind& env0Bind,
		const xrDX12::NativePass::SSrvBind& env1Bind,
		float envWeight,
		const Fvector& envColorLin,
		const Fvector& ambColorLin,
		float skyRot);

	// Updates SHARC world-space radiance hash cache from live G-Buffer + 1/16th screen bounce rays
	bool DispatchSharcUpdate(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		u32 width,
		u32 height);

	// Traces area-light soft RayQuery shadows for shadowed dynamic point/spot lights and adds into rt_Accumulator
	// Adds lightRt (the unshadowed light) to accumRt with ray traced shadows on it
	bool DispatchRayTracedDynamicLights(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* lightRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SDxrWorldLightGPU* rtLights,
		u32 rtLightCount,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height);

	bool DispatchRayTracedShadows(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height,
		const xrDX12::NativePass::SSrvBind& contactBind = xrDX12::NativePass::SSrvBind::Null(),
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	bool DispatchRayTracedAO(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height,
		ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	bool DispatchRayTracedReflections(
		xrDX12::CDx12NativeTexture2D* hizTex,
		u32 hizMipCount,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* sceneRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const xrDX12::NativePass::SSrvBind& env0Bind,
		const xrDX12::NativePass::SSrvBind& env1Bind,
		xrDX12::CDx12RenderTarget* tonemapRt,
		const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb,
		const xrDX12::NativePass::SSrvBind& wgiClip0Bind,
		const xrDX12::NativePass::SSrvBind& wgiClip1Bind,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height);

	bool DispatchRayTracedGI(
		xrDX12::CDx12NativeTexture2D* hizTex,
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* accumRt,
		xrDX12::CDx12RenderTarget* mvRt,
		xrDX12::CDx12NativeTexture3D* stbnTex,
		const xrDX12::NativePass::SSrvBind& aoBind,
		const SR5ViewContext& vc,
		const Fmatrix& prevViewProj,
		bool prevValid,
		bool dlssRRActive,
		u32 width,
		u32 height);

	// Packs G-Buffer into Diffuse Albedo, Specular Albedo, and World Normal + Roughness for DLSS-RR
	bool DispatchDlssRRGuides(
		xrDX12::CDx12RenderTarget* posRt,
		xrDX12::CDx12RenderTarget* colRt,
		xrDX12::CDx12RenderTarget* mvRt,
		const Fmatrix& invView,
		u32 width,
		u32 height);

	bool IsReady() const { return m_asReady && m_shadersReady && m_activeTlasSrv.IsValid(); }
	bool HasShadowsThisFrame() const { return m_shadowsBuiltThisFrame && m_shadowOutTex.IsValid(); }
	bool HasAoThisFrame() const { return m_aoBuiltThisFrame && m_aoHistTex[m_aoCurIdx].IsValid(); }
	bool HasReflectionsThisFrame() const { return m_reflBuiltThisFrame && m_reflHistTex[m_reflCurIdx].IsValid(); }
	bool HasGiThisFrame() const { return m_giBuiltThisFrame && m_giHistTex[m_giCurIdx].IsValid(); }
	bool HasDynLightsThisFrame() const { return m_dynLightsBuiltThisFrame; }
	bool HasRrGuidesThisFrame() const { return m_rrGuidesBuiltThisFrame && m_rrDiffAlbedoTex.IsValid(); }
	bool IsAnyDxrPassActiveThisFrame() const
	{
		return m_shadowsBuiltThisFrame || m_aoBuiltThisFrame || m_reflBuiltThisFrame ||
			m_giBuiltThisFrame || m_dynLightsBuiltThisFrame;
	}

	xrDX12::NativePass::SSrvBind GetShadowSrvBind();
	xrDX12::NativePass::SSrvBind GetAoSrvBind();
	xrDX12::NativePass::SSrvBind GetReflSrvBind();
	xrDX12::NativePass::SSrvBind GetGiSrvBind();

	xrDX12::CDx12NativeTexture2D* GetReflHitDistTex() { return (m_reflBuiltThisFrame && m_reflHitDistTex.IsValid()) ? &m_reflHitDistTex : nullptr; }
	xrDX12::CDx12NativeTexture2D* GetRrDiffAlbedoTex() { return (m_rrGuidesBuiltThisFrame && m_rrDiffAlbedoTex.IsValid()) ? &m_rrDiffAlbedoTex : nullptr; }
	xrDX12::CDx12NativeTexture2D* GetRrSpecAlbedoTex() { return (m_rrGuidesBuiltThisFrame && m_rrSpecAlbedoTex.IsValid()) ? &m_rrSpecAlbedoTex : nullptr; }
	xrDX12::CDx12NativeTexture2D* GetRrNormRoughTex()  { return (m_rrGuidesBuiltThisFrame && m_rrNormRoughTex.IsValid())  ? &m_rrNormRoughTex  : nullptr; }

	void ResetFrameFlags()
	{
		m_shadowsBuiltThisFrame = false;
		m_aoBuiltThisFrame = false;
		m_reflBuiltThisFrame = false;
		m_giBuiltThisFrame = false;
		m_sharcUpdatedThisFrame = false;
		m_dynLightsBuiltThisFrame = false;
		m_rrGuidesBuiltThisFrame = false;
	}

	void GetTelemetry(
		bool& outReady,
		u32& outTriCount,
		uint64_t& outAsBytes,
		u32& outShadowDispatches,
		u32& outAoDispatches,
		u32* outReflDispatches = nullptr,
		u32* outGiDispatches = nullptr,
		u32* outSharcDispatches = nullptr,
		u32* outDynLightDispatches = nullptr,
		u32* outDynInstCount = nullptr,
		u32* outMatCount = nullptr) const;

	// Helper: packs a unit world-space normal into octahedral SNORM16x2
	static u32 PackOctNormal(const Fvector& n);

private:
	struct alignas(16) SDxrSceneCB
	{
		Fvector4 vWgiClip0Origin;
		Fvector4 vWgiClip0Extra;
		Fvector4 vWgiClip1Origin;
		Fvector4 vWgiClip1Extra;
		u32      vGeomIndices[4];
		u32      vCacheIndices[4];
		u32      vSceneFlags[4];
		Fvector4 vCamPosPad;
		Fvector4 vSunDirActive;
		Fvector4 vSunColorUnder;
		Fvector4 vHemiColorPad;
		u32      vEnvIndices[4];
		Fvector4 vEnvColorWeight;
		Fvector4 vAmbColorRot;
	};

	CDxrManagerDX12() = default;
	~CDxrManagerDX12() { Destroy(); }

	bool EnsureShaders();
	bool EnsureGuideShader();
	bool EnsureSizeResources(u32 width, u32 height, bool allowAllocate = true);
	bool EnsureGuideResources(u32 width, u32 height);
	bool EnsureSharcResources();
	bool EnsureDynamicTlasResources();

	// A skeleton posed on the GPU, with one shape for all its meshes
	struct SDxrSkin
	{
		const CKinematics*         skeleton = nullptr;
		std::vector<const void*>   meshData;  // Index data of each mesh, tells when the skeleton draws other meshes
		std::vector<u32>           meshVerts;
		std::vector<float>         pose;      // Bones as 3x4 matrices
		D3D12MA::VirtualAllocation vertAlloc{}, triAlloc{}, blasAlloc{};
		u64                        firstVert = 0, firstTri = 0, blasOffset = 0;
		u32                        vertCount = 0, triCount = 0;
		u32                        lastUsed = 0;
		u32                        refits = 0;
		bool                       built = false;
	};
	struct SDxrSkinCopy
	{
		xrDX12::CDx12NativeBuffer* dst;
		u64                        dstOffset;
		xrDX12::SUploadSlice       src;
	};
	bool EnsureSkinResources();
	void ReleaseSkin(SDxrSkin& skin);
	SDxrSkin* AcquireSkin(const SDxrDynamicInstance& di, u32 frameIndex, u32& uploadedVerts, std::vector<SDxrSkinCopy>& copies);
	void UpdateSkins(ID3D12GraphicsCommandList4* cmd, std::vector<SDxrDynamicInstance>& dynInstances, u32 frameIndex,
		std::vector<SDxrSkin*>& outSkins);
	void RefreshMaterialTable(ID3D12GraphicsCommandList* cmd, u32 frameSlot, u32 frameIndex);
	SDxrSceneCB BuildSceneCB(const SR5ViewContext& vc, const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb) const;

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_guideShaderAttempted = false;
	bool m_guideShaderReady = false;
	bool m_asReady = false;
	bool m_sharcReady = false;
	bool m_sharcNeedsClear = true;
	bool m_dynTlasReady = false;
	bool m_hasAlphaTest = false;
	bool m_activeAlphaTest = false;
	bool m_materialsDirty = true;

	bool m_shadowsBuiltThisFrame = false;
	bool m_aoBuiltThisFrame = false;
	bool m_reflBuiltThisFrame = false;
	bool m_giBuiltThisFrame = false;
	bool m_sharcUpdatedThisFrame = false;
	bool m_dynLightsBuiltThisFrame = false;
	bool m_rrGuidesBuiltThisFrame = false;

	bool m_shadowHistValid = false;
	bool m_aoHistValid = false;
	bool m_reflHistValid = false;
	bool m_giHistValid = false;
	bool m_dynLightHistValid = false;

	u32 m_shadowCurIdx = 0;
	u32 m_aoCurIdx = 0;
	u32 m_reflCurIdx = 0;
	u32 m_giCurIdx = 0;
	u32 m_dynLightCurIdx = 0;
	u32 m_lastMatRefreshFrame = u32(-1);
	u64 m_lastMatSrvVer = 0;

	Fvector m_prevCamPos{ 0.f, 0.f, 0.f };
	bool    m_prevCamPosValid = false;

	u32      m_width = 0;
	u32      m_height = 0;
	u32      m_halfW = 0;
	u32      m_halfH = 0;
	u32      m_guideW = 0;
	u32      m_guideH = 0;
	u32      m_triCount = 0;
	u32      m_worldLightCount = 0;
	u32      m_lastDynInstCount = 0;
	uint64_t m_asTotalBytes = 0;
	u32      m_shadowDispatches = 0;
	u32      m_aoDispatches = 0;
	u32      m_reflDispatches = 0;
	u32      m_giDispatches = 0;
	u32      m_sharcDispatches = 0;
	u32      m_dynLightDispatches = 0;

	// Acceleration structures (level + tree BLASes in one buffer, static/triple-buffered dynamic TLAS)
	Microsoft::WRL::ComPtr<ID3D12Resource> m_blasRes;
	std::vector<D3D12_RAYTRACING_INSTANCE_DESC> m_fixedInsts; // level and trees, first in every dynamic TLAS
	Microsoft::WRL::ComPtr<ID3D12Resource> m_tlasRes;
	xrDX12::SDescriptorIndex               m_tlasSrv{};
	xrDX12::SDescriptorIndex               m_activeTlasSrv{};

	Microsoft::WRL::ComPtr<ID3D12Resource> m_dynTlasRes[xrDX12::kMaxFramesInFlight];
	Microsoft::WRL::ComPtr<ID3D12Resource> m_dynTlasScratch[xrDX12::kMaxFramesInFlight];
	Microsoft::WRL::ComPtr<ID3D12Resource> m_dynTlasInstBuf[xrDX12::kMaxFramesInFlight];
	xrDX12::SDescriptorIndex               m_dynTlasSrv[xrDX12::kMaxFramesInFlight]{};

	// Posed skeletons. Their vertices, triangles and materials sit after the level's in the shared buffers
	std::vector<SDxrSkin>                          m_skins;
	Microsoft::WRL::ComPtr<D3D12MA::VirtualBlock>  m_skinVertBlock;
	Microsoft::WRL::ComPtr<D3D12MA::VirtualBlock>  m_skinTriBlock;
	Microsoft::WRL::ComPtr<D3D12MA::VirtualBlock>  m_skinBlasBlock;
	Microsoft::WRL::ComPtr<ID3D12Resource>         m_skinBlasRes;
	Microsoft::WRL::ComPtr<ID3D12Resource>         m_skinScratchRes;
	xrDX12::CDx12NativeBuffer                      m_skinRestBuf; // Rest pose, same layout as the posed vertices
	u32                                            m_skinFirstVert = 0;
	u32                                            m_skinFirstTri = 0;
	u32                                            m_skinFirstMat = 0;

	// Bindless hit-surface geometry + material + world-lights + SHARC buffers
	xrDX12::CDx12NativeBuffer     m_dxrVertsBuf;
	xrDX12::CDx12NativeBuffer     m_dxrIndicesBuf;
	xrDX12::CDx12NativeBuffer     m_dxrMaterialsBuf;
	xrDX12::CDx12NativeBuffer     m_worldLightsBuf;
	xrDX12::CDx12NativeBuffer     m_rtDynLightsBuf;
	xrDX12::CDx12NativeBuffer     m_sharcHashBuf;
	xrDX12::CDx12NativeBuffer     m_sharcAccumBuf;
	xrDX12::CDx12NativeBuffer     m_sharcResolvedBuf;
	std::vector<SDxrMaterialInit> m_materialsCpu;
	SDxrLevelGeometry             m_pendingGeometry;

	// SM 6.6 DXIL Inline RayQuery compute shaders & PSOs
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csSkin;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadows;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadowsTemporal;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csShadowsDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csAo;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csAoDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csRefl;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csReflResolve;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGi;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGiDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGiSpatial;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csGiApply;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csSharcUpdate;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csSharcResolve;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csSharcClear;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csDynLights;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csDynLightsDenoise;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csDynLightsApply;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csRrGuides;

	ID3D12PipelineState* m_psoSkin = nullptr;
	ID3D12PipelineState* m_psoShadows = nullptr;
	ID3D12PipelineState* m_psoShadowsTemporal = nullptr;
	ID3D12PipelineState* m_psoShadowsDenoise = nullptr;
	ID3D12PipelineState* m_psoAo = nullptr;
	ID3D12PipelineState* m_psoAoDenoise = nullptr;
	ID3D12PipelineState* m_psoRefl = nullptr;
	ID3D12PipelineState* m_psoReflResolve = nullptr;
	ID3D12PipelineState* m_psoGi = nullptr;
	ID3D12PipelineState* m_psoGiDenoise = nullptr;
	ID3D12PipelineState* m_psoGiSpatial = nullptr;
	ID3D12PipelineState* m_psoGiApply = nullptr;
	ID3D12PipelineState* m_psoSharcUpdate = nullptr;
	ID3D12PipelineState* m_psoSharcResolve = nullptr;
	ID3D12PipelineState* m_psoSharcClear = nullptr;
	ID3D12PipelineState* m_psoDynLights = nullptr;
	ID3D12PipelineState* m_psoDynLightsDenoise = nullptr;
	ID3D12PipelineState* m_psoDynLightsApply = nullptr;
	ID3D12PipelineState* m_psoRrGuides = nullptr;

	// Viewport-sized DXR outputs & SVGF ping-pong history buffers
	std::mutex                   m_resMutex;
	xrDX12::CDx12NativeTexture2D m_shadowRawTex;
	xrDX12::CDx12NativeTexture2D m_shadowHistTex[2];
	xrDX12::CDx12NativeTexture2D m_shadowOutTex;

	xrDX12::CDx12NativeTexture2D m_aoRawTex;
	xrDX12::CDx12NativeTexture2D m_aoHistTex[2];

	xrDX12::CDx12NativeTexture2D m_reflRawTex;
	xrDX12::CDx12NativeTexture2D m_reflMetaTex;
	xrDX12::CDx12NativeTexture2D m_reflHitDistTex;
	xrDX12::CDx12NativeTexture2D m_reflHistTex[2];

	xrDX12::CDx12NativeTexture2D m_giRawTex;
	xrDX12::CDx12NativeTexture2D m_giHistTex[2];

	xrDX12::CDx12NativeTexture2D m_dynLightRawTex;
	xrDX12::CDx12NativeTexture2D m_dynLightHistTex[2];

	// DLSS Ray Reconstruction guide buffers (allocated on demand even without DXR BLAS!)
	xrDX12::CDx12NativeTexture2D m_rrDiffAlbedoTex;
	xrDX12::CDx12NativeTexture2D m_rrSpecAlbedoTex;
	xrDX12::CDx12NativeTexture2D m_rrNormRoughTex;

	// Live Atmospherics/weather sky dome environment cubemaps & calibrated linear irradiance
	xrDX12::NativePass::SSrvBind m_liveEnv0Bind{};
	xrDX12::NativePass::SSrvBind m_liveEnv1Bind{};
	float   m_liveEnvWeight = 0.0f;
	Fvector m_liveEnvColorLin{ 0.35f, 0.35f, 0.35f };
	Fvector m_liveAmbColorLin{ 0.04f, 0.04f, 0.04f };
	float   m_liveSkyRot = 0.0f;
};

#endif // USE_DX12
