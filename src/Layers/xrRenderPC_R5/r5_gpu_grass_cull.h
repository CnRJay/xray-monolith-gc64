#pragma once

#if defined(USE_DX12)

#include "../xrRenderDX12/dx12_native_rhi.h"
#include <memory>

// ============================================================================
// xrRenderPC_R5 — DX12 GPU-Driven Grass Compute Culler & Indirect Draw Emitter
// ============================================================================
// 1:1 port of R4 CGpuGrassCuller running native_grass_cull.cs on CDetailManager's
// 32-byte InstanceHW StructuredBuffer:
//   - Per-tuft 6-plane frustum culling
//   - Camera/light distance fade + optional stochastic dithered thinning
//   - Conservative previous-frame Hi-Z occlusion culling on main view
//   - Compacts surviving instances & emits D3D12 ExecuteIndirect args per bucket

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

	bool Dispatch(
		xrDX12::CDx12NativeBuffer& srcInstanceBuf,
		u32 totalInstances,
		u32 instanceCap,
		const SGrassBucketMetaGPU* buckets,
		u32 bucketCount,
		u32 primaryBucketCount,
		const Fmatrix& viewProj,
		const Fvector& camPos,
		const Fvector4& fadeParams,
		const xrDX12::NativePass::SSrvBind& prevHiZBind,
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

	bool IsActive() const { return m_active && m_culledBuf.IsValid() && m_indirectArgsBuf.IsValid(); }
	xrDX12::SDescriptorIndex GetCulledSRV() const { return m_culledBuf.GetSrv(); }
	ID3D12Resource* GetIndirectArgsBuffer() const { return m_indirectArgsBuf.GetResource(); }
	u32 GetBucketByteOffset(u32 bucketIdx) const { return bucketIdx * 20u; }

private:
	CGpuGrassCuller() = default;
	~CGpuGrassCuller() { Destroy(); }

	struct alignas(16) SGrassCullCB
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
	};

	bool EnsureShaders();
	bool EnsureBuffers(u32 instanceCap, u32 bucketCount);
	static void ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6]);

	bool m_shadersAttempted = false;
	bool m_shadersReady = false;
	bool m_active = false;

	u32 m_instanceCap = 0;
	u32 m_bucketCap = 0;

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csClearArgs;
	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csCullGrass;

	xrDX12::CDx12NativeBuffer m_culledBuf;
	xrDX12::CDx12NativeBuffer m_indirectArgsBuf;
	xrDX12::CDx12NativeBuffer m_bucketMetaBuf;
};

#endif // USE_DX12
