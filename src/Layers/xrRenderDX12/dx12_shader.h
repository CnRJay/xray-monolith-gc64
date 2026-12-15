#pragma once

// ============================================================================
// xrRenderDX12 — Dual-Compiler Shader Modules & D3D12 Reflection
// ============================================================================
// Compiles both:
//   - FXC SM 5.0 DXBC (100% of existing Anomaly/GAMMA community mod shaders)
//   - DXC SM 6.6 DXIL (native bindless compute / AS / MS mesh shaders)
// Extracts CBV/SRV/Sampler/UAV slot tables via D3DReflect for Root Signature A.

#include "dx12_rhi_types.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace xrDX12
{
	enum class EShaderStage : uint8_t
	{
		Vertex = 0,
		Pixel,
		Geometry,
		Hull,
		Domain,
		Compute,
		Amplification,
		Mesh
	};

	struct SShaderVarInfo
	{
		std::string name;
		uint32_t    offset = 0;
		uint32_t    size = 0;
		uint16_t    rows = 1;
		uint16_t    cols = 4;
	};

	struct SShaderCBufferInfo
	{
		std::string                 name;
		uint32_t                    bindPoint = 0; // b0..b13
		uint32_t                    byteSize = 0;
		std::vector<SShaderVarInfo> variables;
	};

	struct SShaderBindingInfo
	{
		std::string name;
		uint32_t    bindPoint = 0;
		uint32_t    bindCount = 1;
	};

	struct SShaderMacroDef
	{
		const char* name = nullptr;
		const char* value = nullptr;
	};

	class CDx12ShaderModule
	{
	public:
		CDx12ShaderModule() = default;
		~CDx12ShaderModule() = default;

		uint32_t AddRef() { return m_refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t rem = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (rem == 0)
				xr_delete(this);
			return rem;
		}

		// Compile HLSL source buffer with FXC SM 5.0 DXBC (resolves #include via X-Ray FS $game_shaders$/r3/)
		bool CompileFXC(
			const char* debugName,
			const char* sourceCode,
			size_t sourceLen,
			const char* entryPoint,
			EShaderStage stage,
			const SShaderMacroDef* macros = nullptr,
			uint32_t macroCount = 0);

		// Compile shader file from $game_shaders$/r3/ with FXC SM 5.0 DXBC
		bool CompileFileFXC(
			const char* relativeName,
			const char* entryPoint,
			EShaderStage stage,
			const SShaderMacroDef* macros = nullptr,
			uint32_t macroCount = 0);

		// Compile shader file from $game_shaders$/r3/ with DXC SM 6.6 DXIL
		bool CompileFileDXIL(
			const char* relativeName,
			const char* entryPoint,
			EShaderStage stage,
			const SShaderMacroDef* macros = nullptr,
			uint32_t macroCount = 0);

		// Initialize from pre-compiled DXBC/DXIL bytecode
		bool InitFromBytecode(const void* data, size_t size, EShaderStage stage, EShaderFormat fmt, const char* debugName = nullptr);
		bool LoadFromBytecode(const void* data, size_t size, EShaderStage stage, EShaderFormat fmt = EShaderFormat::FXC_DXBC_SM50, const char* debugName = nullptr)
		{
			return InitFromBytecode(data, size, stage, fmt, debugName);
		}

		bool                 IsValid() const { return !m_bytecode.empty(); }
		const void*          GetData() const { return m_bytecode.data(); }
		size_t               GetSize() const { return m_bytecode.size(); }
		D3D12_SHADER_BYTECODE GetBytecode() const { return { m_bytecode.data(), m_bytecode.size() }; }
		uint64_t             GetHash() const { return m_hash; }
		EShaderStage         GetStage() const { return m_stage; }
		EShaderFormat        GetFormat() const { return m_format; }
		const std::string&   GetName() const { return m_name; }
		const std::string&   GetErrors() const { return m_errors; }

		const std::vector<SShaderCBufferInfo>& GetCBuffers() const { return m_cbuffers; }
		const std::vector<SShaderBindingInfo>& GetTextures() const { return m_textures; }
		const std::vector<SShaderBindingInfo>& GetSamplers() const { return m_samplers; }
		const std::vector<SShaderBindingInfo>& GetUavs() const { return m_uavs; }

		// Exact reflected register-slot bounds (0 means stage uses none of that resource type)
		uint32_t GetRequiredCbvSlots() const { return m_requiredCbvSlots; }
		uint32_t GetRequiredSrvSlots() const { return m_requiredSrvSlots; }
		uint32_t GetRequiredSamplerSlots() const { return m_requiredSamplerSlots; }
		uint32_t GetRequiredUavSlots() const { return m_requiredUavSlots; }

	private:
		bool ReflectDXBC();

		std::atomic<uint32_t>           m_refCount{ 1 };
		std::string                     m_name;
		std::string                     m_errors;
		std::vector<uint8_t>            m_bytecode;
		uint64_t                        m_hash = 0;
		EShaderStage                    m_stage = EShaderStage::Pixel;
		EShaderFormat                   m_format = EShaderFormat::FXC_DXBC_SM50;

		std::vector<SShaderCBufferInfo> m_cbuffers;
		std::vector<SShaderBindingInfo> m_textures;
		std::vector<SShaderBindingInfo> m_samplers;
		std::vector<SShaderBindingInfo> m_uavs;
		uint32_t                        m_requiredCbvSlots = 0;
		uint32_t                        m_requiredSrvSlots = 0;
		uint32_t                        m_requiredSamplerSlots = 0;
		uint32_t                        m_requiredUavSlots = 0;
	};

	// Transitive content hash of HLSL source plus all recursively #include'd headers in $game_shaders$
	uint64_t HashShaderSourceWithIncludes(const void* src, size_t srcLen, const char* shaderBaseDir = "r3\\");
}
