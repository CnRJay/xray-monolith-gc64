#pragma once

// ============================================================================
// xrRenderDX12 — Core RHI Types & Enhanced Barrier Mapping
// ============================================================================
// Separated DX12 backend layer mirroring src/Layers/xrRenderDX10/.
// Keeps xrRender_R4 (AnomalyDX11.exe) 100% independent for DX11-only hardware
// while sharing engine-level contracts (IRender_interface, IRenderDeviceRender,
// xrImageIO, xrShaderCompiler, meshlet data, and texture streaming policy).

#include <cstdint>

#if defined(USE_DX12)
#include <d3d12.h>
#endif

namespace xrDX12
{
	static constexpr uint32_t kMaxFramesInFlight = 3;
	static constexpr uint32_t kInvalidDescriptor = 0xFFFFFFFFu;
	static constexpr uint32_t kBindlessSrvUavCapacity = 1000000;
	static constexpr uint32_t kPersistentSrvUavCapacity = 65536;
	static constexpr uint32_t kFrameRingSrvUavStart = 65536;
	static constexpr uint32_t kFrameRingSrvUavPerFrame = (kBindlessSrvUavCapacity - kFrameRingSrvUavStart) / kMaxFramesInFlight;
	static constexpr uint32_t kBindlessSamplerCapacity = 2048;
	static constexpr uint32_t kPersistentSamplerCapacity = 256;

	// Standard persistent sampler indices allocated on device creation
	static constexpr uint32_t kSamplerLinearWrap  = 0;
	static constexpr uint32_t kSamplerLinearClamp = 1;
	static constexpr uint32_t kSamplerPointClamp  = 2;
	static constexpr uint32_t kSamplerPointWrap   = 3;
	static constexpr uint32_t kSamplerAnisoWrap   = 4;
	static constexpr uint32_t kSamplerAnisoClamp  = 5;
	static constexpr uint32_t kSamplerShadowCmp   = 6;

	enum class EQueueType : uint8_t
	{
		Direct = 0,       // Main graphics + present
		AsyncCompute = 1, // Froxels, Hi-Z, World GI, GPU grass/meshlet culling
		Copy = 2          // Texture streaming & DirectStorage DMA uploads
	};

	// 1:1 counterpart to xrRenderPC_R4's ERgState so Render Graph passes port cleanly
	// to DX12 Enhanced Barriers (D3D12_BARRIER_SYNC / ACCESS / LAYOUT).
	enum class EResourceState : uint8_t
	{
		Undefined = 0,
		RenderTarget,
		DepthWrite,
		DepthRead,
		ShaderResourcePS,
		ShaderResourceCS,
		ShaderResourceAll,
		UnorderedAccess,
		CopySrc,
		CopyDst,
		IndirectArgument,
		Present
	};

	enum class EShaderFormat : uint8_t
	{
		FXC_DXBC_SM50 = 0, // Community Anomaly/GAMMA mod shaders (100% Day-1 compat)
		DXC_DXIL_SM66 = 1  // Native engine passes, SM 6.6 bindless & AS/MS mesh shaders
	};

	// Strongly-typed shader-visible descriptor index for SM 6.6 ResourceDescriptorHeap[].
	struct SDescriptorIndex
	{
		uint32_t index = kInvalidDescriptor;
		bool IsValid() const { return index != kInvalidDescriptor; }
	};

