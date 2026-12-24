#include "stdafx.h"
#include "dx12_shader.h"
#include "dx12_pso_cache.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"

#include <d3d12shader.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace xrDX12
{
	namespace
	{
		const char* StageToFxcTarget(EShaderStage stage)
		{
			switch (stage)
			{
			case EShaderStage::Vertex:   return "vs_5_0";
			case EShaderStage::Pixel:    return "ps_5_0";
			case EShaderStage::Geometry: return "gs_5_0";
			case EShaderStage::Hull:     return "hs_5_0";
			case EShaderStage::Domain:   return "ds_5_0";
			case EShaderStage::Compute:  return "cs_5_0";
			default:                     return "ps_5_0";
			}
		}

		const char* StageToDxilTarget(EShaderStage stage)
		{
			switch (stage)
			{
			case EShaderStage::Vertex:        return "vs_6_6";
			case EShaderStage::Pixel:         return "ps_6_6";
			case EShaderStage::Geometry:      return "gs_6_6";
			case EShaderStage::Hull:          return "hs_6_6";
			case EShaderStage::Domain:        return "ds_6_6";
			case EShaderStage::Compute:       return "cs_6_6";
			case EShaderStage::Amplification: return "as_6_6";
			case EShaderStage::Mesh:          return "ms_6_6";
			default:                          return "cs_6_6";
			}
		}

		// X-Ray VFS ID3DInclude handler resolving #include files from $game_shaders$/r3/
		class CXrFxcIncludeHandler final : public ID3DInclude
		{
		public:
			HRESULT __stdcall Open(D3D_INCLUDE_TYPE /*IncludeType*/, LPCSTR pFileName, LPCVOID /*pParentData*/,
				LPCVOID* ppData, UINT* pBytes) override
			{
				if (!pFileName || !ppData || !pBytes)
					return E_INVALIDARG;

				string_path pname{};
				strconcat(sizeof(pname), pname, "r3\\", pFileName);
				string_path fn{};
				FS.update_path(fn, "$game_shaders$", pname);

				IReader* r = FS.r_open(fn);
				if (!r)
				{
					// Try direct $game_shaders$ fallback
					FS.update_path(fn, "$game_shaders$", pFileName);
					r = FS.r_open(fn);
				}
				if (!r)
					return E_FAIL;

				const UINT sz = static_cast<UINT>(r->length());
				void* buf = xr_malloc(sz + 1);
				memcpy(buf, r->pointer(), sz);
				static_cast<char*>(buf)[sz] = '\0';
				FS.r_close(r);

				*ppData = buf;
				*pBytes = sz;
				return S_OK;
			}

			HRESULT __stdcall Close(LPCVOID pData) override
			{
				if (pData)
				{
					void* p = const_cast<void*>(pData);
					xr_free(p);
				}
				return S_OK;
			}
		};
	} // namespace

	bool CDx12ShaderModule::CompileFXC(
		const char* debugName,
		const char* sourceCode,
		size_t sourceLen,
		const char* entryPoint,
		EShaderStage stage,
		const SShaderMacroDef* macros,
		uint32_t macroCount)
	{
		m_name = debugName ? debugName : "unnamed";
		m_stage = stage;
		m_format = EShaderFormat::FXC_DXBC_SM50;
		m_bytecode.clear();
		m_errors.clear();

		std::vector<D3D_SHADER_MACRO> d3dMacros;
		d3dMacros.reserve(macroCount + 8);
		// Standard X-Ray DX11/SM5 compatibility defines so 100% of Anomaly/GAMMA shaders compile cleanly
		d3dMacros.push_back({ "USE_DX11", "1" });
		d3dMacros.push_back({ "SM_5", "1" });
		d3dMacros.push_back({ "FP16_FILTER", "1" });
		d3dMacros.push_back({ "FP16_BLEND", "1" });
		for (uint32_t i = 0; i < macroCount; ++i)
		{
			if (macros && macros[i].name)
				d3dMacros.push_back({ macros[i].name, macros[i].value ? macros[i].value : "1" });
		}
		d3dMacros.push_back({ nullptr, nullptr });

		CXrFxcIncludeHandler inc;
		ComPtr<ID3DBlob> code, err;
		UINT flags = D3DCOMPILE_PACK_MATRIX_ROW_MAJOR | D3DCOMPILE_OPTIMIZATION_LEVEL3;
		if (stage != EShaderStage::Compute)
			flags |= D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY;

		HRESULT hr = D3DCompile(
			sourceCode, sourceLen, m_name.c_str(),
			d3dMacros.data(), &inc,
			entryPoint ? entryPoint : "main",
			StageToFxcTarget(stage),
			flags, 0, &code, &err);

		if (err && err->GetBufferSize() > 0)
			m_errors.assign(static_cast<const char*>(err->GetBufferPointer()), err->GetBufferSize());

		if (FAILED(hr) || !code)
		{
			Msg("! [DX12] FXC compile failed (%s:%s/%s): %s",
				m_name.c_str(), entryPoint ? entryPoint : "main", StageToFxcTarget(stage),
				m_errors.empty() ? "unknown error" : m_errors.c_str());
			return false;
		}

		return InitFromBytecode(code->GetBufferPointer(), code->GetBufferSize(), stage, EShaderFormat::FXC_DXBC_SM50, m_name.c_str());
	}

	bool CDx12ShaderModule::CompileFileFXC(
		const char* relativeName,
		const char* entryPoint,
		EShaderStage stage,
		const SShaderMacroDef* macros,
		uint32_t macroCount)
	{
		if (!relativeName || !relativeName[0])
			return false;

		string_path pname{};
		strconcat(sizeof(pname), pname, "r3\\", relativeName);
		string_path fn{};
		FS.update_path(fn, "$game_shaders$", pname);

		IReader* r = FS.r_open(fn);
		if (!r)
		{
			Msg("! [DX12] Shader file not found: %s", fn);
			return false;
		}

		const bool ok = CompileFXC(relativeName, static_cast<const char*>(r->pointer()), r->length(),
			entryPoint, stage, macros, macroCount);
		FS.r_close(r);
		return ok;
	}

	bool CDx12ShaderModule::CompileFileDXIL(
		const char* relativeName,
		const char* entryPoint,
		EShaderStage stage,
		const SShaderMacroDef* macros,
		uint32_t macroCount)
	{
		if (!relativeName || !relativeName[0])
			return false;

		std::vector<xrShaderCompiler::SShaderDefine> defs;
		defs.reserve(macroCount);
		for (uint32_t i = 0; i < macroCount; ++i)
		{
			if (macros && macros[i].name)
				defs.push_back({ macros[i].name, macros[i].value ? macros[i].value : "1" });
		}

		auto res = xrShaderCompiler::CompileFileDXIL(
			relativeName,
			entryPoint ? entryPoint : "main",
			StageToDxilTarget(stage),
			defs.empty() ? nullptr : defs.data(),
			static_cast<u32>(defs.size()));

		m_errors = res.errors;
		if (!res.success || res.bytecode.empty())
		{
			Msg("! [DX12] DXC compile failed (%s:%s/%s): %s",
				relativeName, entryPoint ? entryPoint : "main", StageToDxilTarget(stage),
				m_errors.c_str());
			return false;
		}

		return InitFromBytecode(res.bytecode.data(), res.bytecode.size(), stage, EShaderFormat::DXC_DXIL_SM66, relativeName);
	}

	bool CDx12ShaderModule::InitFromBytecode(const void* data, size_t size, EShaderStage stage, EShaderFormat fmt, const char* debugName)
	{
		if (!data || size == 0)
			return false;

		if (debugName)
			m_name = debugName;
		m_stage = stage;
		m_format = fmt;
		m_bytecode.resize(size);
		memcpy(m_bytecode.data(), data, size);
		m_hash = CDx12PsoCache::HashBytes(m_bytecode.data(), m_bytecode.size());

		if (fmt == EShaderFormat::FXC_DXBC_SM50)
			ReflectDXBC();

		return true;
	}

	bool CDx12ShaderModule::ReflectDXBC()
	{
		m_cbuffers.clear();
		m_textures.clear();
		m_samplers.clear();
		m_uavs.clear();
		m_requiredCbvSlots = 0;
		m_requiredSrvSlots = 0;
		m_requiredSamplerSlots = 0;
		m_requiredUavSlots = 0;

		ComPtr<ID3D12ShaderReflection> refl;
		HRESULT hr = D3DReflect(m_bytecode.data(), m_bytecode.size(), IID_PPV_ARGS(&refl));
		if (FAILED(hr) || !refl)
			return false;

		D3D12_SHADER_DESC sd{};
		refl->GetDesc(&sd);

		// Extract bound resources (CBVs, SRVs, Samplers, UAVs)
		for (UINT i = 0; i < sd.BoundResources; ++i)
		{
			D3D12_SHADER_INPUT_BIND_DESC bd{};
			if (FAILED(refl->GetResourceBindingDesc(i, &bd)))
				continue;

			switch (bd.Type)
			{
			case D3D_SIT_CBUFFER:
			{
				SShaderCBufferInfo cb{};
				cb.name = bd.Name ? bd.Name : "";
				cb.bindPoint = bd.BindPoint;

				if (ID3D12ShaderReflectionConstantBuffer* rcb = refl->GetConstantBufferByName(bd.Name))
				{
					D3D12_SHADER_BUFFER_DESC cbd{};
					if (SUCCEEDED(rcb->GetDesc(&cbd)))
					{
						cb.byteSize = cbd.Size;
						cb.variables.reserve(cbd.Variables);
						for (UINT vi = 0; vi < cbd.Variables; ++vi)
						{
							ID3D12ShaderReflectionVariable* var = rcb->GetVariableByIndex(vi);
							D3D12_SHADER_VARIABLE_DESC vd{};
							if (var && SUCCEEDED(var->GetDesc(&vd)))
							{
								SShaderVarInfo svi{};
								svi.name = vd.Name ? vd.Name : "";
								svi.offset = vd.StartOffset;
								svi.size = vd.Size;
								if (ID3D12ShaderReflectionType* vt = var->GetType())
								{
									D3D12_SHADER_TYPE_DESC td{};
									if (SUCCEEDED(vt->GetDesc(&td)))
									{
										svi.rows = static_cast<uint16_t>(td.Rows);
										svi.cols = static_cast<uint16_t>(td.Columns);
									}
								}
								cb.variables.push_back(std::move(svi));
							}
						}
					}
				}
				m_cbuffers.push_back(std::move(cb));
				m_requiredCbvSlots = std::max(m_requiredCbvSlots, bd.BindPoint + std::max(bd.BindCount, 1u));
				break;
			}
			case D3D_SIT_TEXTURE:
			case D3D_SIT_STRUCTURED:
			case D3D_SIT_BYTEADDRESS:
				m_textures.push_back({ bd.Name ? bd.Name : "", bd.BindPoint, bd.BindCount });
				m_requiredSrvSlots = std::max(m_requiredSrvSlots, bd.BindPoint + std::max(bd.BindCount, 1u));
				break;
			case D3D_SIT_SAMPLER:
				m_samplers.push_back({ bd.Name ? bd.Name : "", bd.BindPoint, bd.BindCount });
				m_requiredSamplerSlots = std::max(m_requiredSamplerSlots, bd.BindPoint + std::max(bd.BindCount, 1u));
				break;
			case D3D_SIT_UAV_RWTYPED:
			case D3D_SIT_UAV_RWSTRUCTURED:
			case D3D_SIT_UAV_RWBYTEADDRESS:
				m_uavs.push_back({ bd.Name ? bd.Name : "", bd.BindPoint, bd.BindCount });
				m_requiredUavSlots = std::max(m_requiredUavSlots, bd.BindPoint + std::max(bd.BindCount, 1u));
				break;
			default:
				break;
			}
		}

		return true;
	}

	namespace
	{
		std::mutex g_includeHashMutex;
		std::unordered_map<std::string, uint64_t> g_includeHashCache;

		std::string NormalizeIncludeKey(const char* baseDir, const char* incName)
		{
			std::string key;
			if (baseDir && baseDir[0])
			{
				key.assign(baseDir);
				if (key.back() != '\\' && key.back() != '/')
					key.push_back('\\');
			}
			key.append(incName);
			for (char& c : key)
			{
				if (c == '/') c = '\\';
				else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			}
			return key;
		}

		void ExtractIncludesFromSource(const char* text, size_t len, std::vector<std::string>& outIncludes)
		{
			size_t i = 0;
			while (i < len)
			{
				// Skip leading horizontal whitespace on the line
				while (i < len && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'))
					++i;

				if (i < len && text[i] == '#')
				{
					++i;
					while (i < len && (text[i] == ' ' || text[i] == '\t'))
						++i;
					if (i + 7 <= len && memcmp(text + i, "include", 7) == 0 &&
						(i + 7 == len || text[i + 7] == ' ' || text[i + 7] == '\t' || text[i + 7] == '"' || text[i + 7] == '<'))
					{
						i += 7;
						while (i < len && (text[i] == ' ' || text[i] == '\t'))
							++i;
						if (i < len && (text[i] == '"' || text[i] == '<'))
						{
							const char closeCh = (text[i] == '"') ? '"' : '>';
							++i;
							const size_t start = i;
							while (i < len && text[i] != closeCh && text[i] != '\n' && text[i] != '\r')
								++i;
							if (i < len && text[i] == closeCh && i > start)
								outIncludes.emplace_back(text + start, i - start);
						}
					}
				}

				// Advance to next line
				while (i < len && text[i] != '\n')
					++i;
				if (i < len && text[i] == '\n')
					++i;
			}
		}

		uint64_t HashIncludeFileRecursive(const char* incName, const char* shaderBaseDir,
			std::unordered_set<std::string>& visited)
		{
			const std::string key = NormalizeIncludeKey(shaderBaseDir, incName);
			if (!visited.insert(key).second)
				return 0;

			{
				std::lock_guard<std::mutex> lock(g_includeHashMutex);
				auto it = g_includeHashCache.find(key);
				if (it != g_includeHashCache.end())
					return it->second;
			}

			IReader* r = nullptr;
			if (shaderBaseDir && shaderBaseDir[0])
			{
				string_path pname{};
				strconcat(sizeof(pname), pname, shaderBaseDir, incName);
				r = FS.r_open("$game_shaders$", pname);
			}
			if (!r)
				r = FS.r_open("$game_shaders$", incName);

			if (!r)
				return 0;

			const size_t sz = r->length();
			std::vector<char> buf(sz);
			if (sz > 0)
				CopyMemory(buf.data(), r->pointer(), sz);
			FS.r_close(r);

			uint64_t h = CDx12PsoCache::HashBytes(buf.data(), sz);
			std::vector<std::string> childIncs;
			ExtractIncludesFromSource(buf.data(), sz, childIncs);
			for (const auto& child : childIncs)
			{
				const uint64_t ch = HashIncludeFileRecursive(child.c_str(), shaderBaseDir, visited);
				if (ch != 0)
				{
					h ^= ch * 0x9E3779B97F4A7C15ull;
					h *= 1099511628211ull;
				}
			}

			{
				std::lock_guard<std::mutex> lock(g_includeHashMutex);
				g_includeHashCache[key] = h;
			}
			return h;
		}
	}

	uint64_t HashShaderSourceWithIncludes(const void* src, size_t srcLen, const char* shaderBaseDir)
	{
		if (!src || srcLen == 0)
			return 0;

		uint64_t h = CDx12PsoCache::HashBytes(src, srcLen);
		std::vector<std::string> includes;
		ExtractIncludesFromSource(static_cast<const char*>(src), srcLen, includes);
		if (!includes.empty())
		{
			std::unordered_set<std::string> visited;
			for (const auto& inc : includes)
			{
				const uint64_t ih = HashIncludeFileRecursive(inc.c_str(), shaderBaseDir, visited);
				if (ih != 0)
				{
					h ^= ih * 0xBF58476D1CE4E5B9ull;
					h *= 1099511628211ull;
				}
			}
		}
		return h;
	}
}
