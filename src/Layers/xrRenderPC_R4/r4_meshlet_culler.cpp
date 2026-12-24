#include "stdafx.h"

#if defined(USE_DX11)

#include "r4_meshlet_culler.h"
#include "r4_shader_cache.h"
#include "../xrRender/FVisual.h"
#include "../xrRender/FTreeVisual.h"
#include "../xrRender/uv_density.h"
#include "../xrRender/xrRender_console.h"
#include "../../3rd party/meshoptimizer/meshoptimizer.h"
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace
{
	template <typename T>
	void SafeReleaseMeshlet(T*& p)
	{
		if (p)
		{
			p->Release();
			p = nullptr;
		}
	}

	bool DeclHasFloat3PositionAt0(const D3DVERTEXELEMENT9* dcl)
	{
		if (!dcl)
			return false;
		for (int i = 0; i < MAXD3DDECLLENGTH; ++i)
		{
			if (dcl[i].Stream == 0xFF || dcl[i].Type == D3DDECLTYPE_UNUSED)
				break;
			if (dcl[i].Usage == D3DDECLUSAGE_POSITION && dcl[i].UsageIndex == 0)
				return dcl[i].Stream == 0 && dcl[i].Offset == 0 && dcl[i].Type == D3DDECLTYPE_FLOAT3;
		}
		return false;
	}

	bool VisualIsLandscape(const Fvisual* fv)
	{
		if (!fv || !fv->shader)
			return false;
		ShaderElement* E = fv->shader->E[0]._get();
		return E && (E->flags.isLandscape || E->flags.bLandscape);
	}

	bool VisualMayBeTwoSided(const Fvisual* fv)
	{
		if (!fv || !fv->shader)
			return true;

		bool checkedAny = false;
		for (u32 elemIdx = 0; elemIdx < 2; ++elemIdx)
		{
			ShaderElement* E = fv->shader->E[elemIdx]._get();
			if (!E || E->passes.empty())
				continue;
			for (u32 passIdx = 0; passIdx < E->passes.size(); ++passIdx)
			{
				SPass* P = E->passes[passIdx]._get();
				if (!P || !P->state || !P->state->state)
					return true;
				// Treat anything other than standard CW-front CULL_BACK as two-sided (disable backface cone)
				ID3D11RasterizerState* rs = P->state->state->GetRasterizerState();
				if (!rs)
					return true;
				D3D11_RASTERIZER_DESC desc{};
				rs->GetDesc(&desc);
				if (desc.CullMode != D3D11_CULL_BACK || desc.FrontCounterClockwise)
					return true;
				checkedAny = true;
			}
		}
		return !checkedAny;
	}
}

CMeshletManager& CMeshletManager::Instance()
{
	static CMeshletManager s_instance;
	return s_instance;
}

void CMeshletManager::FreeCaptureData()
{
	std::vector<std::vector<Fvector>>().swap(m_capPositions);
	std::vector<std::vector<u16>>().swap(m_capIndices);
	std::vector<std::vector<Ivector2_s16>>().swap(m_capUVs);
}

void CMeshletManager::BeginLevelCapture()
{
	UnloadLevel();
	FreeCaptureData();
}

void CMeshletManager::CaptureVB(u32 vbId, const D3DVERTEXELEMENT9* dcl, const BYTE* data, u32 vCount, u32 vStride)
{
	if (!data || vCount == 0 || vStride < sizeof(Fvector))
		return;
	if (vbId >= m_capPositions.size())
	{
		m_capPositions.resize(vbId + 1);
		m_capUVs.resize(vbId + 1);
	}
	if (!DeclHasFloat3PositionAt0(dcl))
		return;

	auto& dst = m_capPositions[vbId];
	dst.resize(vCount);
	for (u32 i = 0; i < vCount; ++i)
		std::memcpy(&dst[i], data + size_t(i) * vStride, sizeof(Fvector));

	// base texture UVs, packed as two shorts in every level format
	for (const D3DVERTEXELEMENT9* e = dcl; e->Stream != 0xFF; ++e)
	{
		if (e->Usage != D3DDECLUSAGE_TEXCOORD || e->UsageIndex != 0 || (e->Type != D3DDECLTYPE_SHORT2 && e->Type != D3DDECLTYPE_SHORT4))
			continue;
		auto& uvs = m_capUVs[vbId];
		uvs.resize(vCount);
		for (u32 i = 0; i < vCount; ++i)
			std::memcpy(&uvs[i], data + size_t(i) * vStride + e->Offset, sizeof(Ivector2_s16));
		break;
	}
}

