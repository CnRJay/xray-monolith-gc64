#include "stdafx.h"
#pragma hdrstop

#include "../../xrEngine/Render.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/tss.h"
#include "../xrRender/blenders/Blender.h"
#include "../xrRender/blenders/Blender_Recorder.h"
#pragma warning(push)
#pragma warning(disable : 4512)
#include "../../xrEngine/ai_script_space.h"
#pragma warning(pop)
#include "../../xrEngine/ai_script_lua_extension.h"
#include "luabind/return_reference_to_policy.hpp"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/xrRender_console.h"

using namespace luabind;

namespace
{
	class adopt_dx10options
	{
	public:
		bool _dx10_msaa_alphatest_atoc()
		{
			return (RImplementation.o.dx10_msaa_alphatest == CRender::MSAA_ATEST_DX10_0_ATOC);
		}

		LPCSTR _get_level()
		{
			if (!g_pGameLevel)
				return "";
			const shared_str level_name = g_pGameLevel->name();
			return level_name.c_str() ? level_name.c_str() : "";
		}
	};

	class adopt_dx10sampler
	{
		CBlender_Compile* m_pC;
		u32 m_SI;
	public:
		adopt_dx10sampler(CBlender_Compile* C, u32 SamplerIndex) : m_pC(C), m_SI(SamplerIndex)
		{
			if (u32(-1) == m_SI) m_pC = nullptr;
		}
		adopt_dx10sampler(const adopt_dx10sampler& _C) : m_pC(_C.m_pC), m_SI(_C.m_SI)
		{
			if (u32(-1) == m_SI) m_pC = nullptr;
		}
		adopt_dx10sampler& _clamp()
		{
			if (m_pC) m_pC->i_dx10Address(m_SI, D3DTADDRESS_CLAMP);
			return *this;
		}
	};

#pragma warning(push)
#pragma warning(disable : 4512)
	class adopt_compiler
	{
		CBlender_Compile* C;
		bool& m_bFirstPass;

		void TryEndPass()
		{
			if (!m_bFirstPass) C->r_End();
			m_bFirstPass = false;
		}
	public:
		adopt_compiler(CBlender_Compile* _C, bool& bFirstPass) : C(_C), m_bFirstPass(bFirstPass) { m_bFirstPass = true; }
		adopt_compiler(const adopt_compiler& _C) : C(_C.C), m_bFirstPass(_C.m_bFirstPass) {}

		adopt_compiler& _options(int P, bool S) { C->SetParams(P, S); return *this; }
		adopt_compiler& _o_emissive(bool E) { C->SH->flags.bEmissive = E; return *this; }
		adopt_compiler& _o_scopelense(u32 lenseType) { C->SH->flags.iScopeLense = lenseType; return *this; }
		adopt_compiler& _o_afterupscaling(bool E) { C->SH->flags.bAfterUpscaling = E; return *this; }
		adopt_compiler& _o_distort(bool E) { C->SH->flags.bDistort = E; return *this; }
		adopt_compiler& _o_wmark(bool E) { C->SH->flags.bWmark = E; return *this; }

