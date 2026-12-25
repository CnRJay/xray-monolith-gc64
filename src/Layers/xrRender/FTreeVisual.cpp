#include "stdafx.h"
#pragma hdrstop

#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/igame_level.h"
#include "../../xrEngine/environment.h"
#include "../../xrEngine/fmesh.h"

#include "../../build_config_defines.h"

#include "ftreevisual.h"

shared_str m_xform;
shared_str m_xform_v;
shared_str c_consts;
shared_str c_wave;
shared_str c_wind;
shared_str c_c_bias;
shared_str c_c_scale;
shared_str c_c_sun;

shared_str c_prev_wave;
shared_str c_prev_wind;

shared_str c_c_PrevBendersPos;
shared_str c_c_BendersPos;
shared_str c_c_BendersSetup;

FTreeVisual::FTreeVisual(void)
{
}

FTreeVisual::~FTreeVisual(void)
{
}

void FTreeVisual::Release()
{
	dxRender_Visual::Release();
}

void FTreeVisual::Load(const char* N, IReader* data, u32 dwFlags)
{
	dxRender_Visual::Load(N, data, dwFlags);

	D3DVERTEXELEMENT9* vFormat = NULL;

	// read vertices
	R_ASSERT(data->find_chunk(OGF_GCONTAINER));
	{
		// verts
		u32 ID = data->r_u32();
		vBase = data->r_u32();
		vCount = data->r_u32();
		vFormat = RImplementation.getVB_Format(ID);

		VERIFY(NULL==p_rm_Vertices);

		p_rm_Vertices = RImplementation.getVB(ID);
		p_rm_Vertices->AddRef();

		// indices
		dwPrimitives = 0;
		ID = data->r_u32();
		iBase = data->r_u32();
		iCount = data->r_u32();
		dwPrimitives = iCount / 3;

		VERIFY(NULL==p_rm_Indices);
		p_rm_Indices = RImplementation.getIB(ID);
		p_rm_Indices->AddRef();
	}

	// load tree-def
	R_ASSERT(data->find_chunk(OGF_TREEDEF2));
	{
		data->r(&xform, sizeof(xform));
		data->r(&c_scale, sizeof(c_scale));
		c_scale.rgb.mul(.5f);
		c_scale.hemi *= .5f;
		c_scale.sun *= .5f;
		data->r(&c_bias, sizeof(c_bias));
		c_bias.rgb.mul(.5f);
		c_bias.hemi *= .5f;
		c_bias.sun *= .5f;
		//Msg				("hemi[%f / %f], sun[%f / %f]",c_scale.hemi,c_bias.hemi,c_scale.sun,c_bias.sun);
	}

	// Geom
	rm_geom.create(vFormat, p_rm_Vertices, p_rm_Indices);

	// Get constants
	m_xform = "m_xform";
	m_xform_v = "m_xform_v";
	c_consts = "consts";
	c_wave = "wave";
	c_wind = "wind";
	c_c_bias = "c_bias";
	c_c_scale = "c_scale";
	c_c_sun = "c_sun";

	c_prev_wave = "prev_wave";
	c_prev_wind = "prev_wind";

	c_c_PrevBendersPos = "benders_prevpos";
	c_c_BendersPos = "benders_pos";
	c_c_BendersSetup = "benders_setup";
}

struct FTreeVisual_setup
{
	u32 dwFrame;
	float scale;
	Fvector4 wave;
	Fvector4 wind;

	FTreeVisual_setup()
	{
		dwFrame = 0;
	}

	void calculate(u32 viewport_id)
	{
		const bool on_rt = CRenderThread::IsOnRenderThread();
		dwFrame = viewport_id;
		const float time_global = on_rt ? Device.m_rt_view.fTimeGlobal : Device.fTimeGlobal;

		// Calc wind-vector3, scale
		float tm_rot = PI_MUL_2 * time_global / ps_r__Tree_w_rot;

#ifdef TREE_WIND_EFFECT
		float fValue = Device.m_rt_env.valid ? Device.m_rt_env.tree_amplitude_intensity : g_pGamePersistent->Environment().CurrentEnv->m_fTreeAmplitudeIntensity;
		wind.set(_sin(tm_rot), 0, _cos(tm_rot), 0);
		wind.normalize();
#if RENDER!=R_R1
		wind.mul(fValue); // dir1*amplitude
#else // R1
		wind.mul(ps_r__Tree_w_amp); // dir1*amplitude
#endif //-RENDER!=R_R1
#else //!TREE_WIND_EFFECT
		wind.set				(_sin(tm_rot),0,_cos(tm_rot),0);	wind.normalize	();	wind.mul(ps_r__Tree_w_amp);	// dir1*amplitude
#endif //-TREE_WIND_EFFECT
		scale = 1.f / float(FTreeVisual_quant);

		// setup constants
		wave.set(ps_r__Tree_Wave.x, ps_r__Tree_Wave.y, ps_r__Tree_Wave.z,
		         time_global * ps_r__Tree_w_speed); // wave
		wave.div(PI_MUL_2);
	}
};