// Fills dxRender_Visual::uv_density of the level's meshes and trees
void CMeshletManager::MeasureVisuals(const xr_vector<dxRender_Visual*>& visuals,
	const std::unordered_map<ID3DVertexBuffer*, u32>& vbLookup, const std::unordered_map<ID3DIndexBuffer*, u32>& ibLookup)
{
	tbb::parallel_for(size_t(0), size_t(visuals.size()), [&](size_t vi)
	{
		dxRender_Visual* v = visuals[vi];
		const IRender_Mesh* mesh = nullptr;
		float uvScale = 32.f / 32768.f, meshScale = 1.f; // unpack_tc_base
		if (!v)
			return;
		if (v->Type == MT_NORMAL || v->Type == MT_PROGRESSIVE)
			mesh = static_cast<Fvisual*>(v);
		else if (v->Type == MT_TREE_ST || v->Type == MT_TREE_PM)
		{
			const FTreeVisual* tree = static_cast<FTreeVisual*>(v);
			mesh = tree;
			uvScale = 1.f / float(FTreeVisual_quant);
			meshScale = tree->GetScale();
		}
		if (!mesh || !(meshScale > 0.f))
			return;
		const auto vb = vbLookup.find(mesh->p_rm_Vertices);
		const auto ib = ibLookup.find(mesh->p_rm_Indices);
		if (vb == vbLookup.end() || ib == ibLookup.end() || vb->second >= m_capUVs.size() || ib->second >= m_capIndices.size())
			return;
		const auto& uvs = m_capUVs[vb->second];
		const auto& idx = m_capIndices[ib->second];
		if (size_t(mesh->vBase) + mesh->vCount > uvs.size() || size_t(mesh->iBase) + mesh->iCount > idx.size())
			return;
		const Fvector* pos = m_capPositions[vb->second].data() + mesh->vBase;
		const Ivector2_s16* uv = uvs.data() + mesh->vBase;
		v->uv_density = MeasureUvDensity(idx.data() + mesh->iBase, mesh->iCount, mesh->vCount,
			[&](u32 i) -> const Fvector& { return pos[i]; },
			[&](u32 i) { return Fvector2().set(uv[i].x * uvScale, uv[i].y * uvScale); }) / meshScale;
	});
}

void CMeshletManager::CaptureIB(u32 ibId, const u16* data, u32 iCount)
{
	if (!data || iCount == 0)
		return;
	if (ibId >= m_capIndices.size())
		m_capIndices.resize(ibId + 1);

	auto& dst = m_capIndices[ibId];
	dst.assign(data, data + iCount);
}

void CMeshletManager::UnloadLevel()
{
	m_levelReady = false;
	m_cullActive = false;
	m_meshletCount = 0;
	m_visualCount = 0;
	m_totalIndices = 0;
	m_buildTimeMs = 0;

	SafeReleaseMeshlet(m_meshletSrv);
	SafeReleaseMeshlet(m_meshletBuf);
	SafeReleaseMeshlet(m_srcIndicesSrv);
	SafeReleaseMeshlet(m_srcIndicesBuf);
	SafeReleaseMeshlet(m_visualMetaSrv);
	SafeReleaseMeshlet(m_visualMetaBuf);
	SafeReleaseMeshlet(m_culledIBUav);
	SafeReleaseMeshlet(m_culledIB);
	SafeReleaseMeshlet(m_indirectArgsUav);
	SafeReleaseMeshlet(m_indirectArgsBuf);
	FreeCaptureData();
}

void CMeshletManager::Destroy()
{
	UnloadLevel();
	SafeReleaseMeshlet(m_csClearArgs);
	SafeReleaseMeshlet(m_csCullMeshlets);
	SafeReleaseMeshlet(m_cb);
	m_shadersAttempted = false;
	m_shadersReady = false;
}

