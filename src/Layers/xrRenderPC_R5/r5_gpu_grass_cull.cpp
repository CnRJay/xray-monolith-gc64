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
	m_csCullGrassResident.reset();
	m_culledBuf.Destroy();
	m_indirectArgsBuf.Destroy();
	m_bucketMetaBuf.Destroy();
	ResetResidentPool();
	m_activeBlocksBuf.Destroy();
	m_bucketLookupBuf.Destroy();
	m_objRadiiBuf.Destroy();
	m_shadersAttempted = false;
	m_shadersReady = false;
	m_active = false;
	m_instanceCap = 0;
	m_bucketCap = 0;
	m_activeBlockCap = 0;
	m_lookupCap = 0;
	m_objRadiiCap = 0;
}

void CGpuGrassCuller::ResetResidentPool()
{
	if (m_poolInstBuf)
	{
		m_poolInstBuf->Destroy();
		m_poolInstBuf.reset();
	}
	if (m_poolMetaBuf)
	{
		m_poolMetaBuf->Destroy();
		m_poolMetaBuf.reset();
	}
	m_poolBlockCap = 0;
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
	m_csCullGrassResident = xrDX12::NativePass::CompileShader(
		"native_grass_cull.cs", xrDX12::EShaderStage::Compute, nullptr, 0, "CSCullGrassResident");

	if (!m_csClearArgs || !m_csCullGrass || !m_csCullGrassResident)
	{
		m_csClearArgs.reset();
		m_csCullGrass.reset();
		m_csCullGrassResident.reset();
		return false;
	}

	m_shadersReady = true;
	Msg("* [DX12 GpuGrassCull] Native DX12 Compute Frustum + Hi-Z Indirect Grass Culler initialized.");
	return true;
}

bool CGpuGrassCuller::EnsureBuffers(u32 instanceCap, u32 bucketCount)
{
	if (instanceCap > m_instanceCap || !m_culledBuf.IsValid())
	{
		m_instanceCap = 0;
		const u32 newCap = std::max(instanceCap, 65536u);
		if (!m_culledBuf.CreateStructured("R5_GrassCulledInstances", newCap, CDetailManager::hw_InstanceStride, true))
			return false;
		m_instanceCap = newCap;
	}

	if (bucketCount > m_bucketCap || !m_indirectArgsBuf.IsValid() || !m_bucketMetaBuf.IsValid())
	{
		m_bucketCap = 0;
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

bool CGpuGrassCuller::EnsureResidentPoolBuffers(ID3D12GraphicsCommandList* cmd, u32 requiredBlockCount)
{
	if (!cmd || requiredBlockCount == 0)
		return m_poolInstBuf && m_poolInstBuf->IsValid() && m_poolMetaBuf && m_poolMetaBuf->IsValid();

	if (requiredBlockCount <= m_poolBlockCap && m_poolInstBuf && m_poolInstBuf->IsValid() &&
		m_poolMetaBuf && m_poolMetaBuf->IsValid())
		return true;

	u32 newBlockCap = std::max(m_poolBlockCap ? m_poolBlockCap * 2u : 4096u, requiredBlockCount);
	newBlockCap = std::min<u32>(newBlockCap, CDetailManager::kMaxResidentBlocks);
	if (requiredBlockCount > newBlockCap)
		return false;

	const u32 elemCount = newBlockCap * CDetailManager::kResidentBlockSize;
	auto newInst = std::make_unique<xrDX12::CDx12NativeBuffer>();
	auto newMeta = std::make_unique<xrDX12::CDx12NativeBuffer>();
	if (!newInst->CreateStructured("R5_GrassResidentPoolInst", elemCount, CDetailManager::hw_InstanceStride, false) ||
		!newMeta->CreateStructured("R5_GrassResidentPoolMeta", elemCount, sizeof(u32), false))
	{
		newInst->Destroy();
		newMeta->Destroy();
		return false;
	}

	if (m_poolInstBuf && m_poolInstBuf->IsValid() && m_poolMetaBuf && m_poolMetaBuf->IsValid() && m_poolBlockCap > 0)
	{
		const u64 oldElems = u64(m_poolBlockCap) * CDetailManager::kResidentBlockSize;
		m_poolInstBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_SOURCE);
		m_poolMetaBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_SOURCE);
		newInst->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		newMeta->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		xrDX12::CDx12Device::Instance().FlushBarriers(cmd);

		cmd->CopyBufferRegion(newInst->GetResource(), 0, m_poolInstBuf->GetResource(), 0,
			oldElems * CDetailManager::hw_InstanceStride);
		cmd->CopyBufferRegion(newMeta->GetResource(), 0, m_poolMetaBuf->GetResource(), 0,
			oldElems * sizeof(u32));
	}

	if (m_poolInstBuf) m_poolInstBuf->Destroy();
	if (m_poolMetaBuf) m_poolMetaBuf->Destroy();
	m_poolInstBuf = std::move(newInst);
	m_poolMetaBuf = std::move(newMeta);
	m_poolBlockCap = newBlockCap;
	Msg("* [DX12 GpuGrassCull] Resident GPU pool grown to %u blocks (%u instances, %.1f MB)",
		m_poolBlockCap, elemCount, double(elemCount * (CDetailManager::hw_InstanceStride + sizeof(u32))) / (1024.0 * 1024.0));
	return true;
}