void FTreeVisual::Render(float LOD)
{
	PROF_EVENT("FTreeVisual::Render");
	const bool on_rt = CRenderThread::IsOnRenderThread();
	const u32 cur_vp = on_rt ? Device.m_rt_view.dwViewport : Device.dwViewport;
	const bool svp = Device.m_SecondViewport.IsSVPFrame(); // pip this viewport's prev-wind slot
	static FTreeVisual_setup tvs[2], prev_tvs[2];
	if (tvs[svp].dwFrame != cur_vp)
	{
		prev_tvs[svp] = tvs[svp]; // Save previous frame calculations
		tvs[svp].calculate(cur_vp);
	}
	const bool isSmap = (RImplementation.phase == CRender::PHASE_SMAP);
	// setup constants
#if RENDER!=R_R1
	if (!isSmap)
	{
		Fmatrix xform_v;
		xform_v.mul_43(RCache.get_xform_view(), xform);
		RCache.tree.set_m_xform_v(xform_v); // matrix
	}
#endif
	float s = ps_r__Tree_SBC;
	RCache.tree.set_m_xform(xform); // matrix
	RCache.tree.set_consts(tvs[svp].scale, tvs[svp].scale, 0, 0); // consts/scale
	RCache.tree.set_wave(tvs[svp].wave); // wave
	RCache.tree.set_wind(tvs[svp].wind); // wind

	if (!isSmap)
	{
		RCache.set_c(c_prev_wave, prev_tvs[svp].wave);
		RCache.set_c(c_prev_wind, prev_tvs[svp].wind);
	}

#if RENDER!=R_R1
	if (!isSmap)
	{
		s *= 1.3333f;
		RCache.tree.set_c_scale(s * c_scale.rgb.x, s * c_scale.rgb.y, s * c_scale.rgb.z, s * c_scale.hemi); // scale
		RCache.tree.set_c_bias(s * c_bias.rgb.x, s * c_bias.rgb.y, s * c_bias.rgb.z, s * c_bias.hemi); // bias
		RCache.tree.set_c_sun(s * c_scale.sun, s * c_bias.sun, 0, 0); // sun
	}
#else
	CEnvDescriptor& desc = *g_pGamePersistent->Environment().CurrentEnv;
	RCache.tree.set_c_scale(s * c_scale.rgb.x, s * c_scale.rgb.y, s * c_scale.rgb.z, s * c_scale.hemi); // scale
	RCache.tree.set_c_bias(s * c_bias.rgb.x + desc.ambient.x, s * c_bias.rgb.y + desc.ambient.y,
	                       s * c_bias.rgb.z + desc.ambient.z, s * c_bias.hemi); // bias
	RCache.tree.set_c_sun(s * c_scale.sun, s * c_bias.sun, 0, 0); // sun
#endif

#if RENDER==R_R4 || RENDER==R_R3 || RENDER==R_R5

	if (ps_ssfx_grass_interactive.y > 0)
	{
		// Pack grass benders once per viewport instead of re-looping for every tree draw.
		static u32 s_benders_vp = u32(-1);
		static int s_benders_qty = -1;
		static Fvector4 s_benders_curr[32];
		static Fvector4 s_benders_prev[32];
		static R_constant* s_last_benders_c = nullptr;
		static R_constant* s_last_prev_benders_c = nullptr;
		static u32 s_last_benders_upload_vp = u32(-1);

		const int BendersQty = _min(16, ps_ssfx_grass_interactive.y + 1);
		if (s_benders_vp != cur_vp || s_benders_qty != BendersQty)
		{
			s_benders_vp = cur_vp;
			s_benders_qty = BendersQty;
			s_last_benders_c = nullptr;
			s_last_prev_benders_c = nullptr;
			ZeroMemory(s_benders_curr, sizeof(s_benders_curr));
			ZeroMemory(s_benders_prev, sizeof(s_benders_prev));

			const bool use_snap = Device.m_rt_env.valid;
			const Fvector& cam_pos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
			IGame_Persistent::grass_data& GData = g_pGamePersistent->grass_shader_data;

			if (ps_ssfx_grass_interactive.x > 0)
				s_benders_curr[0].set(cam_pos.x, cam_pos.y, cam_pos.z, -1.0f);
			s_benders_curr[16].set(0.0f, -99.0f, 0.0f, 1.0f);

			for (int Bend = 1; Bend < BendersQty; Bend++)
			{
				if (use_snap)
				{
					s_benders_curr[Bend].set(Device.m_rt_env.grass_pos[Bend]);
					s_benders_curr[Bend + 16].set(Device.m_rt_env.grass_dir[Bend]);
				}
				else
				{
					s_benders_curr[Bend].set(GData.pos[Bend].x, GData.pos[Bend].y, GData.pos[Bend].z, GData.radius_curr[Bend]);
					s_benders_curr[Bend + 16].set(GData.dir[Bend].x, GData.dir[Bend].y, GData.dir[Bend].z, GData.str[Bend]);
				}
			}

			for (int Bend = 0; Bend < BendersQty; Bend++)
			{
				if (use_snap)
				{
					s_benders_prev[Bend].set(Device.m_rt_env.grass_prev_pos[Bend]);
					s_benders_prev[Bend + 16].set(Device.m_rt_env.grass_prev_dir[Bend]);
				}
				else
				{
					s_benders_prev[Bend].set(GData.prev_pos[Bend]);
					s_benders_prev[Bend + 16].set(GData.prev_dir[Bend]);
				}
			}
		}

		// Upload bender arrays only when shader pass or viewport changes (skips redundant 512B copies across tree batches)
		if (R_constant* cBenders = RCache.get_c(c_c_BendersPos))
		{
			if (s_last_benders_upload_vp != cur_vp || s_last_benders_c != cBenders)
			{
				RCache.set_c(c_c_BendersSetup, ps_ssfx_int_grass_params_1);
				RCache.set_c_bytes(cBenders, s_benders_curr, sizeof(s_benders_curr));
				s_last_benders_c = cBenders;
				s_last_benders_upload_vp = cur_vp;
			}
		}
		if (!isSmap)
		{
			if (R_constant* cPrevBenders = RCache.get_c(c_c_PrevBendersPos))
			{
				if (s_last_benders_upload_vp != cur_vp || s_last_prev_benders_c != cPrevBenders)
				{
					RCache.set_c_bytes(cPrevBenders, s_benders_prev, sizeof(s_benders_prev));
					s_last_prev_benders_c = cPrevBenders;
				}
			}
		}
	}
#endif
}

