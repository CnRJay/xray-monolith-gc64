#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_gpu_grass_cull.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRender/xrRender_console.h"
#include "../xrRender/DetailManager.h"

#include <algorithm>
#include <cstring>

CGpuGrassCuller& CGpuGrassCuller::Instance()
{
	static CGpuGrassCuller s_instance;
	return s_instance;
}

void CGpuGrassCuller::Destroy()
{
	m_csClearArgs.reset();
	m_csCullGrass.reset();
	m_culledBuf.Destroy();
	m_indirectArgsBuf.Destroy();
	m_bucketMetaBuf.Destroy();
	m_shadersAttempted = false;
	m_shadersReady = false;
	m_active = false;
	m_instanceCap = 0;
	m_bucketCap = 0;
}

bool CGpuGrassCuller::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted)
		return false;
	m_shadersAttempted = true;

	m_csClearArgs = xrDX12::NativePass::CompileShader(
		"native_grass_cull.cs", xrDX12::EShaderStage::Compute, nullptr, 0, "CSClearArgs");
	m_csCullGrass = xrDX12::NativePass::CompileShader(
		"native_grass_cull.cs", xrDX12::EShaderStage::Compute, nullptr, 0, "CSCullGrass");

	if (!m_csClearArgs || !m_csCullGrass)
	{
		m_csClearArgs.reset();
		m_csCullGrass.reset();
		return false;
	}

	m_shadersReady = true;
	Msg("* [DX12 GpuGrassCull] Native DX12 Compute Frustum + Hi-Z Indirect Grass Culler initialized.");
	return true;
}

bool CGpuGrassCuller::EnsureBuffers(u32 instanceCap, u32 bucketCount)
{
	if (instanceCap > m_instanceCap)
	{
		const u32 newCap = std::max(instanceCap, 65536u);
		if (!m_culledBuf.CreateStructured("R5_GrassCulledInstances", newCap, CDetailManager::hw_InstanceStride, true))
			return false;
		m_instanceCap = newCap;
	}

	if (bucketCount > m_bucketCap)
	{
		const u32 newBuckets = std::max(bucketCount, 128u);
		if (!m_indirectArgsBuf.CreateRaw("R5_GrassIndirectArgs", newBuckets * 20u, true))
			return false;
		if (!m_bucketMetaBuf.CreateStructured("R5_GrassBucketMeta", newBuckets, sizeof(SGrassBucketMetaGPU), false))
			return false;
		m_bucketCap = newBuckets;
	}

	return true;
}

void CGpuGrassCuller::ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6])
{
	outPlanes[0].set(vp._14 + vp._11, vp._24 + vp._21, vp._34 + vp._31, vp._44 + vp._41);
	outPlanes[1].set(vp._14 - vp._11, vp._24 - vp._21, vp._34 - vp._31, vp._44 - vp._41);
	outPlanes[2].set(vp._14 + vp._12, vp._24 + vp._22, vp._34 + vp._32, vp._44 + vp._42);
	outPlanes[3].set(vp._14 - vp._12, vp._24 - vp._22, vp._34 - vp._32, vp._44 - vp._42);
	outPlanes[4].set(vp._13,          vp._23,          vp._33,          vp._43);
	outPlanes[5].set(vp._14 - vp._13, vp._24 - vp._23, vp._34 - vp._33, vp._44 - vp._43);

	for (int i = 0; i < 6; ++i)
	{
		const float len = _sqrt(outPlanes[i].x * outPlanes[i].x + outPlanes[i].y * outPlanes[i].y + outPlanes[i].z * outPlanes[i].z);
		if (len > 1e-6f)
		{
			const float inv = 1.0f / len;
			outPlanes[i].x *= inv;
			outPlanes[i].y *= inv;
			outPlanes[i].z *= inv;
			outPlanes[i].w *= inv;
		}
	}
}

bool CGpuGrassCuller::Dispatch(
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
	bool forceLod1)
{
	m_active = false;
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!dev.IsFrameActive() || !cmd || !srcInstanceBuf.IsValid() || totalInstances == 0 || !buckets || bucketCount == 0 || primaryBucketCount == 0)
		return false;

	if (!EnsureShaders() || !EnsureBuffers(instanceCap, bucketCount))
		return false;

	PIX_EVENT(GRASS_CULL);

	const uint32_t frameSlot = dev.GetFrameIndex();
	if (!m_bucketMetaBuf.UploadData(cmd, frameSlot, buckets, uint64_t(bucketCount) * sizeof(SGrassBucketMetaGPU)))
		return false;

	SGrassCullCB cb{};
	cb.mViewProj = viewProj;
	cb.mPrevView = prevView;
	cb.mPrevViewProj = prevViewProj;
	ExtractFrustumPlanes(viewProj, cb.vFrustumPlanes);
	cb.vCameraPos.set(camPos.x, camPos.y, camPos.z, 0.0f);
	cb.vFadeParams = fadeParams;
	const bool useHiZ = (enableHiZ && prevHiZBind.srv.IsValid() && hizWidth > 0 && hizHeight > 0 && hizMipCount > 0);
	cb.vHiZParams.set(float(hizWidth), float(hizHeight), float(hizMipCount > 0 ? (hizMipCount - 1u) : 0u), useHiZ ? 1.0f : 0.0f);
	cb.vPrevProjScale.set(_abs(prevProj._11), _abs(prevProj._22), prevProj._31, prevProj._32);
	cb.vCounts[0] = totalInstances;
	cb.vCounts[1] = bucketCount;
	cb.vCounts[2] = (enableDitherThinning ? 1u : 0u) | (forceLod1 ? 2u : 0u);
	cb.vCounts[3] = primaryBucketCount;

	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));
	if (!cbSlice.IsValid())
		return false;

	const xrDX12::NativePass::SSrvBind srvs[3] = {
		xrDX12::NativePass::SSrvBind::FromBuffer(srcInstanceBuf),
		xrDX12::NativePass::SSrvBind::FromBuffer(m_bucketMetaBuf),
		useHiZ ? prevHiZBind : xrDX12::NativePass::SSrvBind::Null()
	};
	const xrDX12::NativePass::SUavBind uavs[2] = {
		xrDX12::NativePass::SUavBind::FromBuffer(m_culledBuf),
		xrDX12::NativePass::SUavBind::FromBuffer(m_indirectArgsBuf)
	};

	// Pass 1: Clear indirect args (sets IndexCount, StartIndex, BaseVertex, InstanceCount = 0)
	xrDX12::NativePass::DispatchCS(
		m_csClearArgs.get(), cbSlice, {},
		srvs, 3, uavs, 2, nullptr, 0,
		(bucketCount + 63u) / 64u, 1u, 1u);

	// Pass 2: Parallel per-instance frustum + distance + dither + Hi-Z cull & compact
	xrDX12::NativePass::DispatchCS(
		m_csCullGrass.get(), cbSlice, {},
		srvs, 3, uavs, 2, nullptr, 0,
		(totalInstances + 63u) / 64u, 1u, 1u);

	// Transition outputs for graphics VS (t3) and ExecuteIndirect consumption
	m_culledBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	m_indirectArgsBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);

	// Restore RCache dirty state so subsequent grass draws cleanly rebind VS/PS/IA/RT
	xrDX12::NativePass::ResetRCacheAfterNativePass();

	m_active = true;
	return true;
}

#endif // USE_DX12
