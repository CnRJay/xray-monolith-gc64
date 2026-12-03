#pragma once

#if defined(USE_DX11) || defined(USE_DX12)

#include <vector>
#include <string>

// ============================================================================
// Dual-Compiler Shader Seam (FXC SM 5.0 DXBC + DXC SM 6.6 DXIL)
// ============================================================================
// Architecture for DX11 + Day-1 Mod-Compatible DX12:
//   - Community Anomaly / GAMMA mod shaders -> FXC SM 5.0 DXBC (accepted
//     natively by both DX11 and DX12 PSOs with zero mod shader rewrites).
//   - Native engine passes, SM 6.6 bindless (ResourceDescriptorHeap), wave
//     intrinsics, and Amplification/Mesh Shaders (as_6_6 / ms_6_6) -> DXC
//     (dxcompiler.dll) SM 6.6 DXIL.
//
// Loaded dynamically via LoadLibrary so DX11 builds carry zero hard DLL
// dependency on dxcompiler.dll.

namespace xrShaderCompiler
{
	enum class EShaderBackend : u8
	{
		FXC_DXBC_SM5 = 0, // Legacy / community mod shaders (DX11 + DX12 compat)
		DXC_DXIL_SM66     // Native SM 6.6 bindless / compute / mesh shaders (DX12)
	};

	struct SShaderDefine
	{
		const char* name;
		const char* value;
	};

	struct SCompileResult
	{
		bool               success = false;
		EShaderBackend     backend = EShaderBackend::DXC_DXIL_SM66;
		std::vector<u8>    bytecode; // DXIL (or DXBC)
		std::string        errors;
		float              compileMs = 0.0f;
	};

	// Dynamically load dxcompiler.dll (searches exe dir -> PATH -> Windows SDK).
	bool InitDXC();
	void ShutdownDXC();
	bool IsDxcAvailable();
	const char* GetLoadedDxcPath();

	// Compile an HLSL source buffer to SM 6.6 DXIL (e.g. "cs_6_6", "vs_6_6", "ps_6_6", "as_6_6", "ms_6_6").
	// Resolves #include directives through X-Ray's FS ($game_shaders$ + r3/).
	SCompileResult CompileSourceDXIL(
		const char* sourceName,
		const char* sourceCode,
		size_t sourceLen,
		const char* entryPoint,
		const char* targetProfile,
		const SShaderDefine* defines = nullptr,
		u32 defineCount = 0);

	// Load a shader file from $game_shaders$ (e.g. "native_meshlet_cull.cs") and compile to DXIL.
	SCompileResult CompileFileDXIL(
		const char* relativeShaderPath,
		const char* entryPoint,
		const char* targetProfile,
		const SShaderDefine* defines = nullptr,
		u32 defineCount = 0);

	// Console command (r4_dxc_test): validates DXC SM 6.6 DXIL compilation of native engine
	// compute shaders + an inline SM 6.6 Bindless + Mesh Shader (ms_6_6) smoke test.
	void RunValidationSuite();
}

#endif // USE_DX11 || USE_DX12
