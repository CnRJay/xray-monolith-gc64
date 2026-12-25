#pragma once

// ============================================================================
// xrRenderDX12 — Dual-Compiler PSO Cache & Root Signature Architecture
// ============================================================================
// Supports coexisting shader pipelines in the same DX12 frame:
//
//   1. Mod-Compatibility Pipeline (FXC SM 5.0 DXBC):
//      - Fixed compatibility Root Signature matching X-Ray's legacy
//        b0..b13, t0..t31, s0..s15 shader bindings.
//      - Executes existing Anomaly / GAMMA community mod shaders on DX12.
//
//   2. Native Bindless & Mesh-Shader Pipeline (DXC SM 6.6 DXIL):
//      - Direct-Indexed Root Signature (16 inline root constants +
//        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
//        D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED).
//
//   3. Lightweight UI/2D Root Signature (b0 Root CBV + 1 SRV + 1 Sampler)
//      for zero-copy direct binding of persistent bindless textures.
//
// Backed by ID3D12PipelineLibrary1 on disk for instant warm-start PSO loads.

#include "dx12_rhi_types.h"

#if defined(USE_DX12)
#include <d3d12.h>
#include <wrl/client.h>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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
		uint8_t  rootSigKind = 0;     // 0 = ModCompat, 1 = Bindless, 2 = UI

		bool operator==(const SGraphicsPsoKey& o) const
		{
			return vsHash == o.vsHash && psHash == o.psHash && gsHash == o.gsHash &&
				hsHash == o.hsHash && dsHash == o.dsHash &&
				inputLayoutHash == o.inputLayoutHash && renderStateHash == o.renderStateHash &&
				rootSigKind == o.rootSigKind;
		}
	};

	struct SMeshShaderPsoKey
	{
		uint64_t asHash = 0;
		uint64_t msHash = 0;
		uint64_t psHash = 0;
		uint64_t renderStateHash = 0;

		bool operator==(const SMeshShaderPsoKey& o) const
		{
			return asHash == o.asHash && msHash == o.msHash &&
				psHash == o.psHash && renderStateHash == o.renderStateHash;
		}
	};

	struct SMeshShaderPsoDesc
	{
		ID3D12RootSignature*  pRootSignature = nullptr;
		D3D12_SHADER_BYTECODE AS{};
		D3D12_SHADER_BYTECODE MS{};
		D3D12_SHADER_BYTECODE PS{};
		D3D12_BLEND_DESC      BlendState{};
		UINT                  SampleMask = UINT_MAX;
		D3D12_RASTERIZER_DESC RasterizerState{};
		D3D12_DEPTH_STENCIL_DESC DepthStencilState{};
		D3D12_RT_FORMAT_ARRAY RTVFormats{};
		DXGI_FORMAT           DSVFormat = DXGI_FORMAT_UNKNOWN;
		DXGI_SAMPLE_DESC      SampleDesc{ 1, 0 };
	};

	struct SComputePsoKey
	{
		uint64_t csHash = 0;
		bool     usesBindlessRootSig = true;

		bool operator==(const SComputePsoKey& o) const
		{
			return csHash == o.csHash && usesBindlessRootSig == o.usesBindlessRootSig;
		}
	};

	class CDx12PsoCache
	{
	public:
		static CDx12PsoCache& Instance();

		bool Init(ID3D12Device* device, bool supportsSm66Bindless, const char* pipelineLibraryCachePath = nullptr);
		void Shutdown();
		void SaveLibraryToDisk();

		// Builds every pipeline seen in earlier sessions, in parallel. Call it behind the loading screen.
		void Prewarm(const std::vector<std::vector<uint8_t>>& shaders);

		ID3D12RootSignature* GetModCompatRootSig() const { return m_modCompatRootSig.Get(); }
		ID3D12RootSignature* GetModCompatComputeRootSig() const { return m_modCompatComputeRootSig.Get(); }
		ID3D12RootSignature* GetBindlessRootSig() const { return m_bindlessRootSig.Get(); }
		ID3D12RootSignature* GetUiRootSig() const { return m_uiRootSig.Get(); }

		ID3D12PipelineState* GetOrCreateGraphicsPso(const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
			bool* building = nullptr); // if given, a missing PSO is built in the background and this is set until it is ready
		ID3D12PipelineState* GetOrCreateComputePso(const SComputePsoKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);
		ID3D12PipelineState* GetOrCreateMeshShaderPso(const SMeshShaderPsoKey& key, const SMeshShaderPsoDesc& desc);

		static uint64_t HashBytes(const void* data, size_t size);

		uint32_t GetCachedGraphicsCount() const { return m_graphicsPsoCount; }
		uint32_t GetCachedComputeCount() const { return m_computePsoCount; }
		uint32_t GetCachedMeshShaderCount() const { return m_meshPsoCount; }

	private:
		CDx12PsoCache() = default;

		struct SGraphicsKeyHash
		{
			size_t operator()(const SGraphicsPsoKey& k) const;
		};
		struct SComputeKeyHash
		{
			size_t operator()(const SComputePsoKey& k) const;
		};
		struct SMeshKeyHash
		{
			size_t operator()(const SMeshShaderPsoKey& k) const;
		};

		// All that is needed to build a ModCompat draw pipeline before its first draw (pointers are not saved)
		struct SGraphicsRecipe
		{
			SGraphicsPsoKey                    key;
			D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
			D3D12_INPUT_ELEMENT_DESC           elems[16]{};
			char                               semantics[16][16]{};
		};

		bool CreateRootSignatures(bool supportsSm66Bindless);
		static bool FillRecipe(SGraphicsRecipe& r, const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
		void BuildRecipe(SGraphicsRecipe& r, const D3D12_SHADER_BYTECODE (&code)[5]);
		void RecordRecipe(const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
		void LoadRecipes();
		void SaveRecipes();

		ID3D12Device*                                m_device = nullptr;
		Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_modCompatRootSig;
		Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_modCompatComputeRootSig;
		Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_bindlessRootSig;
		Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_uiRootSig;
		Microsoft::WRL::ComPtr<ID3D12PipelineLibrary1> m_pipelineLib;
		std::vector<uint8_t>                         m_loadedLibBlob;
		std::string                                  m_cachePath;

		std::mutex m_mutex;
		std::mutex m_pipelineLibMutex;
		std::unordered_map<SGraphicsPsoKey, Microsoft::WRL::ComPtr<ID3D12PipelineState>, SGraphicsKeyHash> m_graphicsPsos;
		std::unordered_map<SComputePsoKey, Microsoft::WRL::ComPtr<ID3D12PipelineState>, SComputeKeyHash>   m_computePsos;
		std::unordered_map<SMeshShaderPsoKey, Microsoft::WRL::ComPtr<ID3D12PipelineState>, SMeshKeyHash>   m_meshPsos;

		std::unordered_map<SGraphicsPsoKey, SGraphicsRecipe, SGraphicsKeyHash> m_graphicsRecipes;
		std::unordered_set<SGraphicsPsoKey, SGraphicsKeyHash>                  m_building;
		std::atomic<int> m_backgroundBuilds{ 0 };
		bool     m_recipesDirty    = false;
		uint32_t m_builtAtFirstUse = 0;

		uint32_t m_graphicsPsoCount = 0;
		uint32_t m_computePsoCount  = 0;
		uint32_t m_meshPsoCount     = 0;
		std::atomic<bool> m_libDirty{ false };
	};
}
