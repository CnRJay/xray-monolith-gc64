#pragma once

#if defined(USE_DX12)

#include "../xrRenderDX12/dx12_native_rhi.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_rt.h"
#include "../xrRender/SH_Texture.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

class dxRender_Visual;

// Main color texture of a visual, null if it has none
ref_texture ResolveVisualBaseTexture(const dxRender_Visual* fv);

// ============================================================================
// Native DX12 Static Level Meshlet Pipeline (CMeshletManagerDX12)
// ============================================================================
// Tier 1 (SM 6.6 Bindless Hardware Mesh Shaders — AS/MS via DXC):
//   Packs opaque static level geometry into <= 64-vertex / <= 126-triangle
//   meshlets with bounding spheres & normal cones. Renders all opaque static
//   shadow cascade geometry in a single DispatchMesh() call using as_6_6
//   (Wave-compacted frustum + cone cull) + ms_6_6 + ResourceDescriptorHeap[].
//
// Tier 2 (Universal DX12 Compute Cluster Culler + ExecuteIndirect):
//   Culls 128-triangle static level meshlets (frustum + normal-cone + prev-Hi-Z)
//   into a raw R32_UINT culled Index Buffer + DrawIndexedInstancedIndirect args
//   for G-Buffer static geometry and fallback shadow cascades.

class CMeshletManagerDX12
{
public:
	static constexpr u32 MAX_TRIS_PER_MESHLET = 128u;
	static constexpr u32 HW_MAX_VERTS_PER_MESHLET = 64u;
	static constexpr u32 HW_MAX_TRIS_PER_MESHLET = 126u;
	static constexpr u32 MIN_TRIS_FOR_MESHLETS = 256u;
	static constexpr u32 MAX_TOTAL_INDICES = 16u * 1024u * 1024u;

	static CMeshletManagerDX12& Instance();

	void BeginLevelCapture();
	void CaptureVB(u32 vbId, const D3DVERTEXELEMENT9* dcl, const BYTE* data, u32 vCount, u32 vStride);
	void CaptureIB(u32 ibId, const u16* data, u32 iCount);

	void BuildFromVisuals(
		const xr_vector<dxRender_Visual*>& visuals,
		const xr_vector<ID3DVertexBuffer*>& nVB,
		const xr_vector<ID3DIndexBuffer*>& nIB);

	void UnloadLevel();
	void Destroy();

	// Tier 1: Hardware AS/MS Mesh Shader shadow cascade dispatch (returns true if HW mesh shaders rendered opaque statics)
	bool DispatchShadowMeshShaders(
		xrDX12::CDx12RenderTarget* smapRt,
		const Fmatrix& viewProj,
		const Fvector& camPos,
		const Fvector& lightDir,
		bool enableConeCull);

	// Tier 1: Hardware AS/MS Mesh Shader Main G-Buffer depth Z-prepass (Early-Z overdraw rejection while keeping 100% mod PS compat)
	bool DispatchGBufferZPrepassMeshShaders(
		ID3DDepthStencilView* depthDsv,
		u32 width,
		u32 height,
		const Fmatrix& viewProj,
		const Fvector& camPos,
		const xrDX12::NativePass::SSrvBind& prevHiZBind,
		const Fmatrix& prevView,
		const Fmatrix& prevProj,
		const Fmatrix& prevViewProj,
		u32 hizWidth,
		u32 hizHeight,
		u32 hizMipCount,
		bool enableHiZ,
		bool enableConeCull);

	// Tier 2: Universal DX12 Compute Cluster Culler + ExecuteIndirect (G-Buffer & shadow fallback)
	bool DispatchCull(
		const Fmatrix& viewProj,
		const Fvector& camPos,
		bool isOrtho,
		const Fvector& lightDir,
		const xrDX12::NativePass::SSrvBind& prevHiZBind,
		const Fmatrix& prevView,
		const Fmatrix& prevProj,
		const Fmatrix& prevViewProj,
		u32 hizWidth,
		u32 hizHeight,
		u32 hizMipCount,
		bool enableHiZ,
		bool enableConeCull);

	void EndCullPass()
	{
		m_cullActive = false;
		m_hwShadowActive = false;
	}

	bool IsReady() const { return m_levelReady; }
	bool IsCullActive() const { return m_cullActive && m_culledIB.IsValid() && m_indirectArgsBuf.IsValid(); }
	bool IsHwShadowActive() const { return m_hwShadowActive; }
	bool IsHwMeshShadersReady() const { return m_hwShadersReady && m_hwMeshletCount > 0; }

	ID3D12Resource* GetCulledIBResource() const { return m_culledIB.GetResource(); }
	u32             GetCulledIBByteSize() const { return static_cast<u32>(m_culledIB.GetSizeBytes()); }
	ID3D12Resource* GetIndirectArgsResource() const { return m_indirectArgsBuf.GetResource(); }
	u32             GetVisualArgsByteOffset(u32 visualId) const { return visualId * 20u; }

