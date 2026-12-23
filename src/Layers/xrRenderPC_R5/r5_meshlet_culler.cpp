#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_meshlet_culler.h"
#include "r5.h"
#include "r5_dxr.h"
#include "r5_console.h"
#include "../xrRender/uv_density.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRender/FVisual.h"
#include "../xrRender/FTreeVisual.h"
#include "../../xrEngine/fmesh.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrCore/profiler.h"
#include "../../3rd party/meshoptimizer/meshoptimizer.h"

#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_map>

namespace
{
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

	bool FindTexcoord0(const D3DVERTEXELEMENT9* dcl, u16& outOffset, u8& outType)
	{
		if (!dcl)
			return false;
		for (int i = 0; i < MAXD3DDECLLENGTH; ++i)
		{
			if (dcl[i].Stream == 0xFF || dcl[i].Type == D3DDECLTYPE_UNUSED)
				break;
			if (dcl[i].Stream == 0 && dcl[i].Usage == D3DDECLUSAGE_TEXCOORD && dcl[i].UsageIndex == 0)
			{
				outOffset = dcl[i].Offset;
				outType = dcl[i].Type;
				return true;
			}
		}
		return false;
	}

	bool VisualIsAlphaTestedFoliage(const dxRender_Visual* fv)
	{
		if (!fv || !fv->shader)
			return false;
		ShaderElement* E = fv->shader->E[0]._get();
		if (!E || E->passes.empty())
			return false;
		SPass* P = E->passes[0]._get();
		if (!P)
			return false;
		// Reject alpha-blended glass/water; accept alpha-tested cutouts (aref) and static trees
		if (P->state && P->state->state && P->state->state->GetDesc().blend.RenderTarget[0].BlendEnable)
			return false;
		const bool hasAref =
			(P->vs && P->vs->cName.size() && strstr(P->vs->cName.c_str(), "aref")) ||
			(P->ps && P->ps->cName.size() && strstr(P->ps->cName.c_str(), "aref"));
		return hasAref;
	}
}

ref_texture ResolveVisualBaseTexture(const dxRender_Visual* fv)
{
	if (!fv || !fv->shader)
		return {};
	ShaderElement* E = fv->shader->E[0]._get();
	if (!E || E->passes.empty())
		return {};
	SPass* P = E->passes[0]._get();
	if (!P || !P->T || P->T->empty())
		return {};
	u32 wantStage = u32(-1);
	if (P->constants)
	{
		if (auto c = P->constants->get("s_base"))
			wantStage = c->samp.index;
	}
	ref_texture firstValid;
	for (const auto& entry : *P->T)
	{
		if (!entry.second || !entry.second->cName.size())
			continue;
		const char* name = entry.second->cName.c_str();
		if (name[0] == '$')
			continue;
		if (wantStage != u32(-1) && entry.first == wantStage)
			return entry.second;
		if (!firstValid)
			firstValid = entry.second;
	}
	return firstValid;
}

namespace
{
	bool VisualIsLandscape(const Fvisual* fv)
	{
		if (!fv || !fv->shader)
			return false;
		ShaderElement* E = fv->shader->E[0]._get();
		return E && (E->flags.isLandscape || E->flags.bLandscape);
	}

	bool VisualMayBeTwoSided(const dxRender_Visual* fv)
	{
		if (!fv || !fv->shader)
			return true;
		ShaderElement* E = fv->shader->E[0]._get();
		if (!E || E->passes.empty())
			return true;
		SPass* P = E->passes[0]._get();
		if (!P || !P->state || !P->state->state)
			return true;
		return P->state->state->GetDesc().rasterizer.CullMode == D3D12_CULL_MODE_NONE;
	}

	bool VisualIsOpaqueSolidForHwShadow(const dxRender_Visual* fv)
	{
		if (!fv || !fv->shader)
			return false;
		// Check shadow element (SE_R2_SHADOW = 4) if present, else main element 0
		ShaderElement* E = fv->shader->E[SE_R2_SHADOW]._get();
		if (!E || E->passes.empty())
			E = fv->shader->E[0]._get();
		if (!E || E->passes.empty())
			return false;
		SPass* P = E->passes[0]._get();
		if (!P)
			return false;
		// Skip alpha-tested (aref) or alpha-blended meshes so HW depth-only MS never loses cutouts
		if (P->vs && P->vs->cName.size() && strstr(P->vs->cName.c_str(), "aref"))
			return false;
		if (P->ps && P->ps->cName.size() && strstr(P->ps->cName.c_str(), "aref"))
			return false;
		if (P->state && P->state->state)
		{
			const auto& desc = P->state->state->GetDesc();
			if (desc.blend.RenderTarget[0].BlendEnable || desc.rasterizer.CullMode == D3D12_CULL_MODE_NONE)
				return false;
		}
		return true;
	}

	// Upload static structured buffer via synchronous immediate staging (safe during level_Load when !IsFrameActive)
	bool UploadStaticStructuredBuffer(
		xrDX12::CDx12NativeBuffer& buf,
		const char* name,
		const void* data,
		u32 elemCount,
		u32 strideBytes)
	{
		if (!data || elemCount == 0 || strideBytes == 0)
			return false;
		if (!buf.CreateStructured(name, elemCount, strideBytes, false))
			return false;

		const uint64_t totalBytes = uint64_t(elemCount) * strideBytes;
		xrDX12::SGpuAllocation staging;
		void* mapped = nullptr;
		if (!xrDX12::CDx12Allocator::Instance().CreateStagingBuffer(totalBytes, staging, &mapped) || !mapped)
		{
			buf.Destroy();
			return false;
		}
		memcpy(mapped, data, static_cast<size_t>(totalBytes));
		staging.resource->Unmap(0, nullptr);

		auto& dev = xrDX12::CDx12Device::Instance();
		bool inlineOnFrame = false;
		ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
		if (!cmd)
		{
			staging.Reset();
			buf.Destroy();
			return false;
		}

		buf.TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		dev.FlushBarriers(cmd);
		cmd->CopyBufferRegion(buf.GetResource(), 0, staging.resource, 0, totalBytes);
		buf.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		dev.FlushBarriers(cmd);

		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);
		return true;
	}
} // namespace

CMeshletManagerDX12& CMeshletManagerDX12::Instance()
{
	static CMeshletManagerDX12 s_instance;
	return s_instance;
}

void CMeshletManagerDX12::FreeCaptureData()
{
	std::vector<std::vector<Fvector>>().swap(m_capPositions);
	std::vector<std::vector<Fvector2>>().swap(m_capUVs);
	std::vector<std::vector<u16>>().swap(m_capIndices);
}

