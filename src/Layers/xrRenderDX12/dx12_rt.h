#pragma once

// ============================================================================
// xrRenderDX12 — Native DX12 Render Targets (Color / Depth-Stencil / UAV)
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace xrDX12
{
	class CDx12RenderTarget
	{
	public:
		CDx12RenderTarget() = default;
		~CDx12RenderTarget();

		uint32_t AddRef() { return m_refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release();

		bool CreateColor(const char* name, uint32_t width, uint32_t height, DXGI_FORMAT format,
			bool allowUav = false, uint32_t mipLevels = 1, const float clearColor[4] = nullptr);

		bool CreateColor3D(const char* name, uint32_t width, uint32_t height, uint32_t depth,
			DXGI_FORMAT format, const float clearColor[4] = nullptr);

		bool CreateDepthStencil(const char* name, uint32_t width, uint32_t height, DXGI_FORMAT dsvFormat,
			float clearDepth = 1.0f, uint8_t clearStencil = 0);

		void Destroy(uint64_t retireFenceValue = 0);

		// State-tracked automatic resource barrier (no-op if already in targetState)
		void TransitionTo(ID3D12GraphicsCommandList* cmdList, EResourceState targetState);
		void AppendTransition(D3D12_RESOURCE_BARRIER* barriers, uint32_t& count, uint32_t maxBarriers, EResourceState targetState);
		void ForceState(EResourceState state) { m_state = state; }

		void ClearColor(ID3D12GraphicsCommandList* cmdList, const float rgba[4]);
		void ClearDepthStencil(ID3D12GraphicsCommandList* cmdList,
			D3D12_CLEAR_FLAGS flags = D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
			float depth = 1.0f, uint8_t stencil = 0);
		void ClearDepthStencilRect(ID3D12GraphicsCommandList* cmdList, const D3D12_RECT& rect,
			D3D12_CLEAR_FLAGS flags = D3D12_CLEAR_FLAG_DEPTH,
			float depth = 1.0f, uint8_t stencil = 0);

		// Copies full resource from src into this RT (auto-manages CopySrc/CopyDst states)
		void CopyFrom(ID3D12GraphicsCommandList* cmdList, CDx12RenderTarget& src);

		// Downsamples mip 0 -> mip N-1 via fullscreen bilinear passes (ends uniformly in ShaderResourcePS)
		void GenerateMips(ID3D12GraphicsCommandList* cmdList);

		// Synchronous CPU readback to RGBA8 (for F12 screenshots & savegame thumbnails)
		static bool ReadbackResourceToRGBA8(ID3D12Resource* srcRes, EResourceState srcCurrentState,
			uint32_t& outW, uint32_t& outH, std::vector<uint8_t>& outRGBA);

		// Synchronous CPU readback to raw float32 RGBA (preserves FP16 G-Buffer & alpha channels)
		static bool ReadbackResourceToFloatRGBA(ID3D12Resource* srcRes, EResourceState srcCurrentState,
			uint32_t& outW, uint32_t& outH, std::vector<float>& outRGBA);

		bool                        IsValid() const { return m_alloc.IsValid(); }
		bool                        IsDepth() const { return m_isDepth; }
		ID3D12Resource*             GetResource() const { return m_alloc.resource; }
		uint32_t                    GetWidth() const { return m_width; }
		uint32_t                    GetHeight() const { return m_height; }
		uint32_t                    GetMipLevels() const { return m_mipLevels; }
		DXGI_FORMAT                 GetFormat() const { return m_format; }
		DXGI_FORMAT                 GetSrvFormat() const { return m_srvFormat; }
		EResourceState              GetState() const { return m_state; }
		const std::string&          GetName() const { return m_name; }

		D3D12_CPU_DESCRIPTOR_HANDLE GetRtvHandle() const;
		D3D12_CPU_DESCRIPTOR_HANDLE GetDsvHandle() const;
		SDescriptorIndex            GetSrvIndex() const { return m_srvIndex; }
		SDescriptorIndex            GetStencilSrvIndex() const { return m_stencilSrvIndex; }
		SDescriptorIndex            GetUavIndex() const { return m_uavIndex; }

	private:
		std::atomic<uint32_t> m_refCount{ 1 };
		std::string           m_name;
		SGpuAllocation        m_alloc;
		uint32_t              m_width = 0;
		uint32_t              m_height = 0;
		uint32_t              m_mipLevels = 1;
		DXGI_FORMAT           m_format = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT           m_srvFormat = DXGI_FORMAT_UNKNOWN;
		bool                  m_isDepth = false;
		EResourceState        m_state = EResourceState::Undefined;

		uint32_t              m_rtvSlot = kInvalidDescriptor;
		uint32_t              m_dsvSlot = kInvalidDescriptor;
		SDescriptorIndex      m_srvIndex;
		SDescriptorIndex      m_stencilSrvIndex;
		SDescriptorIndex      m_uavIndex;
		std::vector<uint32_t>         m_mipRtvSlots;
		std::vector<SDescriptorIndex> m_mipSrvs;
	};
}
