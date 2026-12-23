#pragma once

#if defined(USE_DX11)

#include <d3d11_4.h>
#include <atomic>
#include <unordered_map>
#include <vector>

class dxRender_Visual;

// ============================================================================
// Static Level Meshlet Builder & DX11 Compute Cluster Culler (CMeshletManager)
// ============================================================================
// Splits large static level.geom Fvisual chunks (>= 256 tris) into 128-triangle
// spatially coherent meshlets via meshoptimizer + bounding spheres + normal cones.
// On DX11: computes frustum + backface-cone + conservative prev-frame Hi-Z culling
// into a raw R32_UINT hardware Index Buffer + DrawIndexedInstancedIndirect args.
// On DX12: the exact same meshlet data feeds Hardware Mesh Shaders (AS/MS) 1:1.

class CMeshletManager
{
	struct Ivector2_s16 { s16 x, y; };

public:
	static constexpr u32 MAX_TRIS_PER_MESHLET = 128u;
	static constexpr u32 MIN_TRIS_FOR_MESHLETS = 256u;
	static constexpr u32 MAX_TOTAL_INDICES = 16u * 1024u * 1024u; // 64 MB R32_UINT culled IB cap

	static CMeshletManager& Instance();

	// Load-time capture of static level VB positions & 16-bit IB data (freed right after BuildFromVisuals)
	void BeginLevelCapture();
	void CaptureVB(u32 vbId, const D3DVERTEXELEMENT9* dcl, const BYTE* data, u32 vCount, u32 vStride);
	void CaptureIB(u32 ibId, const u16* data, u32 iCount);

	// Parallel TBB meshlet build across all qualifying static MT_NORMAL Fvisuals
	void BuildFromVisuals(
		const xr_vector<dxRender_Visual*>& visuals,
		const xr_vector<ID3DVertexBuffer*>& nVB,
		const xr_vector<ID3DIndexBuffer*>& nIB);

	// Free level-specific GPU buffers (called on CRender::level_Unload)
	void UnloadLevel();

	// Full teardown including shaders (called on OnDeviceDestroy)
	void Destroy();

	// Dispatch GPU cluster culling before static G-Buffer draw
	bool DispatchCull(
		ID3D11DeviceContext* ctx,
		const Fmatrix& viewProj,
		const Fvector& camPos,
		bool isOrtho,
		const Fvector& lightDir,
		ID3D11ShaderResourceView* prevHiZSrv,
		const Fmatrix& prevView,
		const Fmatrix& prevProj,
		const Fmatrix& prevViewProj,
		u32 hizWidth,
		u32 hizHeight,
		u32 hizMipCount,
		bool enableHiZ,
		bool enableConeCull);

	void EndCullPass() { m_cullActive = false; }

	bool IsReady() const { return m_levelReady; }
	bool IsCullActive() const { return m_cullActive && m_culledIB != nullptr && m_indirectArgsBuf != nullptr; }
	ID3D11Buffer* GetCulledIB() const { return m_culledIB; }
	ID3D11Buffer* GetIndirectArgsBuffer() const { return m_indirectArgsBuf; }
	u32 GetVisualArgsByteOffset(u32 visualId) const { return visualId * 20u; }

	// Thread-safe console stats trigger (`r4_meshlets_dump`) — executes readback on Render Thread
	void RequestDumpStats() { m_dumpRequested.store(true, std::memory_order_release); }
	void DumpStats(ID3D11DeviceContext* ctx);

private:
	CMeshletManager() = default;
	~CMeshletManager() { Destroy(); }

	struct SMeshletGPU
	{
		Fvector4 boundSphere;    // xyz = center, w = radius
		Fvector4 coneAxisCutoff; // xyz = outward normal axis, w = sin(halfAngle) (>= 1.0 disables backface cull)
		u32 ranges[4];           // [0]=srcIndexOffset, [1]=indexCount, [2]=visualId, [3]=outIndexBase
	};

	struct SVisualMetaGPU
	{
		u32 outIndexBase;
		u32 maxIndexCount;
		u32 baseVertex;
		u32 pad;
	};

	struct SMeshletCullCB
	{
		Fmatrix mViewProj;
		Fmatrix mPrevView;
		Fmatrix mPrevViewProj;
		Fvector4 vFrustumPlanes[6];
		Fvector4 vCameraPos;
		Fvector4 vLightDir;
		Fvector4 vHiZParams;
		Fvector4 vPrevProjScale;
		u32 vCounts[4];
	};

	bool EnsureShaders();
	void FreeCaptureData();
	void MeasureVisuals(const xr_vector<dxRender_Visual*>& visuals, const std::unordered_map<ID3DVertexBuffer*, u32>& vbLookup,
		const std::unordered_map<ID3DIndexBuffer*, u32>& ibLookup);
	static void ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6]);

	// Temporary load-time CPU copies of level.geom positions & indices
	std::vector<std::vector<Fvector>> m_capPositions;
	std::vector<std::vector<u16>> m_capIndices;
	std::vector<std::vector<Ivector2_s16>> m_capUVs;

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_levelReady = false;
	bool m_cullActive = false;
	std::atomic<bool> m_dumpRequested{ false };

	u32 m_meshletCount = 0;
	u32 m_visualCount = 0;
	u32 m_totalIndices = 0;
	u32 m_buildTimeMs = 0;

	ID3D11ComputeShader* m_csClearArgs = nullptr;
	ID3D11ComputeShader* m_csCullMeshlets = nullptr;
	ID3D11Buffer* m_cb = nullptr;

	// Immutable level-resident meshlet & source-index buffers
	ID3D11Buffer* m_meshletBuf = nullptr;
	ID3D11ShaderResourceView* m_meshletSrv = nullptr;

	ID3D11Buffer* m_srcIndicesBuf = nullptr;
	ID3D11ShaderResourceView* m_srcIndicesSrv = nullptr;

	ID3D11Buffer* m_visualMetaBuf = nullptr;
	ID3D11ShaderResourceView* m_visualMetaSrv = nullptr;

	// Dynamic GPU-written culled 32-bit Index Buffer & Indirect Draw Args
	ID3D11Buffer* m_culledIB = nullptr;
	ID3D11UnorderedAccessView* m_culledIBUav = nullptr;

	ID3D11Buffer* m_indirectArgsBuf = nullptr;
	ID3D11UnorderedAccessView* m_indirectArgsUav = nullptr;
};

#endif // USE_DX11
