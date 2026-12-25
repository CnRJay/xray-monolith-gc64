#pragma once

// ============================================================================
// xrRenderDX12 — Native DX12 Execution Backend (RootSig A ModCompat + B Bindless)
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_descriptors.h"
#include "dx12_buffer.h"
#include "dx12_rt.h"
#include "dx12_shader.h"
#include "dx12_state.h"
#include "dx12_cbuffer.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace xrDX12
{
	class CDx12Backend
	{
	public:
		static constexpr uint32_t kMaxRtvs     = 8;
		static constexpr uint32_t kMaxVbSlots  = 4;
		static constexpr uint32_t kMaxCbvs     = 14;
		static constexpr uint32_t kMaxPsSrvs   = 128;
		static constexpr uint32_t kMaxStageSrvs = 16;
		static constexpr uint32_t kMaxSamplers = 16;
		static constexpr uint32_t kMaxUavs     = 8;
		static constexpr uint32_t kNumStages   = 6; // VS, PS, GS, HS, DS, CS

		static CDx12Backend& Instance();

		bool Init();
		void Shutdown();
		void BeginFrame();
		void InvalidateBoundPipeline();

		// Render targets & viewport/scissor
		void SetBackBufferAsTarget();
		void SetRenderTargets(uint32_t count, CDx12RenderTarget* const* colorRts, CDx12RenderTarget* depthRt,
			bool includeSwapchainBackbufferAtSlot0 = false, bool useSwapchainDepth = false);
		uint32_t GetNumBoundRtvs() const { return m_numRtvs; }
		DXGI_FORMAT GetBoundRtvFormat(uint32_t slot = 0) const { return (slot < kMaxRtvs) ? m_rtvFormats[slot] : DXGI_FORMAT_UNKNOWN; }
		DXGI_FORMAT GetBoundDsvFormat() const { return m_dsvFormat; }
		uint32_t GetRtWidth() const { return m_rtWidth; }
		uint32_t GetRtHeight() const { return m_rtHeight; }
		void SetViewport(float x, float y, float w, float h, float minZ = 0.0f, float maxZ = 1.0f);
		const D3D12_VIEWPORT& GetViewport() const { return m_viewport; }
		void SetScissor(int left, int top, int right, int bottom);
		void ResetScissor();

		// Shaders & Input Layout
		void SetVS(const CDx12ShaderModule* vs);
		const CDx12ShaderModule* GetVS() const { return m_vs; }
		void SetPS(const CDx12ShaderModule* ps);
		void SetGS(const CDx12ShaderModule* gs);
		void SetHS(const CDx12ShaderModule* hs);
		void SetDS(const CDx12ShaderModule* ds);
		void SetCS(const CDx12ShaderModule* cs);
		void SetInputLayout(const D3D12_INPUT_ELEMENT_DESC* elems, uint32_t count, uint64_t layoutHash);

		// Pipeline state
		void SetState(const SPipelineStateDesc& state);
		void SetCullMode(D3D12_CULL_MODE mode);
		void SetFillMode(D3D12_FILL_MODE mode);
		void SetDepthState(bool enable, bool writeEnable, D3D12_COMPARISON_FUNC func = D3D12_COMPARISON_FUNC_LESS_EQUAL);
		void SetStencilState(bool enable, uint32_t ref = 0,
			D3D12_COMPARISON_FUNC func = D3D12_COMPARISON_FUNC_ALWAYS,
			uint8_t readMask = 0xFF, uint8_t writeMask = 0xFF,
			D3D12_STENCIL_OP failOp = D3D12_STENCIL_OP_KEEP,
			D3D12_STENCIL_OP zfailOp = D3D12_STENCIL_OP_KEEP,
			D3D12_STENCIL_OP passOp = D3D12_STENCIL_OP_KEEP);
		void SetStencilRef(uint32_t ref);
		void SetBlendState(bool enable, D3D12_BLEND src = D3D12_BLEND_SRC_ALPHA, D3D12_BLEND dst = D3D12_BLEND_INV_SRC_ALPHA,
			D3D12_BLEND_OP op = D3D12_BLEND_OP_ADD, uint8_t writeMask = D3D12_COLOR_WRITE_ENABLE_ALL);
		void SetBlendDesc(const D3D12_BLEND_DESC& desc);
		void SetBlendFactor(const float rgba[4]);
		void SetDepthWriteEnable(bool writeEnable);
		void SetColorWriteMask(uint8_t mask);
		SPipelineStateDesc& MutableState() { m_psoDirty = true; return m_state; }
		const SPipelineStateDesc& GetState() const { return m_state; }

		// Geometry streams
		void SetVertexBuffer(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes, uint32_t strideBytes);
		void SetVertexBuffer(uint32_t slot, const CDx12Buffer* vb, uint32_t strideBytes, uint32_t byteOffset = 0);
		void SetIndexBuffer(D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes, DXGI_FORMAT format = DXGI_FORMAT_R16_UINT);
		void SetIndexBuffer(const CDx12Buffer* ib, DXGI_FORMAT format = DXGI_FORMAT_R16_UINT, uint32_t byteOffset = 0);
		void SetQuadIndexBuffer();
		CDx12Buffer* GetQuadIndexBuffer() { return &m_quadIb; }

		// Per-stage resource bindings (ModCompat RootSig A)
		void SetStageCBV(EShaderStage stage, uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes);
		void SetCBV(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS gpuAddr, uint32_t sizeBytes); // Sets VS + PS
		void SetPsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner = nullptr);
		void SetVsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner = nullptr);
		void SetGsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner = nullptr);
		void SetDsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner = nullptr);
		void SetCsSRV(uint32_t slot, SDescriptorIndex srvIdx, CDx12RenderTarget* rtOwner = nullptr);
		void SetStageSampler(EShaderStage stage, uint32_t slot, SDescriptorIndex smpIdx);
		void SetSampler(uint32_t slot, SDescriptorIndex smpIdx); // Sets all stages
		void CopyPsSamplerSlot(uint32_t srcSlot, uint32_t dstSlot);
		void SetUAV(uint32_t slot, SDescriptorIndex uavIdx, CDx12RenderTarget* rtOwner = nullptr);
		void ClearResourceBindings();

		// Thread-safe persistent hash-cached 16-slot sampler tables (shared by ModCompat + Native AsyncCompute)
		D3D12_GPU_DESCRIPTOR_HANDLE GetOrCreateSamplerTable(const SDescriptorIndex samplers[kMaxSamplers]);
		void RefreshSamplerTables();

		// Draws & Compute Dispatches
		void Draw(D3D12_PRIMITIVE_TOPOLOGY topo, uint32_t vertexCount, uint32_t startVertex = 0, uint32_t instanceCount = 1, uint32_t startInstance = 0);
		void DrawIndexed(D3D12_PRIMITIVE_TOPOLOGY topo, uint32_t indexCount, uint32_t startIndex = 0, int32_t baseVertex = 0, uint32_t instanceCount = 1, uint32_t startInstance = 0);
		void DrawIndexedIndirect(D3D12_PRIMITIVE_TOPOLOGY topo, ID3D12Resource* argsBuf, uint64_t byteOffset);
		void DrawIndexedIndirectMulti(D3D12_PRIMITIVE_TOPOLOGY topo, ID3D12Resource* argsBuf, uint64_t byteOffset, uint32_t maxCommandCount);
		void DrawFullscreenTriangle();

		// Legacy FXC SM 5.0 Compute Dispatch (Root Signature A-Compute)
		void DispatchModCompat(const CDx12ShaderModule* cs, uint32_t groupX, uint32_t groupY, uint32_t groupZ);
		void DispatchModCompatIndirect(const CDx12ShaderModule* cs, ID3D12Resource* argsBuf, uint64_t byteOffset);

		// Native SM 6.6 Bindless Compute Dispatch (Root Signature B)
		void DispatchBindless(const CDx12ShaderModule* cs,
			uint32_t groupX, uint32_t groupY, uint32_t groupZ,
			const uint32_t rootConstants16[16],
			D3D12_GPU_VIRTUAL_ADDRESS frameCbAddr = 0,
			D3D12_GPU_VIRTUAL_ADDRESS passCbAddr = 0);

		// Native SM 6.6 Bindless Hardware Mesh Shader Dispatch (Root Signature B + DispatchMesh)
		void DispatchMeshBindless(ID3D12PipelineState* meshPso,
			uint32_t groupX, uint32_t groupY, uint32_t groupZ,
			const uint32_t rootConstants16[16],
			D3D12_GPU_VIRTUAL_ADDRESS frameCbAddr = 0,
			D3D12_GPU_VIRTUAL_ADDRESS passCbAddr = 0);

		// Stats
		uint32_t GetFrameDrawCalls() const { return m_drawCalls; }
		uint32_t GetFramePrimitives() const { return m_primitives; }
		uint32_t GetFrameDispatches() const { return m_dispatches; }
		uint32_t GetSamplerTableCount() const { return m_samplerTableCount.load(std::memory_order_relaxed); }
		SDescriptorIndex GetNullSrv() const { return m_nullSrv; }
		SDescriptorIndex GetNullUav() const { return m_nullUav; }

	private:
		CDx12Backend() = default;

		bool PrepareGraphicsDraw(D3D12_PRIMITIVE_TOPOLOGY topo);
		bool PrepareComputeModCompat(const CDx12ShaderModule* cs);
		void RebindActiveRenderTargets(ID3D12GraphicsCommandList* cmd);
		static D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyToType(D3D12_PRIMITIVE_TOPOLOGY topo);

		// Null descriptors for unbound ModCompat table entries & sparse MRT slots
		CDx12Buffer                 m_nullCbv;
		CDx12Buffer                 m_quadIb;
		SDescriptorIndex            m_nullSrv;
		SDescriptorIndex            m_nullUav;
		uint32_t                    m_nullRtvSlot = kInvalidDescriptor;
		D3D12_CPU_DESCRIPTOR_HANDLE m_nullRtvHandle{};
		Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_drawIndexedIndirectSig;
		Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_dispatchIndirectSig;

		// Persistent hash-cached 16-slot sampler tables (never overflows 2048 hardware cap)
		struct SSamplerTableKey
		{
			std::array<uint32_t, kMaxSamplers> indices{};
			bool operator==(const SSamplerTableKey& o) const noexcept { return indices == o.indices; }
		};
		struct SSamplerTableKeyHash
		{
			size_t operator()(const SSamplerTableKey& k) const noexcept
			{
				uint64_t h = 14695981039346656037ull;
				for (uint32_t idx : k.indices)
				{
					h ^= idx;
					h *= 1099511628211ull;
				}
				return static_cast<size_t>(h);
			}
		};
		std::mutex m_samplerTableMutex;
		std::unordered_map<SSamplerTableKey, SDescriptorSlice, SSamplerTableKeyHash> m_samplerTableCache;
		std::atomic<uint32_t> m_samplerTableCount{ 0 };

		// Active state
		const CDx12ShaderModule* m_vs = nullptr;
		const CDx12ShaderModule* m_ps = nullptr;
		const CDx12ShaderModule* m_gs = nullptr;
		const CDx12ShaderModule* m_hs = nullptr;
		const CDx12ShaderModule* m_ds = nullptr;
		const CDx12ShaderModule* m_cs = nullptr;

		std::vector<D3D12_INPUT_ELEMENT_DESC> m_inputElems;
		uint64_t                              m_inputLayoutHash = 0;

		SPipelineStateDesc                    m_state = SPipelineStateDesc::Default();
		uint32_t                              m_numRtvs = 1;
		DXGI_FORMAT                           m_rtvFormats[kMaxRtvs]{};
		DXGI_FORMAT                           m_dsvFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
		CDx12RenderTarget*                    m_activeRtvs[kMaxRtvs]{};
		CDx12RenderTarget*                    m_activeDepthRt = nullptr;
		bool                                  m_activeSwapchainRtv0 = false;
		bool                                  m_activeSwapchainDsv = false;
		bool                                  m_rtDirty = false;
		uint32_t                              m_rtWidth = 1;
		uint32_t                              m_rtHeight = 1;

		struct SCbvBinding
		{
			D3D12_GPU_VIRTUAL_ADDRESS addr = 0;
			uint32_t                  size = 0;
		};
		SCbvBinding        m_cbvs[kNumStages][kMaxCbvs]{};
		SDescriptorIndex   m_psSrvs[kMaxPsSrvs]{};
		CDx12RenderTarget* m_psSrvRts[kMaxPsSrvs]{};
		SDescriptorIndex   m_vsSrvs[kMaxStageSrvs]{};
		CDx12RenderTarget* m_vsSrvRts[kMaxStageSrvs]{};
		SDescriptorIndex   m_gsSrvs[kMaxStageSrvs]{};
		CDx12RenderTarget* m_gsSrvRts[kMaxStageSrvs]{};
		SDescriptorIndex   m_dsSrvs[kMaxStageSrvs]{};
		CDx12RenderTarget* m_dsSrvRts[kMaxStageSrvs]{};
		SDescriptorIndex   m_csSrvs[kMaxPsSrvs]{};
		CDx12RenderTarget* m_csSrvRts[kMaxPsSrvs]{};
		SDescriptorIndex   m_samplers[kNumStages][kMaxSamplers]{};
		SDescriptorIndex   m_uavs[kMaxUavs]{};
		CDx12RenderTarget* m_uavRts[kMaxUavs]{};

		ID3D12PipelineState* m_boundPso = nullptr;
		ID3D12RootSignature* m_boundRootSig = nullptr;
		D3D12_PRIMITIVE_TOPOLOGY_TYPE m_boundTopoType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
		D3D12_PRIMITIVE_TOPOLOGY      m_boundTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
		D3D12_GPU_VIRTUAL_ADDRESS     m_boundRootCbv[kNumStages][2]{};

		D3D12_VIEWPORT m_viewport{ 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
		D3D12_RECT     m_scissor{ 0, 0, 1, 1 };
		bool           m_viewportDirty = true;
		bool           m_scissorDirty = true;
		float          m_blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		bool           m_blendFactorDirty = false;

		D3D12_VERTEX_BUFFER_VIEW m_cachedVbv[kMaxVbSlots]{};
		D3D12_INDEX_BUFFER_VIEW  m_cachedIbv{};
		bool                     m_hasCachedVbv[kMaxVbSlots]{};
		bool                     m_hasCachedIbv = false;
		bool                     m_iaDirty = false;

		uint32_t m_boundCbvCount[kNumStages]{};
		uint32_t m_boundPsSrvCount = 0;
		uint32_t m_boundVsSrvCount = 0;
		uint32_t m_boundGsSrvCount = 0;
		uint32_t m_boundDsSrvCount = 0;
		const CDx12ShaderModule* m_boundSmpMod[kNumStages]{};

		bool m_psoDirty = true;
		bool m_cbvDirty[kNumStages]{ true, true, true, true, true, true };
		bool m_psSrvDirty = true;
		bool m_vsSrvDirty = true;
		bool m_gsSrvDirty = true;
		bool m_dsSrvDirty = true;
		bool m_smpDirty[kNumStages]{ true, true, true, true, true, true };

		uint32_t m_drawCalls = 0;
		uint32_t m_primitives = 0;
		uint32_t m_dispatches = 0;
	};
}