bool CMeshletManager::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted || !HW.pDevice)
		return false;
	m_shadersAttempted = true;

	ID3DBlob* blobClear = nullptr;
	if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
		"r3\\native_meshlet_cull.cs", "CSClearVisualArgs", "cs_5_0", nullptr, CDX11ShaderCache::kNativeFastFlags, &blobClear, "MeshletCull"))
	{
		return false;
	}
	HW.pDevice->CreateComputeShader(blobClear->GetBufferPointer(), blobClear->GetBufferSize(), nullptr, &m_csClearArgs);
	SafeReleaseMeshlet(blobClear);

	ID3DBlob* blobCull = nullptr;
	if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
		"r3\\native_meshlet_cull.cs", "CSCullMeshlets", "cs_5_0", nullptr, CDX11ShaderCache::kNativeFastFlags, &blobCull, "MeshletCull"))
	{
		SafeReleaseMeshlet(m_csClearArgs);
		return false;
	}
	HW.pDevice->CreateComputeShader(blobCull->GetBufferPointer(), blobCull->GetBufferSize(), nullptr, &m_csCullMeshlets);
	SafeReleaseMeshlet(blobCull);

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth = (sizeof(SMeshletCullCB) + 15u) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)) || !m_csClearArgs || !m_csCullMeshlets)
	{
		SafeReleaseMeshlet(m_csClearArgs);
		SafeReleaseMeshlet(m_csCullMeshlets);
		SafeReleaseMeshlet(m_cb);
		return false;
	}

	m_shadersReady = true;
	return true;
}

