#include "stdafx.h"

#if defined(USE_DX11)

#include "r4_gpu_grass_cull.h"
#include "r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"
#include "../xrRender/DetailManager.h"
#include <algorithm>
#include <cstring>

namespace
{
	template <typename T>
	void SafeReleaseGrass(T*& p)
	{
		if (p)
		{
			p->Release();
			p = nullptr;
		}
	}
}

CGpuGrassCuller& CGpuGrassCuller::Instance()
{
	static CGpuGrassCuller s_instance;
	return s_instance;
}

void CGpuGrassCuller::Destroy()
{
	SafeReleaseGrass(m_csClearArgs);
	SafeReleaseGrass(m_csCullGrass);
	SafeReleaseGrass(m_csCullGrassResident);
	SafeReleaseGrass(m_cb);
	SafeReleaseGrass(m_culledUav);
	SafeReleaseGrass(m_culledSrv);
	SafeReleaseGrass(m_culledBuf);
	SafeReleaseGrass(m_indirectArgsUav);
	SafeReleaseGrass(m_indirectArgsBuf);
	SafeReleaseGrass(m_bucketMetaSrv);
	SafeReleaseGrass(m_bucketMetaBuf);
	ResetResidentPool();
	SafeReleaseGrass(m_activeBlocksSrv);
	SafeReleaseGrass(m_activeBlocksBuf);
	SafeReleaseGrass(m_bucketLookupSrv);
	SafeReleaseGrass(m_bucketLookupBuf);
	SafeReleaseGrass(m_objRadiiSrv);
	SafeReleaseGrass(m_objRadiiBuf);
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
	SafeReleaseGrass(m_poolInstSrv);
	SafeReleaseGrass(m_poolInstBuf);
	SafeReleaseGrass(m_poolMetaSrv);
	SafeReleaseGrass(m_poolMetaBuf);
	m_poolBlockCap = 0;
	m_uploadInstScratch.clear();
	m_uploadMetaScratch.clear();
}

bool CGpuGrassCuller::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted || !HW.pDevice)
		return false;
	m_shadersAttempted = true;

	ID3DBlob* blobClear = nullptr;
	if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
		"r3\\native_grass_cull.cs", "CSClearArgs", "cs_5_0", nullptr, CDX11ShaderCache::kNativeFastFlags, &blobClear, "GpuGrassCull"))
	{
		return false;
	}
	HW.pDevice->CreateComputeShader(blobClear->GetBufferPointer(), blobClear->GetBufferSize(), nullptr, &m_csClearArgs);
	SafeReleaseGrass(blobClear);

	ID3DBlob* blobCull = nullptr;
	if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
		"r3\\native_grass_cull.cs", "CSCullGrass", "cs_5_0", nullptr, CDX11ShaderCache::kNativeFastFlags, &blobCull, "GpuGrassCull"))
	{
		SafeReleaseGrass(m_csClearArgs);
		return false;
	}
	HW.pDevice->CreateComputeShader(blobCull->GetBufferPointer(), blobCull->GetBufferSize(), nullptr, &m_csCullGrass);
	SafeReleaseGrass(blobCull);

	ID3DBlob* blobCullRes = nullptr;
	if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
		"r3\\native_grass_cull.cs", "CSCullGrassResident", "cs_5_0", nullptr, CDX11ShaderCache::kNativeFastFlags, &blobCullRes, "GpuGrassCull"))
	{
		SafeReleaseGrass(m_csClearArgs);
		SafeReleaseGrass(m_csCullGrass);
		return false;
	}
	HW.pDevice->CreateComputeShader(blobCullRes->GetBufferPointer(), blobCullRes->GetBufferSize(), nullptr, &m_csCullGrassResident);
	SafeReleaseGrass(blobCullRes);

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth = (sizeof(SGrassCullCB) + 15u) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)) || !m_csClearArgs || !m_csCullGrass || !m_csCullGrassResident)
	{
		Destroy();
		m_shadersAttempted = true;
		return false;
	}

	m_shadersReady = true;
	Msg("* [GpuGrassCull] DX11 Compute Frustum + Hi-Z Indirect Grass Culler initialized.");
	return true;
}