void CMeshletManagerDX12::BeginLevelCapture()
{
	UnloadLevel();
	FreeCaptureData();
}

void CMeshletManagerDX12::CaptureVB(u32 vbId, const D3DVERTEXELEMENT9* dcl, const BYTE* data, u32 vCount, u32 vStride)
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

	auto& dstUv = m_capUVs[vbId];
	dstUv.assign(vCount, Fvector2{ 0.0f, 0.0f });
	u16 tcOff = 0;
	u8 tcType = D3DDECLTYPE_UNUSED;
	if (FindTexcoord0(dcl, tcOff, tcType))
	{
		if ((tcType == D3DDECLTYPE_FLOAT2 || tcType == D3DDECLTYPE_FLOAT3 || tcType == D3DDECLTYPE_FLOAT4) &&
			u32(tcOff) + sizeof(Fvector2) <= vStride)
		{
			for (u32 i = 0; i < vCount; ++i)
				std::memcpy(&dstUv[i], data + size_t(i) * vStride + tcOff, sizeof(Fvector2));
		}
		else if ((tcType == D3DDECLTYPE_SHORT2 || tcType == D3DDECLTYPE_SHORT4) &&
			u32(tcOff) + 4u <= vStride)
		{
			for (u32 i = 0; i < vCount; ++i)
			{
				int16_t s[2]{};
				std::memcpy(s, data + size_t(i) * vStride + tcOff, sizeof(s));
				dstUv[i].set(float(s[0]) * (1.0f / 1024.0f), float(s[1]) * (1.0f / 1024.0f));
			}
		}
		else if ((tcType == D3DDECLTYPE_SHORT2N || tcType == D3DDECLTYPE_SHORT4N) &&
			u32(tcOff) + 4u <= vStride)
		{
			for (u32 i = 0; i < vCount; ++i)
			{
				int16_t s[2]{};
				std::memcpy(s, data + size_t(i) * vStride + tcOff, sizeof(s));
				dstUv[i].set(float(s[0]) * (1.0f / 32767.0f), float(s[1]) * (1.0f / 32767.0f));
			}
		}
	}
}

void CMeshletManagerDX12::CaptureIB(u32 ibId, const u16* data, u32 iCount)
{
	if (!data || iCount == 0)
		return;
	if (ibId >= m_capIndices.size())
		m_capIndices.resize(ibId + 1);

	auto& dst = m_capIndices[ibId];
	dst.assign(data, data + iCount);
}

void CMeshletManagerDX12::UnloadLevel()
{
	m_levelReady = false;
	m_cullActive = false;
	m_hwShadowActive = false;
	m_meshletCount = 0;
	m_hwMeshletCount = 0;
	m_visualCount = 0;
	m_totalIndices = 0;
	m_buildTimeMs = 0;

	m_meshletBuf.Destroy();
	m_srcIndicesBuf.Destroy();
	m_visualMetaBuf.Destroy();
	m_culledIB.Destroy();
	m_indirectArgsBuf.Destroy();

	m_hwMeshletBuf.Destroy();
	m_hwPositionsBuf.Destroy();
	m_hwVertIndicesBuf.Destroy();
	m_hwPrimIndicesBuf.Destroy();
	CDxrManagerDX12::Instance().UnloadLevel();
	FreeCaptureData();
}

void CMeshletManagerDX12::Destroy()
{
	UnloadLevel();
	CDxrManagerDX12::Instance().Destroy();
	m_csClearArgs.reset();
	m_csCullMeshlets.reset();
	m_asShadow.reset();
	m_msShadow.reset();
	m_shadersAttempted = false;
	m_shadersReady = false;
	m_hwShadersAttempted = false;
	m_hwShadersReady = false;
}

bool CMeshletManagerDX12::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted)
		return false;
	m_shadersAttempted = true;

	using xrDX12::EShaderStage;
	using xrDX12::NativePass::CompileShader;
	m_csClearArgs    = CompileShader("native_meshlet_cull.cs", EShaderStage::Compute, nullptr, 0, "CSClearVisualArgs");
	m_csCullMeshlets = CompileShader("native_meshlet_cull.cs", EShaderStage::Compute, nullptr, 0, "CSCullMeshlets");

	m_shadersReady = (m_csClearArgs != nullptr && m_csCullMeshlets != nullptr);
	return m_shadersReady;
}

bool CMeshletManagerDX12::EnsureHwMeshShaders()
{
	if (m_hwShadersReady)
		return true;
	if (m_hwShadersAttempted)
		return false;
	m_hwShadersAttempted = true;

	const auto& dev = xrDX12::CDx12Device::Instance();
	const auto& caps = dev.GetCaps();
	if (!caps.supportsMeshShaders || !caps.supportsShaderModel66 ||
		!xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig() ||
		!xrShaderCompiler::IsDxcAvailable())
	{
		return false;
	}

	auto as = std::make_unique<xrDX12::CDx12ShaderModule>();
	auto ms = std::make_unique<xrDX12::CDx12ShaderModule>();
	if (as->CompileFileDXIL("native_meshlet_ms.hlsl", "ASMain", xrDX12::EShaderStage::Amplification) &&
		ms->CompileFileDXIL("native_meshlet_ms.hlsl", "MSMain", xrDX12::EShaderStage::Mesh))
	{
		m_asShadow = std::move(as);
		m_msShadow = std::move(ms);
		m_hwShadersReady = true;
		Msg("* [DX12 MeshShaders] SM 6.6 Bindless Hardware Amplification + Mesh Shaders (as_6_6 / ms_6_6) compiled & READY.");
		return true;
	}

	Msg("~ [DX12 MeshShaders] DXC AS/MS compile unavailable; using DX12 CS + ExecuteIndirect meshlet path.");
	return false;
}

