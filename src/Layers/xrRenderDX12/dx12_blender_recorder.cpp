#include "stdafx.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/blenders/Blender_Recorder.h"
#include "../xrRender/blenders/Blender.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/tss.h"

void fix_texture_name(LPSTR fn);

void CBlender_Compile::r_Stencil(BOOL Enable, u32 Func, u32 Mask, u32 WriteMask, u32 Fail, u32 Pass, u32 ZFail)
{
	RS.SetRS(D3DRS_STENCILENABLE, BC(Enable));
	if (!Enable) return;
	RS.SetRS(D3DRS_STENCILFUNC, Func);
	RS.SetRS(D3DRS_STENCILMASK, Mask);
	RS.SetRS(D3DRS_STENCILWRITEMASK, WriteMask);
	RS.SetRS(D3DRS_STENCILFAIL, Fail);
	RS.SetRS(D3DRS_STENCILPASS, Pass);
	RS.SetRS(D3DRS_STENCILZFAIL, ZFail);
	RS.SetRS(D3DRS_CCW_STENCILFUNC, Func);
	RS.SetRS(D3DRS_CCW_STENCILFAIL, Fail);
	RS.SetRS(D3DRS_CCW_STENCILPASS, Pass);
	RS.SetRS(D3DRS_CCW_STENCILZFAIL, ZFail);
}

void CBlender_Compile::r_StencilRef(u32 Ref)
{
	RS.SetRS(D3DRS_STENCILREF, Ref);
}

void CBlender_Compile::r_CullMode(D3DCULL Mode)
{
	RS.SetRS(D3DRS_CULLMODE, static_cast<u32>(Mode));
}

void CBlender_Compile::r_dx10Texture(LPCSTR ResourceName, LPCSTR texture)
{
	VERIFY(ResourceName);
	if (!texture) return;

	string256 TexName;
	xr_strcpy(TexName, texture);
	fix_texture_name(TexName);

	R_constant* C = ctable.get(ResourceName);
	if (!C) return;

	R_ASSERT(C->type == RC_dx10texture);
	const u32 stage = C->samp.index;
	passTextures.push_back(mk_pair(stage, ref_texture(DEV->_CreateTexture(TexName))));
}

void CBlender_Compile::i_dx10Address(u32 s, u32 address)
{
	if (s == u32(-1)) return;
	RS.SetSAMP(s, D3DSAMP_ADDRESSU, address);
	RS.SetSAMP(s, D3DSAMP_ADDRESSV, address);
	RS.SetSAMP(s, D3DSAMP_ADDRESSW, address);
}

void CBlender_Compile::i_dx10BorderColor(u32 s, u32 color)
{
	if (s == u32(-1)) return;
	RS.SetSAMP(s, D3DSAMP_BORDERCOLOR, color);
}

void CBlender_Compile::i_dx10Filter_Min(u32 s, u32 f)
{
	if (s == u32(-1)) return;
	RS.SetSAMP(s, D3DSAMP_MINFILTER, f);
}

void CBlender_Compile::i_dx10Filter_Mip(u32 s, u32 f)
{
	if (s == u32(-1)) return;
	RS.SetSAMP(s, D3DSAMP_MIPFILTER, f);
}

void CBlender_Compile::i_dx10Filter_Mag(u32 s, u32 f)
{
	if (s == u32(-1)) return;
	RS.SetSAMP(s, D3DSAMP_MAGFILTER, f);
}

void CBlender_Compile::i_dx10FilterAnizo(u32 s, BOOL value)
{
	if (s == u32(-1)) return;
	RS.SetSAMP(s, XRDX10SAMP_ANISOTROPICFILTER, value);
}

void CBlender_Compile::i_dx10Filter(u32 s, u32 _min, u32 _mip, u32 _mag)
{
	if (s == u32(-1)) return;
	i_dx10Filter_Min(s, _min);
	i_dx10Filter_Mip(s, _mip);
	i_dx10Filter_Mag(s, _mag);
}