void CMeshletManager::BuildFromVisuals(
	const xr_vector<dxRender_Visual*>& visuals,
	const xr_vector<ID3DVertexBuffer*>& nVB,
	const xr_vector<ID3DIndexBuffer*>& nIB)
{
	if (!HW.pDevice || m_capPositions.empty() || m_capIndices.empty())
	{
		FreeCaptureData();
		return;
	}

	CTimer buildTimer;
	buildTimer.Start();

	std::unordered_map<ID3DVertexBuffer*, u32> vbLookup;
	vbLookup.reserve(nVB.size());
	for (u32 i = 0; i < nVB.size(); ++i)
		if (nVB[i]) vbLookup[nVB[i]] = i;

	std::unordered_map<ID3DIndexBuffer*, u32> ibLookup;
	ibLookup.reserve(nIB.size());
	for (u32 i = 0; i < nIB.size(); ++i)
		if (nIB[i]) ibLookup[nIB[i]] = i;

	MeasureVisuals(visuals, vbLookup, ibLookup);

	struct SVisualJob
	{
		Fvisual* fv = nullptr;
		u32 vbId = 0;
		u32 ibId = 0;
		u32 visualId = 0;
		u32 outIndexBase = 0;
		bool twoSided = false;
	};

	std::vector<SVisualJob> jobs;
	u32 runningIndexOffset = 0;

	for (dxRender_Visual* baseV : visuals)
	{
		if (!baseV || baseV->Type != MT_NORMAL)
			continue;

		Fvisual* fv = static_cast<Fvisual*>(baseV);
		fv->m_meshletVisualId = u32(-1);

		// Keep terrain visuals on direct indexed draw so previous-frame Hi-Z occlusion behind
		// dynamic fire/anomaly props or dense grass never causes ground chunks to vanish/pop.
		if (VisualIsLandscape(fv))
			continue;

		if (fv->dwPrimitives < MIN_TRIS_FOR_MESHLETS || fv->iCount < MIN_TRIS_FOR_MESHLETS * 3u || (fv->iCount % 3u) != 0)
			continue;
		if (runningIndexOffset + fv->iCount > MAX_TOTAL_INDICES)
			continue;

		auto vbIt = vbLookup.find(fv->p_rm_Vertices);
		auto ibIt = ibLookup.find(fv->p_rm_Indices);
		if (vbIt == vbLookup.end() || ibIt == ibLookup.end())
			continue;

		const u32 vbId = vbIt->second;
		const u32 ibId = ibIt->second;
		if (vbId >= m_capPositions.size() || m_capPositions[vbId].empty())
			continue;
		if (ibId >= m_capIndices.size() || m_capIndices[ibId].empty())
			continue;
		if (fv->vBase + fv->vCount > m_capPositions[vbId].size())
			continue;
		if (fv->iBase + fv->iCount > m_capIndices[ibId].size())
			continue;

		SVisualJob job{};
		job.fv = fv;
		job.vbId = vbId;
		job.ibId = ibId;
		job.visualId = u32(jobs.size());
		job.outIndexBase = runningIndexOffset;
		job.twoSided = VisualMayBeTwoSided(fv);
		runningIndexOffset += fv->iCount;
		jobs.push_back(job);
	}

	if (jobs.empty())
	{
		FreeCaptureData();
		return;
	}

	struct SVisualResult
	{
		std::vector<SMeshletGPU> meshlets;
		std::vector<u32> indices;
		bool ok = false;
	};

	std::vector<SVisualResult> results(jobs.size());

	// Parallel meshoptimizer cache-locality reorder + 128-tri meshlet build + sphere/normal-cone computation
	tbb::parallel_for(tbb::blocked_range<size_t>(0, jobs.size(), 4),
		[&](const tbb::blocked_range<size_t>& r)
		{
			for (size_t ji = r.begin(); ji < r.end(); ++ji)
			{
				const SVisualJob& job = jobs[ji];
				const Fvisual* fv = job.fv;
				const auto& srcPos = m_capPositions[job.vbId];
				const auto& srcIdx = m_capIndices[job.ibId];

				std::vector<u32> idxIn(fv->iCount);
				std::vector<u32> idxOpt(fv->iCount);
				u32 maxLocalV = 0;
				for (u32 k = 0; k < fv->iCount; ++k)
				{
					const u32 v = srcIdx[fv->iBase + k];
					idxIn[k] = v;
					if (v > maxLocalV) maxLocalV = v;
				}
				if (maxLocalV >= fv->vCount)
					continue;

				// Optimize vertex cache locality so consecutive 128-triangle slices form tight spatial clusters
				meshopt_optimizeVertexCache(idxOpt.data(), idxIn.data(), fv->iCount, fv->vCount);

				const u32 totalTris = fv->iCount / 3u;
				const u32 numMeshlets = (totalTris + MAX_TRIS_PER_MESHLET - 1u) / MAX_TRIS_PER_MESHLET;

				auto& outRes = results[ji];
				outRes.meshlets.reserve(numMeshlets);
				outRes.indices = std::move(idxOpt);

				for (u32 m = 0; m < numMeshlets; ++m)
				{
					const u32 triStart = m * MAX_TRIS_PER_MESHLET;
					const u32 triCount = std::min(MAX_TRIS_PER_MESHLET, totalTris - triStart);
					const u32 idxStart = triStart * 3u;
					const u32 idxCount = triCount * 3u;

					// Compute tight AABB-centered bounding sphere & normal cone
					Fvector bmin{ flt_max, flt_max, flt_max };
					Fvector bmax{ -flt_max, -flt_max, -flt_max };
					Fvector avgNormal{ 0.f, 0.f, 0.f };
					std::vector<Fvector> triNormals;
					triNormals.reserve(triCount);

					for (u32 t = 0; t < triCount; ++t)
					{
						const u32 i0 = outRes.indices[idxStart + t * 3u + 0u];
						const u32 i1 = outRes.indices[idxStart + t * 3u + 1u];
						const u32 i2 = outRes.indices[idxStart + t * 3u + 2u];
						const Fvector& p0 = srcPos[fv->vBase + i0];
						const Fvector& p1 = srcPos[fv->vBase + i1];
						const Fvector& p2 = srcPos[fv->vBase + i2];

						bmin.min(p0); bmin.min(p1); bmin.min(p2);
						bmax.max(p0); bmax.max(p1); bmax.max(p2);

						if (!job.twoSided)
						{
							Fvector e1, e2, n;
							e1.sub(p1, p0);
							e2.sub(p2, p0);
							n.crossproduct(e1, e2); // LH CW outward normal
							const float lenSq = n.square_magnitude();
							if (lenSq > 1e-12f)
							{
								n.mul(1.0f / _sqrt(lenSq));
								triNormals.push_back(n);
								avgNormal.add(n);
							}
						}
					}

					Fvector center;
					center.add(bmin, bmax).mul(0.5f);
					float radiusSq = 0.0f;
					for (u32 k = 0; k < idxCount; ++k)
					{
						const Fvector& p = srcPos[fv->vBase + outRes.indices[idxStart + k]];
						const float d2 = center.distance_to_sqr(p);
						if (d2 > radiusSq) radiusSq = d2;
					}
					const float radius = _sqrt(radiusSq) + 0.02f;

					Fvector coneAxis{ 0.f, 1.f, 0.f };
					float sinHalfAngle = 1.0f; // >= 1.0 disables backface cone cull
					if (!job.twoSided && !triNormals.empty())
					{
						const float avgLenSq = avgNormal.square_magnitude();
						if (avgLenSq > 1e-6f)
						{
							coneAxis.mul(avgNormal, 1.0f / _sqrt(avgLenSq));
							float minDot = 1.0f;
							for (const Fvector& tn : triNormals)
							{
								const float d = coneAxis.dotproduct(tn);
								if (d < minDot) minDot = d;
							}
							if (minDot > 0.15f)
								sinHalfAngle = _sqrt(std::max(0.0f, 1.0f - minDot * minDot));
						}
					}

					SMeshletGPU mg{};
					mg.boundSphere.set(center.x, center.y, center.z, radius);
					mg.coneAxisCutoff.set(coneAxis.x, coneAxis.y, coneAxis.z, sinHalfAngle);
					mg.ranges[0] = job.outIndexBase + idxStart; // Global srcIndexOffset
					mg.ranges[1] = idxCount;
					mg.ranges[2] = job.visualId;
					mg.ranges[3] = job.outIndexBase;
					outRes.meshlets.push_back(mg);
				}

				outRes.ok = !outRes.meshlets.empty();
			}
		});

	// Flatten successful visuals into contiguous GPU upload arrays
	std::vector<SMeshletGPU> allMeshlets;
	std::vector<u32> allIndices;
	std::vector<SVisualMetaGPU> allVisualMeta;
	allIndices.reserve(runningIndexOffset);
	allVisualMeta.reserve(jobs.size());

	u32 packedVisualCount = 0;
	u32 packedIndexOffset = 0;
	for (size_t ji = 0; ji < jobs.size(); ++ji)
	{
		if (!results[ji].ok)
			continue;

		const u32 vid = packedVisualCount++;
		const u32 baseIdx = packedIndexOffset;
		const u32 cntIdx = u32(results[ji].indices.size());

		for (auto& m : results[ji].meshlets)
		{
			const u32 localOff = m.ranges[0] - jobs[ji].outIndexBase;
			m.ranges[0] = baseIdx + localOff;
			m.ranges[2] = vid;
			m.ranges[3] = baseIdx;
			allMeshlets.push_back(m);
		}

		allIndices.insert(allIndices.end(), results[ji].indices.begin(), results[ji].indices.end());

		SVisualMetaGPU vm{};
		vm.outIndexBase = baseIdx;
		vm.maxIndexCount = cntIdx;
		vm.baseVertex = jobs[ji].fv->vBase;
		vm.pad = 0;
		allVisualMeta.push_back(vm);

		jobs[ji].fv->m_meshletVisualId = vid;
		packedIndexOffset += cntIdx;
	}

	// Done with temporary CPU copies
	FreeCaptureData();

	if (allMeshlets.empty() || allIndices.empty() || allVisualMeta.empty())
		return;

	// Upload immutable meshlets, source indices, and visual metadata to GPU
	auto createImmutableStructured = [](const void* initPtr, u32 elemCount, u32 stride,
		ID3D11Buffer*& outBuf, ID3D11ShaderResourceView*& outSrv) -> bool
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = elemCount * stride;
		bd.Usage = D3D11_USAGE_IMMUTABLE;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = stride;
		D3D11_SUBRESOURCE_DATA sd{};
		sd.pSysMem = initPtr;
		if (FAILED(HW.pDevice->CreateBuffer(&bd, &sd, &outBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.FirstElement = 0;
		srvd.Buffer.NumElements = elemCount;
		if (FAILED(HW.pDevice->CreateShaderResourceView(outBuf, &srvd, &outSrv)))
			return false;
		return true;
	};

	bool ok = createImmutableStructured(allMeshlets.data(), u32(allMeshlets.size()), sizeof(SMeshletGPU), m_meshletBuf, m_meshletSrv)
		&& createImmutableStructured(allIndices.data(), u32(allIndices.size()), sizeof(u32), m_srcIndicesBuf, m_srcIndicesSrv)
		&& createImmutableStructured(allVisualMeta.data(), u32(allVisualMeta.size()), sizeof(SVisualMetaGPU), m_visualMetaBuf, m_visualMetaSrv);

	if (ok)
	{
		// Allocate GPU-written raw R32_UINT hardware Index Buffer
		D3D11_BUFFER_DESC ibDesc{};
		ibDesc.ByteWidth = u32(allIndices.size()) * sizeof(u32);
		ibDesc.Usage = D3D11_USAGE_DEFAULT;
		ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS;
		ibDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		ok = SUCCEEDED(HW.pDevice->CreateBuffer(&ibDesc, nullptr, &m_culledIB));
		if (ok)
		{
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
			uavd.Format = DXGI_FORMAT_R32_TYPELESS;
			uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uavd.Buffer.FirstElement = 0;
			uavd.Buffer.NumElements = u32(allIndices.size());
			uavd.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
			ok = SUCCEEDED(HW.pDevice->CreateUnorderedAccessView(m_culledIB, &uavd, &m_culledIBUav));
		}
	}

	if (ok)
	{
		// Allocate DrawIndexedInstancedIndirect args buffer (20 bytes / visual)
		D3D11_BUFFER_DESC argDesc{};
		argDesc.ByteWidth = u32(allVisualMeta.size()) * 20u;
		argDesc.Usage = D3D11_USAGE_DEFAULT;
		argDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		argDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		ok = SUCCEEDED(HW.pDevice->CreateBuffer(&argDesc, nullptr, &m_indirectArgsBuf));
		if (ok)
		{
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
			uavd.Format = DXGI_FORMAT_R32_TYPELESS;
			uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uavd.Buffer.FirstElement = 0;
			uavd.Buffer.NumElements = u32(allVisualMeta.size()) * 5u;
			uavd.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
			ok = SUCCEEDED(HW.pDevice->CreateUnorderedAccessView(m_indirectArgsBuf, &uavd, &m_indirectArgsUav));
		}
	}

	if (!ok)
	{
		for (auto& j : jobs)
			j.fv->m_meshletVisualId = u32(-1);
		UnloadLevel();
		Msg("! [Meshlets] Failed to allocate DX11 meshlet GPU buffers; falling back to classic static draws.");
		return;
	}

	m_meshletCount = u32(allMeshlets.size());
	m_visualCount = u32(allVisualMeta.size());
	m_totalIndices = u32(allIndices.size());
	m_buildTimeMs = buildTimer.GetElapsed_ms();
	m_levelReady = true;

	Msg("* [Meshlets] Built %u meshlets across %u static meshes (%u tris, %.1f MB culled IB) in %u ms.",
		m_meshletCount, m_visualCount, m_totalIndices / 3u,
		double(m_totalIndices * 4ull) / (1024.0 * 1024.0), m_buildTimeMs);
}

void CMeshletManager::ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6])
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