void CMeshletManagerDX12::BuildFromVisuals(
	const xr_vector<dxRender_Visual*>& visuals,
	const xr_vector<ID3DVertexBuffer*>& nVB,
	const xr_vector<ID3DIndexBuffer*>& nIB)
{
	if (!xrDX12::CDx12Device::Instance().IsCreated() || m_capPositions.empty() || m_capIndices.empty())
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

	// Fill dxRender_Visual::uv_density of level static meshes and trees for screen-size texture streaming
	tbb::parallel_for(size_t(0), size_t(visuals.size()), [&](size_t vi)
	{
		dxRender_Visual* v = visuals[vi];
		const IRender_Mesh* mesh = nullptr;
		float uvAdjust = 1.f;
		float meshScale = 1.f;
		if (!v)
			return;
		if (v->Type == MT_NORMAL || v->Type == MT_PROGRESSIVE)
		{
			mesh = static_cast<Fvisual*>(v);
		}
		else if (v->Type == MT_TREE_ST || v->Type == MT_TREE_PM)
		{
			const FTreeVisual* tree = static_cast<FTreeVisual*>(v);
			mesh = tree;
			// CaptureVB decoded SHORT2 by 1/1024; rescale to FTreeVisual_quant
			uvAdjust = 1024.f / float(FTreeVisual_quant);
			meshScale = tree->GetScale();
		}
		if (!mesh || !(meshScale > 0.f))
			return;
		const auto vb = vbLookup.find(mesh->p_rm_Vertices);
		const auto ib = ibLookup.find(mesh->p_rm_Indices);
		if (vb == vbLookup.end() || ib == ibLookup.end() ||
			vb->second >= m_capPositions.size() || vb->second >= m_capUVs.size() || ib->second >= m_capIndices.size())
			return;
		const auto& posVec = m_capPositions[vb->second];
		const auto& uvVec = m_capUVs[vb->second];
		const auto& idxVec = m_capIndices[ib->second];
		if (size_t(mesh->vBase) + mesh->vCount > posVec.size() ||
			size_t(mesh->vBase) + mesh->vCount > uvVec.size() ||
			size_t(mesh->iBase) + mesh->iCount > idxVec.size())
			return;
		const Fvector* pos = posVec.data() + mesh->vBase;
		const Fvector2* uv = uvVec.data() + mesh->vBase;
		v->uv_density = MeasureUvDensity(idxVec.data() + mesh->iBase, mesh->iCount, mesh->vCount,
			[&](u32 i) -> const Fvector& { return pos[i]; },
			[&](u32 i) { return Fvector2().set(uv[i].x * uvAdjust, uv[i].y * uvAdjust); }) / meshScale;
	});

	struct SVisualJob
	{
		Fvisual* fv = nullptr;
		u32 vbId = 0;
		u32 ibId = 0;
		u32 visualId = 0;
		u32 outIndexBase = 0;
		bool twoSided = false;
		bool hwShadowOk = false;
	};

	std::vector<SVisualJob> jobs;
	u32 runningIndexOffset = 0;

	for (dxRender_Visual* baseV : visuals)
	{
		if (!baseV || baseV->Type != MT_NORMAL)
			continue;

		Fvisual* fv = static_cast<Fvisual*>(baseV);
		fv->m_meshletVisualId = u32(-1);
		fv->m_meshletHwShadow = false;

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
		job.twoSided = VisualMayBeTwoSided(fv);
		job.hwShadowOk = !job.twoSided && VisualIsOpaqueSolidForHwShadow(fv);
		jobs.push_back(job);
	}

	// Sort meshlet visuals by (SPass state/shaders/textures, rm_geom) BEFORE assigning visualId
	// so GPU-driven Multi-Draw ExecuteIndirect can batch same-pass + same-VB meshes consecutively!
	std::sort(jobs.begin(), jobs.end(), [](const SVisualJob& a, const SVisualJob& b)
	{
		const SPass* pa = (a.fv->shader && a.fv->shader->E[0] && !a.fv->shader->E[0]->passes.empty()) ? a.fv->shader->E[0]->passes[0]._get() : nullptr;
		const SPass* pb = (b.fv->shader && b.fv->shader->E[0] && !b.fv->shader->E[0]->passes.empty()) ? b.fv->shader->E[0]->passes[0]._get() : nullptr;
		const void* sa = pa ? static_cast<const void*>(pa->state._get()) : nullptr;
		const void* sb = pb ? static_cast<const void*>(pb->state._get()) : nullptr;
		if (sa != sb) return sa < sb;
		const void* vsa = pa ? static_cast<const void*>(pa->vs._get()) : nullptr;
		const void* vsb = pb ? static_cast<const void*>(pb->vs._get()) : nullptr;
		if (vsa != vsb) return vsa < vsb;
		const void* psa = pa ? static_cast<const void*>(pa->ps._get()) : nullptr;
		const void* psb = pb ? static_cast<const void*>(pb->ps._get()) : nullptr;
		if (psa != psb) return psa < psb;
		const void* ta = pa ? static_cast<const void*>(pa->T._get()) : nullptr;
		const void* tb = pb ? static_cast<const void*>(pb->T._get()) : nullptr;
		if (ta != tb) return ta < tb;
		if (a.fv->rm_geom._get() != b.fv->rm_geom._get())
			return a.fv->rm_geom._get() < b.fv->rm_geom._get();
		return a.fv < b.fv;
	});

	for (size_t ji = 0; ji < jobs.size(); ++ji)
	{
		jobs[ji].visualId = u32(ji);
		jobs[ji].outIndexBase = runningIndexOffset;
		runningIndexOffset += jobs[ji].fv->iCount;
	}

	if (jobs.empty())
	{
		FreeCaptureData();
		return;
	}

	struct SVisualResult
	{
		std::vector<SMeshletGPU>   meshlets;
		std::vector<u32>           indices;
		std::vector<SHwMeshletGPU> hwMeshlets;
		std::vector<Fvector>       hwPositions;
		std::vector<u32>           hwVertIndices;
		std::vector<u32>           hwPrimIndices;
		bool ok = false;
	};

	std::vector<SVisualResult> results(jobs.size());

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

				meshopt_optimizeVertexCache(idxOpt.data(), idxIn.data(), fv->iCount, fv->vCount);

				const u32 totalTris = fv->iCount / 3u;
				const u32 numMeshlets = (totalTris + MAX_TRIS_PER_MESHLET - 1u) / MAX_TRIS_PER_MESHLET;

				auto& outRes = results[ji];
				outRes.meshlets.reserve(numMeshlets);
				outRes.indices = std::move(idxOpt);

				// 1. Build Tier 2 128-tri CS + ExecuteIndirect meshlets
				for (u32 m = 0; m < numMeshlets; ++m)
				{
					const u32 triStart = m * MAX_TRIS_PER_MESHLET;
					const u32 triCount = std::min(MAX_TRIS_PER_MESHLET, totalTris - triStart);
					const u32 idxStart = triStart * 3u;
					const u32 idxCount = triCount * 3u;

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
							n.crossproduct(e1, e2);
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
					float sinHalfAngle = 1.0f;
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
					mg.ranges[0] = job.outIndexBase + idxStart;
					mg.ranges[1] = idxCount;
					mg.ranges[2] = job.visualId;
					mg.ranges[3] = job.outIndexBase;
					outRes.meshlets.push_back(mg);
				}

				// 2. Pack Tier 1 Hardware Mesh Shader clusters (strict <= 64 unique verts, <= 126 tris)
				if (job.hwShadowOk)
				{
					outRes.hwPositions.assign(srcPos.begin() + fv->vBase, srcPos.begin() + fv->vBase + fv->vCount);
					u32 curVerts[HW_MAX_VERTS_PER_MESHLET];
					u32 curPrims[HW_MAX_TRIS_PER_MESHLET];
					u32 vCnt = 0;
					u32 tCnt = 0;

					auto flushHwMeshlet = [&]()
					{
						if (tCnt == 0 || vCnt == 0)
							return;

						Fvector bmin{ flt_max, flt_max, flt_max };
						Fvector bmax{ -flt_max, -flt_max, -flt_max };
						Fvector avgNormal{ 0.f, 0.f, 0.f };
						Fvector triNormals[HW_MAX_TRIS_PER_MESHLET];
						u32 nCnt = 0;

						for (u32 i = 0; i < vCnt; ++i)
						{
							const Fvector& p = outRes.hwPositions[curVerts[i]];
							bmin.min(p);
							bmax.max(p);
						}
						for (u32 t = 0; t < tCnt; ++t)
						{
							const u32 pk = curPrims[t];
							const Fvector& p0 = outRes.hwPositions[curVerts[pk & 0xFFu]];
							const Fvector& p1 = outRes.hwPositions[curVerts[(pk >> 8u) & 0xFFu]];
							const Fvector& p2 = outRes.hwPositions[curVerts[(pk >> 16u) & 0xFFu]];
							Fvector e1, e2, n;
							e1.sub(p1, p0);
							e2.sub(p2, p0);
							n.crossproduct(e1, e2);
							const float l2 = n.square_magnitude();
							if (l2 > 1e-12f)
							{
								n.mul(1.0f / _sqrt(l2));
								triNormals[nCnt++] = n;
								avgNormal.add(n);
							}
						}

						Fvector center;
						center.add(bmin, bmax).mul(0.5f);
						float rSq = 0.0f;
						for (u32 i = 0; i < vCnt; ++i)
						{
							const float d2 = center.distance_to_sqr(outRes.hwPositions[curVerts[i]]);
							if (d2 > rSq) rSq = d2;
						}
						const float radius = _sqrt(rSq) + 0.02f;

						Fvector coneAxis{ 0.f, 1.f, 0.f };
						float sinHalf = 1.0f;
						const float avgL2 = avgNormal.square_magnitude();
						if (nCnt > 0 && avgL2 > 1e-6f)
						{
							coneAxis.mul(avgNormal, 1.0f / _sqrt(avgL2));
							float minDot = 1.0f;
							for (u32 i = 0; i < nCnt; ++i)
								minDot = std::min(minDot, coneAxis.dotproduct(triNormals[i]));
							if (minDot > 0.15f)
								sinHalf = _sqrt(std::max(0.0f, 1.0f - minDot * minDot));
						}

						SHwMeshletGPU hm{};
						hm.boundSphere.set(center.x, center.y, center.z, radius);
						hm.coneAxisCutoff.set(coneAxis.x, coneAxis.y, coneAxis.z, sinHalf);
						hm.packed[0] = u32(outRes.hwVertIndices.size());
						hm.packed[1] = u32(outRes.hwPrimIndices.size());
						hm.packed[2] = vCnt;
						hm.packed[3] = tCnt;
						outRes.hwMeshlets.push_back(hm);

						outRes.hwVertIndices.insert(outRes.hwVertIndices.end(), curVerts, curVerts + vCnt);
						outRes.hwPrimIndices.insert(outRes.hwPrimIndices.end(), curPrims, curPrims + tCnt);
						vCnt = 0;
						tCnt = 0;
					};

					auto findOrCount = [&](u32 v, u32& outLocal) -> bool
					{
						for (u32 i = 0; i < vCnt; ++i)
						{
							if (curVerts[i] == v) { outLocal = i; return true; }
						}
						return false;
					};

					for (u32 t = 0; t < totalTris; ++t)
					{
						const u32 v0 = outRes.indices[t * 3u + 0u];
						const u32 v1 = outRes.indices[t * 3u + 1u];
						const u32 v2 = outRes.indices[t * 3u + 2u];
						u32 l0 = 0, l1 = 0, l2 = 0;
						const bool h0 = findOrCount(v0, l0);
						const bool h1 = findOrCount(v1, l1);
						const bool h2 = findOrCount(v2, l2);
						u32 needed = (!h0 ? 1u : 0u) + (!h1 && v1 != v0 ? 1u : 0u) + (!h2 && v2 != v0 && v2 != v1 ? 1u : 0u);
						if (tCnt >= HW_MAX_TRIS_PER_MESHLET || (vCnt + needed) > HW_MAX_VERTS_PER_MESHLET)
							flushHwMeshlet();

						auto addVert = [&](u32 v) -> u32
						{
							for (u32 i = 0; i < vCnt; ++i)
								if (curVerts[i] == v) return i;
							curVerts[vCnt] = v;
							return vCnt++;
						};
						l0 = addVert(v0);
						l1 = addVert(v1);
						l2 = addVert(v2);
						curPrims[tCnt++] = (l0 & 0xFFu) | ((l1 & 0xFFu) << 8u) | ((l2 & 0xFFu) << 16u);
					}
					flushHwMeshlet();
				}

				outRes.ok = !outRes.meshlets.empty();
			}
		});

	// Flatten successful visuals into GPU upload arrays
	std::vector<SMeshletGPU>    allMeshlets;
	std::vector<u32>            allIndices;
	std::vector<SVisualMetaGPU> allVisualMeta;
	std::vector<SHwMeshletGPU>  allHwMeshlets;
	std::vector<Fvector>        allHwPositions;
	std::vector<u32>            allHwVertIndices;
	std::vector<u32>            allHwPrimIndices;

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

		if (!results[ji].hwMeshlets.empty())
		{
			const u32 posBase = u32(allHwPositions.size());
			const u32 vIdxBase = u32(allHwVertIndices.size());
			const u32 pIdxBase = u32(allHwPrimIndices.size());
			allHwPositions.insert(allHwPositions.end(), results[ji].hwPositions.begin(), results[ji].hwPositions.end());
			for (u32 lv : results[ji].hwVertIndices)
				allHwVertIndices.push_back(posBase + lv);
			allHwPrimIndices.insert(allHwPrimIndices.end(), results[ji].hwPrimIndices.begin(), results[ji].hwPrimIndices.end());
			for (auto hm : results[ji].hwMeshlets)
			{
				hm.packed[0] += vIdxBase;
				hm.packed[1] += pIdxBase;
				allHwMeshlets.push_back(hm);
			}
			jobs[ji].fv->m_meshletHwShadow = true;
		}
	}

	// Collect the level for ray tracing: all solid geometry as one shape, all alpha-tested geometry as another,
	// and one shape per tree model that every copy of the tree shares
	CDxrManagerDX12::SDxrLevelGeometry dxrGeometry;
	auto& dxrMaterials = dxrGeometry.materials;
	std::vector<u32> dxrSolidIndices, dxrAlphaIndices, dxrTreeIndices;
	std::vector<CDxrManagerDX12::SDxrModel> dxrTreeModels;     // firstIndex counts from the first tree index
	std::vector<CDxrManagerDX12::SDxrPlacement> dxrTrees;
	if (xrDX12::CDx12Device::Instance().GetCaps().supportsRaytracing11)
	{
		std::unordered_map<const void*, u32> matLookup;
		std::map<std::array<u32, 4>, u32> treeModels;
		auto getOrAddMat = [&](const ref_texture& tex, u32 flags, float alphaRef) -> u32
		{
			const void* key = reinterpret_cast<const void*>(
				reinterpret_cast<uintptr_t>(tex._get()) ^ (uintptr_t(flags) * 0x9E3779B97F4A7C15ull));
			auto it = matLookup.find(key);
			if (it != matLookup.end())
				return it->second;
			const u32 id = u32(dxrMaterials.size());
			CDxrManagerDX12::SDxrMaterialInit mi{};
			mi.tex = tex;
			mi.flags = flags;
			mi.alphaRef = alphaRef;
			mi.roughness = (flags & 2u) ? 0.85f : 0.65f;
			dxrMaterials.push_back(std::move(mi));
			matLookup[key] = id;
			return id;
		};

		for (dxRender_Visual* baseV : visuals)
		{
			// MT_NORMAL is in world space, trees are in model space and placed with their own matrix
			if (!baseV || (baseV->Type != MT_NORMAL && baseV->Type != MT_TREE_ST && baseV->Type != MT_TREE_PM))
				continue;
			const FTreeVisual* tree = baseV->Type != MT_NORMAL ? static_cast<const FTreeVisual*>(baseV) : nullptr;
			const IRender_Mesh* fv = tree ? static_cast<const IRender_Mesh*>(tree) : static_cast<const Fvisual*>(baseV);
			u32 iBase = fv->iBase, iCount = fv->iCount;
			if (baseV->Type == MT_TREE_PM)
			{
				// The index range holds every detail level, the first one is the full model
				const FSlideWindowItem* swi = static_cast<const FTreeVisual_PM*>(tree)->GetSWI();
				if (!swi || swi->count == 0)
					continue;
				iBase += swi->sw[0].offset;
				iCount = swi->sw[0].num_tris * 3u;
			}
			if (iCount < 3u || (iCount % 3u) != 0 || fv->vCount == 0)
				continue;

			const bool isAlphaFoliage = VisualIsAlphaTestedFoliage(baseV);
			const bool isOpaqueSolid = (!isAlphaFoliage && VisualIsOpaqueSolidForHwShadow(baseV));
			if (!isOpaqueSolid && !isAlphaFoliage)
				continue;

			auto vbIt = vbLookup.find(fv->p_rm_Vertices);
			auto ibIt = ibLookup.find(fv->p_rm_Indices);
			if (vbIt == vbLookup.end() || ibIt == ibLookup.end())
				continue;
			const u32 vbId = vbIt->second;
			const u32 ibId = ibIt->second;
			if (vbId >= m_capPositions.size() || m_capPositions[vbId].empty() ||
				ibId >= m_capIndices.size() || m_capIndices[ibId].empty())
				continue;
			if (fv->vBase + fv->vCount > m_capPositions[vbId].size() ||
				iBase + iCount > m_capIndices[ibId].size())
				continue;

			const auto& srcPos = m_capPositions[vbId];
			const auto& srcUv  = (vbId < m_capUVs.size() && m_capUVs[vbId].size() == srcPos.size()) ? m_capUVs[vbId] : std::vector<Fvector2>();
			const auto& srcIdx = m_capIndices[ibId];

			u32 maxLocalV = 0;
			for (u32 k = 0; k < iCount; ++k)
				if (srcIdx[iBase + k] > maxLocalV) maxLocalV = srcIdx[iBase + k];
			if (maxLocalV >= fv->vCount)
				continue;

			// Copies of a tree share its vertex and index range
			if (tree)
			{
				const auto [it, isNew] = treeModels.try_emplace({ vbId, fv->vBase, ibId, iBase }, u32(dxrTreeModels.size()));
				if (!isNew)
				{
					dxrTrees.push_back({ tree->GetXform(), it->second });
					continue;
				}
			}

			const ref_texture baseTex = ResolveVisualBaseTexture(baseV);
			const u32 matFlags = isAlphaFoliage ? (1u | 2u | 4u) : (VisualMayBeTwoSided(baseV) ? 4u : 0u);
			const u32 matId = getOrAddMat(baseTex, matFlags, isAlphaFoliage ? 0.42f : 0.0f);

			// Compute smooth area-weighted vertex normals directly from world triangle positions
			std::vector<Fvector> smoothN(fv->vCount, Fvector{ 0.f, 0.f, 0.f });
			for (u32 k = 0; k < iCount; k += 3u)
			{
				const u32 i0 = srcIdx[iBase + k + 0u];
				const u32 i1 = srcIdx[iBase + k + 1u];
				const u32 i2 = srcIdx[iBase + k + 2u];
				const Fvector& p0 = srcPos[fv->vBase + i0];
				const Fvector& p1 = srcPos[fv->vBase + i1];
				const Fvector& p2 = srcPos[fv->vBase + i2];
				Fvector e1, e2, fn;
				e1.sub(p1, p0);
				e2.sub(p2, p0);
				fn.crossproduct(e1, e2);
				smoothN[i0].add(fn);
				smoothN[i1].add(fn);
				smoothN[i2].add(fn);
			}

			auto& dstVerts = dxrGeometry.verts;
			auto& dstIdx   = tree ? dxrTreeIndices : (isAlphaFoliage ? dxrAlphaIndices : dxrSolidIndices);
			if (tree)
			{
				dxrTrees.push_back({ tree->GetXform(), u32(dxrTreeModels.size()) });
				dxrTreeModels.push_back({ u32(dstIdx.size()), iCount, isOpaqueSolid });
			}
			const float uvScale = tree ? 1024.0f / float(FTreeVisual_quant) : 1.0f; // captured with the level's scale
			const u32 vertBase = u32(dstVerts.size());
			dstVerts.resize(vertBase + fv->vCount);
			for (u32 v = 0; v < fv->vCount; ++v)
			{
				auto& dv = dstVerts[vertBase + v];
				dv.pos = srcPos[fv->vBase + v];
				dv.matId = matId;
				dv.uv = !srcUv.empty() ? srcUv[fv->vBase + v] : Fvector2{ 0.f, 0.f };
				dv.uv.mul(uvScale);
				dv.packedNormal = CDxrManagerDX12::PackOctNormal(smoothN[v]);
				dv.pad = 0u;
			}
			for (u32 k = 0; k < iCount; ++k)
				dstIdx.push_back(vertBase + srcIdx[iBase + k]);
		}
	}

	FreeCaptureData();

	if (allMeshlets.empty() || allIndices.empty() || allVisualMeta.empty())
		return;

	bool ok =
		UploadStaticStructuredBuffer(m_meshletBuf, "r5_meshlets", allMeshlets.data(), u32(allMeshlets.size()), sizeof(SMeshletGPU)) &&
		UploadStaticStructuredBuffer(m_srcIndicesBuf, "r5_meshlet_src_idx", allIndices.data(), u32(allIndices.size()), sizeof(u32)) &&
		UploadStaticStructuredBuffer(m_visualMetaBuf, "r5_meshlet_vmeta", allVisualMeta.data(), u32(allVisualMeta.size()), sizeof(SVisualMetaGPU)) &&
		m_culledIB.CreateRaw("r5_meshlet_culled_ib", u32(allIndices.size()) * sizeof(u32), true) &&
		m_indirectArgsBuf.CreateRaw("r5_meshlet_indirect_args", u32(allVisualMeta.size()) * 20u, true);

	if (!ok)
	{
		for (auto& j : jobs)
		{
			j.fv->m_meshletVisualId = u32(-1);
			j.fv->m_meshletHwShadow = false;
		}
		UnloadLevel();
		Msg("! [DX12 Meshlets] Failed to allocate meshlet GPU buffers; falling back to classic static draws.");
		return;
	}

	// Upload optional Tier 1 Hardware Mesh Shader buffers
	if (!allHwMeshlets.empty() && !allHwPositions.empty())
	{
		const bool hwOk =
			UploadStaticStructuredBuffer(m_hwMeshletBuf, "r5_hw_meshlets", allHwMeshlets.data(), u32(allHwMeshlets.size()), sizeof(SHwMeshletGPU)) &&
			UploadStaticStructuredBuffer(m_hwPositionsBuf, "r5_hw_meshlet_pos", allHwPositions.data(), u32(allHwPositions.size()), sizeof(Fvector)) &&
			UploadStaticStructuredBuffer(m_hwVertIndicesBuf, "r5_hw_meshlet_vidx", allHwVertIndices.data(), u32(allHwVertIndices.size()), sizeof(u32)) &&
			UploadStaticStructuredBuffer(m_hwPrimIndicesBuf, "r5_hw_meshlet_pidx", allHwPrimIndices.data(), u32(allHwPrimIndices.size()), sizeof(u32));
		if (hwOk)
		{
			m_hwMeshletCount = u32(allHwMeshlets.size());
			EnsureHwMeshShaders();
		}
		else
		{
			for (auto& j : jobs) j.fv->m_meshletHwShadow = false;
		}
	}

	if (!dxrSolidIndices.empty())
	{
		// With ray tracing off this stays in system memory, so it costs no video memory until it is used
		auto& g = dxrGeometry;
		auto addLevelShape = [&](const std::vector<u32>& indices, bool opaque)
		{
			g.placements.push_back({ Fidentity, u32(g.models.size()) });
			g.models.push_back({ u32(g.indices.size()), u32(indices.size()), opaque });
			g.indices.insert(g.indices.end(), indices.begin(), indices.end());
		};
		addLevelShape(dxrSolidIndices, true);
		if (!dxrAlphaIndices.empty())
			addLevelShape(dxrAlphaIndices, false);

		const u32 firstTreeModel = u32(g.models.size());
		const u32 firstTreeIndex = u32(g.indices.size());
		for (auto& model : dxrTreeModels)
			g.models.push_back({ firstTreeIndex + model.firstIndex, model.indexCount, model.opaque });
		for (auto& tree : dxrTrees)
			g.placements.push_back({ tree.xform, firstTreeModel + tree.model });
		g.indices.insert(g.indices.end(), dxrTreeIndices.begin(), dxrTreeIndices.end());
		CDxrManagerDX12::Instance().SetLevelGeometry(std::move(dxrGeometry));
		CDxrManagerDX12::Instance().EnsureLevelAS();
	}

	m_meshletCount = u32(allMeshlets.size());
	m_visualCount = u32(allVisualMeta.size());
	m_totalIndices = u32(allIndices.size());
	m_buildTimeMs = buildTimer.GetElapsed_ms();
	m_levelReady = true;

	Msg("* [DX12 Meshlets] Built %u CS meshlets + %u HW AS/MS meshlets across %u static meshes (%u tris, %.1f MB culled IB, HW_MS=%d) in %u ms.",
		m_meshletCount, m_hwMeshletCount, m_visualCount, m_totalIndices / 3u,
		double(m_totalIndices * 4ull) / (1024.0 * 1024.0),
		IsHwMeshShadersReady() ? 1 : 0, m_buildTimeMs);
}

