#include "stdafx.h"
#include "dx12_backend.h"
#include "dx12_device.h"
#include "dx12_pso_cache.h"

#include <algorithm>
#include <cstring>

namespace xrDX12
{
	CDx12Backend& CDx12Backend::Instance()
	{
		static CDx12Backend s_instance;
		return s_instance;
	}

	bool CDx12Backend::Init()
	{
		Shutdown();

		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		CDx12SamplerCache::Instance().Init();

		// 1. 256-byte zeroed null CBV buffer
		uint8_t zeros[256]{};
		if (!m_nullCbv.CreateStatic(zeros, sizeof(zeros), L"xrDX12_NullCBV"))
			return false;

		// 2. Persistent 16384-quad 16-bit index buffer (matches X-Ray RCache.QuadIB)
		constexpr uint32_t kMaxQuads = 16384;
		std::vector<uint16_t> quadIndices(kMaxQuads * 6);
		for (uint32_t q = 0; q < kMaxQuads; ++q)
		{
			const uint16_t b = static_cast<uint16_t>(q * 4);
			quadIndices[q * 6 + 0] = b + 0;
			quadIndices[q * 6 + 1] = b + 1;
			quadIndices[q * 6 + 2] = b + 2;
			quadIndices[q * 6 + 3] = b + 2;
			quadIndices[q * 6 + 4] = b + 1;
			quadIndices[q * 6 + 5] = b + 3;
		}
		if (!m_quadIb.CreateStatic(quadIndices.data(), quadIndices.size() * sizeof(uint16_t), L"xrDX12_QuadIB"))
			return false;

		// 3. Null Texture2D SRV + Null UAV for safe ModCompat table padding
		m_nullSrv = dev.GetSrvUavHeap().Allocate();
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			srv.Texture2D.MipLevels = 1;
			dev.GetSrvUavHeap().WriteSrv(d3d, m_nullSrv.index, nullptr, &srv);
		}

		m_nullUav = dev.GetSrvUavHeap().Allocate();
		{
			D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
			dev.GetSrvUavHeap().WriteUav(d3d, m_nullUav.index, nullptr, nullptr, &uav);
		}

		// 3b. Persistent Null RTV descriptor for sparse MRT slot preservation (e.g. SV_Target2 without slot 0/1)
		m_nullRtvSlot = dev.GetRtvHeap().Allocate();
		if (m_nullRtvSlot == kInvalidDescriptor)
			return false;
		{
			m_nullRtvHandle = dev.GetRtvHeap().GetCpuHandle(m_nullRtvSlot);
			D3D12_RENDER_TARGET_VIEW_DESC nullRtv{};
			nullRtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			nullRtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
			d3d->CreateRenderTargetView(nullptr, &nullRtv, m_nullRtvHandle);
		}