bool CGpuGrassCuller::EnsureBuffers(u32 instanceCap, u32 bucketCount)
{
	if (!HW.pDevice)
		return false;

	if (instanceCap > m_instanceCap || !m_culledBuf || !m_culledSrv || !m_culledUav)
	{
		SafeReleaseGrass(m_culledUav);
		SafeReleaseGrass(m_culledSrv);
		SafeReleaseGrass(m_culledBuf);
		m_instanceCap = 0;

		const u32 newCap = std::max(instanceCap, 65536u);
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = newCap * CDetailManager::hw_InstanceStride;
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = CDetailManager::hw_InstanceStride;
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_culledBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.FirstElement = 0;
		srvd.Buffer.NumElements = newCap;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_culledBuf, &srvd, &m_culledSrv)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
		uavd.Format = DXGI_FORMAT_UNKNOWN;
		uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavd.Buffer.FirstElement = 0;
		uavd.Buffer.NumElements = newCap;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_culledBuf, &uavd, &m_culledUav)))
			return false;

		m_instanceCap = newCap;
	}

	if (bucketCount > m_bucketCap || !m_indirectArgsBuf || !m_indirectArgsUav || !m_bucketMetaBuf || !m_bucketMetaSrv)
	{
		SafeReleaseGrass(m_indirectArgsUav);
		SafeReleaseGrass(m_indirectArgsBuf);
		SafeReleaseGrass(m_bucketMetaSrv);
		SafeReleaseGrass(m_bucketMetaBuf);
		m_bucketCap = 0;

		const u32 newBuckets = std::max(bucketCount, 128u);

		// DrawIndexedInstancedIndirect args buffer: 5 uints = 20 bytes per bucket
		D3D11_BUFFER_DESC argDesc{};
		argDesc.ByteWidth = newBuckets * 20u;
		argDesc.Usage = D3D11_USAGE_DEFAULT;
		argDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		argDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		if (FAILED(HW.pDevice->CreateBuffer(&argDesc, nullptr, &m_indirectArgsBuf)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC argUav{};
		argUav.Format = DXGI_FORMAT_R32_TYPELESS;
		argUav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		argUav.Buffer.FirstElement = 0;
		argUav.Buffer.NumElements = newBuckets * 5u;
		argUav.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_indirectArgsBuf, &argUav, &m_indirectArgsUav)))
			return false;

		// Dynamic bucket metadata table uploaded per pass
		D3D11_BUFFER_DESC metaDesc{};
		metaDesc.ByteWidth = newBuckets * sizeof(SGrassBucketMetaGPU);
		metaDesc.Usage = D3D11_USAGE_DYNAMIC;
		metaDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		metaDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		metaDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		metaDesc.StructureByteStride = sizeof(SGrassBucketMetaGPU);
		if (FAILED(HW.pDevice->CreateBuffer(&metaDesc, nullptr, &m_bucketMetaBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC metaSrv{};
		metaSrv.Format = DXGI_FORMAT_UNKNOWN;
		metaSrv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		metaSrv.Buffer.FirstElement = 0;
		metaSrv.Buffer.NumElements = newBuckets;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_bucketMetaBuf, &metaSrv, &m_bucketMetaSrv)))
			return false;

		m_bucketCap = newBuckets;
	}

	return true;
}