void CMeshletManagerDX12::ExtractFrustumPlanes(const Fmatrix& vp, Fvector4 outPlanes[6])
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

bool CMeshletManagerDX12::DispatchShadowMeshShaders(
	xrDX12::CDx12RenderTarget* smapRt,
	const Fmatrix& viewProj,
	const Fvector& camPos,
	const Fvector& lightDir,
	bool enableConeCull)
{
	m_hwShadowActive = false;
	if (!ps_r4_meshlets || !ps_r5_mesh_shaders || !m_levelReady || !smapRt || !smapRt->IsValid() || m_hwMeshletCount == 0)
		return false;
	if (!EnsureHwMeshShaders())
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;
	ID3D12RootSignature* rs = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!rs)
		return false;

	PIX_EVENT(MESHLET_SHADOWS);

	// Build/fetch cached depth-only AS+MS Mesh Shader PSO matching smapRt format
	xrDX12::SPipelineStateDesc st = xrDX12::SPipelineStateDesc::Default();
	st.rasterizer.CullMode = D3D12_CULL_MODE_BACK;
	st.rasterizer.DepthClipEnable = TRUE;
	st.depthStencil.DepthEnable = TRUE;
	st.depthStencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	st.depthStencil.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
	st.depthStencil.StencilEnable = FALSE;

	xrDX12::SMeshShaderPsoKey key{};
	key.asHash = m_asShadow->GetHash();
	key.msHash = m_msShadow->GetHash();
	key.psHash = 0;
	key.renderStateHash = st.ComputeHash() ^ (uint64_t(smapRt->GetFormat()) * 0x9E3779B97F4A7C15ull);

	xrDX12::SMeshShaderPsoDesc psoDesc{};
	psoDesc.pRootSignature = rs;
	psoDesc.AS = m_asShadow->GetBytecode();
	psoDesc.MS = m_msShadow->GetBytecode();
	psoDesc.BlendState = st.blend;
	psoDesc.SampleMask = UINT_MAX;
	psoDesc.RasterizerState = st.rasterizer;
	psoDesc.DepthStencilState = st.depthStencil;
	psoDesc.RTVFormats.NumRenderTargets = 0;
	psoDesc.DSVFormat = smapRt->GetFormat();
	psoDesc.SampleDesc = { 1, 0 };

	ID3D12PipelineState* meshPso = xrDX12::CDx12PsoCache::Instance().GetOrCreateMeshShaderPso(key, psoDesc);
	if (!meshPso)
		return false;

	auto& be = xrDX12::CDx12Backend::Instance();
	be.SetRenderTargets(0, nullptr, smapRt);
	be.SetViewport(0.0f, 0.0f, float(smapRt->GetWidth()), float(smapRt->GetHeight()), 0.0f, 1.0f);
	be.SetScissor(0, 0, int(smapRt->GetWidth()), int(smapRt->GetHeight()));

	SHwMeshPassCB cb{};
	cb.mViewProj = viewProj;
	cb.mPrevView = Fidentity;
	cb.mPrevViewProj = Fidentity;
	ExtractFrustumPlanes(viewProj, cb.vFrustumPlanes);
	cb.vCameraPos.set(camPos.x, camPos.y, camPos.z, 0.0f);
	cb.vLightDir.set(lightDir.x, lightDir.y, lightDir.z, 0.0f);
	cb.vHiZParams.set(0.0f, 0.0f, 0.0f, 0.0f);
	cb.vPrevProjScale.set(0.0f, 0.0f, 0.0f, 0.0f);
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	uint32_t rootConsts[16]{};
	rootConsts[0] = m_hwMeshletBuf.GetSrv().index;
	rootConsts[1] = m_hwPositionsBuf.GetSrv().index;
	rootConsts[2] = m_hwVertIndicesBuf.GetSrv().index;
	rootConsts[3] = m_hwPrimIndicesBuf.GetSrv().index;
	rootConsts[4] = m_hwMeshletCount;
	rootConsts[5] = (enableConeCull ? 1u : 0u) | 2u; // ortho directional sun cascade
	rootConsts[6] = 0u;

	const uint32_t asGroups = (m_hwMeshletCount + 31u) / 32u;
	be.DispatchMeshBindless(meshPso, asGroups, 1u, 1u, rootConsts, cbSlice.gpuAddr);
	++m_hwMeshDispatchCount;
	m_hwShadowActive = true;
	return true;
}

