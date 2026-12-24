#pragma once

#if defined(USE_DX11)

#include <d3d11_4.h>
#include <vector>
#include "../xrRender/DetailManager.h"

// ============================================================================
// GPU-Driven Grass Compute Culler & Indirect Draw Emitter (CGpuGrassCuller)
// ============================================================================
// Runs native_grass_cull.cs on CDetailManager's 32-byte InstanceHW buffer:
//   - Per-tuft 6-plane frustum culling
//   - Camera/light distance fade + optional stochastic dithered thinning
//   - Conservative previous-frame Hi-Z occlusion culling on main view (zero pop-in)
//   - Compacts surviving instances & emits DrawIndexedInstancedIndirect args per bucket

struct SGrassBucketMetaGPU
{
	u32 srcBase;
	u32 srcCount;
	u32 dstBase;
	u32 indexCount;
	u32 startIndex;
	u32 baseVertex;
	u32 lod1Bucket;   // 0xFFFFFFFF if no LOD1, else companion LOD1 bucket index
	float lod1DistSq; // squared camera distance threshold for LOD1
};

class CGpuGrassCuller
{
public:
	static CGpuGrassCuller& Instance();

	void Destroy();

	// Dispatch GPU culling for the active grass render pass (main view, sun cascade, or SVP scope).
	// Returns true if GPU culling succeeded and indirect draw args / culled SRV are ready.
	bool Dispatch(
		ID3D11DeviceContext* ctx,
		ID3D11ShaderResourceView* srcInstanceSrv,
		u32 totalInstances,
		u32 instanceCap,
		const SGrassBucketMetaGPU* buckets,
		u32 bucketCount,
		u32 primaryBucketCount,
		const Fmatrix& viewProj,
		const Fvector& camPos,
		const Fvector4& fadeParams,
		ID3D11ShaderResourceView* prevHiZSrv,
		const Fmatrix& prevView,
		const Fmatrix& prevProj,
		const Fmatrix& prevViewProj,
		u32 hizWidth,
		u32 hizHeight,
		u32 hizMipCount,
		bool enableHiZ,
		bool enableDitherThinning,
		bool forceLod1);

	void ResetResidentPool();
	bool UploadResidentBlocks(
		ID3D11DeviceContext* ctx,
		const CDetailManager::SResidentBlockUpload* uploads,
		u32 uploadCount,
		u32 requiredBlockCount,
		xr_vector<CDetailManager::SResidentBlockUpload>* failedOut = nullptr);

	bool DispatchResident(
		ID3D11DeviceContext* ctx,
		const CDetailManager::SResidentActiveBlock* activeBlocks,
		u32 activeBlockCount,
		const u32* bucketLookup,
		u32 nObj,
		const float* objRadii,
		u32 dstInstanceCap,
		const SGrassBucketMetaGPU* buckets,
		u32 bucketCount,
		u32 primaryBucketCount,
		const Fmatrix& viewProj,
		const Fvector& camPos,
		const Fvector4& fadeParams,
		const Fvector4& ssaParams,
		bool noScale,
		ID3D11ShaderResourceView* prevHiZSrv,
		const Fmatrix& prevView,
		const Fmatrix& prevProj,
		const Fmatrix& prevViewProj,
		u32 hizWidth,
		u32 hizHeight,
		u32 hizMipCount,
		bool enableHiZ,
		bool enableDitherThinning,
		bool forceLod1);

	void EndPass() { m_active = false; }

	bool IsActive() const { return m_active && m_culledSrv != nullptr && m_indirectArgsBuf != nullptr; }
	ID3D11ShaderResourceView* GetCulledSRV() const { return m_culledSrv; }
	ID3D11Buffer* GetIndirectArgsBuffer() const { return m_indirectArgsBuf; }
	u32 GetBucketByteOffset(u32 bucketIdx) const { return bucketIdx * 20u; }

private:
	CGpuGrassCuller() = default;
	~CGpuGrassCuller() { Destroy(); }

	struct SGrassCullCB
	{
		Fmatrix mViewProj;
		Fmatrix mPrevView;
		Fmatrix mPrevViewProj;
		Fvector4 vFrustumPlanes[6];
		Fvector4 vCameraPos;
		Fvector4 vFadeParams;
		Fvector4 vHiZParams;
		Fvector4 vPrevProjScale;
		u32 vCounts[4];
		Fvector4 vSsaParams;
		u32 vResidentParams[4];
	};

	bool EnsureShaders();
	bool EnsureBuffers(u32 instanceCap, u32 bucketCount);
	bool EnsureResidentPoolBuffers(ID3D11DeviceContext* ctx, u32 requiredBlockCount);
	bool EnsureResidentDynamicBuffers(u32 activeBlockCount, u32 nObj);
	static void ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6]);

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_active = false;

	u32 m_instanceCap = 0;
	u32 m_bucketCap = 0;
	u32 m_poolBlockCap = 0;
	u32 m_activeBlockCap = 0;
	u32 m_lookupCap = 0;
	u32 m_objRadiiCap = 0;

	ID3D11ComputeShader* m_csClearArgs = nullptr;
	ID3D11ComputeShader* m_csCullGrass = nullptr;
	ID3D11ComputeShader* m_csCullGrassResident = nullptr;
	ID3D11Buffer* m_cb = nullptr;

	ID3D11Buffer* m_culledBuf = nullptr;
	ID3D11ShaderResourceView* m_culledSrv = nullptr;
	ID3D11UnorderedAccessView* m_culledUav = nullptr;

	ID3D11Buffer* m_indirectArgsBuf = nullptr;
	ID3D11UnorderedAccessView* m_indirectArgsUav = nullptr;

	ID3D11Buffer* m_bucketMetaBuf = nullptr;
	ID3D11ShaderResourceView* m_bucketMetaSrv = nullptr;

	// Persistent GPU-resident 64-instance slot pool
	ID3D11Buffer* m_poolInstBuf = nullptr;
	ID3D11ShaderResourceView* m_poolInstSrv = nullptr;
	ID3D11Buffer* m_poolMetaBuf = nullptr;
	ID3D11ShaderResourceView* m_poolMetaSrv = nullptr;

	// Small dynamic per-frame resident dispatch metadata
	ID3D11Buffer* m_activeBlocksBuf = nullptr;
	ID3D11ShaderResourceView* m_activeBlocksSrv = nullptr;
	ID3D11Buffer* m_bucketLookupBuf = nullptr;
	ID3D11ShaderResourceView* m_bucketLookupSrv = nullptr;
	ID3D11Buffer* m_objRadiiBuf = nullptr;
	ID3D11ShaderResourceView* m_objRadiiSrv = nullptr;

	// Reusable scratch buffers for coalesced multi-block resident uploads
	xr_vector<CDetailManager::InstanceHW> m_uploadInstScratch;
	xr_vector<u32> m_uploadMetaScratch;
};

#endif // USE_DX11