bool CGpuGrassCuller::UploadResidentBlocks(
	const CDetailManager::SResidentBlockUpload* uploads,
	u32 uploadCount,
	u32 requiredBlockCount,
	xr_vector<CDetailManager::SResidentBlockUpload>* failedOut)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!dev.IsFrameActive() || !cmd || !EnsureResidentPoolBuffers(cmd, requiredBlockCount))
	{
		if (failedOut && uploads && uploadCount > 0)
			failedOut->insert(failedOut->end(), uploads, uploads + uploadCount);
		return false;
	}
	if (!uploads || uploadCount == 0)
		return true;

	PROF_EVENT("DX12 CGpuGrassCuller::UploadResidentBlocks", PROF_CAT(Rendering));
	const uint32_t frameSlot = dev.GetFrameIndex();
	constexpr u64 kInstStride = CDetailManager::hw_InstanceStride;
	constexpr u64 kBlkElems = CDetailManager::kResidentBlockSize;
	constexpr u32 kMaxRunBlocks = 256u;

	xr_vector<u32> order;
	order.reserve(uploadCount);
	for (u32 i = 0; i < uploadCount; ++i)
	{
		if (uploads[i].count > 0 && uploads[i].poolBlockId < m_poolBlockCap)
			order.push_back(i);
	}
	if (order.empty())
		return true;

	if (order.size() > 1)
	{
		std::stable_sort(order.begin(), order.end(),
			[uploads](u32 a, u32 b) { return uploads[a].poolBlockId < uploads[b].poolBlockId; });
	}

	m_poolInstBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
	m_poolMetaBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
	dev.FlushBarriers(cmd);

	auto& alloc = xrDX12::CDx12Allocator::Instance();
	const size_t n = order.size();
	size_t idx = 0;
	while (idx < n)
	{
		const u32 firstBlock = uploads[order[idx]].poolBlockId;
		size_t runEnd = idx + 1;
		while (runEnd < n && (runEnd - idx) < kMaxRunBlocks &&
			uploads[order[runEnd]].poolBlockId == firstBlock + u32(runEnd - idx))
		{
			++runEnd;
		}

		const u32 runBlocks = u32(runEnd - idx);
		const u64 instBytes = (runBlocks == 1u)
			? (std::min<u64>(uploads[order[idx]].count, kBlkElems) * kInstStride)
			: (u64(runBlocks) * kBlkElems * kInstStride);
		const u64 metaBytes = (runBlocks == 1u)
			? (std::min<u64>(uploads[order[idx]].count, kBlkElems) * sizeof(u32))
			: (u64(runBlocks) * kBlkElems * sizeof(u32));

		const auto instSlice = alloc.AllocateUpload(frameSlot, instBytes, 16);
		const auto metaSlice = alloc.AllocateUpload(frameSlot, metaBytes, 16);
		if (!instSlice.IsValid() || !metaSlice.IsValid())
		{
			if (failedOut)
			{
				for (size_t k = idx; k < n; ++k)
					failedOut->push_back(uploads[order[k]]);
			}
			m_poolInstBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			m_poolMetaBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			return false;
		}

		if (runBlocks == 1u)
		{
			const auto& u = uploads[order[idx]];
			std::memcpy(instSlice.cpuPtr, u.instances, size_t(instBytes));
			std::memcpy(metaSlice.cpuPtr, u.meta, size_t(metaBytes));
		}
		else
		{
			auto* dstInst = static_cast<u8*>(instSlice.cpuPtr);
			auto* dstMeta = static_cast<u8*>(metaSlice.cpuPtr);
			for (u32 b = 0; b < runBlocks; ++b)
			{
				const auto& u = uploads[order[idx + b]];
				std::memcpy(dstInst + u64(b) * kBlkElems * kInstStride, u.instances, size_t(kBlkElems * kInstStride));
				std::memcpy(dstMeta + u64(b) * kBlkElems * sizeof(u32), u.meta, size_t(kBlkElems * sizeof(u32)));
			}
		}

		const u64 dstInstOff = u64(firstBlock) * kBlkElems * kInstStride;
		const u64 dstMetaOff = u64(firstBlock) * kBlkElems * sizeof(u32);
		cmd->CopyBufferRegion(m_poolInstBuf->GetResource(), dstInstOff, instSlice.resource, instSlice.offset, instBytes);
		cmd->CopyBufferRegion(m_poolMetaBuf->GetResource(), dstMetaOff, metaSlice.resource, metaSlice.offset, metaBytes);

		idx = runEnd;
	}

	m_poolInstBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	m_poolMetaBuf->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	return true;
}