		adopt_compiler& _pass(LPCSTR vs, LPCSTR ps)
		{
			TryEndPass();
			// DX12 strict stage linkage compatibility: legacy mod l_special scripts pair
			// shadow_direct_model or models_selflight with accum_emissive* (expects p_flat TEXCOORD0).
			if (vs && ps && 0 == strnicmp(ps, "accum_emissive", 14) &&
				(0 == strnicmp(vs, "shadow_direct_model", 19) || 0 == stricmp(vs, "models_selflight")))
				vs = "deffer_model_flat";
			C->r_Pass(vs, ps, true);
			return *this;
		}
		adopt_compiler& _passgs(LPCSTR vs, LPCSTR gs, LPCSTR ps) { TryEndPass(); C->r_Pass(vs, gs, ps, true); return *this; }
		adopt_compiler& _fog(bool _fog) { C->PassSET_LightFog(FALSE, _fog); return *this; }
		adopt_compiler& _ZB(bool _test, bool _write) { C->PassSET_ZB(_test, _write); return *this; }
		adopt_compiler& _blend(bool _blend, u32 abSRC, u32 abDST) { C->PassSET_ablend_mode(_blend, abSRC, abDST); return *this; }
		adopt_compiler& _aref(bool _aref, u32 aref) { C->PassSET_ablend_aref(_aref, aref); return *this; }
		adopt_compiler& _dx10texture(LPCSTR _resname, LPCSTR _texname)
		{
			if (_texname && 0 == xr_strcmp(_texname, "$user$ui"))
				C->SH->flags.bAfterUpscaling = TRUE;
			C->r_dx10Texture(_resname, _texname);
			return *this;
		}
		adopt_dx10sampler _dx10sampler(LPCSTR _name) { return adopt_dx10sampler(C, C->r_dx10Sampler(_name)); }
		adopt_compiler& _dx10color_write_enable(bool cR, bool cG, bool cB, bool cA) { C->r_ColorWriteEnable(cR, cG, cB, cA); return *this; }
		adopt_compiler& _dx10Stencil(bool Enable, u32 Func, u32 Mask, u32 WriteMask, u32 Fail, u32 Pass, u32 ZFail)
		{
			C->r_Stencil(Enable, Func, Mask, WriteMask, Fail, Pass, ZFail);
			return *this;
		}
		adopt_compiler& _dx10StencilRef(u32 Ref) { C->r_StencilRef(Ref); return *this; }
		adopt_compiler& _dx10CullMode(u32 Ref) { C->r_CullMode(static_cast<D3DCULL>(Ref)); return *this; }
		adopt_compiler& _dx10ATOC(bool Enable) { C->RS.SetRS(XRDX10RS_ALPHATOCOVERAGE, Enable); return *this; }
		adopt_compiler& _dx10ZFunc(u32 Func) { C->RS.SetRS(D3DRS_ZFUNC, Func); return *this; }
		adopt_dx10options _dx10Options() { return adopt_dx10options(); }
	};
#pragma warning(pop)

	class adopt_blend {};
	class adopt_cmp_func {};
	class adopt_stencil_op {};

	void LuaLogR5(LPCSTR caMessage)
	{
		Lua::LuaOut(Lua::eLuaMessageTypeMessage, "%s", caMessage);
	}

	void LuaErrorR5(lua_State* L)
	{
		Debug.fatal(DEBUG_INFO, "LUA shader error: %s", lua_tostring(L, -1));
	}
}

extern int luaopen_lua_extensions(lua_State* L, bool IsDebug = false);

