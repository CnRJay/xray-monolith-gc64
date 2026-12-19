#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_sampler_feedback.h"
#include "r5_texture_streamer.h"
#include "r5_console.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"
#include "../../xrCore/profiler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
	struct SSamplerFeedbackRootCB
	{
		uint32_t gPosSrvIdx;
		uint32_t gPairedSrvIdx;
		uint32_t gFeedbackUavIdx;
		uint32_t gSamplerIdx;
		uint32_t gScreenW;
		uint32_t gScreenH;
		uint32_t gTexW;
		uint32_t gTexH;
		uint32_t gMipCount;
		uint32_t gFrameIndex;
		uint32_t gBatchOffset;
		uint32_t gPad0;
		float    gProjScale;
		float    gPad1;
		float    gPad2;
		float    gPad3;
	};
	static_assert(sizeof(SSamplerFeedbackRootCB) == 64, "SamplerFeedbackRootCB must match 16 root uint32s");

	bool IsTypelessFormat(DXGI_FORMAT fmt)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_BC1_TYPELESS:
		case DXGI_FORMAT_BC2_TYPELESS:
		case DXGI_FORMAT_BC3_TYPELESS:
		case DXGI_FORMAT_BC4_TYPELESS:
		case DXGI_FORMAT_BC5_TYPELESS:
		case DXGI_FORMAT_BC6H_TYPELESS:
		case DXGI_FORMAT_BC7_TYPELESS:
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:
		case DXGI_FORMAT_B8G8R8X8_TYPELESS:
		case DXGI_FORMAT_R16G16B16A16_TYPELESS:
		case DXGI_FORMAT_R8_TYPELESS:
		case DXGI_FORMAT_R8G8_TYPELESS:
			return true;
		default:
			return false;
		}
	}
}

CSamplerFeedbackManagerDX12& CSamplerFeedbackManagerDX12::Instance()
{
	static CSamplerFeedbackManagerDX12 s_instance;
	return s_instance;
}

bool CSamplerFeedbackManagerDX12::EnsureInit()
{
	if (m_ready)
		return true;
	if (m_attempted)
		return false;
	m_attempted = true;

	auto& dev = xrDX12::CDx12Device::Instance();
	const auto& caps = dev.GetCaps();
	if (!dev.IsCreated() || !caps.supportsSamplerFeedback || !caps.supportsShaderModel66 ||
		!dev.GetDevice8() || !xrShaderCompiler::IsDxcAvailable())
	{
		return false;
	}

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS)
		return false;

	auto cs = std::make_unique<xrDX12::CDx12ShaderModule>();
	if (!cs->CompileFileDXIL("native_sampler_feedback.hlsl", "CSMain", xrDX12::EShaderStage::Compute))
	{
		Msg("~ [DX12 SamplerFeedback] DXC SM 6.6 shader compile failed; Sampler Feedback disabled.");
		return false;
	}

	D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
	psoDesc.pRootSignature = bindlessRS;
	psoDesc.CS = cs->GetBytecode();

	xrDX12::SComputePsoKey psoKey{};
	psoKey.csHash = cs->GetHash();
	psoKey.usesBindlessRootSig = true;

	ID3D12PipelineState* pso = xrDX12::CDx12PsoCache::Instance().GetOrCreateComputePso(psoKey, psoDesc);
	if (!pso)
		return false;

	// Create 3-frame readback ring buffer
	D3D12_HEAP_PROPERTIES rbHeap{};
	rbHeap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC rbDesc{};
	rbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	rbDesc.Width = uint64_t(xrDX12::kMaxFramesInFlight) * kReadbackBytesPerFrame;
	rbDesc.Height = 1;
	rbDesc.DepthOrArraySize = 1;
	rbDesc.MipLevels = 1;
	rbDesc.Format = DXGI_FORMAT_UNKNOWN;
	rbDesc.SampleDesc.Count = 1;
	rbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	if (FAILED(dev.GetDevice()->CreateCommittedResource(
		&rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_readbackRing))))
	{
		return false;
	}
	m_readbackRing->SetName(L"xrDX12_SamplerFeedback_ReadbackRing");

	void* mapped = nullptr;
	D3D12_RANGE readRange{ 0, SIZE_T(rbDesc.Width) };
	if (FAILED(m_readbackRing->Map(0, &readRange, &mapped)) || !mapped)
	{
		m_readbackRing.Reset();
		return false;
	}

	m_readbackMapped = static_cast<const uint8_t*>(mapped);
	m_csFeedback = std::move(cs);
	m_psoFeedback = pso;
	m_ready = true;
	Msg("* [DX12 SamplerFeedback] Hardware Min-Mip Sampler Feedback (SM 6.6 + 3-frame readback ring) READY.");
	return true;
}

