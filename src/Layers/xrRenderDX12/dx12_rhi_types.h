#pragma once

// ============================================================================
// xrRenderDX12 — Core RHI Types & Enhanced Barrier Mapping
// ============================================================================
// Separated DX12 backend layer mirroring src/Layers/xrRenderDX10/.
// Keeps xrRender_R4 (AnomalyDX11.exe) 100% independent for DX11-only hardware
// while sharing engine-level contracts (IRender_interface, IRenderDeviceRender,
// xrImageIO, xrShaderCompiler, meshlet data, and texture streaming policy).

#include <cstdint>

namespace xrDX12
{
	static constexpr uint32_t kMaxFramesInFlight = 3;
	static constexpr uint32_t kInvalidDescriptor = 0xFFFFFFFFu;
	static constexpr uint32_t kBindlessSrvUavCapacity = 65536;
	static constexpr uint32_t kBindlessSamplerCapacity = 2048;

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
	};
}