#define PCOPY(a)	a = pFrom->a

void FTreeVisual::Copy(dxRender_Visual* pSrc)
{
	dxRender_Visual::Copy(pSrc);

	FTreeVisual* pFrom = fast_dynamic_cast<FTreeVisual*>(pSrc);

	PCOPY(rm_geom);

	PCOPY(p_rm_Vertices);
	if (p_rm_Vertices) p_rm_Vertices->AddRef();

	PCOPY(vBase);
	PCOPY(vCount);

	PCOPY(p_rm_Indices);
	if (p_rm_Indices) p_rm_Indices->AddRef();

	PCOPY(iBase);
	PCOPY(iCount);
	PCOPY(dwPrimitives);

	PCOPY(xform);
	PCOPY(c_scale);
	PCOPY(c_bias);
}

//-----------------------------------------------------------------------------------
// Stripified Tree
//-----------------------------------------------------------------------------------
FTreeVisual_ST::FTreeVisual_ST(void)
{
}

FTreeVisual_ST::~FTreeVisual_ST(void)
{
}

void FTreeVisual_ST::Release()
{
	inherited::Release();
}

void FTreeVisual_ST::Load(const char* N, IReader* data, u32 dwFlags)
{
	inherited::Load(N, data, dwFlags);
}

void FTreeVisual_ST::Render(float LOD)
{
	inherited::Render(LOD);
	RCache.set_Geometry(rm_geom);
	RCache.Render(D3DPT_TRIANGLELIST, vBase, 0, vCount, iBase, dwPrimitives);
	RCache.stat.r.s_flora.add(vCount);
}

void FTreeVisual_ST::Copy(dxRender_Visual* pSrc)
{
	inherited::Copy(pSrc);
}

//-----------------------------------------------------------------------------------
// Progressive Tree
//-----------------------------------------------------------------------------------
FTreeVisual_PM::FTreeVisual_PM(void)
{
	pSWI = 0;
	last_lod = 0;
}

FTreeVisual_PM::~FTreeVisual_PM(void)
{
}

void FTreeVisual_PM::Release()
{
	inherited::Release();
}

void FTreeVisual_PM::Load(const char* N, IReader* data, u32 dwFlags)
{
	inherited::Load(N, data, dwFlags);
	R_ASSERT(data->find_chunk(OGF_SWICONTAINER));
	{
		u32 ID = data->r_u32();
		pSWI = RImplementation.getSWI(ID);
	}
}

void FTreeVisual_PM::Render(float LOD)
{
	inherited::Render(LOD);
	int lod_id = last_lod;
	if (LOD >= 0.f)
	{
		lod_id = iFloor((1.f - LOD) * float(pSWI->count - 1) + 0.5f);
		last_lod = lod_id;
	}
	VERIFY(lod_id>=0 && lod_id<int(pSWI->count));
	FSlideWindow& SW = pSWI->sw[lod_id];
	RCache.set_Geometry(rm_geom);
	RCache.Render(D3DPT_TRIANGLELIST, vBase, 0, SW.num_verts, iBase + SW.offset, SW.num_tris);
	RCache.stat.r.s_flora.add(SW.num_verts);
}

void FTreeVisual_PM::Copy(dxRender_Visual* pSrc)
{
	inherited::Copy(pSrc);
	FTreeVisual_PM* pFrom = fast_dynamic_cast<FTreeVisual_PM*>(pSrc);
	PCOPY(pSWI);
}