ID3D12Resource* CSamplerFeedbackManagerDX12::GetOrCreateClearTexture(u32 w, u32 h, ID3D12GraphicsCommandList* targetCmd)
{
	const uint64_t key = (uint64_t(w) << 32) | uint64_t(h);
	auto it = m_clearTextures.find(key);
	if (it != m_clearTextures.end() && it->second)
		return it->second.Get();

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Device* d3d = dev.GetDevice();
	if (!d3d)
		return nullptr;

	D3D12_HEAP_PROPERTIES hp{};
	hp.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_RESOURCE_DESC td{};
	td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	td.Width = w;
	td.Height = h;
	td.DepthOrArraySize = 1;
	td.MipLevels = 1;
	td.Format = DXGI_FORMAT_R8_UINT;
	td.SampleDesc.Count = 1;
	td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	ComPtr<ID3D12Resource> tex;
	if (FAILED(d3d->CreateCommittedResource(
		&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tex))))
		return nullptr;
	tex->SetName(L"xrDX12_SamplerFeedback_ClearFF");

	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
	UINT numRows = 0;
	UINT64 rowBytes = 0, totalBytes = 0;
	d3d->GetCopyableFootprints(&td, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);

	xrDX12::SGpuAllocation staging;
	void* mapped = nullptr;
	if (!xrDX12::CDx12Allocator::Instance().CreateStagingBuffer(totalBytes, staging, &mapped) || !mapped)
		return nullptr;
	std::memset(mapped, 0xFF, static_cast<size_t>(totalBytes));
	staging.resource->Unmap(0, nullptr);

	bool inlineOnFrame = false;
	ID3D12GraphicsCommandList* cmd = targetCmd ? targetCmd : dev.BeginUploadCommands(inlineOnFrame);
	if (!cmd)
	{
		staging.Reset();
		return nullptr;
	}

	dev.QueueTransition(cmd, tex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
	dev.FlushBarriers(cmd);

	D3D12_TEXTURE_COPY_LOCATION dstLoc{};
	dstLoc.pResource = tex.Get();
	dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	dstLoc.SubresourceIndex = 0;

	D3D12_TEXTURE_COPY_LOCATION srcLoc{};
	srcLoc.pResource = staging.resource;
	srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	srcLoc.PlacedFootprint = fp;

	cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
	dev.QueueTransition(cmd, tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
	dev.FlushBarriers(cmd);
	if (targetCmd)
		xrDX12::CDx12Allocator::Instance().DeferRelease(staging, dev.GetCurrentFrameFenceTarget());
	else
		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);

	ID3D12Resource* raw = tex.Get();
	m_clearTextures[key] = std::move(tex);
	return raw;
}