u32 CBlender_Compile::r_dx10Sampler(LPCSTR ResourceName)
{
	VERIFY(ResourceName);
	string256 name;
	xr_strcpy(name, ResourceName);
	fix_texture_name(name);

	R_constant* C = ctable.get(name);
	if (!C) return u32(-1);

	R_ASSERT(C->type == RC_sampler);
	const u32 stage = C->samp.index;
	if (stage == u32(-1)) return u32(-1);

	if (0 == xr_strcmp(ResourceName, "smp_nofilter"))
	{
		i_dx10Address(stage, D3DTADDRESS_CLAMP);
		i_dx10Filter(stage, D3DTEXF_POINT, D3DTEXF_NONE, D3DTEXF_POINT);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_rtlinear"))
	{
		i_dx10Address(stage, D3DTADDRESS_CLAMP);
		i_dx10Filter(stage, D3DTEXF_LINEAR, D3DTEXF_NONE, D3DTEXF_LINEAR);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_linear"))
	{
		i_dx10Address(stage, D3DTADDRESS_WRAP);
		i_dx10Filter(stage, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_LINEAR);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_base"))
	{
		i_dx10Address(stage, D3DTADDRESS_WRAP);
		i_dx10FilterAnizo(stage, TRUE);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_material"))
	{
		i_dx10Address(stage, D3DTADDRESS_CLAMP);
		i_dx10Filter(stage, D3DTEXF_LINEAR, D3DTEXF_NONE, D3DTEXF_LINEAR);
		RS.SetSAMP(stage, D3DSAMP_ADDRESSW, D3DTADDRESS_WRAP);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_smap"))
	{
		i_dx10Address(stage, D3DTADDRESS_CLAMP);
		i_dx10Filter(stage, D3DTEXF_LINEAR, D3DTEXF_NONE, D3DTEXF_LINEAR);
		RS.SetSAMP(stage, XRDX10SAMP_COMPARISONFILTER, TRUE);
		RS.SetSAMP(stage, XRDX10SAMP_COMPARISONFUNC, D3D_COMPARISON_LESS_EQUAL);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_jitter"))
	{
		i_dx10Address(stage, D3DTADDRESS_WRAP);
		i_dx10Filter(stage, D3DTEXF_POINT, D3DTEXF_NONE, D3DTEXF_POINT);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_linear2"))
	{
		i_dx10Address(stage, D3DTADDRESS_WRAP);
		i_dx10Filter(stage, D3DTEXF_LINEAR, D3DTEXF_LINEAR, D3DTEXF_LINEAR);
	}
	else if (0 == xr_strcmp(ResourceName, "smp_point"))
	{
		i_dx10Address(stage, D3DTADDRESS_WRAP);
		i_dx10Filter(stage, D3DTEXF_POINT, D3DTEXF_POINT, D3DTEXF_POINT);
	}

	return stage;
}

void CBlender_Compile::r_Pass(LPCSTR _vs, LPCSTR _gs, LPCSTR _ps, bool bFog, BOOL bZtest, BOOL bZwrite, BOOL bABlend,
                              D3DBLEND abSRC, D3DBLEND abDST, BOOL aTest, u32 aRef)
{
	RS.Invalidate();
	ctable.clear();
	passTextures.clear();
	passMatrices.clear();
	passConstants.clear();
	dwStage = 0;

	PassSET_ZB(bZtest, bZwrite);
	PassSET_Blend(bABlend, abSRC, abDST, aTest, aRef);
	PassSET_LightFog(FALSE, bFog);

	// DX12 strict stage linkage compatibility: legacy mod l_special passes sometimes pair
	// shadow_direct_model or models_selflight with accum_emissive* (reads p_flat TEXCOORD0).
	if (_vs && _ps && 0 == strnicmp(_ps, "accum_emissive", 14) &&
		(0 == strnicmp(_vs, "shadow_direct_model", 19) || 0 == stricmp(_vs, "models_selflight")))
		_vs = "deffer_model_flat";

	SPS* ps = DEV->_CreatePS(_ps);
	SVS* vs = DEV->_CreateVS(_vs);
	SGS* gs = DEV->_CreateGS(_gs);
	dest.ps = ps;
	dest.vs = vs;
	dest.gs = gs;
	dest.hs = DEV->_CreateHS("null");
	dest.ds = DEV->_CreateDS("null");
	dest.cs = DEV->_CreateCS("null");

	ctable.merge(&ps->constants);
	ctable.merge(&vs->constants);
	ctable.merge(&gs->constants);

	if (0 == stricmp(_ps, "null"))
	{
		RS.SetTSS(0, D3DTSS_COLOROP, D3DTOP_DISABLE);
		RS.SetTSS(0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	}
}

void CBlender_Compile::r_TessPass(LPCSTR vs, LPCSTR hs, LPCSTR ds, LPCSTR gs, LPCSTR ps, bool bFog, BOOL bZtest,
                                  BOOL bZwrite, BOOL bABlend, D3DBLEND abSRC, D3DBLEND abDST, BOOL aTest, u32 aRef)
{
	r_Pass(vs, gs, ps, bFog, bZtest, bZwrite, bABlend, abSRC, abDST, aTest, aRef);
	dest.hs = DEV->_CreateHS(hs);
	dest.ds = DEV->_CreateDS(ds);
	ctable.merge(&dest.hs->constants);
	ctable.merge(&dest.ds->constants);
}

void CBlender_Compile::r_ComputePass(LPCSTR cs)
{
	ctable.clear();
	dest.cs = DEV->_CreateCS(cs);
	ctable.merge(&dest.cs->constants);
}

void CBlender_Compile::r_End()
{
	SetMapping();
	dest.constants = DEV->_CreateConstantTable(ctable);
	dest.state = DEV->_CreateState(RS.GetContainer());
	dest.T = DEV->_CreateTextureList(passTextures);
	dest.C = nullptr;
	SH->passes.push_back(DEV->_CreatePass(dest));
}