bool CGpuGrassCuller::EnsureResidentDynamicBuffers(u32 activeBlockCount, u32 nObj)
{
	if (activeBlockCount > m_activeBlockCap || !m_activeBlocksBuf.IsValid())
	{
		m_activeBlockCap = 0;
		const u32 newCap = std::max(activeBlockCount, 2048u);
		if (!m_activeBlocksBuf.CreateStructured("R5_GrassActiveBlocks", newCap, sizeof(CDetailManager::SResidentActiveBlock), false))
			return false;
		m_activeBlockCap = newCap;
	}
	const u32 lookupNeeded = 3u * nObj;
	if (lookupNeeded > m_lookupCap || !m_bucketLookupBuf.IsValid())
	{
		m_lookupCap = 0;
		const u32 newCap = std::max(lookupNeeded, 256u);
		if (!m_bucketLookupBuf.CreateStructured("R5_GrassBucketLookup", newCap, sizeof(u32), false))
			return false;
		m_lookupCap = newCap;
	}
	if (nObj > m_objRadiiCap || !m_objRadiiBuf.IsValid())
	{
		m_objRadiiCap = 0;
		const u32 newCap = std::max(nObj, 64u);
		if (!m_objRadiiBuf.CreateStructured("R5_GrassObjRadii", newCap, sizeof(float), false))
			return false;
		m_objRadiiCap = newCap;
	}
	return true;
}

bool CGpuGrassCuller::DispatchResident(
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
	if (!dev.IsFrameActive() || !cmd || !m_poolInstBuf || !m_poolInstBuf->IsValid() ||
		!m_poolMetaBuf || !m_poolMetaBuf->IsValid() || !activeBlocks || activeBlockCount == 0 ||
		!bucketLookup || !objRadii || nObj == 0 || !buckets || bucketCount == 0 || primaryBucketCount == 0)
		return false;

	if (!EnsureShaders() || !EnsureBuffers(dstInstanceCap, bucketCount) || !EnsureResidentDynamicBuffers(activeBlockCount, nObj))
		return false;

	PIX_EVENT(GRASS_CULL_RESIDENT);

	const uint32_t frameSlot = dev.GetFrameIndex();
	if (!m_bucketMetaBuf.UploadData(cmd, frameSlot, buckets, uint64_t(bucketCount) * sizeof(SGrassBucketMetaGPU)) ||
		!m_activeBlocksBuf.UploadData(cmd, frameSlot, activeBlocks, uint64_t(activeBlockCount) * sizeof(CDetailManager::SResidentActiveBlock)) ||
		!m_bucketLookupBuf.UploadData(cmd, frameSlot, bucketLookup, uint64_t(3u * nObj) * sizeof(u32)) ||
		!m_objRadiiBuf.UploadData(cmd, frameSlot, objRadii, uint64_t(nObj) * sizeof(float)))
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
	cb.vCounts[0] = activeBlockCount * CDetailManager::kResidentBlockSize;
	cb.vCounts[1] = bucketCount;
	cb.vCounts[2] = (enableDitherThinning ? 1u : 0u) | (forceLod1 ? 2u : 0u);
	cb.vCounts[3] = primaryBucketCount;
	cb.vSsaParams = ssaParams;
	cb.vResidentParams[0] = nObj;
	cb.vResidentParams[1] = activeBlockCount;
	cb.vResidentParams[2] = noScale ? 1u : 0u;
	cb.vResidentParams[3] = 0u;

	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));
	if (!cbSlice.IsValid())
		return false;

	const xrDX12::NativePass::SSrvBind srvs[8] = {
		xrDX12::NativePass::SSrvBind::Null(),
		xrDX12::NativePass::SSrvBind::FromBuffer(m_bucketMetaBuf),
		useHiZ ? prevHiZBind : xrDX12::NativePass::SSrvBind::Null(),
		xrDX12::NativePass::SSrvBind::FromBuffer(*m_poolInstBuf),
		xrDX12::NativePass::SSrvBind::FromBuffer(*m_poolMetaBuf),
		xrDX12::NativePass::SSrvBind::FromBuffer(m_activeBlocksBuf),
		xrDX12::NativePass::SSrvBind::FromBuffer(m_bucketLookupBuf),
		xrDX12::NativePass::SSrvBind::FromBuffer(m_objRadiiBuf)
	};
	const xrDX12::NativePass::SUavBind uavs[2] = {
		xrDX12::NativePass::SUavBind::FromBuffer(m_culledBuf),
		xrDX12::NativePass::SUavBind::FromBuffer(m_indirectArgsBuf)
	};

	xrDX12::NativePass::DispatchCS(
		m_csClearArgs.get(), cbSlice, {}, srvs, 8, uavs, 2, nullptr, 0,
		(bucketCount + 63u) / 64u, 1u, 1u);

	xrDX12::NativePass::DispatchCS(
		m_csCullGrassResident.get(), cbSlice, {}, srvs, 8, uavs, 2, nullptr, 0,
		activeBlockCount, 1u, 1u);

	m_culledBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	m_indirectArgsBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
	xrDX12::NativePass::ResetRCacheAfterNativePass();

	m_active = true;
	return true;
}

#endif // USE_DX12