		// 4. Cached CommandSignatures for DrawIndexedInstancedIndirect & DispatchIndirect
		{
			D3D12_INDIRECT_ARGUMENT_DESC arg{};
			arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
			D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
			sigDesc.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
			sigDesc.NumArgumentDescs = 1;
			sigDesc.pArgumentDescs = &arg;
			d3d->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&m_drawIndexedIndirectSig));
		}
		{
			D3D12_INDIRECT_ARGUMENT_DESC arg{};
			arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
			D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
			sigDesc.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
			sigDesc.NumArgumentDescs = 1;
			sigDesc.pArgumentDescs = &arg;
			d3d->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&m_dispatchIndirectSig));
		}

		ClearResourceBindings();
		m_state = SPipelineStateDesc::Default();
		return true;
	}

	void CDx12Backend::Shutdown()
	{
		auto& dev = CDx12Device::Instance();
		if (m_nullSrv.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_nullSrv, 0);
			m_nullSrv = {};
		}
		if (m_nullUav.IsValid())
		{
			dev.GetSrvUavHeap().FreeDeferred(m_nullUav, 0);
			m_nullUav = {};
		}
		if (m_nullRtvSlot != kInvalidDescriptor)
		{
			dev.GetRtvHeap().Free(m_nullRtvSlot);
			m_nullRtvSlot = kInvalidDescriptor;
			m_nullRtvHandle = {};
		}
		m_drawIndexedIndirectSig.Reset();
		m_dispatchIndirectSig.Reset();
		{
			std::lock_guard<std::mutex> lock(m_samplerTableMutex);
			m_samplerTableCache.clear();
			m_samplerTableCount.store(0, std::memory_order_relaxed);
		}
		m_quadIb.Destroy(0);
		m_nullCbv.Destroy(0);
		CDx12SamplerCache::Instance().Shutdown();
		m_boundPso = nullptr;
		m_boundRootSig = nullptr;
	}

	void CDx12Backend::BeginFrame()
	{
		m_drawCalls = 0;
		m_primitives = 0;
		m_dispatches = 0;
		m_boundPso = nullptr;
		m_boundRootSig = nullptr;
		m_boundTopoType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
		m_boundTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
		m_psoDirty = true;
		m_viewportDirty = true;
		m_scissorDirty = true;
		m_blendFactorDirty = true;
		for (uint32_t i = 0; i < kMaxVbSlots; ++i)
			m_hasCachedVbv[i] = false;
		m_hasCachedIbv = false;
		m_iaDirty = false;
		for (uint32_t s = 0; s < kNumStages; ++s)
		{
			m_boundCbvCount[s] = 0;
			m_boundRootCbv[s][0] = 0;
			m_boundRootCbv[s][1] = 0;
			m_boundSmpMod[s] = nullptr;
		}
		m_boundPsSrvCount = m_boundVsSrvCount = m_boundGsSrvCount = m_boundDsSrvCount = 0;
		ClearResourceBindings();
		SetBackBufferAsTarget();
	}

	void CDx12Backend::InvalidateBoundPipeline()
	{
		m_boundPso = nullptr;
		m_boundRootSig = nullptr;
		m_boundTopoType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
		m_boundTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
		m_psoDirty = true;
		m_viewportDirty = true;
		m_scissorDirty = true;
		m_blendFactorDirty = true;
		m_rtDirty = true;
		m_iaDirty = true;
		m_boundPsSrvCount = m_boundVsSrvCount = m_boundGsSrvCount = m_boundDsSrvCount = 0;
		for (uint32_t s = 0; s < kNumStages; ++s)
		{
			m_boundCbvCount[s] = 0;
			m_boundRootCbv[s][0] = 0;
			m_boundRootCbv[s][1] = 0;
			m_boundSmpMod[s] = nullptr;
			m_cbvDirty[s] = true;
			m_smpDirty[s] = true;
		}
		m_psSrvDirty = m_vsSrvDirty = m_gsSrvDirty = m_dsSrvDirty = true;
	}

	void CDx12Backend::ClearResourceBindings()
	{
		for (uint32_t s = 0; s < kNumStages; ++s)
		{
			for (uint32_t i = 0; i < kMaxCbvs; ++i)
				m_cbvs[s][i] = {};
			for (uint32_t i = 0; i < kMaxSamplers; ++i)
				m_samplers[s][i] = {};
			m_boundSmpMod[s] = nullptr;
			m_cbvDirty[s] = true;
			m_smpDirty[s] = true;
		}
		for (uint32_t i = 0; i < kMaxPsSrvs; ++i) { m_psSrvs[i] = {}; m_psSrvRts[i] = nullptr; }
		for (uint32_t i = 0; i < kMaxStageSrvs; ++i) { m_vsSrvs[i] = {}; m_vsSrvRts[i] = nullptr; }
		for (uint32_t i = 0; i < kMaxStageSrvs; ++i) { m_gsSrvs[i] = {}; m_gsSrvRts[i] = nullptr; }
		for (uint32_t i = 0; i < kMaxStageSrvs; ++i) { m_dsSrvs[i] = {}; m_dsSrvRts[i] = nullptr; }
		for (uint32_t i = 0; i < kMaxPsSrvs; ++i) { m_csSrvs[i] = {}; m_csSrvRts[i] = nullptr; }
		for (uint32_t i = 0; i < kMaxUavs; ++i) { m_uavs[i] = {}; m_uavRts[i] = nullptr; }
		m_psSrvDirty = m_vsSrvDirty = m_gsSrvDirty = m_dsSrvDirty = true;
	}

	void CDx12Backend::SetBackBufferAsTarget()
	{
		auto& dev = CDx12Device::Instance();
		m_numRtvs = 1;
		for (uint32_t i = 0; i < kMaxRtvs; ++i)
		{
			m_rtvFormats[i] = DXGI_FORMAT_UNKNOWN;
			m_activeRtvs[i] = nullptr;
		}
		m_activeDepthRt = nullptr;
		m_activeSwapchainRtv0 = true;
		m_activeSwapchainDsv = true;
		m_rtvFormats[0] = dev.GetBackBufferFormat();
		m_dsvFormat = dev.GetDepthFormat();
		m_rtWidth = dev.GetWidth();
		m_rtHeight = dev.GetHeight();
		m_viewport = { 0.0f, 0.0f, float(m_rtWidth), float(m_rtHeight), 0.0f, 1.0f };
		m_scissor = { 0, 0, static_cast<LONG>(m_rtWidth), static_cast<LONG>(m_rtHeight) };
		m_viewportDirty = true;
		m_scissorDirty = true;
		m_psoDirty = true;

		if (dev.IsFrameActive())
		{
			dev.BindBackBuffer();
			m_rtDirty = false;
		}
		else
		{
			m_rtDirty = true;
		}
	}

	void CDx12Backend::SetRenderTargets(uint32_t count, CDx12RenderTarget* const* colorRts, CDx12RenderTarget* depthRt,
		bool includeSwapchainBackbufferAtSlot0, bool useSwapchainDepth)
	{
		auto& dev = CDx12Device::Instance();
		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		if (!cmd || !dev.IsFrameActive())
			return;

		count = std::min(count, kMaxRtvs);
		D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[kMaxRtvs]{};
		uint32_t highestNonNullPlusOne = 0;
		uint32_t targetW = 0;
		uint32_t targetH = 0;

		for (uint32_t i = 0; i < kMaxRtvs; ++i)
		{
			m_rtvFormats[i] = DXGI_FORMAT_UNKNOWN;
			m_activeRtvs[i] = nullptr;
			rtvHandles[i] = m_nullRtvHandle;
		}
		m_activeDepthRt = nullptr;

		auto unbindConflictingSrv = [&](CDx12RenderTarget* rt)
		{
			if (!rt) return;
			for (uint32_t s = 0; s < kMaxPsSrvs; ++s)
			{
				if (m_psSrvRts[s] == rt)
				{
					m_psSrvs[s] = {};
					m_psSrvRts[s] = nullptr;
					m_psSrvDirty = true;
				}
			}
			for (uint32_t s = 0; s < kMaxStageSrvs; ++s)
			{
				if (m_vsSrvRts[s] == rt) { m_vsSrvs[s] = {}; m_vsSrvRts[s] = nullptr; m_vsSrvDirty = true; }
				if (m_gsSrvRts[s] == rt) { m_gsSrvs[s] = {}; m_gsSrvRts[s] = nullptr; m_gsSrvDirty = true; }
				if (m_dsSrvRts[s] == rt) { m_dsSrvs[s] = {}; m_dsSrvRts[s] = nullptr; m_dsSrvDirty = true; }
			}
		};

		// Preserve sparse RTV slot indices 0..count-1 using the persistent null RTV descriptor for null slots
		// so shaders writing SV_TargetN (e.g. ssfx_sky_mv.ps -> SV_Target2) always land on the exact bound slot.
		for (uint32_t i = 0; i < count; ++i)
		{
			if (i == 0 && includeSwapchainBackbufferAtSlot0)
			{
				rtvHandles[0] = dev.GetCurrentBackBufferRtv();
				m_rtvFormats[0] = dev.GetBackBufferFormat();
				m_activeRtvs[0] = nullptr;
				targetW = dev.GetWidth();
				targetH = dev.GetHeight();
				highestNonNullPlusOne = 1;
			}
			else if (colorRts && colorRts[i] && colorRts[i]->IsValid() && !colorRts[i]->IsDepth())
			{
				unbindConflictingSrv(colorRts[i]);
				colorRts[i]->TransitionTo(cmd, EResourceState::RenderTarget);
				rtvHandles[i] = colorRts[i]->GetRtvHandle();
				m_rtvFormats[i] = colorRts[i]->GetFormat();
				m_activeRtvs[i] = colorRts[i];
				if (targetW == 0)
				{
					targetW = colorRts[i]->GetWidth();
					targetH = colorRts[i]->GetHeight();
				}
				highestNonNullPlusOne = i + 1;
			}
			else
			{
				rtvHandles[i] = m_nullRtvHandle;
				m_rtvFormats[i] = DXGI_FORMAT_UNKNOWN;
				m_activeRtvs[i] = nullptr;
			}
		}

		D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle{};
		const D3D12_CPU_DESCRIPTOR_HANDLE* pDsv = nullptr;
		m_dsvFormat = DXGI_FORMAT_UNKNOWN;

		if (useSwapchainDepth)
		{
			dev.EnsureMainDepthWrite();
			dsvHandle = dev.GetDepthDsv();
			pDsv = &dsvHandle;
			m_dsvFormat = dev.GetDepthFormat();
			if (targetW == 0)
			{
				targetW = dev.GetWidth();
				targetH = dev.GetHeight();
			}
		}
		else if (depthRt && depthRt->IsValid() && depthRt->IsDepth())
		{
			unbindConflictingSrv(depthRt);
			depthRt->TransitionTo(cmd, EResourceState::DepthWrite);
			dsvHandle = depthRt->GetDsvHandle();
			pDsv = &dsvHandle;
			m_dsvFormat = depthRt->GetFormat();
			m_activeDepthRt = depthRt;
			if (targetW == 0)
			{
				targetW = depthRt->GetWidth();
				targetH = depthRt->GetHeight();
			}
		}

		m_numRtvs = highestNonNullPlusOne;
		m_activeSwapchainRtv0 = (highestNonNullPlusOne > 0 && includeSwapchainBackbufferAtSlot0);
		m_activeSwapchainDsv = useSwapchainDepth;
		m_rtDirty = false;
		m_psoDirty = true;

		dev.FlushBarriers(cmd);
		cmd->OMSetRenderTargets(m_numRtvs, m_numRtvs > 0 ? rtvHandles : nullptr, FALSE, pDsv);

		if (targetW > 0 && targetH > 0)
		{
			m_rtWidth = targetW;
			m_rtHeight = targetH;
			// Do NOT clobber m_viewport / m_scissor here: callers (u_setrt, phase_smap_spot,
			// rmNear/rmFar, RCache.set_Scissor) set the desired viewport/scissor before deferred ApplyRTandZB().
			m_viewportDirty = true;
			m_scissorDirty = true;
		}
	}

	void CDx12Backend::SetViewport(float x, float y, float w, float h, float minZ, float maxZ)
	{
		m_viewport = { x, y, w, h, minZ, maxZ };
		m_viewportDirty = false;
		ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList();
		if (cmd && CDx12Device::Instance().IsFrameActive())
			cmd->RSSetViewports(1, &m_viewport);
		else
			m_viewportDirty = true;
	}

	void CDx12Backend::SetScissor(int left, int top, int right, int bottom)
	{
		m_scissor = { left, top, right, bottom };
		m_scissorDirty = false;
		ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList();
		if (cmd && CDx12Device::Instance().IsFrameActive())
			cmd->RSSetScissorRects(1, &m_scissor);
		else
			m_scissorDirty = true;
	}

	void CDx12Backend::ResetScissor()
	{
		SetScissor(0, 0, int(m_rtWidth), int(m_rtHeight));
	}

	void CDx12Backend::SetVS(const CDx12ShaderModule* vs) { if (m_vs != vs) { m_vs = vs; m_psoDirty = true; } }
	void CDx12Backend::SetPS(const CDx12ShaderModule* ps) { if (m_ps != ps) { m_ps = ps; m_psoDirty = true; } }
	void CDx12Backend::SetGS(const CDx12ShaderModule* gs) { if (m_gs != gs) { m_gs = gs; m_psoDirty = true; } }
	void CDx12Backend::SetHS(const CDx12ShaderModule* hs) { if (m_hs != hs) { m_hs = hs; m_psoDirty = true; } }
	void CDx12Backend::SetDS(const CDx12ShaderModule* ds) { if (m_ds != ds) { m_ds = ds; m_psoDirty = true; } }
	void CDx12Backend::SetCS(const CDx12ShaderModule* cs) { m_cs = cs; }

	void CDx12Backend::SetInputLayout(const D3D12_INPUT_ELEMENT_DESC* elems, uint32_t count, uint64_t layoutHash)
	{
		if (m_inputLayoutHash == layoutHash && m_inputElems.size() == count)
			return;
		if (elems && count > 0)
			m_inputElems.assign(elems, elems + count);
		else
			m_inputElems.clear();
		m_inputLayoutHash = layoutHash;
		m_psoDirty = true;
	}

	void CDx12Backend::SetState(const SPipelineStateDesc& state)
	{
		m_state = state;
		m_psoDirty = true;
	}

	void CDx12Backend::SetCullMode(D3D12_CULL_MODE mode)
	{
		if (m_state.rasterizer.CullMode != mode)
		{
			m_state.rasterizer.CullMode = mode;
			m_psoDirty = true;
		}
	}

	void CDx12Backend::SetFillMode(D3D12_FILL_MODE mode)
	{
		if (m_state.rasterizer.FillMode != mode)
		{
			m_state.rasterizer.FillMode = mode;
			m_psoDirty = true;
		}
	}

	void CDx12Backend::SetDepthState(bool enable, bool writeEnable, D3D12_COMPARISON_FUNC func)
	{
		const BOOL e = enable ? TRUE : FALSE;
		const D3D12_DEPTH_WRITE_MASK w = writeEnable ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
		if (m_state.depthStencil.DepthEnable != e ||
			m_state.depthStencil.DepthWriteMask != w ||
			m_state.depthStencil.DepthFunc != func)
		{
			m_state.depthStencil.DepthEnable = e;
			m_state.depthStencil.DepthWriteMask = w;
			m_state.depthStencil.DepthFunc = func;
			m_psoDirty = true;
		}
	}

	void CDx12Backend::SetStencilState(bool enable, uint32_t ref,
		D3D12_COMPARISON_FUNC func, uint8_t readMask, uint8_t writeMask,
		D3D12_STENCIL_OP failOp, D3D12_STENCIL_OP zfailOp, D3D12_STENCIL_OP passOp)
	{
		m_state.depthStencil.StencilEnable = enable ? TRUE : FALSE;
		m_state.depthStencil.StencilReadMask = readMask;
		m_state.depthStencil.StencilWriteMask = writeMask;
		m_state.depthStencil.FrontFace.StencilFunc = func;
		m_state.depthStencil.FrontFace.StencilFailOp = failOp;
		m_state.depthStencil.FrontFace.StencilDepthFailOp = zfailOp;
		m_state.depthStencil.FrontFace.StencilPassOp = passOp;
		m_state.depthStencil.BackFace = m_state.depthStencil.FrontFace;
		m_state.stencilRef = ref;
		m_psoDirty = true;
	}

	void CDx12Backend::SetStencilRef(uint32_t ref)
	{
		m_state.stencilRef = ref;
		if (CDx12Device::Instance().IsFrameActive())
		{
			if (ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList())
				cmd->OMSetStencilRef(ref);
		}
	}

	void CDx12Backend::SetBlendState(bool enable, D3D12_BLEND src, D3D12_BLEND dst, D3D12_BLEND_OP op, uint8_t writeMask)
	{
		auto& rt = m_state.blend.RenderTarget[0];
		rt.BlendEnable = enable ? TRUE : FALSE;
		rt.SrcBlend = src;
		rt.DestBlend = dst;
		rt.BlendOp = op;
		rt.SrcBlendAlpha = src;
		rt.DestBlendAlpha = dst;
		rt.BlendOpAlpha = op;
		rt.RenderTargetWriteMask = writeMask;
		m_psoDirty = true;
	}

	void CDx12Backend::SetBlendDesc(const D3D12_BLEND_DESC& desc)
	{
		m_state.blend = desc;
		m_psoDirty = true;
	}

	void CDx12Backend::SetBlendFactor(const float rgba[4])
	{
		if (!rgba)
			return;
		if (memcmp(m_blendFactor, rgba, sizeof(m_blendFactor)) != 0)
		{
			memcpy(m_blendFactor, rgba, sizeof(m_blendFactor));
			m_blendFactorDirty = true;
		}
	}

	void CDx12Backend::SetDepthWriteEnable(bool writeEnable)
	{
		const D3D12_DEPTH_WRITE_MASK mask = writeEnable ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
		if (m_state.depthStencil.DepthWriteMask != mask)
		{
			m_state.depthStencil.DepthWriteMask = mask;
			m_psoDirty = true;
		}
	}

	void CDx12Backend::SetColorWriteMask(uint8_t mask)
	{
		if (m_state.blend.RenderTarget[0].RenderTargetWriteMask != mask)
		{
			m_state.blend.RenderTarget[0].RenderTargetWriteMask = mask;
			m_psoDirty = true;
		}
	}

	void CDx12Backend::RebindActiveRenderTargets(ID3D12GraphicsCommandList* cmd)
	{
		if (!cmd || !m_rtDirty)
			return;
		auto& dev = CDx12Device::Instance();
		D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[kMaxRtvs]{};
		uint32_t highestNonNullPlusOne = 0;
		const uint32_t limit = std::min(m_numRtvs, kMaxRtvs);
		for (uint32_t i = 0; i < limit; ++i)
		{
			if (i == 0 && m_activeSwapchainRtv0)
			{
				rtvHandles[0] = dev.GetCurrentBackBufferRtv();
				highestNonNullPlusOne = 1;
			}
			else if (m_activeRtvs[i] && m_activeRtvs[i]->IsValid())
			{
				rtvHandles[i] = m_activeRtvs[i]->GetRtvHandle();
				highestNonNullPlusOne = i + 1;
			}
			else
			{
				rtvHandles[i] = m_nullRtvHandle;
			}
		}
		D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle{};
		const D3D12_CPU_DESCRIPTOR_HANDLE* pDsv = nullptr;
		if (m_activeSwapchainDsv)
		{
			dsvHandle = dev.GetDepthDsv();
			pDsv = &dsvHandle;
		}
		else if (m_activeDepthRt && m_activeDepthRt->IsValid())
		{
			dsvHandle = m_activeDepthRt->GetDsvHandle();
			pDsv = &dsvHandle;
		}
		cmd->OMSetRenderTargets(highestNonNullPlusOne, highestNonNullPlusOne > 0 ? rtvHandles : nullptr, FALSE, pDsv);
		m_rtDirty = false;
	}

	void CDx12Backend::SetVertexBuffer(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes, uint32_t strideBytes)
	{
		D3D12_VERTEX_BUFFER_VIEW vbv{};
		vbv.BufferLocation = gpuAddr;
		vbv.SizeInBytes = sizeBytes;
		vbv.StrideInBytes = strideBytes;
		if (slot < kMaxVbSlots)
		{
			m_cachedVbv[slot] = vbv;
			m_hasCachedVbv[slot] = (gpuAddr != 0 && sizeBytes > 0);
		}
		ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList();
		if (!cmd || !CDx12Device::Instance().IsFrameActive())
		{
			m_iaDirty = true;
			return;
		}
		cmd->IASetVertexBuffers(slot, 1, &vbv);
	}

	void CDx12Backend::SetVertexBuffer(uint32_t slot, const CDx12Buffer* vb, uint32_t strideBytes, uint32_t byteOffset)
	{
		if (!vb || !vb->IsValid() || byteOffset >= vb->GetSize())
			return;
		SetVertexBuffer(slot, vb->GetGpuAddress() + byteOffset, static_cast<uint32_t>(vb->GetSize() - byteOffset), strideBytes);
	}

	void CDx12Backend::SetIndexBuffer(D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes, DXGI_FORMAT format)
	{
		D3D12_INDEX_BUFFER_VIEW ibv{};
		ibv.BufferLocation = gpuAddr;
		ibv.SizeInBytes = sizeBytes;
		ibv.Format = format;
		m_cachedIbv = ibv;
		m_hasCachedIbv = (gpuAddr != 0 && sizeBytes > 0);
		ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList();
		if (!cmd || !CDx12Device::Instance().IsFrameActive())
		{
			m_iaDirty = true;
			return;
		}
		cmd->IASetIndexBuffer(&ibv);
	}

	void CDx12Backend::SetIndexBuffer(const CDx12Buffer* ib, DXGI_FORMAT format, uint32_t byteOffset)
	{
		if (!ib || !ib->IsValid() || byteOffset >= ib->GetSize())
			return;
		SetIndexBuffer(ib->GetGpuAddress() + byteOffset, static_cast<uint32_t>(ib->GetSize() - byteOffset), format);
	}

	void CDx12Backend::SetQuadIndexBuffer()
	{
		SetIndexBuffer(&m_quadIb, DXGI_FORMAT_R16_UINT, 0);
	}

	void CDx12Backend::SetStageCBV(EShaderStage stage, uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes)
	{
		const uint32_t s = static_cast<uint32_t>(stage);
		if (s >= kNumStages || slot >= kMaxCbvs)
			return;
		if (m_cbvs[s][slot].addr != gpuAddr || m_cbvs[s][slot].size != sizeBytes)
		{
			m_cbvs[s][slot] = { gpuAddr, sizeBytes };
			m_cbvDirty[s] = true;
		}
	}

	void CDx12Backend::SetCBV(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes)
	{
		SetStageCBV(EShaderStage::Vertex, slot, gpuAddr, sizeBytes);
		SetStageCBV(EShaderStage::Pixel, slot, gpuAddr, sizeBytes);
	}

	void CDx12Backend::SetPsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner)
	{
		if (slot >= kMaxPsSrvs)
			return;
		if (m_psSrvs[slot].index != srvIdx.index || m_psSrvRts[slot] != rtOwner)
		{
			m_psSrvs[slot] = srvIdx;
			m_psSrvRts[slot] = rtOwner;
			m_psSrvDirty = true;
		}
	}

	void CDx12Backend::SetVsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner)
	{
		if (slot >= kMaxStageSrvs)
			return;
		if (m_vsSrvs[slot].index != srvIdx.index || m_vsSrvRts[slot] != rtOwner)
		{
			m_vsSrvs[slot] = srvIdx;
			m_vsSrvRts[slot] = rtOwner;
			m_vsSrvDirty = true;
		}
	}

	void CDx12Backend::SetGsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner)
	{
		if (slot >= kMaxStageSrvs)
			return;
		if (m_gsSrvs[slot].index != srvIdx.index || m_gsSrvRts[slot] != rtOwner)
		{
			m_gsSrvs[slot] = srvIdx;
			m_gsSrvRts[slot] = rtOwner;
			m_gsSrvDirty = true;
		}
	}

	void CDx12Backend::SetDsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner)
	{
		if (slot >= kMaxStageSrvs)
			return;
		if (m_dsSrvs[slot].index != srvIdx.index || m_dsSrvRts[slot] != rtOwner)
		{
			m_dsSrvs[slot] = srvIdx;
			m_dsSrvRts[slot] = rtOwner;
			m_dsSrvDirty = true;
		}
	}

	void CDx12Backend::SetCsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner)
	{
		if (slot >= kMaxPsSrvs)
			return;
		m_csSrvs[slot] = srvIdx;
		m_csSrvRts[slot] = rtOwner;
	}

	void CDx12Backend::SetStageSampler(EShaderStage stage, uint32_t slot, SDescriptorIndex smpIdx)
	{
		const uint32_t s = static_cast<uint32_t>(stage);
		if (s >= kNumStages || slot >= kMaxSamplers)
			return;
		if (m_samplers[s][slot].index != smpIdx.index)
		{
			m_samplers[s][slot] = smpIdx;
			m_smpDirty[s] = true;
		}
	}

	void CDx12Backend::SetSampler(uint32_t slot, SDescriptorIndex smpIdx)
	{
		for (uint32_t s = 0; s < kNumStages; ++s)
			SetStageSampler(static_cast<EShaderStage>(s), slot, smpIdx);
	}

	void CDx12Backend::CopyPsSamplerSlot(uint32_t srcSlot, uint32_t dstSlot)
	{
		if (srcSlot >= kMaxSamplers || dstSlot >= kMaxSamplers)
			return;
		const uint32_t psIdx = static_cast<uint32_t>(EShaderStage::Pixel);
		SetStageSampler(EShaderStage::Pixel, dstSlot, m_samplers[psIdx][srcSlot]);
	}

	void CDx12Backend::SetUAV(uint32_t slot, SDescriptorIndex uavIdx, CDx12RenderTarget* rtOwner)
	{
		if (slot >= kMaxUavs)
			return;
		m_uavs[slot] = uavIdx;
		m_uavRts[slot] = rtOwner;
	}

	D3D12_GPU_DESCRIPTOR_HANDLE CDx12Backend::GetOrCreateSamplerTable(const SDescriptorIndex samplers[kMaxSamplers])
	{
		SSamplerTableKey key{};
		for (uint32_t i = 0; i < kMaxSamplers; ++i)
			key.indices[i] = samplers[i].IsValid() ? samplers[i].index : kSamplerAnisoWrap;

		std::lock_guard<std::mutex> lock(m_samplerTableMutex);
		auto it = m_samplerTableCache.find(key);
		if (it != m_samplerTableCache.end())
			return it->second.gpuStart;

		auto& dev = CDx12Device::Instance();
		auto& smpHeap = dev.GetSamplerHeap();
		SDescriptorSlice slice = smpHeap.AllocatePersistentTable(kMaxSamplers);
		if (!slice.IsValid())
		{
			// Fallback to slot 0 if table cache ever fills
			return smpHeap.GetGpuHandle(0);
		}

		const uint32_t smpInc = smpHeap.GetDescriptorSize();
		ID3D12Device* d3d = dev.GetDevice();
		for (uint32_t i = 0; i < kMaxSamplers; ++i)
		{
			D3D12_CPU_DESCRIPTOR_HANDLE dst = slice.cpuStart;
			dst.ptr += SIZE_T(i) * smpInc;
			smpHeap.CopyPersistentTo(d3d, dst, key.indices[i]);
		}

		m_samplerTableCache.emplace(key, slice);
		m_samplerTableCount.store(static_cast<uint32_t>(m_samplerTableCache.size()), std::memory_order_relaxed);
		return slice.gpuStart;
	}

	void CDx12Backend::RefreshSamplerTables()
	{
		auto& dev = CDx12Device::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return;
		auto& smpHeap = dev.GetSamplerHeap();
		const uint32_t smpInc = smpHeap.GetDescriptorSize();

		std::lock_guard<std::mutex> lock(m_samplerTableMutex);
		for (const auto& kv : m_samplerTableCache)
		{
			const SSamplerTableKey& key = kv.first;
			const SDescriptorSlice& slice = kv.second;
			if (!slice.IsValid())
				continue;
			for (uint32_t i = 0; i < kMaxSamplers; ++i)
			{
				D3D12_CPU_DESCRIPTOR_HANDLE dst = slice.cpuStart;
				dst.ptr += SIZE_T(i) * smpInc;
				smpHeap.CopyPersistentTo(d3d, dst, key.indices[i]);
			}
		}
	}

	D3D12_PRIMITIVE_TOPOLOGY_TYPE CDx12Backend::TopologyToType(D3D12_PRIMITIVE_TOPOLOGY topo)
	{
		switch (topo)
		{
		case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
			return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
		case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
		case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
			return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
		case D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST:
		case D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST:
			return D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
		default:
			return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		}
	}

	bool CDx12Backend::PrepareGraphicsDraw(D3D12_PRIMITIVE_TOPOLOGY topo)
	{
		auto& dev = CDx12Device::Instance();
		if (!dev.IsFrameActive() || !m_vs || !m_vs->IsValid())
			return false;

		// Skip zero-area scissor draws cleanly (avoids wasted GPU work & D3D12 WARN ID=695)
		if (m_scissor.left >= m_scissor.right || m_scissor.top >= m_scissor.bottom)
			return false;

		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		ID3D12Device* d3d = dev.GetDevice();
		ID3D12RootSignature* rs = CDx12PsoCache::Instance().GetModCompatRootSig();
		if (!cmd || !d3d || !rs)
			return false;

		const uint32_t frameSlot = dev.GetFrameIndex();

		// 1. Ensure active RTVs/DSV are in writable states (guards against CopyFrom/CopyToRT changing state
		//    on a target still cached as bound), then transition any bound SRVs to ShaderResource state.
		for (uint32_t r = 0; r < m_numRtvs; ++r)
		{
			if (m_activeRtvs[r])
				m_activeRtvs[r]->TransitionTo(cmd, EResourceState::RenderTarget);
		}
		if (m_activeSwapchainDsv)
			dev.EnsureMainDepthWrite();
		if (m_activeDepthRt)
			m_activeDepthRt->TransitionTo(cmd, EResourceState::DepthWrite);

		auto isActiveTarget = [&](const CDx12RenderTarget* rt) -> bool
		{
			if (!rt) return false;
			if (rt == m_activeDepthRt) return true;
			for (uint32_t r = 0; r < m_numRtvs; ++r)
				if (m_activeRtvs[r] == rt) return true;
			return false;
		};

		// Transition ONLY the exact SRV slots statically required by each bound shader stage
		// (avoids scanning 144+ slots per draw call across 10,000+ draws/frame!)
		const uint32_t psReqSrv = (m_ps && m_ps->IsValid()) ? std::min<uint32_t>(m_ps->GetRequiredSrvSlots(), kMaxPsSrvs) : 0u;
		for (uint32_t i = 0; i < psReqSrv; ++i)
		{
			if (m_psSrvRts[i])
			{
				if (isActiveTarget(m_psSrvRts[i]))
				{
					m_psSrvs[i] = {};
					m_psSrvRts[i] = nullptr;
					m_psSrvDirty = true;
				}
				else
				{
					m_psSrvRts[i]->TransitionTo(cmd, m_psSrvRts[i]->IsDepth() ? EResourceState::DepthRead : EResourceState::ShaderResourcePS);
				}
			}
		}
		const uint32_t vsReqSrv = m_vs ? std::min<uint32_t>(m_vs->GetRequiredSrvSlots(), kMaxStageSrvs) : 0u;
		for (uint32_t i = 0; i < vsReqSrv; ++i)
		{
			if (m_vsSrvRts[i])
			{
				if (isActiveTarget(m_vsSrvRts[i]))
				{
					m_vsSrvs[i] = {};
					m_vsSrvRts[i] = nullptr;
					m_vsSrvDirty = true;
				}
				else
				{
					m_vsSrvRts[i]->TransitionTo(cmd, m_vsSrvRts[i]->IsDepth() ? EResourceState::DepthRead : EResourceState::ShaderResourceAll);
				}
			}
		}
		if (m_gs && m_gs->IsValid())
		{
			const uint32_t gsReqSrv = std::min<uint32_t>(m_gs->GetRequiredSrvSlots(), kMaxStageSrvs);
			for (uint32_t i = 0; i < gsReqSrv; ++i)
			{
				if (m_gsSrvRts[i])
				{
					if (isActiveTarget(m_gsSrvRts[i]))
					{
						m_gsSrvs[i] = {};
						m_gsSrvRts[i] = nullptr;
						m_gsSrvDirty = true;
					}
					else
					{
						m_gsSrvRts[i]->TransitionTo(cmd, m_gsSrvRts[i]->IsDepth() ? EResourceState::DepthRead : EResourceState::ShaderResourceAll);
					}
				}
			}
		}
		if (m_ds && m_ds->IsValid())
		{
			const uint32_t dsReqSrv = std::min<uint32_t>(m_ds->GetRequiredSrvSlots(), kMaxStageSrvs);
			for (uint32_t i = 0; i < dsReqSrv; ++i)
			{
				if (m_dsSrvRts[i])
				{
					if (isActiveTarget(m_dsSrvRts[i]))
					{
						m_dsSrvs[i] = {};
						m_dsSrvRts[i] = nullptr;
						m_dsSrvDirty = true;
					}
					else
					{
						m_dsSrvRts[i]->TransitionTo(cmd, m_dsSrvRts[i]->IsDepth() ? EResourceState::DepthRead : EResourceState::ShaderResourceAll);
					}
				}
			}
		}

		// Flush all queued SRV transitions in a single batched/Enhanced barrier call
		dev.FlushBarriers(cmd);

		// Restore OM render targets after any command-list reset/split
		RebindActiveRenderTargets(cmd);

		// 2. Bind ModCompat Root Signature if changed
		if (m_boundRootSig != rs)
		{
			cmd->SetGraphicsRootSignature(rs);
			m_boundRootSig = rs;
			m_boundPsSrvCount = m_boundVsSrvCount = m_boundGsSrvCount = m_boundDsSrvCount = 0;
			for (uint32_t s = 0; s < kNumStages; ++s)
			{
				m_boundCbvCount[s] = 0;
				m_boundRootCbv[s][0] = 0;
				m_boundRootCbv[s][1] = 0;
				m_boundSmpMod[s] = nullptr;
				m_cbvDirty[s] = true;
				m_smpDirty[s] = true;
			}
			m_psSrvDirty = m_vsSrvDirty = m_gsSrvDirty = m_dsSrvDirty = true;
		}

		// Restore cached IA VB/IB and viewport/scissor if UI/ImGui/Compute touched the command list
		if (m_iaDirty)
		{
			for (uint32_t slot = 0; slot < kMaxVbSlots; ++slot)
			{
				if (m_hasCachedVbv[slot])
					cmd->IASetVertexBuffers(slot, 1, &m_cachedVbv[slot]);
			}
			if (m_hasCachedIbv)
				cmd->IASetIndexBuffer(&m_cachedIbv);
			m_iaDirty = false;
		}
		if (m_viewportDirty)
		{
			cmd->RSSetViewports(1, &m_viewport);
			m_viewportDirty = false;
		}
		if (m_scissorDirty)
		{
			cmd->RSSetScissorRects(1, &m_scissor);
			m_scissorDirty = false;
		}

		// 3. Resolve & bind Graphics PSO from CDx12PsoCache
		const D3D12_PRIMITIVE_TOPOLOGY_TYPE topoType = TopologyToType(topo);
		if (m_psoDirty || !m_boundPso || m_boundTopoType != topoType)
		{
			SGraphicsPsoKey key{};
			key.vsHash = m_vs->GetHash();
			key.psHash = (m_ps && m_ps->IsValid()) ? m_ps->GetHash() : 0;
			key.gsHash = (m_gs && m_gs->IsValid()) ? m_gs->GetHash() : 0;
			key.hsHash = (m_hs && m_hs->IsValid()) ? m_hs->GetHash() : 0;
			key.dsHash = (m_ds && m_ds->IsValid()) ? m_ds->GetHash() : 0;
			key.inputLayoutHash = m_inputLayoutHash;

			SPipelineStateDesc effState = m_state;
			if (m_dsvFormat == DXGI_FORMAT_UNKNOWN)
			{
				effState.depthStencil.DepthEnable = FALSE;
				effState.depthStencil.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
				effState.depthStencil.StencilEnable = FALSE;
			}

			uint64_t rsHash = effState.ComputeHash();
			rsHash ^= (uint64_t(topoType) << 56) ^ (uint64_t(m_numRtvs) << 48) ^ (uint64_t(m_dsvFormat) << 32);
			for (uint32_t i = 0; i < m_numRtvs; ++i)
				rsHash ^= uint64_t(m_rtvFormats[i]) * (0x9E3779B97F4A7C15ull + i * 31ull);
			key.renderStateHash = rsHash;
			key.rootSigKind = 0; // ModCompat

			D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
			desc.pRootSignature = rs;
			desc.VS = m_vs->GetBytecode();
			if (m_ps && m_ps->IsValid()) desc.PS = m_ps->GetBytecode();
			if (m_gs && m_gs->IsValid()) desc.GS = m_gs->GetBytecode();
			if (m_hs && m_hs->IsValid()) desc.HS = m_hs->GetBytecode();
			if (m_ds && m_ds->IsValid()) desc.DS = m_ds->GetBytecode();
			desc.BlendState = effState.blend;
			if (!desc.BlendState.IndependentBlendEnable) // keep unused slots equal so the saved PSO always matches its key
				std::fill_n(desc.BlendState.RenderTarget + 1, 7, desc.BlendState.RenderTarget[0]);
			desc.SampleMask = UINT_MAX;
			desc.RasterizerState = effState.rasterizer;
			desc.DepthStencilState = effState.depthStencil;
			desc.InputLayout.pInputElementDescs = m_inputElems.empty() ? nullptr : m_inputElems.data();
			desc.InputLayout.NumElements = static_cast<UINT>(m_inputElems.size());
			desc.PrimitiveTopologyType = topoType;
			desc.NumRenderTargets = m_numRtvs;
			for (uint32_t i = 0; i < m_numRtvs; ++i)
				desc.RTVFormats[i] = m_rtvFormats[i];
			desc.DSVFormat = m_dsvFormat;
			desc.SampleDesc.Count = 1;

			// In game a missing scene pipeline is built in the background and its draws wait for it, so the frame
			// never does. Full screen passes have no depth test and cannot be left out.
			bool building = false;
			const bool mayWait = effState.depthStencil.DepthEnable && !Device.dwPrecacheFrame;
			ID3D12PipelineState* pso = CDx12PsoCache::Instance().GetOrCreateGraphicsPso(key, desc, mayWait ? &building : nullptr);
			if (building)
				return false;
			if (!pso)
			{
				static std::unordered_map<uint64_t, bool> s_loggedFailedKeys;
				const uint64_t failSig = CDx12PsoCache::HashBytes(&key, sizeof(key));
				if (s_loggedFailedKeys.emplace(failSig, true).second)
				{
					Msg("! [DX12] Failed PSO shaders: VS='%s' PS='%s' GS='%s'",
						m_vs ? m_vs->GetName().c_str() : "null",
						(m_ps && m_ps->IsValid()) ? m_ps->GetName().c_str() : "null",
						(m_gs && m_gs->IsValid()) ? m_gs->GetName().c_str() : "null");
				}
				return false;
			}
			if (m_boundPso != pso)
			{
				cmd->SetPipelineState(pso);
				m_boundPso = pso;
			}
			m_boundTopoType = topoType;
			cmd->OMSetStencilRef(m_state.stencilRef);
			m_psoDirty = false;
		}

		if (m_blendFactorDirty)
		{
			cmd->OMSetBlendFactor(m_blendFactor);
			m_blendFactorDirty = false;
		}

		auto& srvHeap = dev.GetSrvUavHeap();
		const uint32_t srvInc = srvHeap.GetDescriptorSize();
		const D3D12_GPU_VIRTUAL_ADDRESS nullCbvAddr = m_nullCbv.GetGpuAddress();

		const bool hasPs = (m_ps && m_ps->IsValid());
		const bool hasGs = (m_gs && m_gs->IsValid());
		const bool hasHs = (m_hs && m_hs->IsValid());
		const bool hasDs = (m_ds && m_ds->IsValid());

		// 4. Per-stage CBVs:
		//    VS/PS b0 & b1 use direct Root CBVs (0 descriptor heap slots, 0 CreateConstantBufferView calls!).
		//    Secondary b2..b13 tables are only allocated if the shader actually declares >= 3 CBVs.
		auto bindHotStageCbvs = [&](EShaderStage stage, UINT rootB0, UINT rootB1, UINT rootHiTable, const CDx12ShaderModule* mod) -> bool
		{
			const uint32_t s = static_cast<uint32_t>(stage);
			if (!mod)
				return true;
			const uint32_t req = mod->GetRequiredCbvSlots();
			if (req == 0)
				return true;
			if (!m_cbvDirty[s] && m_boundCbvCount[s] >= req)
				return true;
			if (req >= 1)
			{
				const D3D12_GPU_VIRTUAL_ADDRESS a0 = (m_cbvs[s][0].addr != 0 && m_cbvs[s][0].size > 0) ? m_cbvs[s][0].addr : nullCbvAddr;
				if (m_boundRootCbv[s][0] != a0)
				{
					cmd->SetGraphicsRootConstantBufferView(rootB0, a0);
					m_boundRootCbv[s][0] = a0;
				}
			}
			if (req >= 2)
			{
				const D3D12_GPU_VIRTUAL_ADDRESS a1 = (m_cbvs[s][1].addr != 0 && m_cbvs[s][1].size > 0) ? m_cbvs[s][1].addr : nullCbvAddr;
				if (m_boundRootCbv[s][1] != a1)
				{
					cmd->SetGraphicsRootConstantBufferView(rootB1, a1);
					m_boundRootCbv[s][1] = a1;
				}
			}
			if (req > 2)
			{
				const uint32_t hiCount = std::min<uint32_t>(req - 2, kMaxCbvs - 2);
				SDescriptorSlice slice = srvHeap.AllocateFrameTable(frameSlot, hiCount);
				if (!slice.IsValid())
					return false;
				for (uint32_t i = 0; i < hiCount; ++i)
				{
					const uint32_t slot = i + 2;
					D3D12_CONSTANT_BUFFER_VIEW_DESC cv{};
					if (m_cbvs[s][slot].addr != 0 && m_cbvs[s][slot].size > 0)
					{
						cv.BufferLocation = m_cbvs[s][slot].addr;
						cv.SizeInBytes = m_cbvs[s][slot].size;
					}
					else
					{
						cv.BufferLocation = nullCbvAddr;
						cv.SizeInBytes = 256;
					}
					D3D12_CPU_DESCRIPTOR_HANDLE dst = slice.cpuStart;
					dst.ptr += SIZE_T(i) * srvInc;
					d3d->CreateConstantBufferView(&cv, dst);
				}
				cmd->SetGraphicsRootDescriptorTable(rootHiTable, slice.gpuStart);
			}
			m_boundCbvCount[s] = req;
			m_cbvDirty[s] = false;
			return true;
		};

		auto bindFullStageCbvTable = [&](EShaderStage stage, UINT rootParamIdx, const CDx12ShaderModule* mod) -> bool
		{
			const uint32_t s = static_cast<uint32_t>(stage);
			if (!mod)
				return true;
			const uint32_t req = std::min<uint32_t>(mod->GetRequiredCbvSlots(), kMaxCbvs);
			if (req == 0)
				return true;
			if (!m_cbvDirty[s] && m_boundCbvCount[s] >= req)
				return true;
			SDescriptorSlice slice = srvHeap.AllocateFrameTable(frameSlot, req);
			if (!slice.IsValid())
				return false;
			for (uint32_t i = 0; i < req; ++i)
			{
				D3D12_CONSTANT_BUFFER_VIEW_DESC cv{};
				if (m_cbvs[s][i].addr != 0 && m_cbvs[s][i].size > 0)
				{
					cv.BufferLocation = m_cbvs[s][i].addr;
					cv.SizeInBytes = m_cbvs[s][i].size;
				}
				else
				{
					cv.BufferLocation = nullCbvAddr;
					cv.SizeInBytes = 256;
				}
				D3D12_CPU_DESCRIPTOR_HANDLE dst = slice.cpuStart;
				dst.ptr += SIZE_T(i) * srvInc;
				d3d->CreateConstantBufferView(&cv, dst);
			}
			cmd->SetGraphicsRootDescriptorTable(rootParamIdx, slice.gpuStart);
			m_boundCbvCount[s] = req;
			m_cbvDirty[s] = false;
			return true;
		};

		if (!bindHotStageCbvs(EShaderStage::Vertex, 0, 1, 2, m_vs) ||
			!bindHotStageCbvs(EShaderStage::Pixel,  3, 4, 5, hasPs ? m_ps : nullptr) ||
			!bindFullStageCbvTable(EShaderStage::Geometry, 6, hasGs ? m_gs : nullptr) ||
			!bindFullStageCbvTable(EShaderStage::Hull,     7, hasHs ? m_hs : nullptr) ||
			!bindFullStageCbvTable(EShaderStage::Domain,   8, hasDs ? m_ds : nullptr))
			return false;

		// 5. Compact per-stage SRV tables (Root Params 9..12):
		//    Allocates & copies ONLY the exact register span statically referenced by the shader!
		auto stageSrvTable = [&](const SDescriptorIndex* srvs, uint32_t maxCap, UINT rootParamIdx,
			bool& dirty, uint32_t& boundCount, const CDx12ShaderModule* mod) -> bool
		{
			if (!mod)
				return true;
			const uint32_t req = std::min<uint32_t>(mod->GetRequiredSrvSlots(), maxCap);
			if (req == 0)
				return true;
			if (!dirty && boundCount >= req)
				return true;

			SDescriptorSlice slice = srvHeap.AllocateFrameTable(frameSlot, req);
			if (!slice.IsValid())
				return false;
			D3D12_CPU_DESCRIPTOR_HANDLE srcHandles[kMaxPsSrvs];
			UINT srcSizes[kMaxPsSrvs];
			for (uint32_t i = 0; i < req; ++i)
			{
				const uint32_t srcIdx = srvs[i].IsValid() ? srvs[i].index : m_nullSrv.index;
				srcHandles[i] = srvHeap.GetCpuMirrorHandle(srcIdx);
				srcSizes[i] = 1;
			}
			UINT dstSize = req;
			d3d->CopyDescriptors(1, &slice.cpuStart, &dstSize, req, srcHandles, srcSizes, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
			cmd->SetGraphicsRootDescriptorTable(rootParamIdx, slice.gpuStart);
			boundCount = req;
			dirty = false;
			return true;
		};

		if (!stageSrvTable(m_psSrvs, kMaxPsSrvs,    9,  m_psSrvDirty, m_boundPsSrvCount, hasPs ? m_ps : nullptr) ||
			!stageSrvTable(m_vsSrvs, kMaxStageSrvs, 10, m_vsSrvDirty, m_boundVsSrvCount, m_vs) ||
			!stageSrvTable(m_gsSrvs, kMaxStageSrvs, 11, m_gsSrvDirty, m_boundGsSrvCount, hasGs ? m_gs : nullptr) ||
			!stageSrvTable(m_dsSrvs, kMaxStageSrvs, 12, m_dsSrvDirty, m_boundDsSrvCount, hasDs ? m_ds : nullptr))
			return false;

		// 6. Persistent hash-cached per-stage Sampler tables (Root Params 13..16)
		//    Unconfigured sampler slots resolve by reflected HLSL sampler name (matching X-Ray's
		//    smp_nofilter / smp_rtlinear / smp_jitter / smp_smap / smp_linear conventions).
		auto stageSmpTable = [&](EShaderStage stage, UINT rootParamIdx, const CDx12ShaderModule* mod)
		{
			const uint32_t s = static_cast<uint32_t>(stage);
			if (!mod || mod->GetRequiredSamplerSlots() == 0)
				return;
			if (!m_smpDirty[s] && m_boundSmpMod[s] == mod)
				return;

			SDescriptorIndex resolved[kMaxSamplers];
			for (uint32_t i = 0; i < kMaxSamplers; ++i)
				resolved[i] = m_samplers[s][i];

			for (const auto& smp : mod->GetSamplers())
			{
				if (smp.bindPoint < kMaxSamplers && !resolved[smp.bindPoint].IsValid())
				{
					uint32_t fallback = kSamplerAnisoWrap;
					if (0 == _stricmp(smp.name.c_str(), "smp_nofilter"))
						fallback = kSamplerPointClamp;
					else if (0 == _stricmp(smp.name.c_str(), "smp_rtlinear"))
						fallback = kSamplerLinearClamp;
					else if (0 == _stricmp(smp.name.c_str(), "smp_jitter"))
						fallback = kSamplerPointWrap;
					else if (0 == _stricmp(smp.name.c_str(), "smp_smap"))
						fallback = kSamplerShadowCmp;
					else if (0 == _stricmp(smp.name.c_str(), "smp_linear") || 0 == _stricmp(smp.name.c_str(), "smp_linear2"))
						fallback = kSamplerLinearWrap;
					resolved[smp.bindPoint] = { fallback };
				}
			}

			const D3D12_GPU_DESCRIPTOR_HANDLE gpu = GetOrCreateSamplerTable(resolved);
			cmd->SetGraphicsRootDescriptorTable(rootParamIdx, gpu);
			m_boundSmpMod[s] = mod;
			m_smpDirty[s] = false;
		};

		stageSmpTable(EShaderStage::Pixel,    13, hasPs ? m_ps : nullptr);
		stageSmpTable(EShaderStage::Vertex,   14, m_vs);
		stageSmpTable(EShaderStage::Geometry, 15, hasGs ? m_gs : nullptr);
		stageSmpTable(EShaderStage::Domain,   16, hasDs ? m_ds : nullptr);

		if (m_boundTopology != topo)
		{
			cmd->IASetPrimitiveTopology(topo);
			m_boundTopology = topo;
		}
		return true;
	}

	void CDx12Backend::Draw(D3D12_PRIMITIVE_TOPOLOGY topo, uint32_t vertexCount, uint32_t startVertex, uint32_t instanceCount, uint32_t startInstance)
	{
		if (vertexCount == 0 || instanceCount == 0)
			return;
		if (!PrepareGraphicsDraw(topo))
			return;
		CDx12Device::Instance().GetCommandList()->DrawInstanced(vertexCount, instanceCount, startVertex, startInstance);
		++m_drawCalls;
		m_primitives += (vertexCount / 3) * instanceCount;
	}

	void CDx12Backend::DrawIndexed(D3D12_PRIMITIVE_TOPOLOGY topo, uint32_t indexCount, uint32_t startIndex, int32_t baseVertex, uint32_t instanceCount, uint32_t startInstance)
	{
		if (indexCount == 0 || instanceCount == 0)
			return;
		if (!PrepareGraphicsDraw(topo))
			return;
		CDx12Device::Instance().GetCommandList()->DrawIndexedInstanced(indexCount, instanceCount, startIndex, baseVertex, startInstance);
		++m_drawCalls;
		m_primitives += (indexCount / 3) * instanceCount;
	}

	void CDx12Backend::DrawIndexedIndirect(D3D12_PRIMITIVE_TOPOLOGY topo, ID3D12Resource* argsBuf, uint64_t byteOffset)
	{
		if (!argsBuf || !m_drawIndexedIndirectSig)
			return;
		if (!PrepareGraphicsDraw(topo))
			return;
		CDx12Device::Instance().GetCommandList()->ExecuteIndirect(
			m_drawIndexedIndirectSig.Get(), 1, argsBuf, byteOffset, nullptr, 0);
		++m_drawCalls;
	}

	void CDx12Backend::DrawIndexedIndirectMulti(D3D12_PRIMITIVE_TOPOLOGY topo, ID3D12Resource* argsBuf, uint64_t byteOffset, uint32_t maxCommandCount)
	{
		if (!argsBuf || !m_drawIndexedIndirectSig || maxCommandCount == 0)
			return;
		if (!PrepareGraphicsDraw(topo))
			return;
		CDx12Device::Instance().GetCommandList()->ExecuteIndirect(
			m_drawIndexedIndirectSig.Get(), maxCommandCount, argsBuf, byteOffset, nullptr, 0);
		++m_drawCalls;
	}

	void CDx12Backend::DrawFullscreenTriangle()
	{
		SetInputLayout(nullptr, 0, 0);
		Draw(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, 3, 0, 1, 0);
	}

	bool CDx12Backend::PrepareComputeModCompat(const CDx12ShaderModule* cs)
	{
		auto& dev = CDx12Device::Instance();
		if (!dev.IsFrameActive() || !cs || !cs->IsValid())
			return false;

		ID3D12RootSignature* rs = CDx12PsoCache::Instance().GetModCompatComputeRootSig();
		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		ID3D12Device* d3d = dev.GetDevice();
		if (!rs || !cmd || !d3d)
			return false;

		const uint32_t reqCbv = std::min<uint32_t>(cs->GetRequiredCbvSlots(), kMaxCbvs);
		const uint32_t reqSrv = std::min<uint32_t>(cs->GetRequiredSrvSlots(), kMaxPsSrvs);
		const uint32_t reqUav = std::min<uint32_t>(cs->GetRequiredUavSlots(), kMaxUavs);
		const uint32_t reqSmp = cs->GetRequiredSamplerSlots();

		// Batch all SRV/UAV RT state transitions through the device barrier batcher
		for (uint32_t i = 0; i < reqSrv; ++i)
		{
			if (m_csSrvRts[i])
				m_csSrvRts[i]->TransitionTo(cmd, m_csSrvRts[i]->IsDepth() ? EResourceState::DepthRead : EResourceState::ShaderResourceCS);
		}
		for (uint32_t i = 0; i < reqUav; ++i)
		{
			if (m_uavRts[i])
				m_uavRts[i]->TransitionTo(cmd, EResourceState::UnorderedAccess);
		}
		dev.FlushBarriers(cmd);

		SComputePsoKey key{};
		key.csHash = cs->GetHash();
		key.usesBindlessRootSig = false;

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = rs;
		desc.CS = cs->GetBytecode();

		ID3D12PipelineState* pso = CDx12PsoCache::Instance().GetOrCreateComputePso(key, desc);
		if (!pso)
			return false;

		const uint32_t frameSlot = dev.GetFrameIndex();
		auto& srvHeap = dev.GetSrvUavHeap();
		const uint32_t srvInc = srvHeap.GetDescriptorSize();

		cmd->SetComputeRootSignature(rs);
		cmd->SetPipelineState(pso);

		// Param 0: Compact CBV table (only exact slots reflected by the compute shader)
		if (reqCbv > 0)
		{
			SDescriptorSlice slice = srvHeap.AllocateFrameTable(frameSlot, reqCbv);
			if (!slice.IsValid())
				return false;
			const uint32_t csIdx = static_cast<uint32_t>(EShaderStage::Compute);
			for (uint32_t i = 0; i < reqCbv; ++i)
			{
				D3D12_CONSTANT_BUFFER_VIEW_DESC cv{};
				if (m_cbvs[csIdx][i].addr != 0 && m_cbvs[csIdx][i].size > 0)
				{
					cv.BufferLocation = m_cbvs[csIdx][i].addr;
					cv.SizeInBytes = m_cbvs[csIdx][i].size;
				}
				else
				{
					cv.BufferLocation = m_nullCbv.GetGpuAddress();
					cv.SizeInBytes = 256;
				}
				D3D12_CPU_DESCRIPTOR_HANDLE dst = slice.cpuStart;
				dst.ptr += SIZE_T(i) * srvInc;
				d3d->CreateConstantBufferView(&cv, dst);
			}
			cmd->SetComputeRootDescriptorTable(0, slice.gpuStart);
		}

		// Param 1: Compact SRV table with single batched CopyDescriptors
		if (reqSrv > 0)
		{
			SDescriptorSlice slice = srvHeap.AllocateFrameTable(frameSlot, reqSrv);
			if (!slice.IsValid())
				return false;
			D3D12_CPU_DESCRIPTOR_HANDLE srcHandles[kMaxPsSrvs];
			UINT srcSizes[kMaxPsSrvs];
			for (uint32_t i = 0; i < reqSrv; ++i)
			{
				const uint32_t srcIdx = m_csSrvs[i].IsValid() ? m_csSrvs[i].index : m_nullSrv.index;
				srcHandles[i] = srvHeap.GetCpuMirrorHandle(srcIdx);
				srcSizes[i] = 1;
			}
			UINT dstSize = reqSrv;
			d3d->CopyDescriptors(1, &slice.cpuStart, &dstSize, reqSrv, srcHandles, srcSizes, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
			cmd->SetComputeRootDescriptorTable(1, slice.gpuStart);
		}

		// Param 2: Hash-cached Sampler table (only when CS reflects samplers)
		if (reqSmp > 0)
		{
			const uint32_t csIdx = static_cast<uint32_t>(EShaderStage::Compute);
			SDescriptorIndex resolved[kMaxSamplers];
			for (uint32_t i = 0; i < kMaxSamplers; ++i)
				resolved[i] = m_samplers[csIdx][i];
			for (const auto& smp : cs->GetSamplers())
			{
				if (smp.bindPoint < kMaxSamplers && !resolved[smp.bindPoint].IsValid())
				{
					uint32_t fallback = kSamplerLinearClamp;
					if (0 == _stricmp(smp.name.c_str(), "smp_nofilter"))
						fallback = kSamplerPointClamp;
					else if (0 == _stricmp(smp.name.c_str(), "smp_jitter"))
						fallback = kSamplerPointWrap;
					else if (0 == _stricmp(smp.name.c_str(), "smp_smap"))
						fallback = kSamplerShadowCmp;
					else if (0 == _stricmp(smp.name.c_str(), "smp_linear") || 0 == _stricmp(smp.name.c_str(), "smp_linear2"))
						fallback = kSamplerLinearWrap;
					resolved[smp.bindPoint] = { fallback };
				}
			}
			const D3D12_GPU_DESCRIPTOR_HANDLE gpu = GetOrCreateSamplerTable(resolved);
			cmd->SetComputeRootDescriptorTable(2, gpu);
		}

		// Param 3: Compact UAV table with single batched CopyDescriptors
		if (reqUav > 0)
		{
			SDescriptorSlice slice = srvHeap.AllocateFrameTable(frameSlot, reqUav);
			if (!slice.IsValid())
				return false;
			D3D12_CPU_DESCRIPTOR_HANDLE srcHandles[kMaxUavs];
			UINT srcSizes[kMaxUavs];
			for (uint32_t i = 0; i < reqUav; ++i)
			{
				const uint32_t srcIdx = m_uavs[i].IsValid() ? m_uavs[i].index : m_nullUav.index;
				srcHandles[i] = srvHeap.GetCpuMirrorHandle(srcIdx);
				srcSizes[i] = 1;
			}
			UINT dstSize = reqUav;
			d3d->CopyDescriptors(1, &slice.cpuStart, &dstSize, reqUav, srcHandles, srcSizes, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
			cmd->SetComputeRootDescriptorTable(3, slice.gpuStart);
		}

		return true;
	}

	void CDx12Backend::DispatchModCompat(const CDx12ShaderModule* cs, uint32_t groupX, uint32_t groupY, uint32_t groupZ)
	{
		if (groupX == 0 || groupY == 0 || groupZ == 0)
			return;
		if (!PrepareComputeModCompat(cs))
			return;

		CDx12Device::Instance().GetCommandList()->Dispatch(groupX, groupY, groupZ);
		++m_dispatches;
		m_boundPso = nullptr;
		m_psoDirty = true;
	}

	void CDx12Backend::DispatchModCompatIndirect(const CDx12ShaderModule* cs, ID3D12Resource* argsBuf, uint64_t byteOffset)
	{
		if (!argsBuf || !m_dispatchIndirectSig)
			return;
		if (!PrepareComputeModCompat(cs))
			return;

		CDx12Device::Instance().GetCommandList()->ExecuteIndirect(
			m_dispatchIndirectSig.Get(), 1, argsBuf, byteOffset, nullptr, 0);
		++m_dispatches;
		m_boundPso = nullptr;
		m_psoDirty = true;
	}

	void CDx12Backend::DispatchBindless(const CDx12ShaderModule* cs,
		uint32_t groupX, uint32_t groupY, uint32_t groupZ,
		const uint32_t rootConstants16[16],
		D3D12_GPU_VIRTUAL_ADDRESS frameCbAddr,
		D3D12_GPU_VIRTUAL_ADDRESS passCbAddr)
	{
		auto& dev = CDx12Device::Instance();
		if (!dev.IsFrameActive() || !cs || !cs->IsValid() || groupX == 0 || groupY == 0 || groupZ == 0)
			return;

		ID3D12RootSignature* rs = CDx12PsoCache::Instance().GetBindlessRootSig();
		ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
		if (!rs || !cmd)
			return;

		SComputePsoKey key{};
		key.csHash = cs->GetHash();
		key.usesBindlessRootSig = true;

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = rs;
		desc.CS = cs->GetBytecode();

		ID3D12PipelineState* pso = CDx12PsoCache::Instance().GetOrCreateComputePso(key, desc);
		if (!pso)
			return;

		cmd->SetComputeRootSignature(rs);
		cmd->SetPipelineState(pso);
		if (rootConstants16)
			cmd->SetComputeRoot32BitConstants(0, 16, rootConstants16, 0);
		if (frameCbAddr != 0)
			cmd->SetComputeRootConstantBufferView(1, frameCbAddr);
		if (passCbAddr != 0)
			cmd->SetComputeRootConstantBufferView(2, passCbAddr);

		dev.FlushBarriers(cmd);
		cmd->Dispatch(groupX, groupY, groupZ);
		++m_dispatches;
		// Compute PSO overwrote the command list's bound pipeline state; force graphics PSO rebind.
		m_boundPso = nullptr;
		m_psoDirty = true;
	}

	void CDx12Backend::DispatchMeshBindless(ID3D12PipelineState* meshPso,
		uint32_t groupX, uint32_t groupY, uint32_t groupZ,
		const uint32_t rootConstants16[16],
		D3D12_GPU_VIRTUAL_ADDRESS frameCbAddr,
		D3D12_GPU_VIRTUAL_ADDRESS passCbAddr)
	{
		auto& dev = CDx12Device::Instance();
		if (!dev.IsFrameActive() || !meshPso || groupX == 0 || groupY == 0 || groupZ == 0)
			return;

		ID3D12RootSignature* rs = CDx12PsoCache::Instance().GetBindlessRootSig();
		ID3D12GraphicsCommandList7* cmd7 = dev.GetCommandList7();
		if (!rs || !cmd7)
			return;

		dev.FlushBarriers(cmd7);
		RebindActiveRenderTargets(cmd7);

		if (m_viewportDirty)
		{
			cmd7->RSSetViewports(1, &m_viewport);
			m_viewportDirty = false;
		}
		if (m_scissorDirty)
		{
			cmd7->RSSetScissorRects(1, &m_scissor);
			m_scissorDirty = false;
		}

		cmd7->SetGraphicsRootSignature(rs);
		cmd7->SetPipelineState(meshPso);
		if (rootConstants16)
			cmd7->SetGraphicsRoot32BitConstants(0, 16, rootConstants16, 0);
		if (frameCbAddr != 0)
			cmd7->SetGraphicsRootConstantBufferView(1, frameCbAddr);
		if (passCbAddr != 0)
			cmd7->SetGraphicsRootConstantBufferView(2, passCbAddr);

		cmd7->DispatchMesh(groupX, groupY, groupZ);
		++m_drawCalls;

		// Force ModCompat RootSig & PSO rebind on subsequent legacy draws
		m_boundRootSig = nullptr;
		m_boundPso = nullptr;
		m_psoDirty = true;
	}
}