void CResourceManager::LS_Load()
{
	LSVM = luaL_newstate();
	if (!LSVM)
	{
		Msg("! [DX12] ERROR: Cannot initialize shader LUA VM!");
		return;
	}

	luaopen_base(LSVM);
	luaopen_table(LSVM);
	luaopen_string(LSVM);
	luaopen_math(LSVM);
	luaopen_jit(LSVM);
	luaopen_lua_extensions(LSVM);

	::luabind::open(LSVM);
#if !XRAY_EXCEPTIONS
	if (nullptr == ::luabind::get_error_callback())
		::luabind::set_error_callback(LuaErrorR5);
#endif

	function(LSVM, "log", LuaLogR5);

	module(LSVM)
	[
		class_<adopt_dx10options>("_dx10options")
		.def("dx10_msaa_alphatest_atoc", &adopt_dx10options::_dx10_msaa_alphatest_atoc)
		.def("getLevel", &adopt_dx10options::_get_level),

		class_<adopt_dx10sampler>("_dx10sampler")
		.def("clamp", &adopt_dx10sampler::_clamp, return_reference_to<1>()),

		class_<adopt_compiler>("_compiler")
		.def(constructor<const adopt_compiler&>())
		.def("begin", &adopt_compiler::_pass, return_reference_to<1>())
		.def("begin", &adopt_compiler::_passgs, return_reference_to<1>())
		.def("sorting", &adopt_compiler::_options, return_reference_to<1>())
		.def("emissive", &adopt_compiler::_o_emissive, return_reference_to<1>())
		.def("distort", &adopt_compiler::_o_distort, return_reference_to<1>())
		.def("wmark", &adopt_compiler::_o_wmark, return_reference_to<1>())
		.def("fog", &adopt_compiler::_fog, return_reference_to<1>())
		.def("zb", &adopt_compiler::_ZB, return_reference_to<1>())
		.def("blend", &adopt_compiler::_blend, return_reference_to<1>())
		.def("aref", &adopt_compiler::_aref, return_reference_to<1>())
		.def("scopelense", &adopt_compiler::_o_scopelense, return_reference_to<1>())
		.def("afterupscaling", &adopt_compiler::_o_afterupscaling, return_reference_to<1>())
		.def("dx10color_write_enable", &adopt_compiler::_dx10color_write_enable, return_reference_to<1>())
		.def("color_write_enable", &adopt_compiler::_dx10color_write_enable, return_reference_to<1>())
		.def("dx10texture", &adopt_compiler::_dx10texture, return_reference_to<1>())
		.def("dx10stencil", &adopt_compiler::_dx10Stencil, return_reference_to<1>())
		.def("dx10stencil_ref", &adopt_compiler::_dx10StencilRef, return_reference_to<1>())
		.def("dx10cullmode", &adopt_compiler::_dx10CullMode, return_reference_to<1>())
		.def("dx10atoc", &adopt_compiler::_dx10ATOC, return_reference_to<1>())
		.def("dx10zfunc", &adopt_compiler::_dx10ZFunc, return_reference_to<1>())
		.def("dx10sampler", &adopt_compiler::_dx10sampler)
		.def("dx10Options", &adopt_compiler::_dx10Options),

		class_<adopt_blend>("blend")
		.enum_("blend")
		[
			value("zero", int(D3DBLEND_ZERO)),
			value("one", int(D3DBLEND_ONE)),
			value("srccolor", int(D3DBLEND_SRCCOLOR)),
			value("invsrccolor", int(D3DBLEND_INVSRCCOLOR)),
			value("srcalpha", int(D3DBLEND_SRCALPHA)),
			value("invsrcalpha", int(D3DBLEND_INVSRCALPHA)),
			value("destalpha", int(D3DBLEND_DESTALPHA)),
			value("invdestalpha", int(D3DBLEND_INVDESTALPHA)),
			value("destcolor", int(D3DBLEND_DESTCOLOR)),
			value("invdestcolor", int(D3DBLEND_INVDESTCOLOR)),
			value("srcalphasat", int(D3DBLEND_SRCALPHASAT))
		],

		class_<adopt_cmp_func>("cmp_func")
		.enum_("cmp_func")
		[
			value("never", int(D3DCMP_NEVER)),
			value("less", int(D3DCMP_LESS)),
			value("equal", int(D3DCMP_EQUAL)),
			value("lessequal", int(D3DCMP_LESSEQUAL)),
			value("greater", int(D3DCMP_GREATER)),
			value("notequal", int(D3DCMP_NOTEQUAL)),
			value("greaterequal", int(D3DCMP_GREATEREQUAL)),
			value("always", int(D3DCMP_ALWAYS))
		],

		class_<adopt_stencil_op>("stencil_op")
		.enum_("stencil_op")
		[
			value("keep", int(D3DSTENCILOP_KEEP)),
			value("zero", int(D3DSTENCILOP_ZERO)),
			value("replace", int(D3DSTENCILOP_REPLACE)),
			value("incrsat", int(D3DSTENCILOP_INCRSAT)),
			value("decrsat", int(D3DSTENCILOP_DECRSAT)),
			value("invert", int(D3DSTENCILOP_INVERT)),
			value("incr", int(D3DSTENCILOP_INCR)),
			value("decr", int(D3DSTENCILOP_DECR))
		]
	];

	xr_vector<char*>* folder = FS.file_list_open("$game_shaders$", ::Render->getShaderPath(), FS_ListFiles | FS_RootOnly);
	if (folder)
	{
		for (u32 it = 0; it < folder->size(); ++it)
		{
			string_path namesp, fn;
			xr_strcpy(namesp, (*folder)[it]);
			if (nullptr == strext(namesp) || 0 != xr_strcmp(strext(namesp), ".s"))
				continue;
			*strext(namesp) = 0;
			if (0 == namesp[0]) xr_strcpy(namesp, "_G");
			strconcat(sizeof(fn), fn, ::Render->getShaderPath(), (*folder)[it]);
			FS.update_path(fn, "$game_shaders$", fn);
			Script::bfLoadFileIntoNamespace(LSVM, fn, namesp, true);
		}
		FS.file_list_close(folder);
	}
}

void CResourceManager::LS_Unload()
{
	if (LSVM)
	{
		lua_close(LSVM);
		LSVM = nullptr;
	}
}