bool CMeshletManager::DispatchCull(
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
	bool enableConeCull)
{
	m_cullActive = false;
	if (!ctx || !m_levelReady || m_meshletCount == 0 || m_visualCount == 0)
		return false;
	if (!EnsureShaders())
		return false;

	PROF_EVENT("CMeshletManager::DispatchCull", PROF_CAT(Rendering));

	constexpr u32 kGridStrideX = 1024u;
	const u32 gridX = std::min(m_meshletCount, kGridStrideX);
	const u32 gridY = (m_meshletCount + kGridStrideX - 1u) / kGridStrideX;

	SMeshletCullCB cb{};
	cb.mViewProj = viewProj;
	cb.mPrevView = prevView;
	cb.mPrevViewProj = prevViewProj;
	ExtractFrustumPlanes(viewProj, cb.vFrustumPlanes);
	cb.vCameraPos.set(camPos.x, camPos.y, camPos.z, 0.0f);
	cb.vLightDir.set(lightDir.x, lightDir.y, lightDir.z, 0.0f);
	const bool useHiZ = (!isOrtho && enableHiZ && prevHiZSrv != nullptr && hizWidth > 0 && hizHeight > 0 && hizMipCount > 0);
	cb.vHiZParams.set(float(hizWidth), float(hizHeight), float(hizMipCount > 0 ? (hizMipCount - 1u) : 0u), useHiZ ? 1.0f : 0.0f);
	cb.vPrevProjScale.set(_abs(prevProj._11), _abs(prevProj._22), prevProj._31, prevProj._32);
	cb.vCounts[0] = m_meshletCount;
	cb.vCounts[1] = m_visualCount;
	cb.vCounts[2] = kGridStrideX;
	cb.vCounts[3] = (enableConeCull ? 1u : 0u) | (isOrtho ? 2u : 0u);

	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	std::memcpy(mapped.pData, &cb, sizeof(cb));
	ctx->Unmap(m_cb, 0);

	// Unbind IA index buffer before binding m_culledIBUav for compute write
	ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R16_UINT, 0);

	ID3D11ShaderResourceView* srvs[4] = { m_meshletSrv, m_srcIndicesSrv, m_visualMetaSrv, useHiZ ? prevHiZSrv : nullptr };
	ID3D11UnorderedAccessView* uavs[2] = { m_culledIBUav, m_indirectArgsUav };

	ctx->CSSetConstantBuffers(0, 1, &m_cb);
	ctx->CSSetShaderResources(0, 4, srvs);
	ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);

	// Pass 1: Reset per-visual DrawIndexedInstancedIndirect args
	ctx->CSSetShader(m_csClearArgs, nullptr, 0);
	ctx->Dispatch((m_visualCount + 63u) / 64u, 1u, 1u);

	// Pass 2: Parallel per-meshlet frustum + cone + Hi-Z cull & index compaction
	ctx->CSSetShader(m_csCullMeshlets, nullptr, 0);
	ctx->Dispatch(gridX, gridY, 1u);

	// Cleanly unbind compute UAVs/SRVs so IA can immediately bind m_culledIB
	ID3D11UnorderedAccessView* nullUavs[2] = {};
	ID3D11ShaderResourceView* nullSrvs[4] = {};
	ID3D11Buffer* nullCb = nullptr;
	ctx->CSSetShader(nullptr, nullptr, 0);
	ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
	ctx->CSSetShaderResources(0, 4, nullSrvs);
	ctx->CSSetConstantBuffers(0, 1, &nullCb);
	RCache.InvalidateCSResources(4);
	// Force RCache to re-bind any IB on next classic draw
	RCache.set_Indices(nullptr);

	m_cullActive = true;
	if (!isOrtho && m_dumpRequested.exchange(false, std::memory_order_acq_rel))
		DumpStats(ctx);
	return true;
}