void CGpuGrassCuller::ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6])
{
	// Row-vector D3D clip-space frustum planes: clip = v * vp
	// Left:   w + x >= 0
	// Right:  w - x >= 0
	// Bottom: w + y >= 0
	// Top:    w - y >= 0
	// Near:   z >= 0
	// Far:    w - z >= 0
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
	bool forceLod1)
{
	m_active = false;
	if (!ctx || !srcInstanceSrv || totalInstances == 0 || !buckets || bucketCount == 0 || primaryBucketCount == 0)
		return false;

	if (!EnsureShaders() || !EnsureBuffers(instanceCap, bucketCount))
		return false;

	PROF_EVENT("CGpuGrassCuller::Dispatch", PROF_CAT(Rendering));

	// Upload bucket metadata
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(ctx->Map(m_bucketMetaBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, buckets, bucketCount * sizeof(SGrassBucketMetaGPU));
	ctx->Unmap(m_bucketMetaBuf, 0);

	// Upload cull constants
	SGrassCullCB cb{};
	cb.mViewProj = viewProj;
	cb.mPrevView = prevView;
	cb.mPrevViewProj = prevViewProj;
	ExtractFrustumPlanes(viewProj, cb.vFrustumPlanes);
	cb.vCameraPos.set(camPos.x, camPos.y, camPos.z, 0.0f);
	cb.vFadeParams = fadeParams;
	const bool useHiZ = (enableHiZ && prevHiZSrv != nullptr && hizWidth > 0 && hizHeight > 0 && hizMipCount > 0);
	cb.vHiZParams.set(float(hizWidth), float(hizHeight), float(hizMipCount > 0 ? (hizMipCount - 1u) : 0u), useHiZ ? 1.0f : 0.0f);
	cb.vPrevProjScale.set(_abs(prevProj._11), _abs(prevProj._22), prevProj._31, prevProj._32);
	cb.vCounts[0] = totalInstances;
	cb.vCounts[1] = bucketCount;
	cb.vCounts[2] = (enableDitherThinning ? 1u : 0u) | (forceLod1 ? 2u : 0u);
	cb.vCounts[3] = primaryBucketCount;

	if (FAILED(ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, &cb, sizeof(cb));
	ctx->Unmap(m_cb, 0);

	// Unbind VS SRV slot 3 (DETAIL_INSTANCE_SRV_SLOT) before binding m_culledUav for compute write
	ID3D11ShaderResourceView* nullVsSrv = nullptr;
	ctx->VSSetShaderResources(3, 1, &nullVsSrv);

	ID3D11ShaderResourceView* csSrvs[3] = { srcInstanceSrv, m_bucketMetaSrv, useHiZ ? prevHiZSrv : nullptr };
	ID3D11UnorderedAccessView* csUavs[2] = { m_culledUav, m_indirectArgsUav };

	ctx->CSSetConstantBuffers(0, 1, &m_cb);
	ctx->CSSetShaderResources(0, 3, csSrvs);
	ctx->CSSetUnorderedAccessViews(0, 2, csUavs, nullptr);

	// Pass 1: Clear indirect args (sets IndexCount, StartIndex, BaseVertex, InstanceCount = 0)
	ctx->CSSetShader(m_csClearArgs, nullptr, 0);
	ctx->Dispatch((bucketCount + 63u) / 64u, 1u, 1u);

	// Pass 2: Parallel per-instance frustum + distance + dither + Hi-Z cull & compact
	ctx->CSSetShader(m_csCullGrass, nullptr, 0);
	ctx->Dispatch((totalInstances + 63u) / 64u, 1u, 1u);

	// Cleanly unbind compute UAVs/SRVs so graphics VS can immediately read m_culledSrv!
	ID3D11UnorderedAccessView* nullUavs[2] = {};
	ID3D11ShaderResourceView* nullSrvs[3] = {};
	ID3D11Buffer* nullCb = nullptr;
	ctx->CSSetShader(nullptr, nullptr, 0);
	ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
	ctx->CSSetShaderResources(0, 3, nullSrvs);
	ctx->CSSetConstantBuffers(0, 1, &nullCb);
	RCache.InvalidateCSResources(3);

	m_active = true;
	return true;
}

bool CGpuGrassCuller::EnsureResidentPoolBuffers(ID3D11DeviceContext* ctx, u32 requiredBlockCount)
{
	if (!HW.pDevice || !ctx || requiredBlockCount == 0)
		return m_poolInstBuf != nullptr && m_poolMetaBuf != nullptr;

	if (requiredBlockCount <= m_poolBlockCap && m_poolInstBuf && m_poolMetaBuf)
		return true;

	u32 newBlockCap = std::max(m_poolBlockCap ? m_poolBlockCap * 2u : 4096u, requiredBlockCount);
	newBlockCap = std::min<u32>(newBlockCap, CDetailManager::kMaxResidentBlocks);
	if (requiredBlockCount > newBlockCap)
		return false;

	const u32 elemCount = newBlockCap * CDetailManager::kResidentBlockSize;

	ID3D11Buffer* newInstBuf = nullptr;
	ID3D11ShaderResourceView* newInstSrv = nullptr;
	ID3D11Buffer* newMetaBuf = nullptr;
	ID3D11ShaderResourceView* newMetaSrv = nullptr;

	D3D11_BUFFER_DESC ibd{};
	ibd.ByteWidth = elemCount * CDetailManager::hw_InstanceStride;
	ibd.Usage = D3D11_USAGE_DEFAULT;
	ibd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	ibd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	ibd.StructureByteStride = CDetailManager::hw_InstanceStride;
	if (FAILED(HW.pDevice->CreateBuffer(&ibd, nullptr, &newInstBuf)))
		return false;

	D3D11_SHADER_RESOURCE_VIEW_DESC isrvd{};
	isrvd.Format = DXGI_FORMAT_UNKNOWN;
	isrvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	isrvd.Buffer.FirstElement = 0;
	isrvd.Buffer.NumElements = elemCount;
	if (FAILED(HW.pDevice->CreateShaderResourceView(newInstBuf, &isrvd, &newInstSrv)))
	{
		SafeReleaseGrass(newInstBuf);
		return false;
	}

	D3D11_BUFFER_DESC mbd{};
	mbd.ByteWidth = elemCount * sizeof(u32);
	mbd.Usage = D3D11_USAGE_DEFAULT;
	mbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	mbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	mbd.StructureByteStride = sizeof(u32);
	if (FAILED(HW.pDevice->CreateBuffer(&mbd, nullptr, &newMetaBuf)))
	{
		SafeReleaseGrass(newInstSrv);
		SafeReleaseGrass(newInstBuf);
		return false;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC msrvd{};
	msrvd.Format = DXGI_FORMAT_UNKNOWN;
	msrvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	msrvd.Buffer.FirstElement = 0;
	msrvd.Buffer.NumElements = elemCount;
	if (FAILED(HW.pDevice->CreateShaderResourceView(newMetaBuf, &msrvd, &newMetaSrv)))
	{
		SafeReleaseGrass(newMetaBuf);
		SafeReleaseGrass(newInstSrv);
		SafeReleaseGrass(newInstBuf);
		return false;
	}

	// Preserve existing resident blocks on GPU when growing
	if (m_poolInstBuf && m_poolMetaBuf && m_poolBlockCap > 0)
	{
		const u32 oldElems = m_poolBlockCap * CDetailManager::kResidentBlockSize;
		D3D11_BOX instBox{ 0, 0, 0, oldElems * CDetailManager::hw_InstanceStride, 1, 1 };
		ctx->CopySubresourceRegion(newInstBuf, 0, 0, 0, 0, m_poolInstBuf, 0, &instBox);
		D3D11_BOX metaBox{ 0, 0, 0, oldElems * u32(sizeof(u32)), 1, 1 };
		ctx->CopySubresourceRegion(newMetaBuf, 0, 0, 0, 0, m_poolMetaBuf, 0, &metaBox);
	}

	SafeReleaseGrass(m_poolInstSrv);
	SafeReleaseGrass(m_poolInstBuf);
	SafeReleaseGrass(m_poolMetaSrv);
	SafeReleaseGrass(m_poolMetaBuf);

	m_poolInstBuf = newInstBuf;
	m_poolInstSrv = newInstSrv;
	m_poolMetaBuf = newMetaBuf;
	m_poolMetaSrv = newMetaSrv;
	m_poolBlockCap = newBlockCap;
	Msg("* [GpuGrassCull] Resident GPU pool grown to %u blocks (%u instances, %.1f MB)",
		m_poolBlockCap, elemCount, double(elemCount * (CDetailManager::hw_InstanceStride + sizeof(u32))) / (1024.0 * 1024.0));
	return true;
}

bool CGpuGrassCuller::UploadResidentBlocks(
	ID3D11DeviceContext* ctx,
	const CDetailManager::SResidentBlockUpload* uploads,
	u32 uploadCount,
	u32 requiredBlockCount,
	xr_vector<CDetailManager::SResidentBlockUpload>* failedOut)
{
	if (!ctx || !EnsureResidentPoolBuffers(ctx, requiredBlockCount))
	{
		if (failedOut && uploads && uploadCount > 0)
			failedOut->insert(failedOut->end(), uploads, uploads + uploadCount);
		return false;
	}
	if (!uploads || uploadCount == 0)
		return true;

	PROF_EVENT("CGpuGrassCuller::UploadResidentBlocks", PROF_CAT(Rendering));

	constexpr u32 kInstStride = CDetailManager::hw_InstanceStride;
	constexpr u32 kBlkElems = CDetailManager::kResidentBlockSize;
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
		if (runBlocks == 1u)
		{
			const auto& u = uploads[order[idx]];
			const u32 cnt = std::min<u32>(u.count, kBlkElems);

			const u32 instByteOff = u.poolBlockId * kBlkElems * kInstStride;
			D3D11_BOX instBox{ instByteOff, 0, 0, instByteOff + cnt * kInstStride, 1, 1 };
			ctx->UpdateSubresource(m_poolInstBuf, 0, &instBox, u.instances, 0, 0);

			const u32 metaByteOff = u.poolBlockId * kBlkElems * u32(sizeof(u32));
			D3D11_BOX metaBox{ metaByteOff, 0, 0, metaByteOff + cnt * u32(sizeof(u32)), 1, 1 };
			ctx->UpdateSubresource(m_poolMetaBuf, 0, &metaBox, u.meta, 0, 0);
		}
		else
		{
			const u32 totalElems = runBlocks * kBlkElems;
			m_uploadInstScratch.resize(totalElems);
			m_uploadMetaScratch.resize(totalElems);
			for (u32 b = 0; b < runBlocks; ++b)
			{
				const auto& u = uploads[order[idx + b]];
				std::memcpy(&m_uploadInstScratch[b * kBlkElems], u.instances, kBlkElems * kInstStride);
				std::memcpy(&m_uploadMetaScratch[b * kBlkElems], u.meta, kBlkElems * sizeof(u32));
			}

			const u32 instByteOff = firstBlock * kBlkElems * kInstStride;
			D3D11_BOX instBox{ instByteOff, 0, 0, instByteOff + totalElems * kInstStride, 1, 1 };
			ctx->UpdateSubresource(m_poolInstBuf, 0, &instBox, m_uploadInstScratch.data(), 0, 0);

			const u32 metaByteOff = firstBlock * kBlkElems * u32(sizeof(u32));
			D3D11_BOX metaBox{ metaByteOff, 0, 0, metaByteOff + totalElems * u32(sizeof(u32)), 1, 1 };
			ctx->UpdateSubresource(m_poolMetaBuf, 0, &metaBox, m_uploadMetaScratch.data(), 0, 0);
		}
		idx = runEnd;
	}
	return true;
}

bool CGpuGrassCuller::EnsureResidentDynamicBuffers(u32 activeBlockCount, u32 nObj)
{
	if (!HW.pDevice)
		return false;

	if (activeBlockCount > m_activeBlockCap || !m_activeBlocksBuf || !m_activeBlocksSrv)
	{
		SafeReleaseGrass(m_activeBlocksSrv);
		SafeReleaseGrass(m_activeBlocksBuf);
		m_activeBlockCap = 0;
		const u32 newCap = std::max(activeBlockCount, 2048u);
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = newCap * sizeof(CDetailManager::SResidentActiveBlock);
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(CDetailManager::SResidentActiveBlock);
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_activeBlocksBuf)))
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.FirstElement = 0;
		srvd.Buffer.NumElements = newCap;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_activeBlocksBuf, &srvd, &m_activeBlocksSrv)))
		{
			SafeReleaseGrass(m_activeBlocksBuf);
			return false;
		}
		m_activeBlockCap = newCap;
	}

	const u32 lookupNeeded = 3u * nObj;
	if (lookupNeeded > m_lookupCap || !m_bucketLookupBuf || !m_bucketLookupSrv)
	{
		SafeReleaseGrass(m_bucketLookupSrv);
		SafeReleaseGrass(m_bucketLookupBuf);
		m_lookupCap = 0;
		const u32 newCap = std::max(lookupNeeded, 256u);
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = newCap * sizeof(u32);
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(u32);
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_bucketLookupBuf)))
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.FirstElement = 0;
		srvd.Buffer.NumElements = newCap;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_bucketLookupBuf, &srvd, &m_bucketLookupSrv)))
		{
			SafeReleaseGrass(m_bucketLookupBuf);
			return false;
		}
		m_lookupCap = newCap;
	}

	if (nObj > m_objRadiiCap || !m_objRadiiBuf || !m_objRadiiSrv)
	{
		SafeReleaseGrass(m_objRadiiSrv);
		SafeReleaseGrass(m_objRadiiBuf);
		m_objRadiiCap = 0;
		const u32 newCap = std::max(nObj, 64u);
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = newCap * sizeof(float);
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = sizeof(float);
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_objRadiiBuf)))
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.FirstElement = 0;
		srvd.Buffer.NumElements = newCap;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_objRadiiBuf, &srvd, &m_objRadiiSrv)))
		{
			SafeReleaseGrass(m_objRadiiBuf);
			return false;
		}
		m_objRadiiCap = newCap;
	}

	return true;
}