BOOL CResourceManager::_lua_HasShader(LPCSTR s_shader)
{
	if (!LSVM || !s_shader) return FALSE;
	xrCriticalSectionGuard guard(creationGuard);
	string256 undercorated;
	for (int i = 0, l = static_cast<int>(xr_strlen(s_shader)) + 1; i < l; ++i)
		undercorated[i] = ('\\' == s_shader[i]) ? '_' : s_shader[i];
	return Script::bfIsObjectPresent(LSVM, undercorated, "normal", LUA_TFUNCTION) ||
		Script::bfIsObjectPresent(LSVM, undercorated, "l_special", LUA_TFUNCTION);
}

Shader* CResourceManager::_lua_Create(LPCSTR d_shader, LPCSTR s_textures)
{
	xrCriticalSectionGuard guard(creationGuard);
	CBlender_Compile C;
	Shader S;

	string256 undercorated;
	for (int i = 0, l = static_cast<int>(xr_strlen(d_shader)) + 1; i < l; ++i)
		undercorated[i] = ('\\' == d_shader[i]) ? '_' : d_shader[i];
	LPCSTR s_shader = undercorated;

	C.BT = nullptr;
	C.bEditor = FALSE;
	C.bDetail = FALSE;
	_ParseList(C.L_textures, s_textures);
	C.detail_texture = nullptr;
	C.detail_scaler = nullptr;

	extern bool g_dt_compiling_grass_blend;
	extern bool g_dt_suppress_instancing_redirect;
	extern int ps_r__detail_instancing;
	const bool isDetailsBlend = (0 == _stricmp(s_shader, "details_blend"));
	const bool isDetailsScript = (0 == _strnicmp(s_shader, "details_", 8)) && (0 != _stricmp(s_shader, "details_set"));
	struct GrassBlendScope
	{
		bool prev;
		GrassBlendScope(bool active) : prev(g_dt_compiling_grass_blend)
		{
			if (active) g_dt_compiling_grass_blend = true;
		}
		~GrassBlendScope() { g_dt_compiling_grass_blend = prev; }
	} grassBlendScope(isDetailsBlend && ps_r__detail_instancing != 0 && !g_dt_suppress_instancing_redirect);

	if (Script::bfIsObjectPresent(LSVM, s_shader, "normal_hq", LUA_TFUNCTION))
	{
		C.iElement = 0;
		C.bDetail = dxRenderDeviceRender::Instance().Resources->m_textures_description.GetDetailTexture(
			C.L_textures[0], C.detail_texture, C.detail_scaler);
		S.E[0] = C._lua_Compile(s_shader, C.bDetail ? "normal_hq" : "normal");
	}
	else if (Script::bfIsObjectPresent(LSVM, s_shader, "normal", LUA_TFUNCTION))
	{
		C.iElement = 0;
		C.bDetail = dxRenderDeviceRender::Instance().Resources->m_textures_description.GetDetailTexture(
			C.L_textures[0], C.detail_texture, C.detail_scaler);
		S.E[0] = C._lua_Compile(s_shader, "normal");
		if (S.E[0] && S.E[0]->flags.bDistort && strstr(s_shader, "effects_water"))
			S.E[0]->flags.isWater = TRUE;
	}

	if (Script::bfIsObjectPresent(LSVM, s_shader, "normal", LUA_TFUNCTION))
	{
		C.iElement = 1;
		C.bDetail = dxRenderDeviceRender::Instance().Resources->m_textures_description.GetDetailTexture(
			C.L_textures[0], C.detail_texture, C.detail_scaler);
		S.E[1] = C._lua_Compile(s_shader, "normal");
		if (S.E[1] && S.E[1]->flags.bDistort && strstr(s_shader, "effects_water"))
			S.E[1]->flags.isWater = TRUE;
	}

	if (Script::bfIsObjectPresent(LSVM, s_shader, "l_point", LUA_TFUNCTION))
	{
		C.iElement = 2;
		C.bDetail = FALSE;
		S.E[2] = C._lua_Compile(s_shader, "l_point");
	}
	else if (isDetailsScript && ps_r__detail_instancing && !g_dt_suppress_instancing_redirect && S.E[0] && !S.E[0]->passes.empty())
	{
		// Synthesize depth-only instanced grass shadow cascade element (E[2]) for any instanced details_* shader
		// using the same resolved s_base texture bound by E[0] (preserving Atmospherics pbr_grass, custom mod shaders, and vanilla).
		SPass* P0 = S.E[0]->passes[0]._get();
		const bool hasInstDecode = (P0 && P0->constants && P0->constants->get("dt_instance_base") != nullptr);
		string_path fn, rel;
		strconcat(sizeof(rel), rel, ::Render->getShaderPath(), "dt_inst_grass_shadow.vs");
		if (hasInstDecode && FS.exist(fn, "$game_shaders$", rel))
		{
			LPCSTR baseTex = *C.L_textures[0] ? *C.L_textures[0] : "null";
			if (P0->T)
			{
				if (ref_constant cBase = P0->constants->get("s_base"))
				{
					for (u32 ti = 0; ti < P0->T->size(); ++ti)
					{
						if ((*P0->T)[ti].first == cBase->samp.index && (*P0->T)[ti].second)
						{
							baseTex = (*P0->T)[ti].second->cName.c_str();
							break;
						}
					}
				}
			}

			ShaderElement E2;
			C.iElement = 2;
			C.bDetail = FALSE;
			C.SH = &E2;
			C.r_Pass("dt_inst_grass_shadow", "shadow_direct_base_aref", FALSE, TRUE, TRUE, FALSE);
			C.r_ColorWriteEnable(false, false, false, false);
			C.r_CullMode(D3DCULL_NONE);
			C.r_dx10Texture("s_base", baseTex);
			if (RImplementation.o.ssfx_core)
				C.r_dx10Texture("s_waves", "fx\\wind_wave");
			C.r_dx10Sampler("smp_base");
			C.r_dx10Sampler("smp_linear");
			C.r_dx10Sampler("smp_linear2");
			C.r_End();
			S.E[2] = _CreateElement(E2);
		}
	}

	if (Script::bfIsObjectPresent(LSVM, s_shader, "l_spot", LUA_TFUNCTION))
	{
		C.iElement = 3;
		C.bDetail = FALSE;
		S.E[3] = C._lua_Compile(s_shader, "l_spot");
	}

	if (Script::bfIsObjectPresent(LSVM, s_shader, "l_special", LUA_TFUNCTION))
	{
		C.iElement = 4;
		C.bDetail = FALSE;
		S.E[4] = C._lua_Compile(s_shader, "l_special");
	}

	for (u32 it = 0; it < v_shaders.size(); ++it)
		if (S.equal(v_shaders[it])) return v_shaders[it];

	Shader* N = xr_new<Shader>(S);
	N->dwFlags |= xr_resource_flagged::RF_REGISTERED;
	v_shaders.push_back(N);
	return N;
}