void CMeshletManager::DumpStats(ID3D11DeviceContext* ctx)
{
	if (!m_levelReady || !m_indirectArgsBuf || !ctx || !HW.pDevice)
	{
		Msg("* [Meshlets] Not active (levelReady=%d, r4_meshlets=%d).", m_levelReady ? 1 : 0, ps_r4_meshlets);
		return;
	}

	D3D11_BUFFER_DESC sd{};
	sd.ByteWidth = m_visualCount * 20u;
	sd.Usage = D3D11_USAGE_STAGING;
	sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Buffer* staging = nullptr;
	if (FAILED(HW.pDevice->CreateBuffer(&sd, nullptr, &staging)) || !staging)
		return;

	ctx->CopyResource(staging, m_indirectArgsBuf);
	D3D11_MAPPED_SUBRESOURCE mapped{};
	u64 survivingIndices = 0;
	u32 nonZeroVisuals = 0;
	if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
	{
		const u32* args = static_cast<const u32*>(mapped.pData);
		for (u32 v = 0; v < m_visualCount; ++v)
		{
			const u32 ic = args[v * 5u + 0u];
			survivingIndices += ic;
			if (ic > 0) ++nonZeroVisuals;
		}
		ctx->Unmap(staging, 0);
	}
	staging->Release();

	const u64 totalTris = m_totalIndices / 3u;
	const u64 keptTris = survivingIndices / 3u;
	const double culledPct = totalTris > 0 ? (100.0 * double(totalTris - keptTris) / double(totalTris)) : 0.0;
	Msg("* [Meshlets] meshes=%u (active=%u) | meshlets=%u | tris=%llu/%llu (%.1f%% GPU-culled) | build=%u ms",
		m_visualCount, nonZeroVisuals, m_meshletCount,
		(unsigned long long)keptTris, (unsigned long long)totalTris, culledPct, m_buildTimeMs);
}

#endif // USE_DX11
