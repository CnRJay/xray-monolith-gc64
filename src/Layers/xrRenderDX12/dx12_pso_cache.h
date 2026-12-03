#pragma once

// ============================================================================
// xrRenderDX12 — Dual-Compiler PSO Cache & Root Signature Architecture
// ============================================================================
// Supports TWO coexisting shader pipelines in the same DX12 frame:
//
//   1. Mod-Compatibility Pipeline (FXC SM 5.0 DXBC):
//      - Uses a fixed compatibility Root Signature matching X-Ray's legacy
//        b0..b13, t0..t31, s0..s15 shader bindings.
//      - Executes 100% of existing Anomaly / GAMMA community mod shaders on
//        DX12 without modifying a single mod .ps/.vs/.gs/.hs/.ds file.
//
//   2. Native Bindless & Mesh-Shader Pipeline (DXC SM 6.6 DXIL):
//      - Uses a tiny Direct-Indexed Root Signature (16 inline root constants +
//        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
//        D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED).
//      - Drives native compute passes (Froxels, World GI, Hi-Z, GPU Grass)
//        and hardware Amplification/Mesh Shader (as_6_6 / ms_6_6) rendering
//        of Milestone 12's 128-triangle static level meshlets.
//
// Backed by ID3D12PipelineLibrary1 on disk for instant warm-start PSO loads
// (zero runtime shader-compilation stutter).

#include "dx12_rhi_types.h"
#include <cstddef>
#include <cstdint>

namespace xrDX12
{
	struct SShaderBytecodeView
	{
		const void*   data   = nullptr;
		size_t        size   = 0;
		EShaderFormat format = EShaderFormat::FXC_DXBC_SM50;
		uint64_t      hash   = 0;
	};

	struct SGraphicsPsoKey
	{
		uint64_t vsHash = 0;
		uint64_t psHash = 0;
		uint64_t gsHash = 0;
		uint64_t hsHash = 0;
		uint64_t dsHash = 0;
		uint64_t inputLayoutHash = 0;
		uint64_t renderStateHash = 0; // Blend + Rasterizer + DepthStencil + RTV/DSV formats
		bool     usesBindlessRootSig = false;
	};

	struct SMeshShaderPsoKey
	{
		uint64_t asHash = 0; // Optional Amplification Shader (as_6_6) for GPU frustum/Hi-Z/cone culling
		uint64_t msHash = 0; // Mesh Shader (ms_6_6) emitting <=64 verts / <=128 tris per meshlet
		uint64_t psHash = 0; // Pixel Shader (ps_6_6) sampling ResourceDescriptorHeap[] textures
		uint64_t renderStateHash = 0;
	};

	struct SComputePsoKey
	{
		uint64_t csHash = 0;
		bool     usesBindlessRootSig = true;
	};

	class CDx12PsoCache
	{
	public:
		bool Init(const char* pipelineLibraryCachePath);
		void Shutdown();
		void SaveLibraryToDisk();

		uint32_t GetCachedGraphicsCount() const { return m_graphicsPsoCount; }
		uint32_t GetCachedComputeCount() const { return m_computePsoCount; }
		uint32_t GetCachedMeshShaderCount() const { return m_meshPsoCount; }

	private:
		uint32_t m_graphicsPsoCount = 0;
		uint32_t m_computePsoCount  = 0;
		uint32_t m_meshPsoCount     = 0;
	};
}