bool CSamplerFeedbackManagerDX12::CreateFeedbackPair(
	CTexture* tex,
	const std::shared_ptr<xrDX12::CDx12Texture>& gpuTex,
	SFeedbackPair& outPair)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Device8* dev8 = dev.GetDevice8();
	if (!dev8 || !tex || !gpuTex || !gpuTex->GetBaseSrvIndex().IsValid() || !gpuTex->GetBaseResource())
		return false;

	ID3D12Resource* pairedRes = gpuTex->GetBaseResource();
	const D3D12_RESOURCE_DESC pDesc = pairedRes->GetDesc();
	if (pDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || pDesc.DepthOrArraySize != 1 ||
		pDesc.Width < 16 || pDesc.Height < 16 || pDesc.MipLevels == 0 || IsTypelessFormat(pDesc.Format))
	{
		return false;
	}

	// Pick power-of-2 mip region: D3D12 requires >= 4 and <= half the most detailed mip dimensions
	const u32 maxRegion = static_cast<u32>(std::min<UINT64>(pDesc.Width / 2u, pDesc.Height / 2u));
	if (maxRegion < 4u)
		return false;
	u32 region = 64u;
	while (region > 4u && region > maxRegion)
		region >>= 1u;
	if (region < 4u || region > maxRegion)
		return false;
	const u32 decW = std::max(1u, u32((pDesc.Width + region - 1u) / region));
	const u32 decH = std::max(1u, u32((pDesc.Height + region - 1u) / region));
	if (decW > 64u || decH > 64u)
		return false;

	D3D12_HEAP_PROPERTIES hp{};
	hp.Type = D3D12_HEAP_TYPE_DEFAULT;

	D3D12_RESOURCE_DESC1 fbDesc{};
	fbDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	fbDesc.Width = pDesc.Width;
	fbDesc.Height = pDesc.Height;
	fbDesc.DepthOrArraySize = 1;
	fbDesc.MipLevels = pDesc.MipLevels;
	fbDesc.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE;
	fbDesc.SampleDesc.Count = 1;
	fbDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	fbDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	fbDesc.SamplerFeedbackMipRegion = { region, region, 1 };

	ComPtr<ID3D12Resource> fbMap;
	HRESULT hr = dev8->CreateCommittedResource2(
		&hp, D3D12_HEAP_FLAG_NONE, &fbDesc,
		D3D12_RESOURCE_STATE_COMMON, nullptr, nullptr, IID_PPV_ARGS(&fbMap));
	if (FAILED(hr) || !fbMap)
		return false;
	fbMap->SetName(L"xrDX12_SamplerFeedback_Map");

	D3D12_RESOURCE_DESC decDesc{};
	decDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	decDesc.Width = decW;
	decDesc.Height = decH;
	decDesc.DepthOrArraySize = 1;
	decDesc.MipLevels = 1;
	decDesc.Format = DXGI_FORMAT_R8_UINT;
	decDesc.SampleDesc.Count = 1;
	decDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	ComPtr<ID3D12Resource> decMap;
	hr = dev.GetDevice()->CreateCommittedResource(
		&hp, D3D12_HEAP_FLAG_NONE, &decDesc,
		D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&decMap));
	if (FAILED(hr) || !decMap)
		return false;
	decMap->SetName(L"xrDX12_SamplerFeedback_Decoded");

	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
	UINT numRows = 0;
	UINT64 rowBytes = 0, totalBytes = 0;
	dev.GetDevice()->GetCopyableFootprints(&decDesc, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);
	if (totalBytes > kReadbackBytesPerSlot)
		return false;

	const xrDX12::SDescriptorIndex uavSlot = dev.GetSrvUavHeap().Allocate();
	if (!uavSlot.IsValid())
		return false;

	dev8->CreateSamplerFeedbackUnorderedAccessView(
		pairedRes, fbMap.Get(), dev.GetSrvUavHeap().GetCpuHandle(uavSlot.index));

	outPair.tex = tex;
	outPair.pairedTex = gpuTex;
	outPair.pairedRes = pairedRes;
	outPair.feedbackMap = std::move(fbMap);
	outPair.decodedMap = std::move(decMap);
	outPair.feedbackUav = uavSlot;
	outPair.texW = u32(pDesc.Width);
	outPair.texH = u32(pDesc.Height);
	outPair.mipCount = pDesc.MipLevels;
	outPair.regionSize = region;
	outPair.decW = decW;
	outPair.decH = decH;
	outPair.decodedFootprint = fp;
	outPair.decodedCopyBytes = u32(totalBytes);
	return true;
}