bool CMeshletManagerDX12::DispatchGBufferZPrepassMeshShaders(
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
	bool enableConeCull)
{
	if (!ps_r4_meshlets || !ps_r5_mesh_shaders || !ps_r5_mesh_zprepass ||
		!m_levelReady || !depthDsv || width == 0 || height == 0 || m_hwMeshletCount == 0)
		return false;
	if (!EnsureHwMeshShaders())
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;
	ID3D12RootSignature* rs = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!rs)
		return false;

	PIX_EVENT(MESHLET_ZPREPASS);

	const DXGI_FORMAT dsvFormat = depthDsv->isSwapchainDepth
		? dev.GetDepthFormat()
		: (depthDsv->ownerRT ? depthDsv->ownerRT->GetFormat() : dev.GetDepthFormat());

	// Depth-only Z-Prepass: writes frontmost opaque static depth WITHOUT touching stencil (0x00),
	// so the subsequent ModCompat G-Buffer pass stamps stencil 0x01 and executes SSS24/Atmospherics
	// pixel shaders ONLY for visible frontmost fragments via hardware Early-Z!
	// Apply a small positive depth bias so +/- 1-2 ULP FP differences between DXIL MSMain and FXC VS
	// never reject frontmost G-Buffer surfaces while still rejecting occluded background geometry.
	xrDX12::SPipelineStateDesc st = xrDX12::SPipelineStateDesc::Default();
	st.rasterizer.CullMode = D3D12_CULL_MODE_BACK;
	st.rasterizer.DepthClipEnable = TRUE;
	st.rasterizer.DepthBias = 16;
	st.rasterizer.SlopeScaledDepthBias = 1.5f;
	st.rasterizer.DepthBiasClamp = 0.001f;
	st.depthStencil.DepthEnable = TRUE;
	st.depthStencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	st.depthStencil.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
	st.depthStencil.StencilEnable = FALSE;

	xrDX12::SMeshShaderPsoKey key{};
	key.asHash = m_asShadow->GetHash();
	key.msHash = m_msShadow->GetHash();
	key.psHash = 0;
	key.renderStateHash = st.ComputeHash() ^ (uint64_t(dsvFormat) * 0x9E3779B97F4A7C15ull) ^ 0x5A5A5A5Aull;

	xrDX12::SMeshShaderPsoDesc psoDesc{};
	psoDesc.pRootSignature = rs;
	psoDesc.AS = m_asShadow->GetBytecode();
	psoDesc.MS = m_msShadow->GetBytecode();
	psoDesc.BlendState = st.blend;
	psoDesc.SampleMask = UINT_MAX;
	psoDesc.RasterizerState = st.rasterizer;
	psoDesc.DepthStencilState = st.depthStencil;
	psoDesc.RTVFormats.NumRenderTargets = 0;
	psoDesc.DSVFormat = dsvFormat;
	psoDesc.SampleDesc = { 1, 0 };

	ID3D12PipelineState* meshPso = xrDX12::CDx12PsoCache::Instance().GetOrCreateMeshShaderPso(key, psoDesc);
	if (!meshPso)
		return false;

	auto& be = xrDX12::CDx12Backend::Instance();
	be.SetRenderTargets(0, nullptr, depthDsv->isSwapchainDepth ? nullptr : depthDsv->ownerRT,
		false, depthDsv->isSwapchainDepth);
	be.SetViewport(0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f);
	be.SetScissor(0, 0, int(width), int(height));

	const bool useHiZ = (enableHiZ && prevHiZBind.srv.IsValid() && hizWidth > 0 && hizHeight > 0 && hizMipCount > 0);

	// Compute exact clip-space TAA jitter matching Blender_Recorder_StandartBinding (ssfx_jitter)
	// so Z-Prepass matches SSS 24 / Native TAA / DLSS / FSR vertex shader positions bit-for-bit.
	float jitterX = 0.0f, jitterY = 0.0f;
	if (RImplementation.o.ssfx_core)
	{
		const bool engineTemporalActive = (ps_r4_native_graphics != 0) &&
			((ps_r4_upscaler >= 2) || (ps_r4_upscaler == 1 && ps_r4_native_taa != 0));
		const u32 f = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame;
		const u32 jw = width ? width : (Device.m_rt_view.dwWidth ? Device.m_rt_view.dwWidth : 1u);
		const u32 jh = height ? height : (Device.m_rt_view.dwHeight ? Device.m_rt_view.dwHeight : 1u);
		if (engineTemporalActive)
		{
			float jx = 0.0f, jy = 0.0f;
			if (ps_r4_upscaler == 1)
				GetNativeTaaJitterPx(f, jx, jy);
			else
				GetUpscalerHalton16Px(f, jx, jy);
			jitterX = jx * (2.0f / float(std::max(jw, 1u)));
			jitterY = jy * (2.0f / float(std::max(jh, 1u)));
		}
		else if (ps_r4_native_graphics == 0 && ps_ssfx_taa.x > 0.0f && RImplementation.o.ssfx_taa)
		{
			static const Fvector2 kTaaOffset[4] = { { 0.0f, -1.0f }, { -1.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, 1.0f } };
			jitterX = kTaaOffset[f % 4].x / float(std::max(jw, 1u));
			jitterY = kTaaOffset[f % 4].y / float(std::max(jh, 1u));
		}
	}

	SHwMeshPassCB cb{};
	cb.mViewProj = viewProj;
	cb.mPrevView = prevView;
	cb.mPrevViewProj = prevViewProj;
	ExtractFrustumPlanes(viewProj, cb.vFrustumPlanes);
	cb.vCameraPos.set(camPos.x, camPos.y, camPos.z, 0.0f);
	cb.vLightDir.set(0.0f, -1.0f, 0.0f, 0.0f);
	cb.vHiZParams.set(float(hizWidth), float(hizHeight), float(hizMipCount > 0 ? (hizMipCount - 1u) : 0u), useHiZ ? 1.0f : 0.0f);
	cb.vPrevProjScale.set(_abs(prevProj._11), _abs(prevProj._22), jitterX, jitterY);
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	uint32_t rootConsts[16]{};
	rootConsts[0] = m_hwMeshletBuf.GetSrv().index;
	rootConsts[1] = m_hwPositionsBuf.GetSrv().index;
	rootConsts[2] = m_hwVertIndicesBuf.GetSrv().index;
	rootConsts[3] = m_hwPrimIndicesBuf.GetSrv().index;
	rootConsts[4] = m_hwMeshletCount;
	rootConsts[5] = (enableConeCull ? 1u : 0u) | (useHiZ ? 4u : 0u); // perspective + optional prev Hi-Z cull
	rootConsts[6] = useHiZ ? prevHiZBind.srv.index : 0u;

	const uint32_t asGroups = (m_hwMeshletCount + 31u) / 32u;
	be.DispatchMeshBindless(meshPso, asGroups, 1u, 1u, rootConsts, cbSlice.gpuAddr);
	xrDX12::NativePass::ResetRCacheAfterNativePass();
	++m_hwZPrepassDispatchCount;
	return true;
}

