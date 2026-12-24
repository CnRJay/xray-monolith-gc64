#include "stdafx.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/tss.h"
#include "../xrRender/blenders/Blender.h"
#include "../xrRender/blenders/Blender_Recorder.h"
#include "../xrRender/ShaderResourceTraits.h"
#include "dx12_buffer_utils.h"
#include "dx12_cbuffer_compat.h"
#include "../../xrEngine/shader_bus.h"

void fix_texture_name(LPSTR fn);
bool g_dt_compiling_grass_blend = false;
bool g_dt_suppress_instancing_redirect = false;
extern int ps_r__detail_instancing;

namespace
{
	template <class T>
	BOOL reclaim(xr_vector<T*>& vec, const T* ptr)
	{
		for (auto it = vec.begin(); it != vec.end(); ++it)
		{
			if (*it == ptr)
			{
				vec.erase(it);
				return TRUE;
			}
		}
		return FALSE;
	}

	// Build a standard D3DVERTEXELEMENT9 declaration from a legacy D3DFVF mask (zero D3DX9 dependency)
	void BuildDeclFromFVF(u32 FVF, xr_vector<D3DVERTEXELEMENT9>& out)
	{
		out.clear();
		WORD offset = 0;

		auto push = [&](BYTE type, BYTE usage, BYTE usageIdx, WORD sizeBytes)
		{
			D3DVERTEXELEMENT9 e{};
			e.Stream = 0;
			e.Offset = offset;
			e.Type = type;
			e.Method = D3DDECLMETHOD_DEFAULT;
			e.Usage = usage;
			e.UsageIndex = usageIdx;
			out.push_back(e);
			offset += sizeBytes;
		};

		const u32 posMask = FVF & D3DFVF_POSITION_MASK;
		if (posMask == D3DFVF_XYZ)
			push(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
		else if (posMask == D3DFVF_XYZRHW)
			push(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16);
		else if (posMask == D3DFVF_XYZW)
			push(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16);

		if (FVF & D3DFVF_NORMAL)
			push(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
		if (FVF & D3DFVF_PSIZE)
			push(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE, 0, 4);
		if (FVF & D3DFVF_DIFFUSE)
			push(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
		if (FVF & D3DFVF_SPECULAR)
			push(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);

		const u32 texCount = (FVF & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
		for (u32 i = 0; i < texCount; ++i)
		{
			const u32 coordSizeBits = (FVF >> (16 + i * 2)) & 0x3;
			BYTE type = D3DDECLTYPE_FLOAT2;
			WORD bytes = 8;
			switch (coordSizeBits)
			{
			case D3DFVF_TEXTUREFORMAT1: type = D3DDECLTYPE_FLOAT1; bytes = 4;  break;
			case D3DFVF_TEXTUREFORMAT2: type = D3DDECLTYPE_FLOAT2; bytes = 8;  break;
			case D3DFVF_TEXTUREFORMAT3: type = D3DDECLTYPE_FLOAT3; bytes = 12; break;
			case D3DFVF_TEXTUREFORMAT4: type = D3DDECLTYPE_FLOAT4; bytes = 16; break;
			}
			push(type, D3DDECLUSAGE_TEXCOORD, static_cast<BYTE>(i), bytes);
		}

		D3DVERTEXELEMENT9 end = D3DDECL_END();
		out.push_back(end);
	}

	u32 ComputeDeclStride(const D3DVERTEXELEMENT9* decl)
	{
		if (!decl) return 0;
		u32 maxEnd = 0;
		for (u32 i = 0; i < MAXD3DDECLLENGTH; ++i)
		{
			if (decl[i].Stream == 0xFF || decl[i].Type == D3DDECLTYPE_UNUSED)
				break;
			u32 elemSize = 0;
			switch (decl[i].Type)
			{
			case D3DDECLTYPE_FLOAT1:    elemSize = 4;  break;
			case D3DDECLTYPE_FLOAT2:    elemSize = 8;  break;
			case D3DDECLTYPE_FLOAT3:    elemSize = 12; break;
			case D3DDECLTYPE_FLOAT4:    elemSize = 16; break;
			case D3DDECLTYPE_D3DCOLOR:  elemSize = 4;  break;
			case D3DDECLTYPE_UBYTE4:    elemSize = 4;  break;
			case D3DDECLTYPE_SHORT2:    elemSize = 4;  break;
			case D3DDECLTYPE_SHORT4:    elemSize = 8;  break;
			case D3DDECLTYPE_UBYTE4N:   elemSize = 4;  break;
			case D3DDECLTYPE_SHORT2N:   elemSize = 4;  break;
			case D3DDECLTYPE_SHORT4N:   elemSize = 8;  break;
			case D3DDECLTYPE_USHORT2N:  elemSize = 4;  break;
			case D3DDECLTYPE_USHORT4N:  elemSize = 8;  break;
			case D3DDECLTYPE_UDEC3:     elemSize = 4;  break;
			case D3DDECLTYPE_DEC3N:     elemSize = 4;  break;
			case D3DDECLTYPE_FLOAT16_2: elemSize = 4;  break;
			case D3DDECLTYPE_FLOAT16_4: elemSize = 8;  break;
			default:                    elemSize = 4;  break;
			}
			const u32 end = decl[i].Offset + elemSize;
			if (end > maxEnd) maxEnd = end;
		}
		return maxEnd;
	}

	u32 GetDeclLength(const D3DVERTEXELEMENT9* decl)
	{
		if (!decl) return 0;
		u32 n = 0;
		while (n < MAXD3DDECLLENGTH && decl[n].Stream != 0xFF && decl[n].Type != D3DDECLTYPE_UNUSED)
			++n;
		return n;
	}
}

// ============================================================================
// HS / DS / CS Creation (via ShaderResourceTraits.h)
// ============================================================================

SHS* CResourceManager::_CreateHS(LPCSTR Name) { return CreateShader<SHS>(Name); }
void CResourceManager::_DeleteHS(const SHS* HS) { DestroyShader(HS); }
SDS* CResourceManager::_CreateDS(LPCSTR Name) { return CreateShader<SDS>(Name); }
void CResourceManager::_DeleteDS(const SDS* DS) { DestroyShader(DS); }
SCS* CResourceManager::_CreateCS(LPCSTR Name) { return CreateShader<SCS>(Name); }
void CResourceManager::_DeleteCS(const SCS* CS) { DestroyShader(CS); }

// ============================================================================
// SState
// ============================================================================

SState* CResourceManager::_CreateState(SimulatorStates& state_code)
{
	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < v_states.size(); ++it)
	{
		if (v_states[it]->state_code.equal(state_code))
			return v_states[it];
	}

	SState* s = xr_new<SState>();
	s->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	s->state = ID3DState::Create(state_code);
	s->state_code = state_code;
	const bool blend = state_code.get_RS(D3DRS_ALPHABLENDENABLE, FALSE) != FALSE;
	const u32 dst = state_code.get_RS(D3DRS_DESTBLEND, D3DBLEND_ZERO);
	s->bus_additive = blend && dst == D3DBLEND_ONE;
	const u32 src = state_code.get_RS(D3DRS_SRCBLEND, D3DBLEND_ONE);
	if (s->bus_additive && src == D3DBLEND_ONE)
		s->bus_add_source = SState::bus_add_one;
	else if (s->bus_additive && src == D3DBLEND_SRCALPHA)
		s->bus_add_source = SState::bus_add_alpha;
	s->bus_alpha_blend = blend && dst == D3DBLEND_INVSRCALPHA;
	s->bus_zwrite = state_code.get_RS(D3DRS_ZENABLE, TRUE) != FALSE
		&& state_code.get_RS(D3DRS_ZFUNC, D3DCMP_LESSEQUAL) != D3DCMP_ALWAYS
		&& state_code.get_RS(D3DRS_ZWRITEENABLE, TRUE) != FALSE;
	v_states.push_back(s);
	return s;
}

void CResourceManager::_DeleteState(const SState* state)
{
	if (0 == (state->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_states, state);
}

// ============================================================================
// SPass
// ============================================================================

SPass* CResourceManager::_CreatePass(const SPass& proto)
{
	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < v_passes.size(); ++it)
	{
		if (v_passes[it]->equal(proto))
			return v_passes[it];
	}

	SPass* P = xr_new<SPass>();
	P->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	P->state = proto.state;
	P->ps = proto.ps;
	P->bus_aref = proto.ps._get() && strstr(proto.ps->cName.c_str(), "_aref");
	P->vs = proto.vs;
	P->gs = proto.gs;
	P->hs = proto.hs;
	P->ds = proto.ds;
	P->cs = proto.cs;
	P->constants = proto.constants;
	P->T = proto.T;
	P->C = proto.C;
	if (P->constants._get())
	{
		for (const ref_constant& C : P->constants->table)
			if (C->type == RC_dx10texture && 0 == strncmp(C->name.c_str(), "bus_engine_", 11))
				ShaderBus::count_pass_texture(C->name.c_str(), true);
	}
	v_passes.push_back(P);
	return P;
}

void CResourceManager::_DeletePass(const SPass* P)
{
	if (0 == (P->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	if (P->constants._get())
	{
		for (const ref_constant& C : P->constants->table)
			if (C->type == RC_dx10texture && 0 == strncmp(C->name.c_str(), "bus_engine_", 11))
				ShaderBus::count_pass_texture(C->name.c_str(), false);
	}
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_passes, P);
}

// ============================================================================
// SVS / SPS / SGS
// ============================================================================

SVS* CResourceManager::_CreateVS(LPCSTR _name)
{
	xrCriticalSectionGuard guard(creationGuard);
	// Automatically route detail/grass vertex shaders to engine-bundled 32-byte GPU instancing shaders
	// when r__detail_instancing is enabled so SSS / Atmospherics / custom details_* mods work without a separate patch mod.
	if (ps_r__detail_instancing && !g_dt_suppress_instancing_redirect && _name && 0 != stricmp(_name, "null"))
	{
		string_path fn, rel;
		if (0 == stricmp(_name, "deffer_detail_w_flat"))
		{
			strconcat(sizeof(rel), rel, ::Render->getShaderPath(), "dt_inst_detail_w.vs");
			if (FS.exist(fn, "$game_shaders$", rel))
				_name = "dt_inst_detail_w";
		}
		else if (0 == stricmp(_name, "deffer_detail_s_flat"))
		{
			strconcat(sizeof(rel), rel, ::Render->getShaderPath(), "dt_inst_detail_s.vs");
			if (FS.exist(fn, "$game_shaders$", rel))
				_name = "dt_inst_detail_s";
		}
		else if ((0 == stricmp(_name, "deffer_grass") ||
		          0 == stricmp(_name, "deffer_grass_lod") ||
		          0 == stricmp(_name, "deffer_intancing_grass") ||
		          g_dt_compiling_grass_blend) &&
		         0 != stricmp(_name, "dt_inst_grass_shadow"))
		{
			strconcat(sizeof(rel), rel, ::Render->getShaderPath(), "dt_inst_grass.vs");
			if (FS.exist(fn, "$game_shaders$", rel))
				_name = "dt_inst_grass";
		}
	}

	const int skinning = Engine.External.GetSkinningMode();
	string_path name;
	if (skinning >= 0 && 0 != stricmp(_name, "null"))
		xr_sprintf(name, "%s_%d", _name, skinning);
	else
		xr_strcpy(name, _name);

	auto I = m_vs.find(name);
	if (I != m_vs.end())
		return I->second;

	SVS* _vs = xr_new<SVS>();
	_vs->skinning = skinning;
	_vs->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	m_vs.insert(mk_pair(_vs->set_name(name), _vs));

	if (0 == stricmp(_name, "null"))
		return _vs;

	string_path shName;
	const char* pchr = strchr(_name, '(');
	const ptrdiff_t strSize = pchr ? (pchr - _name) : static_cast<ptrdiff_t>(xr_strlen(_name));
	strncpy_s(shName, _name, strSize);
	shName[strSize] = 0;

	string_path cname;
	strconcat(sizeof(cname), cname, ::Render->getShaderPath(), shName, ".vs");
	FS.update_path(cname, "$game_shaders$", cname);

	IReader* file = FS.r_open(cname);
	if (!file)
	{
		Msg("! [DX12] Missing vertex shader '%s' (%s)", _name, cname);
		return _vs;
	}

	const u32 fileSize = file->length();
	xr_vector<char> srcBuf(fileSize + 1);
	CopyMemory(srcBuf.data(), file->pointer(), fileSize);
	srcBuf[fileSize] = '\0';
	FS.r_close(file);

	LPCSTR c_entry = "main";
	if (strstr(srcBuf.data(), "main_vs_1_1")) c_entry = "main_vs_1_1";
	if (strstr(srcBuf.data(), "main_vs_2_0")) c_entry = "main_vs_2_0";

	void* resPtr = _vs;
	const HRESULT hr = ::Render->shader_compile(name, reinterpret_cast<const DWORD*>(srcBuf.data()),
		fileSize, c_entry, "vs_5_0", D3D10_SHADER_PACK_MATRIX_ROW_MAJOR, resPtr);

	if (FAILED(hr))
		Msg("! [DX12] Failed compiling VS '%s' (hr=0x%08X)", name, hr);

	return _vs;
}

void CResourceManager::_DeleteVS(const SVS* vs)
{
	if (0 == (vs->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_vs.find(const_cast<LPSTR>(*vs->cName));
	if (I != m_vs.end()) m_vs.erase(I);
}

SPS* CResourceManager::_CreatePS(LPCSTR _name)
{
	xrCriticalSectionGuard guard(creationGuard);
	string_path name;
	xr_strcpy(name, _name);

	auto I = m_ps.find(name);
	if (I != m_ps.end())
		return I->second;

	SPS* _ps = xr_new<SPS>();
	_ps->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	m_ps.insert(mk_pair(_ps->set_name(name), _ps));

	if (0 == stricmp(_name, "null"))
	{
		_ps->ps = nullptr;
		return _ps;
	}

	string_path shName;
	const char* pchr = strchr(_name, '(');
	const ptrdiff_t strSize = pchr ? (pchr - _name) : static_cast<ptrdiff_t>(xr_strlen(_name));
	strncpy_s(shName, _name, strSize);
	shName[strSize] = 0;

	string_path cname;
	strconcat(sizeof(cname), cname, ::Render->getShaderPath(), shName, ".ps");
	FS.update_path(cname, "$game_shaders$", cname);

	IReader* file = FS.r_open(cname);
	if (!file)
	{
		Msg("! [DX12] Missing pixel shader '%s' (%s)", _name, cname);
		return _ps;
	}

	const u32 fileSize = file->length();
	xr_vector<char> srcBuf(fileSize + 1);
	CopyMemory(srcBuf.data(), file->pointer(), fileSize);
	srcBuf[fileSize] = '\0';
	FS.r_close(file);

	LPCSTR c_entry = "main";
	if (strstr(srcBuf.data(), "main_ps_1_1")) c_entry = "main_ps_1_1";
	if (strstr(srcBuf.data(), "main_ps_1_2")) c_entry = "main_ps_1_2";
	if (strstr(srcBuf.data(), "main_ps_1_3")) c_entry = "main_ps_1_3";
	if (strstr(srcBuf.data(), "main_ps_1_4")) c_entry = "main_ps_1_4";
	if (strstr(srcBuf.data(), "main_ps_2_0")) c_entry = "main_ps_2_0";

	void* resPtr = _ps;
	const HRESULT hr = ::Render->shader_compile(name, reinterpret_cast<const DWORD*>(srcBuf.data()),
		fileSize, c_entry, "ps_5_0", D3D10_SHADER_PACK_MATRIX_ROW_MAJOR, resPtr);

	if (FAILED(hr))
		Msg("! [DX12] Failed compiling PS '%s' (hr=0x%08X)", name, hr);

	return _ps;
}

void CResourceManager::_DeletePS(const SPS* ps)
{
	if (0 == (ps->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_ps.find(const_cast<LPSTR>(*ps->cName));
	if (I != m_ps.end()) m_ps.erase(I);
}

SGS* CResourceManager::_CreateGS(LPCSTR name)
{
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_gs.find(const_cast<LPSTR>(name));
	if (I != m_gs.end())
		return I->second;

	SGS* _gs = xr_new<SGS>();
	_gs->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	m_gs.insert(mk_pair(_gs->set_name(name), _gs));

	if (0 == stricmp(name, "null"))
	{
		_gs->gs = nullptr;
		return _gs;
	}

	string_path cname;
	strconcat(sizeof(cname), cname, ::Render->getShaderPath(), name, ".gs");
	FS.update_path(cname, "$game_shaders$", cname);

	IReader* file = FS.r_open(cname);
	if (!file)
	{
		Msg("! [DX12] Missing geometry shader '%s' (%s)", name, cname);
		return _gs;
	}

	void* resPtr = _gs;
	const HRESULT hr = ::Render->shader_compile(name, reinterpret_cast<const DWORD*>(file->pointer()),
		file->length(), "main", "gs_5_0", D3D10_SHADER_PACK_MATRIX_ROW_MAJOR, resPtr);
	FS.r_close(file);

	if (FAILED(hr))
		Msg("! [DX12] Failed compiling GS '%s' (hr=0x%08X)", name, hr);

	return _gs;
}

void CResourceManager::_DeleteGS(const SGS* gs)
{
	if (0 == (gs->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_gs.find(const_cast<LPSTR>(*gs->cName));
	if (I != m_gs.end()) m_gs.erase(I);
}

// ============================================================================
// R_constant_table / dx10ConstantBuffer / SInputSignature
// ============================================================================

R_constant_table* CResourceManager::_CreateConstantTable(R_constant_table& C)
{
	if (C.empty()) return nullptr;
	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < v_constant_tables.size(); ++it)
	{
		if (v_constant_tables[it]->equal(C))
			return v_constant_tables[it];
	}
	v_constant_tables.push_back(xr_new<R_constant_table>(C));
	v_constant_tables.back()->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	return v_constant_tables.back();
}

void CResourceManager::_DeleteConstantTable(const R_constant_table* C)
{
	if (0 == (C->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_constant_tables, C);
}

dx10ConstantBuffer* CResourceManager::_CreateConstantBuffer(ID3DShaderReflectionConstantBuffer* pTable)
{
	VERIFY(pTable);
	xrCriticalSectionGuard guard(creationGuard);
	dx10ConstantBuffer* pTempBuffer = xr_new<dx10ConstantBuffer>(pTable);
	for (u32 it = 0; it < v_constant_buffer.size(); ++it)
	{
		dx10ConstantBuffer* buf = v_constant_buffer[it];
		if (pTempBuffer->Similar(*buf))
		{
			xr_delete(pTempBuffer);
			return buf;
		}
	}
	pTempBuffer->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	v_constant_buffer.push_back(pTempBuffer);
	return pTempBuffer;
}

void CResourceManager::_DeleteConstantBuffer(const dx10ConstantBuffer* pBuffer)
{
	if (0 == (pBuffer->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_constant_buffer, pBuffer);
}

SInputSignature* CResourceManager::_CreateInputSignature(ID3DBlob* pBlob)
{
	VERIFY(pBlob);
	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < v_input_signature.size(); ++it)
	{
		if (pBlob->GetBufferSize() == v_input_signature[it]->signature->GetBufferSize() &&
			0 == memcmp(pBlob->GetBufferPointer(), v_input_signature[it]->signature->GetBufferPointer(), pBlob->GetBufferSize()))
		{
			return v_input_signature[it];
		}
	}
	SInputSignature* pSign = xr_new<SInputSignature>(pBlob);
	pSign->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	v_input_signature.push_back(pSign);
	return pSign;
}

void CResourceManager::_DeleteInputSignature(const SInputSignature* pSignature)
{
	if (0 == (pSignature->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_input_signature, pSignature);
}

// ============================================================================
// CRT / CTexture / CMatrix / CConstant
// ============================================================================

CRT* CResourceManager::_CreateRT(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount, bool useUAV, bool mips)
{
	R_ASSERT(Name && Name[0] && w && h);
	xrCriticalSectionGuard guard(creationGuard);

	string_path name;
	xr_strcpy(name, Name);

	auto I = m_rtargets.find(name);
	if (I != m_rtargets.end())
		return I->second;

	CRT* RT = xr_new<CRT>();
	RT->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	m_rtargets.insert(mk_pair(RT->set_name(name), RT));
	if (Device.b_is_Ready)
		RT->create(name, w, h, f, SampleCount, useUAV, mips);
	return RT;
}

void CResourceManager::_DeleteRT(const CRT* RT)
{
	if (0 == (RT->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_rtargets.find(const_cast<LPSTR>(*RT->cName));
	if (I != m_rtargets.end()) m_rtargets.erase(I);
}

CTexture* CResourceManager::_CreateTexture(LPCSTR _Name)
{
	if (!_Name || !_Name[0])
		return nullptr;

	xrCriticalSectionGuard guard(creationGuard);
	string_path Name;
	xr_strcpy(Name, _Name);
	fix_texture_name(Name);

	auto I = m_textures.find(Name);
	if (I != m_textures.end())
		return I->second;

	CTexture* T = xr_new<CTexture>();
	T->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	m_textures.insert(mk_pair(T->set_name(Name), T));
	T->Preload();
	if (Device.b_is_Ready && !bDeferredLoad)
		T->Load();
	return T;
}

CTexture* CResourceManager::_FindTexture(LPCSTR _Name)
{
	if (!_Name || !_Name[0]) return nullptr;
	xrCriticalSectionGuard guard(creationGuard);
	string_path Name;
	xr_strcpy(Name, _Name);
	fix_texture_name(Name);
	auto I = m_textures.find(Name);
	return (I != m_textures.end()) ? I->second : nullptr;
}

void CResourceManager::_DeleteTexture(const CTexture* T)
{
	if (0 == (T->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_textures.find(const_cast<LPSTR>(*T->cName));
	if (I != m_textures.end()) m_textures.erase(I);
}

CMatrix* CResourceManager::_CreateMatrix(LPCSTR Name)
{
	R_ASSERT(Name && Name[0]);
	if (0 == stricmp(Name, "$null")) return nullptr;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_matrices.find(const_cast<LPSTR>(Name));
	if (I != m_matrices.end()) return I->second;

	CMatrix* M = xr_new<CMatrix>();
	M->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	M->dwReference = 1;
	m_matrices.insert(mk_pair(M->set_name(Name), M));
	return M;
}

void CResourceManager::_DeleteMatrix(const CMatrix* M)
{
	if (0 == (M->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_matrices.find(const_cast<LPSTR>(*M->cName));
	if (I != m_matrices.end()) m_matrices.erase(I);
}

CConstant* CResourceManager::_CreateConstant(LPCSTR Name)
{
	R_ASSERT(Name && Name[0]);
	if (0 == stricmp(Name, "$null")) return nullptr;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_constants.find(const_cast<LPSTR>(Name));
	if (I != m_constants.end()) return I->second;

	CConstant* C = xr_new<CConstant>();
	C->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	C->dwReference = 1;
	m_constants.insert(mk_pair(C->set_name(Name), C));
	return C;
}

void CResourceManager::_DeleteConstant(const CConstant* C)
{
	if (0 == (C->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	auto I = m_constants.find(const_cast<LPSTR>(*C->cName));
	if (I != m_constants.end()) m_constants.erase(I);
}

// ============================================================================
// SDeclaration / SGeometry / Lists / Elements / Shaders
// ============================================================================

SDeclaration* CResourceManager::_CreateDecl(D3DVERTEXELEMENT9* dcl)
{
	xrCriticalSectionGuard guard(creationGuard);
	const u32 dcl_len = GetDeclLength(dcl) + 1;

	for (u32 it = 0; it < v_declarations.size(); ++it)
	{
		SDeclaration* D = v_declarations[it];
		if (D->dcl_code.size() == dcl_len &&
			0 == memcmp(D->dcl_code.data(), dcl, dcl_len * sizeof(D3DVERTEXELEMENT9)))
		{
			return D;
		}
	}

	SDeclaration* D = xr_new<SDeclaration>();
	D->dcl_code.assign(dcl, dcl + dcl_len);
	D->layout_hash = dx10BufferUtils::ConvertVertexDeclaration(D->dcl_code, D->dx10_dcl_code);
	D->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	v_declarations.push_back(D);
	return D;
}

void CResourceManager::_DeleteDecl(const SDeclaration* dcl)
{
	if (0 == (dcl->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_declarations, dcl);
}

SGeometry* CResourceManager::CreateGeom(D3DVERTEXELEMENT9* decl, ID3DVertexBuffer* vb, ID3DIndexBuffer* ib)
{
	R_ASSERT(decl && vb);
	xrCriticalSectionGuard guard(creationGuard);
	SDeclaration* dcl = _CreateDecl(decl);
	const u32 vb_stride = ComputeDeclStride(decl);

	for (u32 it = 0; it < v_geoms.size(); ++it)
	{
		SGeometry& G = *v_geoms[it];
		if ((G.dcl == dcl) && (G.vb == vb) && (G.ib == ib) && (G.vb_stride == vb_stride))
			return v_geoms[it];
	}

	SGeometry* Geom = xr_new<SGeometry>();
	Geom->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	Geom->dcl = dcl;
	Geom->vb = vb;
	Geom->vb_stride = vb_stride;
	Geom->ib = ib;
	v_geoms.push_back(Geom);
	return Geom;
}

SGeometry* CResourceManager::CreateGeom(u32 FVF, ID3DVertexBuffer* vb, ID3DIndexBuffer* ib)
{
	xr_vector<D3DVERTEXELEMENT9> dcl;
	BuildDeclFromFVF(FVF, dcl);
	return CreateGeom(dcl.data(), vb, ib);
}

void CResourceManager::DeleteGeom(const SGeometry* Geom)
{
	if (0 == (Geom->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(v_geoms, Geom);
}

STextureList* CResourceManager::_CreateTextureList(STextureList& L)
{
	std::sort(L.begin(), L.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < lst_textures.size(); ++it)
	{
		if (lst_textures[it]->equal(L))
			return lst_textures[it];
	}
	STextureList* lst = xr_new<STextureList>();
	lst->_copy(L);
	lst->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	lst_textures.push_back(lst);
	return lst;
}

void CResourceManager::_DeleteTextureList(const STextureList* L)
{
	if (0 == (L->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(lst_textures, L);
}

SMatrixList* CResourceManager::_CreateMatrixList(SMatrixList& L)
{
	BOOL bEmpty = TRUE;
	for (u32 i = 0; i < L.size(); ++i)
		if (L[i]) { bEmpty = FALSE; break; }
	if (bEmpty) return nullptr;

	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < lst_matrices.size(); ++it)
	{
		SMatrixList* base = lst_matrices[it];
		if (L.size() == base->size() && 0 == memcmp(L.begin(), base->begin(), L.size() * sizeof(ref_matrix)))
			return base;
	}
	SMatrixList* lst = xr_new<SMatrixList>();
	lst->_copy(L);
	lst->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	lst_matrices.push_back(lst);
	return lst;
}

void CResourceManager::_DeleteMatrixList(const SMatrixList* L)
{
	if (0 == (L->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(lst_matrices, L);
}

SConstantList* CResourceManager::_CreateConstantList(SConstantList& L)
{
	BOOL bEmpty = TRUE;
	for (u32 i = 0; i < L.size(); ++i)
		if (L[i]) { bEmpty = FALSE; break; }
	if (bEmpty) return nullptr;

	xrCriticalSectionGuard guard(creationGuard);
	for (u32 it = 0; it < lst_constants.size(); ++it)
	{
		SConstantList* base = lst_constants[it];
		if (L.size() == base->size() && 0 == memcmp(L.begin(), base->begin(), L.size() * sizeof(ref_constant_obsolette)))
			return base;
	}
	SConstantList* lst = xr_new<SConstantList>();
	lst->_copy(L);
	lst->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	lst_constants.push_back(lst);
	return lst;
}

void CResourceManager::_DeleteConstantList(const SConstantList* L)
{
	if (0 == (L->dwFlags & xr_resource_flagged::RF_REGISTERED)) return;
	xrCriticalSectionGuard guard(creationGuard);
	reclaim(lst_constants, L);
}
