#include "stdafx.h"
#include "r5.h"
#include "../xrRenderPC_R4/r4_shader_cache.h"
#include "../xrRenderDX12/dx12_shader.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../../xrEngine/shader_bus.h"

#include <cstdio>
#include <vector>

namespace
{
	class CR5ShaderIncluder final : public ID3DInclude
	{
	public:
		HRESULT __stdcall Open(D3D_INCLUDE_TYPE /*IncludeType*/, LPCSTR pFileName, LPCVOID /*pParentData*/, LPCVOID* ppData, UINT* pBytes) override
		{
			string_path pname;
			strconcat(sizeof(pname), pname, ::Render->getShaderPath(), pFileName);
			IReader* R = FS.r_open("$game_shaders$", pname);
			if (!R)
			{
				R = FS.r_open("$game_shaders$", pFileName);
				if (!R)
					return E_FAIL;
			}
			const UINT sz = static_cast<UINT>(R->length());
			void* buf = xr_malloc(sz + 1);
			CopyMemory(buf, R->pointer(), sz);
			static_cast<char*>(buf)[sz] = '\0';
			FS.r_close(R);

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

	static xrDX12::EShaderStage TargetToStage(LPCSTR pTarget)
	{
		if (!pTarget) return xrDX12::EShaderStage::Pixel;
		switch (pTarget[0])
		{
		case 'v': return xrDX12::EShaderStage::Vertex;
		case 'p': return xrDX12::EShaderStage::Pixel;
		case 'g': return xrDX12::EShaderStage::Geometry;
		case 'h': return xrDX12::EShaderStage::Hull;
		case 'd': return xrDX12::EShaderStage::Domain;
		case 'c': return xrDX12::EShaderStage::Compute;
		default:  return xrDX12::EShaderStage::Pixel;
		}
	}

	static u32 TargetToDest(LPCSTR pTarget)
	{
		if (!pTarget) return RC_dest_pixel;
		switch (pTarget[0])
		{
		case 'v': return RC_dest_vertex;
		case 'p': return RC_dest_pixel;
		case 'g': return RC_dest_geometry;
		case 'h': return RC_dest_hull;
		case 'd': return RC_dest_domain;
		case 'c': return RC_dest_compute;
		default:  return RC_dest_pixel;
		}
	}

	static uint64_t HashShaderKey(LPCSTR name, LPCSTR target, LPCSTR entry,
	                              const void* src, UINT srcLen, const D3D_SHADER_MACRO* defines)
	{
		uint64_t h = 14695981039346656037ull;
		auto mixStr = [&](const char* s)
		{
			if (!s) return;
			while (*s) { h ^= static_cast<uint8_t>(*s++); h *= 1099511628211ull; }
			h ^= 0xFFu; h *= 1099511628211ull;
		};
		mixStr("DX12_R5_V4");
		mixStr(name);
		mixStr(target);
		mixStr(entry);
		if (src && srcLen > 0)
			h ^= xrDX12::HashShaderSourceWithIncludes(src, srcLen, ::Render->getShaderPath()) * 0x9E3779B97F4A7C15ull;
		if (defines)
		{
			for (int i = 0; defines[i].Name != nullptr; ++i)
			{
				mixStr(defines[i].Name);
				mixStr(defines[i].Definition);
			}
		}
		return h;
	}

	static bool TryLoadCachedDxbc(uint64_t keyHash, std::vector<uint8_t>& outBytes)
	{
		string_path cachePath;
		char fname[64];
		xr_sprintf(fname, "shaders_cache_dx12\\fxbc_%016llx.bin", static_cast<unsigned long long>(keyHash));
		FS.update_path(cachePath, "$app_data_root$", fname);

		FILE* f = nullptr;
		if (fopen_s(&f, cachePath, "rb") != 0 || !f)
			return false;
		fseek(f, 0, SEEK_END);
		const long sz = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (sz <= 0 || sz > 16 * 1024 * 1024)
		{
			fclose(f);
			return false;
		}
		outBytes.resize(static_cast<size_t>(sz));
		const bool ok = (fread(outBytes.data(), 1, outBytes.size(), f) == outBytes.size());
		fclose(f);
		if (!ok) outBytes.clear();
		return ok;
	}

	static void SaveCachedDxbc(uint64_t keyHash, const void* data, size_t size)
	{
		if (!data || size == 0)
			return;
		string_path dirPath;
		FS.update_path(dirPath, "$app_data_root$", "shaders_cache_dx12");
		CreateDirectoryA(dirPath, nullptr);

		string_path cachePath;
		char fname[64];
		xr_sprintf(fname, "shaders_cache_dx12\\fxbc_%016llx.bin", static_cast<unsigned long long>(keyHash));
		FS.update_path(cachePath, "$app_data_root$", fname);

		FILE* f = nullptr;
		if (fopen_s(&f, cachePath, "wb") == 0 && f)
		{
			fwrite(data, 1, size, f);
			fclose(f);
		}
	}

	static HRESULT PopulateShaderResult(LPCSTR name, LPCSTR pTarget, const void* bytecode, size_t size, void*& result)
	{
		if (!bytecode || size == 0 || !result)
			return E_FAIL;

		const xrDX12::EShaderStage stage = TargetToStage(pTarget);
		auto* mod = new xrDX12::CDx12ShaderModule();
		if (!mod->LoadFromBytecode(bytecode, size, stage, xrDX12::EShaderFormat::FXC_DXBC_SM50, name))
		{
			mod->Release();
			return E_FAIL;
		}

		// Reflect constant buffers, textures, samplers, UAVs via ID3D12ShaderReflection
		Microsoft::WRL::ComPtr<ID3D12ShaderReflection> refl;
		const HRESULT hrRefl = D3DReflect(bytecode, size, IID_PPV_ARGS(&refl));

		const u32 dest = TargetToDest(pTarget);

		switch (stage)
		{
		case xrDX12::EShaderStage::Vertex:
		{
			SVS* sh = static_cast<SVS*>(result);
			sh->vs = mod;
			if (SUCCEEDED(hrRefl) && refl)
			{
				sh->constants.parse(refl.Get(), dest);
				D3D12_SIGNATURE_PARAMETER_DESC d{};
				sh->bus_uv_first = SUCCEEDED(refl->GetOutputParameterDesc(0, &d)) &&
					d.SemanticName && 0 == xr_strcmp(d.SemanticName, "TEXCOORD") && d.SemanticIndex == 0 && d.Register == 0 &&
					(d.Mask & 3) == 3 && !(d.ReadWriteMask & 3);
			}

			// Create input signature blob for compatibility with SDeclaration
			Microsoft::WRL::ComPtr<ID3DBlob> sigBlob;
			if (SUCCEEDED(D3DGetInputSignatureBlob(bytecode, size, &sigBlob)) && sigBlob && DEV)
				sh->signature = DEV->_CreateInputSignature(sigBlob.Get());
			break;
		}
		case xrDX12::EShaderStage::Pixel:
		{
			SPS* sh = static_cast<SPS*>(result);
			sh->ps = mod;
			if (SUCCEEDED(hrRefl) && refl)
			{
				sh->constants.parse(refl.Get(), dest);
				const R_constant* b = nullptr;
				const R_constant* s = nullptr;
				for (const ref_constant& c : sh->constants.table)
				{
					if (!xr_strcmp(c->name, "s_base")) b = c._get();
					else if (!xr_strcmp(c->name, "smp_base")) s = c._get();
				}
				sh->bus_base = b && s && b->type == RC_dx10texture && s->type == RC_sampler;
				if (sh->bus_base)
				{
					sh->bus_base_t = u8(b->samp.index);
					sh->bus_base_s = u8(s->samp.index);
				}
			}
			break;
		}
		case xrDX12::EShaderStage::Geometry:
		{
			SGS* sh = static_cast<SGS*>(result);
			sh->gs = mod;
			if (SUCCEEDED(hrRefl) && refl)
				sh->constants.parse(refl.Get(), dest);
			break;
		}
		case xrDX12::EShaderStage::Hull:
		{
			SHS* sh = static_cast<SHS*>(result);
			sh->sh = mod;
			if (SUCCEEDED(hrRefl) && refl)
				sh->constants.parse(refl.Get(), dest);
			break;
		}
		case xrDX12::EShaderStage::Domain:
		{
			SDS* sh = static_cast<SDS*>(result);
			sh->sh = mod;
			if (SUCCEEDED(hrRefl) && refl)
				sh->constants.parse(refl.Get(), dest);
			break;
		}
		case xrDX12::EShaderStage::Compute:
		{
			SCS* sh = static_cast<SCS*>(result);
			sh->sh = mod;
			if (SUCCEEDED(hrRefl) && refl)
				sh->constants.parse(refl.Get(), dest);
			break;
		}
		}

		return S_OK;
	}
}

void CRender::addShaderOption(const char* name, const char* value)
{
	D3D_SHADER_MACRO macro = { name, value };
	m_ShaderOptions.push_back(macro);
}

void CRender::shader_option_skinning(s32 mode)
{
	m_skinning = mode;
	Engine.External.SetSkinningMode(mode);
}

HRESULT CRender::shader_compile(
	LPCSTR name,
	DWORD const* pSrcData,
	UINT SrcDataLen,
	LPCSTR pFunctionName,
	LPCSTR pTarget,
	DWORD Flags,
	void*& result)
{
	D3D_SHADER_MACRO defines[128]{};
	int def_it = 0;

	char c_smapsize[32];
	char c_sun_shafts[32];
	char c_ssao[32];
	char c_sun_quality[32];
	char c_smaa_quality[32];
	char c_rain_quality[32];
	char c_inter_grass[32];
	char c_ssr_quality[32];
	char c_ssfx_water[32];
	char c_ssfx_water_parallax[32];
	char c_ssfx_il[32];
	char c_ssfx_ao[32];
	char c_ssfx_pom_refine[32];
	char c_ssfx_terrain_pom_refine[32];
	char c_ssfx_sss_dir_quality[32];
	char c_ssfx_sss_omni_quality[32];
	char c_shader_bus[32];

	auto pushDef = [&](const char* k, const char* v)
	{
		if (def_it < 126)
		{
			defines[def_it].Name = k;
			defines[def_it].Definition = v;
			++def_it;
		}
	};

	for (u32 i = 0; i < m_ShaderOptions.size(); ++i)
		pushDef(m_ShaderOptions[i].Name, m_ShaderOptions[i].Definition);

	const int skinning = Engine.External.GetSkinningMode();

	xr_sprintf(c_smapsize, "%04d", u32(o.smapsize ? o.smapsize : 2048));
	pushDef("SMAP_size", c_smapsize);

	if (o.fp16_filter) pushDef("FP16_FILTER", "1");
	if (o.fp16_blend)  pushDef("FP16_BLEND", "1");
	if (o.HW_smap)     pushDef("USE_HWSMAP", "1");
	if (o.HW_smap_PCF) pushDef("USE_HWSMAP_PCF", "1");
	if (o.HW_smap_FETCH4) pushDef("USE_FETCH4", "1");
	if (o.sjitter)     pushDef("USE_SJITTER", "1");

	pushDef("USE_BRANCHING", "1");
	pushDef("USE_VTF", "1");
	if (HW.Caps.id_vendor == 0x1002) pushDef("INT_RENDER_AMD", "1");
	if (HW.Caps.id_vendor == 0x10DE) pushDef("INT_RENDER_NVIDIA", "1");
	if (o.dx10_sm4_1) pushDef("SM_4_1", "1");
	pushDef("SM_5", "1");
	pushDef("SSFX_MODEXE", "1");

	if (o.Tshadows) pushDef("USE_TSHADOWS", "1");
	if (ps_r2_anomaly_flags.test(R2_AN_FLAG_MBLUR)) pushDef("USE_MBLUR", "1");
	if (o.sunfilter) pushDef("USE_SUNFILTER", "1");
	if (o.sunstatic) pushDef("USE_R2_STATIC_SUN", "1");
	if (o.forceskinw) pushDef("SKIN_COLOR", "1");
	if (o.ssao_blur_on) pushDef("USE_SSAO_BLUR", "1");
	if (o.ssao_hdao)
	{
		pushDef("HDAO", "1");
	}
	else if (o.ssao_hbao)
	{
		pushDef("SSAO_OPT_DATA", o.ssao_half_data ? "2" : "1");
		if (o.hbao_vectorized)
			pushDef("VECTORIZED_CODE", "1");
		pushDef("USE_HBAO", "1");
	}

	if (skinning < 0)      pushDef("SKIN_NONE", "1");
	else if (skinning == 0) pushDef("SKIN_0", "1");
	else if (skinning == 1) pushDef("SKIN_1", "1");
	else if (skinning == 2) pushDef("SKIN_2", "1");
	else if (skinning == 3) pushDef("SKIN_3", "1");
	else if (skinning == 4) pushDef("SKIN_4", "1");

	if (o.advancedpp && ps_r2_ls_flags.test(R2FLAG_SOFT_WATER)) pushDef("USE_SOFT_WATER", "1");
	if (o.advancedpp && ps_r2_ls_flags.test(R2FLAG_SOFT_PARTICLES)) pushDef("USE_SOFT_PARTICLES", "1");
	if (o.advancedpp && ps_r2_ls_flags.test(R2FLAG_DOF)) pushDef("USE_DOF", "1");
	if (o.advancedpp && ps_sunshafts_mode)
	{
		xr_sprintf(c_sun_shafts, "%d", ps_r_sun_shafts);
		pushDef("SUN_SHAFTS_QUALITY", c_sun_shafts);
	}
	if (o.advancedpp && ps_r_ssao)
	{
		xr_sprintf(c_ssao, "%d", ps_r_ssao);
		pushDef("SSAO_QUALITY", c_ssao);
	}
	if (o.advancedpp && ps_r_sun_quality)
	{
		xr_sprintf(c_sun_quality, "%d", ps_r_sun_quality);
		pushDef("SUN_QUALITY", c_sun_quality);
	}
	if (o.advancedpp && ps_r2_ls_flags.test(R2FLAG_STEEP_PARALLAX)) pushDef("ALLOW_STEEPPARALLAX", "1");
	if (ps_r2_anomaly_flags.test(R2_AN_FLAG_WATER_REFLECTIONS)) pushDef("USE_REFLECTIONS", "1");
	if (ps_smaa_quality)
	{
		xr_sprintf(c_smaa_quality, "%d", ps_smaa_quality);
		pushDef("SMAA_QUALITY", c_smaa_quality);
	}

	if (ps_ssfx_rain_1.w > 0)
	{
		xr_sprintf(c_rain_quality, "%d", u8(ps_ssfx_rain_1.w));
		pushDef("SSFX_RAIN_QUALITY", c_rain_quality);
	}
	if (ps_ssfx_grass_interactive.y > 0)
	{
		xr_sprintf(c_inter_grass, "%d", u8(ps_ssfx_grass_interactive.y));
		pushDef("SSFX_INT_GRASS", c_inter_grass);
	}

	xr_sprintf(c_ssr_quality, "%d", u8(std::min(std::max(ps_ssfx_ssr_quality, 0), 5)));
	pushDef("SSFX_SSR_QUALITY", c_ssr_quality);

	xr_sprintf(c_ssfx_water, "%d", u8(std::min(std::max(ps_ssfx_water_quality.x, 0.0f), 4.0f)));
	pushDef("SSFX_WATER_QUALITY", c_ssfx_water);

	const float minWaterParallax = o.ssfx_water_waves_build ? 1.0f : 0.0f;
	xr_sprintf(c_ssfx_water_parallax, "%d", u8(std::min(std::max(ps_ssfx_water_quality.y, minWaterParallax), 3.0f)));
	pushDef("SSFX_WATER_PARALLAX", c_ssfx_water_parallax);

	xr_sprintf(c_ssfx_il, "%d", u8(std::min(std::max(ps_ssfx_il_quality, 0), 64)));
	pushDef("SSFX_IL_QUALITY", c_ssfx_il);

	xr_sprintf(c_ssfx_ao, "%d", u8(std::min(std::max(ps_ssfx_ao_quality, 2), 8)));
	pushDef("SSFX_AO_QUALITY", c_ssfx_ao);

	xr_sprintf(c_ssfx_pom_refine, "%d", u8(std::min(std::max(ps_ssfx_pom_refine, 0), 1)));
	pushDef("SSFX_POM_REFINE", c_ssfx_pom_refine);

	xr_sprintf(c_ssfx_terrain_pom_refine, "%d", u8(std::min(std::max(ps_ssfx_terrain_pom_refine, 0), 1)));
	pushDef("SSFX_TERRA_POM_REFINE", c_ssfx_terrain_pom_refine);

	xr_sprintf(c_ssfx_sss_dir_quality, "%d", u8(std::min(std::max(int(ps_ssfx_sss_quality.x), 1), 24)));
	pushDef("SSFX_SSS_DIR_QUALITY", c_ssfx_sss_dir_quality);

	xr_sprintf(c_ssfx_sss_omni_quality, "%d", u8(std::min(std::max(int(ps_ssfx_sss_quality.y), 1), 12)));
	pushDef("SSFX_SSS_OMNI_QUALITY", c_ssfx_sss_omni_quality);

	if (ps_r__detail_instancing) pushDef("DETAILS_INSTANCING", "1");
	if (o.ssfx_core) pushDef("DT_HAS_SSS_CORE", "1");
	if (o.ssfx_mv_header) pushDef("DT_HAS_MV_HEADER", "1");
	if (o.ssfx_motionvectors) pushDef("DT_HAS_SSS_MV", "1");
	if (o.ssfx_sss_extra) pushDef("DT_HAS_SSS_EXTRA", "1");

	xr_sprintf(c_shader_bus, "%d", ShaderBus::version());
	pushDef("SHADER_BUS", c_shader_bus);

	// Terminate defines array
	defines[def_it] = { nullptr, nullptr };

	// Upgrade legacy targets to SM 5.0
	if (pTarget && 0 == xr_strcmp(pFunctionName, "main"))
	{
		switch (pTarget[0])
		{
		case 'v': pTarget = "vs_5_0"; break;
		case 'p': pTarget = "ps_5_0"; break;
		case 'g': pTarget = "gs_5_0"; break;
		case 'h': pTarget = "hs_5_0"; break;
		case 'd': pTarget = "ds_5_0"; break;
		case 'c': pTarget = "cs_5_0"; break;
		default: break;
		}
	}

	// DX12 strict VS->PS signature linkage compatibility:
	// Some mod water vertex shaders declare `float3 position_w : TEXCOORD2` while the paired PS
	// declares `float4 position_w : TEXCOORD2`. DX11 allows wider PS input masks, whereas DX12
	// rejects PSO creation (ID=662). Promoting the VS output to float4 satisfies both float3 and float4 PS inputs.
	std::string patchedSrc;
	if (name && _stricmp(name, "ssfx_water") == 0 && pTarget && pTarget[0] == 'v' && pSrcData && SrcDataLen > 0)
	{
		patchedSrc.assign(reinterpret_cast<const char*>(pSrcData), SrcDataLen);
		bool modified = false;
		const size_t declPos = patchedSrc.find("position_w");
		if (declPos != std::string::npos)
		{
			const size_t lineStart = patchedSrc.rfind('\n', declPos);
			const size_t searchFrom = (lineStart == std::string::npos) ? 0 : (lineStart + 1);
			const size_t f3Pos = patchedSrc.find("float3", searchFrom);
			if (f3Pos != std::string::npos && f3Pos < declPos)
			{
				patchedSrc.replace(f3Pos, 6, "float4");
				modified = true;
			}
		}
		if (modified)
		{
			size_t assignPos = 0;
			const char* kFrom = "o.position_w = P.xyz;";
			const char* kTo   = "o.position_w = float4(P.xyz, 1.0);";
			while ((assignPos = patchedSrc.find(kFrom, assignPos)) != std::string::npos)
			{
				patchedSrc.replace(assignPos, strlen(kFrom), kTo);
				assignPos += strlen(kTo);
			}
			pSrcData = reinterpret_cast<DWORD const*>(patchedSrc.data());
			SrcDataLen = static_cast<UINT>(patchedSrc.size());
		}
	}

	// Use unified DX12 shader cache (shaders_cache\dx12_cache.bin + manifest for parallel TBB pre-warm)
	const DWORD strictFlags = Flags | D3DCOMPILE_PACK_MATRIX_ROW_MAJOR | D3DCOMPILE_OPTIMIZATION_LEVEL3;
	if (ps_r4_shader_cache && !r__shader_debug)
	{
		std::vector<u8> bytecode;
		ID3DBlob* pErrorBuf = nullptr;
		const HRESULT hrCache = CDX11ShaderCache::Instance().CompileOrLoadFromSource(
			name,
			pSrcData,
			SrcDataLen,
			pFunctionName,
			pTarget,
			defines,
			strictFlags,
			ComputeShaderSettingsSignature(),
			true,
			bytecode,
			&pErrorBuf);
		if (SUCCEEDED(hrCache) && !bytecode.empty())
		{
			_RELEASE(pErrorBuf);
			return PopulateShaderResult(name, pTarget, bytecode.data(), bytecode.size(), result);
		}
		Msg("! [DX12] FXC compile FAILED for '%s' (%s/%s): hr=0x%08X",
			name ? name : "?", pTarget ? pTarget : "?", pFunctionName ? pFunctionName : "?", hrCache);
		if (pErrorBuf && pErrorBuf->GetBufferSize() > 0)
			Msg("! [DX12]   %s", static_cast<const char*>(pErrorBuf->GetBufferPointer()));
		_RELEASE(pErrorBuf);
		return hrCache;
	}

	CR5ShaderIncluder includer;
	Microsoft::WRL::ComPtr<ID3DBlob> codeBlob;
	Microsoft::WRL::ComPtr<ID3DBlob> errBlob;

	// Compile strict SM 5.0 first (avoids DX9 semantic aliasing like POSITION0 vs SV_Position in 3DSS scopes);
	// fall back to D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY only for legacy DX9-syntax shaders.
	HRESULT hr = D3DCompile(
		pSrcData,
		SrcDataLen,
		name,
		defines,
		&includer,
		pFunctionName,
		pTarget,
		strictFlags,
		0,
		&codeBlob,
		&errBlob);

	if (FAILED(hr) || !codeBlob)
	{
		Microsoft::WRL::ComPtr<ID3DBlob> compatCode, compatErr;
		const HRESULT hrCompat = D3DCompile(
			pSrcData,
			SrcDataLen,
			name,
			defines,
			&includer,
			pFunctionName,
			pTarget,
			strictFlags | D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY,
			0,
			&compatCode,
			&compatErr);
		if (SUCCEEDED(hrCompat) && compatCode)
		{
			hr = hrCompat;
			codeBlob = compatCode;
			errBlob = compatErr;
		}
	}

	if (FAILED(hr) || !codeBlob)
	{
		Msg("! [DX12] FXC compile FAILED for '%s' (%s/%s): hr=0x%08X",
			name ? name : "?", pTarget ? pTarget : "?", pFunctionName ? pFunctionName : "?", hr);
		if (errBlob && errBlob->GetBufferSize() > 0)
			Msg("! [DX12]   %s", static_cast<const char*>(errBlob->GetBufferPointer()));
		return hr;
	}

	return PopulateShaderResult(name, pTarget, codeBlob->GetBufferPointer(), codeBlob->GetBufferSize(), result);
}

u64 CRender::ComputeShaderSettingsSignature() const
{
	auto mix = [](u64 h, u64 v) -> u64
	{
		h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
		h *= 0xBF58476D1CE4E5B9ull;
		return h ^ (h >> 31);
	};

	u64 h = 0xCBF29CE484222325ull;
	h = mix(h, 0x44583132ull); // 'DX12'
	h = mix(h, u64(ShaderBus::version()));
	h = mix(h, u64(o.smapsize) | (u64(o.sunstatic) << 16) | (u64(o.forceskinw) << 17) |
	           (u64(o.advancedpp) << 18) | (u64(o.volumetricfog) << 19) | (u64(o.HW_smap) << 23) | (u64(o.HW_smap_PCF) << 24) |
	           (u64(o.ssao_blur_on) << 25) | (u64(o.ssao_opt_data) << 26) | (u64(o.ssao_half_data) << 27) |
	           (u64(o.ssao_hbao) << 28) | (u64(o.ssao_hdao) << 29) | (u64(o.hbao_vectorized) << 30));
	h = mix(h, u64(ps_r_sun_quality) | (u64(ps_r_ssao) << 8) | (u64(ps_r_sun_shafts) << 16) |
	           (u64(ps_sunshafts_mode) << 24) | (u64(ps_smaa_quality) << 32));
	h = mix(h, u64(ps_r2_ls_flags.get()));
	h = mix(h, u64(ps_r2_ls_flags_ext.get()));
	h = mix(h, u64(ps_r2_anomaly_flags.get()));
	h = mix(h, u64(o.ssfx_core) | (u64(o.ssfx_rain) << 1) | (u64(o.ssfx_blood) << 2) |
	           (u64(o.ssfx_branches) << 3) | (u64(o.ssfx_hud_raindrops) << 4) | (u64(o.ssfx_ssr) << 5) |
	           (u64(o.ssfx_terrain) << 6) | (u64(o.ssfx_volumetric) << 7) | (u64(o.ssfx_water) << 8) |
	           (u64(o.ssfx_ao) << 9) | (u64(o.ssfx_il) << 10) | (u64(o.ssfx_sss) << 11) |
	           (u64(o.ssfx_bloom) << 12) | (u64(o.ssfx_taa) << 13) | (u64(o.ssfx_fog) << 14) |
	           (u64(o.ssfx_motionblur) << 15) | (u64(o.ssfx_motionvectors) << 16) | (u64(o.ssfx_glass) << 17) |
	           (u64(o.ssfx_special_pos) << 18) | (u64(o.ssfx_terrain_build) << 19) |
	           (u64(o.ssfx_rain_ripples) << 20) | (u64(o.ssfx_water_waves_build) << 21) |
	           (u64(o.ssfx_ice) << 22) | (u64(o.ssfx_mv_header) << 23) | (u64(o.ssfx_sss_extra) << 24));
	return h;
}