	// Detected hardware capability tiers for progressive DX12 feature enablement.
	struct SDeviceCapabilities
	{
		bool supportsShaderModel66   = false; // Required for SM 6.6 ResourceDescriptorHeap bindless
		bool supportsEnhancedBarrier = false; // Agility SDK Enhanced Barriers (fallback: legacy ResourceBarrier)
		bool supportsMeshShaders     = false; // Tier 1 AS/MS meshlet rendering (fallback: CS cull + ExecuteIndirect)
		bool supportsSamplerFeedback = false; // Tier 0.9+ hardware residency feedback for CTextureStreamer
		bool supportsRaytracing11    = false; // Inline RayQuery (DXR 1.1) for shadows / GI / reflections
		bool supportsDirectStorage   = false; // GPU decompression + NVMe texture streaming queue
		bool supportsTearing         = false; // DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
		uint64_t dedicatedVramBytes  = 0;
		uint32_t vendorId            = 0;
		uint32_t deviceId            = 0;
		char adapterName[128]        = {};
	};

#if defined(USE_DX12)
	inline D3D12_RESOURCE_STATES ToLegacyResourceState(EResourceState s)
	{
		switch (s)
		{
		case EResourceState::Undefined:         return D3D12_RESOURCE_STATE_COMMON;
		case EResourceState::RenderTarget:      return D3D12_RESOURCE_STATE_RENDER_TARGET;
		case EResourceState::DepthWrite:        return D3D12_RESOURCE_STATE_DEPTH_WRITE;
		case EResourceState::DepthRead:         return D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
		case EResourceState::ShaderResourcePS:  return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		case EResourceState::ShaderResourceCS:  return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
		case EResourceState::ShaderResourceAll: return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
		case EResourceState::UnorderedAccess:   return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		case EResourceState::CopySrc:           return D3D12_RESOURCE_STATE_COPY_SOURCE;
		case EResourceState::CopyDst:           return D3D12_RESOURCE_STATE_COPY_DEST;
		case EResourceState::IndirectArgument:  return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
		case EResourceState::Present:           return D3D12_RESOURCE_STATE_PRESENT;
		default:                                return D3D12_RESOURCE_STATE_COMMON;
		}
	}

	struct SEnhancedStateMapping
	{
		D3D12_BARRIER_SYNC   sync;
		D3D12_BARRIER_ACCESS access;
		D3D12_BARRIER_LAYOUT layout;
	};

	inline SEnhancedStateMapping ToEnhancedState(EResourceState s)
	{
		switch (s)
		{
		case EResourceState::Undefined:
			return { D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_UNDEFINED };
		case EResourceState::RenderTarget:
			return { D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_LAYOUT_RENDER_TARGET };
		case EResourceState::DepthWrite:
			return { D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE };
		case EResourceState::DepthRead:
			return { D3D12_BARRIER_SYNC_DEPTH_STENCIL | D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ };
		case EResourceState::ShaderResourcePS:
			return { D3D12_BARRIER_SYNC_PIXEL_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE };
		case EResourceState::ShaderResourceCS:
			return { D3D12_BARRIER_SYNC_COMPUTE_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE };
		case EResourceState::ShaderResourceAll:
			return { D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE };
		case EResourceState::UnorderedAccess:
			return { D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS };
		case EResourceState::CopySrc:
			return { D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE };
		case EResourceState::CopyDst:
			return { D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST, D3D12_BARRIER_LAYOUT_COPY_DEST };
		case EResourceState::IndirectArgument:
			return { D3D12_BARRIER_SYNC_EXECUTE_INDIRECT, D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT, D3D12_BARRIER_LAYOUT_COMMON };
		case EResourceState::Present:
			return { D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_PRESENT };
		default:
			return { D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_LAYOUT_COMMON };
		}
	}

	struct SDx12BufferDesc
	{
		uint32_t ByteWidth = 0;
		uint32_t Usage = 0;
		uint32_t BindFlags = 0;
		uint32_t CPUAccessFlags = 0;
		uint32_t MiscFlags = 0;
		uint32_t StructureByteStride = 0;
	};

	struct SDx12Texture2DDesc
	{
		uint32_t         Width = 0;
		uint32_t         Height = 0;
		uint32_t         MipLevels = 1;
		uint32_t         ArraySize = 1;
		DXGI_FORMAT      Format = DXGI_FORMAT_UNKNOWN;
		DXGI_SAMPLE_DESC SampleDesc{ 1, 0 };
		uint32_t         Usage = 0;
		uint32_t         BindFlags = 0;
		uint32_t         CPUAccessFlags = 0;
		uint32_t         MiscFlags = 0;
	};
#endif
}