	void RecordIndirectBatch(u32 mergedDrawCount)
	{
		++m_indirectBatchesSubmitted;
		m_indirectDrawsMerged += mergedDrawCount;
	}

	void RequestDumpStats() { m_dumpRequested.store(true, std::memory_order_release); }
	void DumpStats();
	void GetTelemetry(
		u32& outMeshlets, u32& outHwMeshlets, u32& outVisuals, bool& outHwReady, u32& outHwDispatches,
		u32* outZPrepassDispatches = nullptr, u32* outIndirectBatches = nullptr, u32* outIndirectMerged = nullptr) const
	{
		outMeshlets = m_meshletCount;
		outHwMeshlets = m_hwMeshletCount;
		outVisuals = m_visualCount;
		outHwReady = IsHwMeshShadersReady();
		outHwDispatches = m_hwMeshDispatchCount;
		if (outZPrepassDispatches) *outZPrepassDispatches = m_hwZPrepassDispatchCount;
		if (outIndirectBatches) *outIndirectBatches = m_indirectBatchesSubmitted;
		if (outIndirectMerged) *outIndirectMerged = m_indirectDrawsMerged;
	}

private:
	CMeshletManagerDX12() = default;
	~CMeshletManagerDX12() { Destroy(); }

	struct SMeshletGPU
	{
		Fvector4 boundSphere;
		Fvector4 coneAxisCutoff;
		u32      ranges[4]; // srcIndexOffset, indexCount, visualId, outIndexBase
	};

	struct SVisualMetaGPU
	{
		u32 outIndexBase;
		u32 maxIndexCount;
		u32 baseVertex;
		u32 pad;
	};

	struct SHwMeshletGPU
	{
		Fvector4 boundSphere;
		Fvector4 coneAxisCutoff;
		u32      packed[4]; // vertOffset, primOffset, vertCount, triCount
	};

	struct SMeshletCullCB
	{
		Fmatrix  mViewProj;
		Fmatrix  mPrevView;
		Fmatrix  mPrevViewProj;
		Fvector4 vFrustumPlanes[6];
		Fvector4 vCameraPos;
		Fvector4 vLightDir;
		Fvector4 vHiZParams;
		Fvector4 vPrevProjScale;
		u32      vCounts[4];
	};

	struct SHwMeshPassCB
	{
		Fmatrix  mViewProj;
		Fmatrix  mPrevView;
		Fmatrix  mPrevViewProj;
		Fvector4 vFrustumPlanes[6];
		Fvector4 vCameraPos;
		Fvector4 vLightDir;
		Fvector4 vHiZParams;
		Fvector4 vPrevProjScale;
	};

	bool EnsureShaders();
	bool EnsureHwMeshShaders();
	void FreeCaptureData();
	static void ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6]);

	std::vector<std::vector<Fvector>>  m_capPositions;
	std::vector<std::vector<Fvector2>> m_capUVs;
	std::vector<std::vector<u16>>      m_capIndices;

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_hwShadersAttempted = false;
	bool m_hwShadersReady = false;
	bool m_levelReady = false;
	bool m_cullActive = false;
	bool m_hwShadowActive = false;
	std::atomic<bool> m_dumpRequested{ false };

	u32 m_meshletCount = 0;
	u32 m_hwMeshletCount = 0;
	u32 m_visualCount = 0;
	u32 m_totalIndices = 0;
	u32 m_buildTimeMs = 0;
	u32 m_hwMeshDispatchCount = 0;
	u32 m_hwZPrepassDispatchCount = 0;
	u32 m_indirectBatchesSubmitted = 0;
	u32 m_indirectDrawsMerged = 0;

	// Tier 2 CS Cull Shaders (FXC SM 5.0 or DXC SM 6.6)
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csClearArgs;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csCullMeshlets;

	// Tier 1 Hardware Mesh Shaders (DXC SM 6.6 as_6_6 + ms_6_6)
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_asShadow;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_msShadow;

	// Tier 2 Level Buffers
	xrDX12::CDx12NativeBuffer m_meshletBuf;
	xrDX12::CDx12NativeBuffer m_srcIndicesBuf;
	xrDX12::CDx12NativeBuffer m_visualMetaBuf;
	xrDX12::CDx12NativeBuffer m_culledIB;
	xrDX12::CDx12NativeBuffer m_indirectArgsBuf;

	// Tier 1 Hardware Mesh Shader Buffers (SM 6.6 Bindless ResourceDescriptorHeap[])
	xrDX12::CDx12NativeBuffer m_hwMeshletBuf;
	xrDX12::CDx12NativeBuffer m_hwPositionsBuf;
	xrDX12::CDx12NativeBuffer m_hwVertIndicesBuf;
	xrDX12::CDx12NativeBuffer m_hwPrimIndicesBuf;
};

#endif // USE_DX12