bool CGpuGrassCuller::DispatchResident(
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
	bool forceLod1)
{
	m_active = false;
	if (!ctx || !m_poolInstSrv || !m_poolMetaSrv || !activeBlocks || activeBlockCount == 0 ||
		!bucketLookup || !objRadii || nObj == 0 || !buckets || bucketCount == 0 || primaryBucketCount == 0)
		return false;

	if (!EnsureShaders() || !EnsureBuffers(dstInstanceCap, bucketCount) || !EnsureResidentDynamicBuffers(activeBlockCount, nObj))
		return false;

	PROF_EVENT("CGpuGrassCuller::DispatchResident", PROF_CAT(Rendering));

	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(ctx->Map(m_bucketMetaBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, buckets, bucketCount * sizeof(SGrassBucketMetaGPU));
	ctx->Unmap(m_bucketMetaBuf, 0);

	if (FAILED(ctx->Map(m_activeBlocksBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, activeBlocks, activeBlockCount * sizeof(CDetailManager::SResidentActiveBlock));
	ctx->Unmap(m_activeBlocksBuf, 0);

	if (FAILED(ctx->Map(m_bucketLookupBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, bucketLookup, 3u * nObj * sizeof(u32));
	ctx->Unmap(m_bucketLookupBuf, 0);

	if (FAILED(ctx->Map(m_objRadiiBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, objRadii, nObj * sizeof(float));
	ctx->Unmap(m_objRadiiBuf, 0);

	SGrassCullCB cb{};
	cb.mViewProj = viewProj;
	cb.mPrevView = prevView;
	cb.mPrevViewProj = prevViewProj;
	ExtractFrustumPlanes(viewProj, cb.vFrustumPlanes);
	cb.vCameraPos.set(camPos.x, camPos.y, camPos.z, 0.0f);
	cb.vFadeParams = fadeParams;
	const bool useHiZ = (enableHiZ && prevHiZSrv != nullptr && hizWidth > 0 && hizHeight > 0 && hizMipCount > 0);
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

	if (FAILED(ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, &cb, sizeof(cb));
	ctx->Unmap(m_cb, 0);

	ID3D11ShaderResourceView* nullVsSrv = nullptr;
	ctx->VSSetShaderResources(3, 1, &nullVsSrv);

	ID3D11ShaderResourceView* csSrvs[8] = {
		nullptr,
		m_bucketMetaSrv,
		useHiZ ? prevHiZSrv : nullptr,
		m_poolInstSrv,
		m_poolMetaSrv,
		m_activeBlocksSrv,
		m_bucketLookupSrv,
		m_objRadiiSrv
	};
	ID3D11UnorderedAccessView* csUavs[2] = { m_culledUav, m_indirectArgsUav };

	ctx->CSSetConstantBuffers(0, 1, &m_cb);
	ctx->CSSetShaderResources(0, 8, csSrvs);
	ctx->CSSetUnorderedAccessViews(0, 2, csUavs, nullptr);

	ctx->CSSetShader(m_csClearArgs, nullptr, 0);
	ctx->Dispatch((bucketCount + 63u) / 64u, 1u, 1u);

	ctx->CSSetShader(m_csCullGrassResident, nullptr, 0);
	ctx->Dispatch(activeBlockCount, 1u, 1u);

	ID3D11UnorderedAccessView* nullUavs[2] = {};
	ID3D11ShaderResourceView* nullSrvs[8] = {};
	ID3D11Buffer* nullCb = nullptr;
	ctx->CSSetShader(nullptr, nullptr, 0);
	ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
	ctx->CSSetShaderResources(0, 8, nullSrvs);
	ctx->CSSetConstantBuffers(0, 1, &nullCb);
	RCache.InvalidateCSResources(8);

	m_active = true;
	return true;
}

#endif // USE_DX11