bool CMeshletManagerDX12::DispatchCull(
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
	bool enableConeCull)
{
	m_cullActive = false;
	if (!ps_r4_meshlets || !m_levelReady || m_meshletCount == 0 || m_visualCount == 0)
		return false;
	if (!EnsureShaders())
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	PIX_EVENT(MESHLET_CULL);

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
	const bool useHiZ = (!isOrtho && enableHiZ && prevHiZBind.srv.IsValid() && hizWidth > 0 && hizHeight > 0 && hizMipCount > 0);
	cb.vHiZParams.set(float(hizWidth), float(hizHeight), float(hizMipCount > 0 ? (hizMipCount - 1u) : 0u), useHiZ ? 1.0f : 0.0f);
	cb.vPrevProjScale.set(_abs(prevProj._11), _abs(prevProj._22), 0.0f, 0.0f);
	cb.vCounts[0] = m_meshletCount;
	cb.vCounts[1] = m_visualCount;
	cb.vCounts[2] = kGridStrideX;
	cb.vCounts[3] = (enableConeCull ? 1u : 0u) | (isOrtho ? 2u : 0u);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const SSrvBind srvs[4] = {
		SSrvBind::FromBuffer(m_meshletBuf),
		SSrvBind::FromBuffer(m_srcIndicesBuf),
		SSrvBind::FromBuffer(m_visualMetaBuf),
		useHiZ ? prevHiZBind : SSrvBind::Null()
	};
	const SUavBind uavs[2] = {
		SUavBind::FromBuffer(m_culledIB),
		SUavBind::FromBuffer(m_indirectArgsBuf)
	};

	// Pass 1: Clear per-visual indirect draw arguments
	DispatchCS(m_csClearArgs.get(), cbSlice, {}, srvs, 4, uavs, 2, nullptr, 0,
		(m_visualCount + 63u) / 64u, 1u, 1u);

	// Pass 2: Frustum + normal-cone + prev-Hi-Z meshlet culling & index compaction
	DispatchCS(m_csCullMeshlets.get(), cbSlice, {}, srvs, 4, uavs, 2, nullptr, 0,
		gridX, gridY, 1u);

	// Transition culled IB -> INDEX_BUFFER and indirect args -> INDIRECT_ARGUMENT in one batched barrier
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	m_culledIB.TransitionTo(cmd, D3D12_RESOURCE_STATE_INDEX_BUFFER);
	m_indirectArgsBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
	ResetRCacheAfterNativePass();

	if (m_dumpRequested.exchange(false, std::memory_order_acq_rel))
		DumpStats();

	m_cullActive = true;
	return true;
}

void CMeshletManagerDX12::DumpStats()
{
	Msg("* [DX12 Meshlets] csMeshlets=%u | hwMeshlets=%u (HW_AS_MS=%s, dispatches=%u) | visuals=%u | totalTris=%u | buildMs=%u",
		m_meshletCount, m_hwMeshletCount,
		IsHwMeshShadersReady() ? "ACTIVE" : "FALLBACK_CS",
		m_hwMeshDispatchCount,
		m_visualCount, m_totalIndices / 3u, m_buildTimeMs);
}

#endif // USE_DX12