ShaderElement* CBlender_Compile::_lua_Compile(LPCSTR namesp, LPCSTR name)
{
	ShaderElement E;
	SH = &E;
	RS.Invalidate();

	LPCSTR t_0 = (!L_textures.empty() && *L_textures[0]) ? *L_textures[0] : "null";
	LPCSTR t_1 = (L_textures.size() > 1 && *L_textures[1]) ? *L_textures[1] : "null";
	LPCSTR t_d = detail_texture ? detail_texture : "null";
	lua_State* LSVM = dxRenderDeviceRender::Instance().Resources->LSVM;
	object shader = get_globals(LSVM)[namesp];
	functor<void> element = object_cast<functor<void>>(shader[name]);
	bool bFirstPass = false;
	adopt_compiler ac = adopt_compiler(this, bFirstPass);
	element(ac, t_0, t_1, t_d);

	// Preserve True PIP / 3DSS reflex reticle & transparent housing / canted cutout flags
	if (namesp && strstr(namesp, "models_reflex_reticle") == namesp)
	{
		if (E.flags.iScopeLense == 0)
			E.flags.iScopeLense = 10;
		else if (E.flags.iScopeLense == 3)
			E.flags.iScopeLense = 12;
	}
	if (E.flags.iScopeLense == 3 && namesp
		&& (strstr(namesp, "models_transparent_hud") == namesp || strstr(namesp, "models_dummy_cutout") == namesp))
		E.flags.iScopeLense = 11;

	r_End();
	return dxRenderDeviceRender::Instance().Resources->_CreateElement(E);
}
