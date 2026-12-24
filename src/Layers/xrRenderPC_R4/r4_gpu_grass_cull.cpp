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
	SafeReleaseGrass(m_cb);
	SafeReleaseGrass(m_culledUav);
	SafeReleaseGrass(m_culledSrv);
	SafeReleaseGrass(m_culledBuf);
	SafeReleaseGrass(m_indirectArgsUav);
	SafeReleaseGrass(m_indirectArgsBuf);
	SafeReleaseGrass(m_bucketMetaSrv);
	SafeReleaseGrass(m_bucketMetaBuf);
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

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth = (sizeof(SGrassCullCB) + 15u) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)) || !m_csClearArgs || !m_csCullGrass)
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

	if (instanceCap > m_instanceCap)
	{
		SafeReleaseGrass(m_culledUav);
		SafeReleaseGrass(m_culledSrv);
		SafeReleaseGrass(m_culledBuf);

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

	if (bucketCount > m_bucketCap)
	{
		SafeReleaseGrass(m_indirectArgsUav);
		SafeReleaseGrass(m_indirectArgsBuf);
		SafeReleaseGrass(m_bucketMetaSrv);
		SafeReleaseGrass(m_bucketMetaBuf);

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

#endif // USE_DX11
