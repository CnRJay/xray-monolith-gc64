#pragma once

// ============================================================================
// xrRenderDX12 — Native Graphics Compute & Fullscreen Pass RHI Layer
// ============================================================================
// Provides clean, fence-safe DX12 primitives for the 1:1 DX11->DX12 port of
// the Native Graphics stack (Hi-Z, STBN, XeGTAO, Contact Shadows, World GI,
// Froxels, PCSS, Clustered Lighting, SSR, Wetness, Water, Clouds/Sky,
// Bloom, Histogram/AgX, TAA+RCAS, DoF/MBlur/Visor Rain, GPU Wind Field).

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"
#include "dx12_rt.h"
#include "dx12_shader.h"
#include "dx12_resource_base.h"

#include <d3d12.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace xrDX12
{
	// ------------------------------------------------------------------------
	// 2D Native Texture (mip-chained SRV/UAV/RTV or DSV, D3D12MA-backed)
	// ------------------------------------------------------------------------
	class CDx12NativeTexture2D
	{
	public:
		CDx12NativeTexture2D() = default;
		~CDx12NativeTexture2D() { Destroy(); }

		CDx12NativeTexture2D(const CDx12NativeTexture2D&) = delete;
		CDx12NativeTexture2D& operator=(const CDx12NativeTexture2D&) = delete;

		bool Create(const char* name, uint32_t width, uint32_t height, DXGI_FORMAT format,
			uint32_t mipLevels = 1, bool allowUav = true, bool allowRtv = false, bool isDepth = false);
		bool CreatePlaced(CDx12TransientHeap& heap, uint64_t heapOffset, const char* name,
			uint32_t width, uint32_t height, DXGI_FORMAT format,
			uint32_t mipLevels = 1, bool allowUav = true);
		void Destroy();

		static uint64_t QueryAllocationInfo(uint32_t width, uint32_t height, DXGI_FORMAT format,
			uint32_t mipLevels, bool allowUav, uint64_t& outAlignment);

		void TransitionTo(ID3D12GraphicsCommandList* cmd, D3D12_RESOURCE_STATES target);
		void BeginAliasedUse(ID3D12GraphicsCommandList* cmd);
		void TransitionSubresource(ID3D12GraphicsCommandList* cmd, uint32_t subresource,
			D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
		void SetTrackedState(D3D12_RESOURCE_STATES state) { m_state = state; }
		void ClearUavFloat(ID3D12GraphicsCommandList* cmd, float r, float g, float b, float a, uint32_t mip = 0);
		void ClearColor(ID3D12GraphicsCommandList* cmd, const float rgba[4], uint32_t mip = 0);
		void ClearDepth(ID3D12GraphicsCommandList* cmd, float depth = 1.0f);
		void CopyFrom(ID3D12GraphicsCommandList* cmd, ID3D12Resource* srcRes, D3D12_RESOURCE_STATES srcCurState);
		void CopyFromRT(ID3D12GraphicsCommandList* cmd, CDx12RenderTarget* srcRt);
		void CopyToRT(ID3D12GraphicsCommandList* cmd, CDx12RenderTarget* dstRt);

		bool                        IsValid() const { return m_placedRes != nullptr || m_alloc.IsValid(); }
		bool                        IsPlaced() const { return m_placedRes != nullptr; }
		bool                        IsDepth() const { return m_isDepth; }
		ID3D12Resource*             GetResource() const { return m_placedRes ? m_placedRes.Get() : m_alloc.resource; }
		uint32_t                    GetWidth() const { return m_width; }
		uint32_t                    GetHeight() const { return m_height; }
		uint32_t                    GetMipLevels() const { return m_mipLevels; }
		DXGI_FORMAT                 GetFormat() const { return m_format; }
		D3D12_RESOURCE_STATES       GetState() const { return m_state; }
		D3D12_RESOURCE_STATES*      StatePtr() { return &m_state; }

		SDescriptorIndex            GetSrv() const { return m_srv; }
		SDescriptorIndex            GetMipSrv(uint32_t mip) const { return (mip < m_mipSrvs.size()) ? m_mipSrvs[mip] : m_srv; }
		SDescriptorIndex            GetMipUav(uint32_t mip = 0) const { return (mip < m_mipUavs.size()) ? m_mipUavs[mip] : SDescriptorIndex{}; }
		D3D12_CPU_DESCRIPTOR_HANDLE GetRtvHandle(uint32_t mip = 0) const;
		D3D12_CPU_DESCRIPTOR_HANDLE GetDsvHandle() const;

	private:
		bool CreateViews(const char* name, DXGI_FORMAT format, DXGI_FORMAT dsvFmt, bool allowUav, bool allowRtv, bool isDepth);

		SGpuAllocation                m_alloc;
		Microsoft::WRL::ComPtr<ID3D12Resource> m_placedRes;
		uint32_t                      m_width = 0;
		uint32_t                      m_height = 0;
		uint32_t                      m_mipLevels = 1;
		DXGI_FORMAT                   m_format = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT                   m_srvFormat = DXGI_FORMAT_UNKNOWN;
		bool                          m_isDepth = false;
		D3D12_RESOURCE_STATES         m_state = D3D12_RESOURCE_STATE_COMMON;

		SDescriptorIndex              m_srv;
		std::vector<SDescriptorIndex> m_mipSrvs;
		std::vector<SDescriptorIndex> m_mipUavs;
		std::vector<uint32_t>         m_rtvSlots;
		uint32_t                      m_dsvSlot = kInvalidDescriptor;
	};

	// ------------------------------------------------------------------------
	// 3D Native Texture (STBN blue noise, World GI clipmaps, Froxels, Clouds)
	// ------------------------------------------------------------------------
	class CDx12NativeTexture3D
	{
	public:
		CDx12NativeTexture3D() = default;
		~CDx12NativeTexture3D() { Destroy(); }

		CDx12NativeTexture3D(const CDx12NativeTexture3D&) = delete;
		CDx12NativeTexture3D& operator=(const CDx12NativeTexture3D&) = delete;

		bool Create(const char* name, uint32_t width, uint32_t height, uint32_t depth,
			DXGI_FORMAT format, bool allowUav = true);
		void Destroy();

		void TransitionTo(ID3D12GraphicsCommandList* cmd, D3D12_RESOURCE_STATES target);
		void TransitionSubresource(ID3D12GraphicsCommandList* cmd, uint32_t subresource,
			D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
		void SetTrackedState(D3D12_RESOURCE_STATES state) { m_state = state; }
		void ClearUavFloat(ID3D12GraphicsCommandList* cmd, float r, float g, float b, float a);
		bool UploadData(ID3D12GraphicsCommandList* cmd, uint32_t frameSlot,
			const void* data, uint32_t rowPitch, uint32_t slicePitch);

		bool                   IsValid() const { return m_alloc.IsValid(); }
		ID3D12Resource*        GetResource() const { return m_alloc.resource; }
		uint32_t               GetWidth() const { return m_width; }
		uint32_t               GetHeight() const { return m_height; }
		uint32_t               GetDepth() const { return m_depth; }
		DXGI_FORMAT            GetFormat() const { return m_format; }
		D3D12_RESOURCE_STATES  GetState() const { return m_state; }
		D3D12_RESOURCE_STATES* StatePtr() { return &m_state; }

		SDescriptorIndex       GetSrv() const { return m_srv; }
		SDescriptorIndex       GetUav() const { return m_uav; }

	private:
		SGpuAllocation        m_alloc;
		uint32_t              m_width = 0;
		uint32_t              m_height = 0;
		uint32_t              m_depth = 0;
		DXGI_FORMAT           m_format = DXGI_FORMAT_UNKNOWN;
		D3D12_RESOURCE_STATES m_state = D3D12_RESOURCE_STATE_COMMON;

		SDescriptorIndex      m_srv;
		SDescriptorIndex      m_uav;
	};

	// ------------------------------------------------------------------------
	// Structured / Raw GPU Buffer (Clustered lights, Froxel lights, Histogram)
	// ------------------------------------------------------------------------
	class CDx12NativeBuffer
	{
	public:
		CDx12NativeBuffer() = default;
		~CDx12NativeBuffer() { Destroy(); }

		CDx12NativeBuffer(const CDx12NativeBuffer&) = delete;
		CDx12NativeBuffer& operator=(const CDx12NativeBuffer&) = delete;

		bool CreateStructured(const char* name, uint32_t elementCount, uint32_t strideBytes, bool allowUav = false);
		bool CreateRaw(const char* name, uint32_t sizeBytes, bool allowUav = true);
		void Destroy();

		void TransitionTo(ID3D12GraphicsCommandList* cmd, D3D12_RESOURCE_STATES target);
		void TransitionSubresource(ID3D12GraphicsCommandList* cmd, uint32_t subresource,
			D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
		void SetTrackedState(D3D12_RESOURCE_STATES state) { m_state = state; }
		bool UploadData(ID3D12GraphicsCommandList* cmd, uint32_t frameSlot, const void* data, uint64_t sizeBytes);
		bool UploadDataRange(ID3D12GraphicsCommandList* cmd, uint32_t frameSlot, uint64_t dstByteOffset, const void* data, uint64_t sizeBytes);
		void ClearUavUint(ID3D12GraphicsCommandList* cmd, uint32_t value = 0);

		bool                   IsValid() const { return m_alloc.IsValid(); }
		ID3D12Resource*        GetResource() const { return m_alloc.resource; }
		uint64_t               GetSizeBytes() const { return m_sizeBytes; }
		D3D12_RESOURCE_STATES  GetState() const { return m_state; }
		D3D12_RESOURCE_STATES* StatePtr() { return &m_state; }

		SDescriptorIndex       GetSrv() const { return m_srv; }
		SDescriptorIndex       GetUav() const { return m_uav; }

	private:
		SGpuAllocation        m_alloc;
		uint64_t              m_sizeBytes = 0;
		uint32_t              m_elementCount = 0;
		uint32_t              m_strideBytes = 0;
		bool                  m_isRaw = false;
		D3D12_RESOURCE_STATES m_state = D3D12_RESOURCE_STATE_COMMON;

		SDescriptorIndex      m_srv;
		SDescriptorIndex      m_uav;
	};

	// ------------------------------------------------------------------------
	// Unified SRV / UAV / RTV binding structs & Native Pass Dispatch helpers
	// ------------------------------------------------------------------------
	namespace NativePass
	{
		struct SSrvBind
		{
			SDescriptorIndex       srv;
			CDx12RenderTarget*     rt = nullptr;
			ID3D12Resource*        res = nullptr;
			D3D12_RESOURCE_STATES* statePtr = nullptr;
			bool                   isDepth = false;
			bool                   isBuffer = false;

			static SSrvBind Null() { return {}; }
			static SSrvBind FromSrvView(const SDx12SrvView* v)
			{
				SSrvBind b;
				if (v)
				{
					b.srv = v->GetLiveSrvIndex();
					b.rt = v->ownerRT;
					b.isDepth = (v->ownerRT != nullptr) ? v->ownerRT->IsDepth() : false;
				}
				return b;
			}
			static SSrvBind FromSrvOnly(SDescriptorIndex idx)
			{
				SSrvBind b;
				b.srv = idx;
				return b;
			}
			static SSrvBind FromRT(CDx12RenderTarget* r)
			{
				SSrvBind b;
				if (r && r->IsValid()) { b.srv = r->GetSrvIndex(); b.rt = r; b.isDepth = r->IsDepth(); }
				return b;
			}
			static SSrvBind FromTex2D(CDx12NativeTexture2D& t)
			{
				SSrvBind b;
				if (t.IsValid()) { b.srv = t.GetSrv(); b.res = t.GetResource(); b.statePtr = t.StatePtr(); b.isDepth = t.IsDepth(); }
				return b;
			}
			// Caller already put the texture in a state both queues can read, so record no barrier
			SSrvBind ReadOnly() const { SSrvBind b = *this; b.statePtr = nullptr; return b; }
			static SSrvBind FromTex2DMip(CDx12NativeTexture2D& t, uint32_t mip)
			{
				SSrvBind b;
				if (t.IsValid()) { b.srv = t.GetMipSrv(mip); b.res = t.GetResource(); b.statePtr = t.StatePtr(); b.isDepth = t.IsDepth(); }
				return b;
			}
			static SSrvBind FromTex3D(CDx12NativeTexture3D& t)
			{
				SSrvBind b;
				if (t.IsValid()) { b.srv = t.GetSrv(); b.res = t.GetResource(); b.statePtr = t.StatePtr(); }
				return b;
			}
			static SSrvBind FromBuffer(CDx12NativeBuffer& buf)
			{
				SSrvBind b;
				if (buf.IsValid()) { b.srv = buf.GetSrv(); b.res = buf.GetResource(); b.statePtr = buf.StatePtr(); b.isBuffer = true; }
				return b;
			}
		};

		struct SUavBind
		{
			SDescriptorIndex       uav;
			CDx12RenderTarget*     rt = nullptr;
			ID3D12Resource*        res = nullptr;
			D3D12_RESOURCE_STATES* statePtr = nullptr;
			bool                   isBuffer = false;

			static SUavBind Null() { return {}; }
			static SUavBind FromRT(CDx12RenderTarget* r)
			{
				SUavBind b;
				if (r && r->IsValid()) { b.uav = r->GetUavIndex(); b.rt = r; }
				return b;
			}
			static SUavBind FromTex2D(CDx12NativeTexture2D& t, uint32_t mip = 0)
			{
				SUavBind b;
				if (t.IsValid()) { b.uav = t.GetMipUav(mip); b.res = t.GetResource(); b.statePtr = t.StatePtr(); }
				return b;
			}
			static SUavBind FromTex3D(CDx12NativeTexture3D& t)
			{
				SUavBind b;
				if (t.IsValid()) { b.uav = t.GetUav(); b.res = t.GetResource(); b.statePtr = t.StatePtr(); }
				return b;
			}
			static SUavBind FromBuffer(CDx12NativeBuffer& buf)
			{
				SUavBind b;
				if (buf.IsValid()) { b.uav = buf.GetUav(); b.res = buf.GetResource(); b.statePtr = buf.StatePtr(); b.isBuffer = true; }
				return b;
			}
		};

		struct SCbvSlice
		{
			D3D12_GPU_VIRTUAL_ADDRESS gpuAddr = 0;
			uint32_t                  sizeBytes = 0;
			bool IsValid() const { return gpuAddr != 0 && sizeBytes > 0; }
		};

		enum class EBlendMode : uint8_t
		{
			Replace = 0,     // Blend off, write RGBA
			Additive,        // ONE + ONE, write RGBA
			Multiply,        // ZERO + SRC_COLOR, write RGBA
			AlphaBlend,      // SRC_ALPHA + INV_SRC_ALPHA, write RGBA
			PreMulAlpha,     // ONE + INV_SRC_ALPHA, write RGBA
			BeerLambert,     // ONE + SRC_ALPHA (transmittance in A), write RGB
			WriteBlueOnly,   // Blend off, write B only (HUD mask stamp)
			WetnessMrt,      // IndependentBlend: RT0 writes R|G (normal), RT1 writes RGBA (albedo/gloss)
		};

		// Compile and disk-cache an HLSL SM 5.0 shader from $game_shaders$/r3/
		std::unique_ptr<CDx12ShaderModule> CompileShader(
			const char* relPath,
			EShaderStage stage,
			const SShaderMacroDef* macros = nullptr,
			uint32_t macroCount = 0,
			const char* entryPoint = "main");

		// Compile an inline HLSL SM 5.0 shader from memory
		std::unique_ptr<CDx12ShaderModule> CompileShaderFromSource(
			const char* debugName,
			const char* src,
			size_t srcLen,
			EShaderStage stage);

		// Allocate & copy 256-byte aligned constant buffer into current frame ring
		SCbvSlice UploadCB(const void* data, size_t sizeBytes);

		// Cached persistent samplers for native passes
		SDescriptorIndex SmpLinearClamp();
		SDescriptorIndex SmpPointClamp();
		SDescriptorIndex SmpLinearWrap();
		SDescriptorIndex SmpShadowCmp();

		// Execute a Compute Shader pass with automatic transitions, UAV barrier, and clean unbind.
		// When overrideCmd != nullptr (e.g. AsyncCompute queue), records directly on overrideCmd
		// without touching Direct queue render targets or CDx12Backend state.
		void DispatchCS(
			const CDx12ShaderModule* cs,
			SCbvSlice cb0,
			SCbvSlice cb1,
			const SSrvBind* srvs, uint32_t srvCount,
			const SUavBind* uavs, uint32_t uavCount,
			const SDescriptorIndex* samplers, uint32_t samplerCount,
			uint32_t groupX, uint32_t groupY, uint32_t groupZ,
			ID3D12GraphicsCommandList* overrideCmd = nullptr);

		// Execute a Fullscreen Triangle PS pass (SV_VertexID, 3 verts) into 0, 1 or 2 CDx12RenderTargets (optionally writing depth)
		void DrawFullscreenPS(
			const CDx12ShaderModule* vs,
			const CDx12ShaderModule* ps,
			SCbvSlice cb0,
			SCbvSlice cb1,
			CDx12RenderTarget* const* rtvs, uint32_t rtvCount,
			CDx12RenderTarget* dsvRt,
			uint32_t vpW, uint32_t vpH,
			const SSrvBind* srvs, uint32_t srvCount,
			const SDescriptorIndex* samplers, uint32_t samplerCount,
			EBlendMode blendMode = EBlendMode::Replace,
			bool depthTest = false,
			D3D12_COMPARISON_FUNC depthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL,
			float vpMinZ = 0.0f, float vpMaxZ = 1.0f,
			bool depthWrite = false,
			bool useSwapchainDsv = false);

		// Restore RCache dirty flags after raw DX12 native passes so legacy draws rebind cleanly
		void ResetRCacheAfterNativePass();
	}
}