void CSamplerFeedbackManagerDX12::DestroyPair(SFeedbackPair& pair)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	const uint64_t retireFence = dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0;
	if (pair.feedbackUav.IsValid() && dev.IsCreated())
		dev.GetSrvUavHeap().FreeDeferred(pair.feedbackUav, retireFence);
	pair.feedbackUav = {};
	// Defer COM release of feedbackMap & decodedMap until GPU passes retireFence so prior
	// in-flight WriteSamplerFeedback / ResolveSubresourceRegion commands never hit a freed resource (TDR 0x887A0006)!
	if (retireFence > 0 && dev.IsCreated())
	{
		if (pair.feedbackMap)
			m_retiredResources.push_back({ std::move(pair.feedbackMap), retireFence });
		if (pair.decodedMap)
			m_retiredResources.push_back({ std::move(pair.decodedMap), retireFence });
	}
	pair.feedbackMap.Reset();
	pair.decodedMap.Reset();
	pair.pairedTex.reset();
	pair.pairedRes = nullptr;
	pair.tex = nullptr;
}

void CSamplerFeedbackManagerDX12::ReclaimRetiredResources(uint64_t safeFence)
{
	size_t writeIdx = 0;
	for (size_t i = 0; i < m_retiredResources.size(); ++i)
	{
		if (m_retiredResources[i].retireFence <= safeFence)
		{
			m_retiredResources[i].res.Reset();
		}
		else
		{
			if (writeIdx != i)
				m_retiredResources[writeIdx] = std::move(m_retiredResources[i]);
			++writeIdx;
		}
	}
	m_retiredResources.resize(writeIdx);
}

void CSamplerFeedbackManagerDX12::HarvestFrameReadback(u32 frameSlot, u32 curFrame)
{
	if (!m_readbackMapped || frameSlot >= xrDX12::kMaxFramesInFlight)
		return;

	for (u32 i = 0; i < kBatchPerFrame; ++i)
	{
		SReadbackSlot& slot = m_pendingReadbacks[frameSlot][i];
		if (!slot.valid || !slot.tex)
			continue;

		const uint8_t* base = m_readbackMapped + slot.rbOffset;
		uint8_t minMip = 0xFFu;
		for (u32 y = 0; y < slot.decH; ++y)
		{
			const uint8_t* row = base + size_t(y) * slot.rowPitch;
			for (u32 x = 0; x < slot.decW; ++x)
			{
				if (row[x] < minMip)
					minMip = row[x];
			}
		}

		if (minMip < 0xFFu)
		{
			CTextureStreamerDX12::Instance().UpdateSamplerFeedbackDemand(slot.tex, u32(minMip), curFrame);
			++m_totalUpdates;
		}
		slot.valid = false;
		slot.tex = nullptr;
	}
}

void CSamplerFeedbackManagerDX12::UpdateAndDispatch(
	xrDX12::CDx12RenderTarget* posRt,
	u32 screenW,
	u32 screenH,
	float fovRad,
	u32 curFrame,
	ID3D12GraphicsCommandList* overrideCmdList)
{
	if (!ps_r4_tex_stream || !ps_r5_sampler_feedback || !posRt || !posRt->IsValid())
		return;
	if (!EnsureInit())
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = overrideCmdList ? overrideCmdList : dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return;

	ComPtr<ID3D12GraphicsCommandList1> cmd1;
	if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&cmd1))) || !cmd1)
		return;

	PROF_EVENT("CSamplerFeedbackManagerDX12::Update", PROF_CAT(Streaming));

	const u32 frameSlot = dev.GetFrameIndex();

	// 0. Safely reclaim deferred feedback/decoded resources once the GPU has passed their retire fence
	if (!m_retiredResources.empty())
		ReclaimRetiredResources(dev.GetSafeReclaimFence());

	// 1. Harvest GPU-decoded min-mip feedback from 3 frames ago (zero GPU/CPU stall)
	HarvestFrameReadback(frameSlot, curFrame);

	// 2. Periodically refresh the tracked feedback pair pool from active streamed textures
	if (m_pairs.empty() || (curFrame & 63u) == 0u)
	{
		std::vector<CTextureStreamerDX12::SFeedbackCandidate> cands;
		CTextureStreamerDX12::Instance().CollectSamplerFeedbackCandidates(cands, kMaxPairs);

		// Evict stale pairs whose resource changed (e.g., promoted/demoted/unloaded)
		for (size_t i = 0; i < m_pairs.size();)
		{
			bool keep = false;
			for (const auto& c : cands)
			{
				if (c.tex == m_pairs[i].tex && c.gpuTex && c.gpuTex->GetBaseResource() == m_pairs[i].pairedRes)
				{
					keep = true;
					break;
				}
			}
			if (!keep)
			{
				DestroyPair(m_pairs[i]);
				m_pairs[i] = std::move(m_pairs.back());
				m_pairs.pop_back();
			}
			else
			{
				++i;
			}
		}

		// Add up to 2 new pairs per refresh tick so creation overhead stays negligible
		u32 added = 0;
		for (const auto& c : cands)
		{
			if (m_pairs.size() >= kMaxPairs || added >= 2u)
				break;
			bool exists = false;
			for (const auto& p : m_pairs)
				if (p.tex == c.tex) { exists = true; break; }
			if (exists)
				continue;

			SFeedbackPair np{};
			if (CreateFeedbackPair(c.tex, c.gpuTex, np))
			{
				m_pairs.push_back(std::move(np));
				++added;
			}
		}
	}

	if (m_pairs.empty())
		return;

	// 3. Dispatch SM 6.6 Sampler Feedback + Hardware Decode for a small round-robin batch
	// When recording on a worker command list (overrideCmdList != nullptr), posRt was already
	// pre-transitioned to ShaderResourceAll on the main command list — never mutate posRt->m_state concurrently.
	if (!overrideCmdList)
	{
		posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
		dev.FlushBarriers(cmd);
	}

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoFeedback);

	const float projScale = tanf(std::max(fovRad, 0.1f) * 0.5f);
	const u32 count = std::min<u32>(kBatchPerFrame, static_cast<u32>(m_pairs.size()));
	const u32 posSrvIdx = posRt->GetSrvIndex().index;

	for (u32 bi = 0; bi < count; ++bi)
	{
		const u32 idx = (m_rrCursor++) % static_cast<u32>(m_pairs.size());
		SFeedbackPair& p = m_pairs[idx];
		if (!p.pairedTex || !p.pairedTex->GetBaseSrvIndex().IsValid() || p.pairedTex->GetBaseResource() != p.pairedRes || !p.feedbackMap || !p.decodedMap)
			continue;

		// Clear opaque feedback map to 0xFF via hardware ENCODE_SAMPLER_FEEDBACK
		ID3D12Resource* clearTex = GetOrCreateClearTexture(p.decW, p.decH, cmd);
		if (clearTex)
		{
			dev.QueueTransition(cmd, p.feedbackMap.Get(), p.fbState, D3D12_RESOURCE_STATE_RESOLVE_DEST);
			p.fbState = D3D12_RESOURCE_STATE_RESOLVE_DEST;
			dev.FlushBarriers(cmd);
			cmd1->ResolveSubresourceRegion(
				p.feedbackMap.Get(), 0, 0, 0,
				clearTex, 0, nullptr,
				DXGI_FORMAT_R8_UINT, D3D12_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK);
		}
		if (p.fbState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
		{
			dev.QueueTransition(cmd, p.feedbackMap.Get(), p.fbState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			p.fbState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
			dev.FlushBarriers(cmd);
		}

		// Record hardware min-mip feedback via SM 6.6 compute shader
		// Always bind the base SRV matching p.pairedRes (never a streamed override SRV with different dimensions/mips!).
		SSamplerFeedbackRootCB rc{};
		rc.gPosSrvIdx = posSrvIdx;
		rc.gPairedSrvIdx = p.pairedTex->GetBaseSrvIndex().index;
		rc.gFeedbackUavIdx = p.feedbackUav.index;
		rc.gSamplerIdx = xrDX12::kSamplerLinearWrap;
		rc.gScreenW = screenW;
		rc.gScreenH = screenH;
		rc.gTexW = p.texW;
		rc.gTexH = p.texH;
		rc.gMipCount = p.mipCount;
		rc.gFrameIndex = curFrame;
		rc.gBatchOffset = bi;
		rc.gProjScale = projScale;

		cmd->SetComputeRoot32BitConstants(0, 16, &rc, 0);
		cmd->Dispatch(2, 2, 1); // 16x16 coarse probe grid (2x2 threadgroups of 8x8)

		// Hardware DECODE_SAMPLER_FEEDBACK -> compact R8_UINT -> 3-frame ring readback
		dev.QueueTransition(cmd, p.feedbackMap.Get(), p.fbState, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
		p.fbState = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
		dev.QueueTransition(cmd, p.decodedMap.Get(), p.decState, D3D12_RESOURCE_STATE_RESOLVE_DEST);
		p.decState = D3D12_RESOURCE_STATE_RESOLVE_DEST;
		dev.FlushBarriers(cmd);

		cmd1->ResolveSubresourceRegion(
			p.decodedMap.Get(), 0, 0, 0,
			p.feedbackMap.Get(), 0, nullptr,
			DXGI_FORMAT_R8_UINT, D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK);

		dev.QueueTransition(cmd, p.feedbackMap.Get(), p.fbState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		p.fbState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		dev.QueueTransition(cmd, p.decodedMap.Get(), p.decState, D3D12_RESOURCE_STATE_COPY_SOURCE);
		p.decState = D3D12_RESOURCE_STATE_COPY_SOURCE;
		dev.FlushBarriers(cmd);

		const u32 rbOffset = frameSlot * kReadbackBytesPerFrame + bi * kReadbackBytesPerSlot;
		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = m_readbackRing.Get();
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		dstLoc.PlacedFootprint = p.decodedFootprint;
		dstLoc.PlacedFootprint.Offset = rbOffset;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = p.decodedMap.Get();
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		srcLoc.SubresourceIndex = 0;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

		SReadbackSlot& rbSlot = m_pendingReadbacks[frameSlot][bi];
		rbSlot.tex = p.tex;
		rbSlot.decW = p.decW;
		rbSlot.decH = p.decH;
		rbSlot.rowPitch = p.decodedFootprint.Footprint.RowPitch;
		rbSlot.rbOffset = rbOffset;
		rbSlot.mipCount = p.mipCount;
		rbSlot.valid = true;

		++m_totalResolves;
	}

	if (!overrideCmdList)
		xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
}

void CSamplerFeedbackManagerDX12::OnLevelUnload()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (dev.IsCreated())
		dev.FlushAllQueues();

	for (auto& p : m_pairs)
		DestroyPair(p);
	m_pairs.clear();
	m_retiredResources.clear();

	for (u32 f = 0; f < xrDX12::kMaxFramesInFlight; ++f)
		for (u32 b = 0; b < kBatchPerFrame; ++b)
			m_pendingReadbacks[f][b] = {};
	m_rrCursor = 0;
}

void CSamplerFeedbackManagerDX12::Destroy()
{
	OnLevelUnload();
	m_clearTextures.clear();
	if (m_readbackRing)
	{
		if (m_readbackMapped)
		{
			D3D12_RANGE written{ 0, 0 };
			m_readbackRing->Unmap(0, &written);
			m_readbackMapped = nullptr;
		}
		m_readbackRing.Reset();
	}
	m_csFeedback.reset();
	m_psoFeedback = nullptr;
	m_ready = false;
	m_attempted = false;
}

void CSamplerFeedbackManagerDX12::GetTelemetry(bool& outReady, u32& outTrackedPairs, u32& outResolves, u32& outFeedbackUpdates) const
{
	outReady = m_ready;
	outTrackedPairs = static_cast<u32>(m_pairs.size());
	outResolves = m_totalResolves;
	outFeedbackUpdates = m_totalUpdates;
}

#endif // USE_DX12
