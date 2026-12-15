#include "stdafx.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"

#include "../xrRender/dxEnvironmentRender.h"
#include "r4_volumetric_froxels.h"
#include "r4_native_graphics.h"
#include "r4_native_lighting.h"
#include "r4_native_post.h"
#include "r4_native_world_gi.h"
#include "r4_upscaler.h"
#include "svp_stats.h" // pip combine sub timers for the breakdown panel
void bus_readback_capture(u32 source, ID3D11Resource* res);

#define STENCIL_CULL 0

namespace
{
	// stock r3\lut.ps with comments and whitespace stripped, its body is a passthrough
	const char* const LUT_IDENTITY_SRC =
		"#include\"common.h\"uniformfloatlut_control;"
		"uniformTexture2Ds_lut_1;uniformTexture2Ds_lut_2;uniformTexture2Ds_lut_3;"
		"uniformTexture2Ds_lut_4;uniformTexture2Ds_lut_5;"
		"structv2p{float2tc0:TEXCOORD0;};"
		"float4main(v2pI):SV_Target{float4final=s_image.Sample(smp_rtlinear,I.tc0);returnfinal;}";

	// drops a leading bom, line and block comments, and every whitespace byte
	void lean_strip_hlsl(const char* src, int len, xr_string& out)
	{
		int i = 0;
		if (len >= 3 && u8(src[0]) == 0xEF && u8(src[1]) == 0xBB && u8(src[2]) == 0xBF)
			i = 3;
		bool line_cmt = false, blk_cmt = false;
		for (; i < len; ++i)
		{
			const char c = src[i];
			if (line_cmt) { if (c == '\n') line_cmt = false; continue; }
			if (blk_cmt) { if (c == '*' && i + 1 < len && src[i + 1] == '/') { blk_cmt = false; ++i; } continue; }
			if (c == '/' && i + 1 < len && src[i + 1] == '/') { line_cmt = true; ++i; continue; }
			if (c == '/' && i + 1 < len && src[i + 1] == '*') { blk_cmt = true; ++i; continue; }
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') continue;
			out += c;
		}
	}

	// verdict on the resolved lut shader, a read failure or any difference means run the pass
	bool lean_lut_identity()
	{
		static int verdict = -1;
		if (verdict >= 0)
			return verdict != 0;
		verdict = 0;
		string_path pname;
		strconcat(sizeof(pname), pname, ::Render->getShaderPath(), "lut.ps");
		IReader* R = FS.r_open("$game_shaders$", pname);
		if (R)
		{
			xr_string norm;
			lean_strip_hlsl((const char*)R->pointer(), R->length(), norm);
			FS.r_close(R);
			verdict = (0 == xr_strcmp(norm.c_str(), LUT_IDENTITY_SRC)) ? 1 : 0;
		}
		Msg("[SVP-LEAN] lut %s", verdict ? "identity" : "real");
		return verdict != 0;
	}
}

void CRenderTarget::DoAsyncScreenshot()
{
	//	Igor: screenshot will not have postprocess applied.
	//	TODO: fox that later
	if (RImplementation.m_bMakeAsyncSS)
	{
		HRESULT hr;

		//	HACK: unbind RT. CopyResourcess needs src and targetr to be unbound.
		//u_setrt				( Device.m_rt_view.dwWidth,Device.m_rt_view.dwHeight,HW.pBaseRT,NULL,NULL,HW.pBaseZB);

		//ID3DTexture2D *pTex = 0;
		//if (RImplementation.o.dx10_msaa)
		//	pTex = rt_Generic->pSurface;
		//else
		//	pTex = rt_Color->pSurface;


		//HW.pDevice->CopyResource( t_ss_async, pTex );
		ID3DTexture2D* pBuffer = nullptr;
		hr = HW.m_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (LPVOID*)&pBuffer);
		// TODO: this won't work in DX11 with HDR due to texture format incompat
		if (SUCCEEDED(hr) && pBuffer)
		{
			HW.pContext->CopyResource(t_ss_async, pBuffer);
			_RELEASE(pBuffer);
		}


		RImplementation.m_bMakeAsyncSS = false;
	}
}

float hclip(float v, float dim) { return 2.f * v / dim - 1.f; }

void CRenderTarget::phase_combine()
{
	PIX_EVENT(phase_combine);
    PROF_EVENT("phase_combine");

	// combine sub timers run on the main pass only so the scope pass never splits the bucket
	const bool sub_tm = !Device.m_SecondViewport.m_render_pass_is_svp;
	auto tm_beg = [sub_tm](svp_stats::section_e s) { if (sub_tm) svp_stats::section_begin(s); };
	auto tm_end = [sub_tm](svp_stats::section_e s) { if (sub_tm) svp_stats::section_end(s); };

	bool ssfx_PrevPos_Requiered = false;

	//	TODO: DX10: Remove half poxel offset
	// Snapshot _menu_pp on the decoupled Render Thread so rapid ESC toggling on the Main Thread
	// cannot flip phase_combine() mid-frame and drop world rendering / PP-UI synchronization.
	bool _menu_pp = CRenderThread::IsOnRenderThread()
		? RImplementation.m_rt_menu_pp
		: (g_pGamePersistent ? g_pGamePersistent->OnRenderPPUI_query() : false);
	if (!Device.m_SecondViewport.IsSVPFrame())
	{
		bus_readback_capture(ShaderBus::readback_light, rt_Accumulator->pSurface);
		phase_bus(ShaderBus::stage_lighting);
	}

	u32 Offset = 0;
	Fvector2 p0, p1;

	//*** exposure-pipeline
	if (t_LUM_src != rt_LUM_pool[0]->pTexture)
		t_LUM_src->surface_set(rt_LUM_pool[0]->pSurface);
	if (t_LUM_dest != rt_LUM_pool[1]->pTexture)
		t_LUM_dest->surface_set(rt_LUM_pool[1]->pSurface);

	const bool use_native_gtao = (ps_r4_native_graphics && ps_r4_native_gtao && m_native_gfx && m_native_gfx->HasHiZThisFrame());
	bool native_gtao_consumed_in_combine1 = false;

	if (!use_native_gtao)
	{
		if (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra)
		{
			if (ps_r_ssao > 0)
			{
				PROF_EVENT("PHASE_AMBIENT_OCCLUSION");
				phase_hdao();
			}
		}
		else
		{
			if (RImplementation.o.ssao_opt_data)
			{
				phase_downsamp();
				//phase_ssao();
			}
			else if (RImplementation.o.ssao_blur_on)
				phase_ssao();
		}
	}

	// Save previus and current matrices
	Fvector2 m_blur_scale;
	{
		static Fmatrix m_saved_viewproj;

		if (!Device.m_SecondViewport.IsSVPFrame())
		{
			static Fvector3 saved_position;
			Position_previous.set(saved_position);
			saved_position.set(Device.m_rt_view.vCameraPosition);

			Matrix_previous.mul(m_saved_viewproj, Device.m_rt_view.mInvView);
			Matrix_current.set(Device.m_rt_view.mProject);
			m_saved_viewproj.set(Device.m_rt_view.mFullTransform);
		}
		float scale = ps_r2_mblur / 2.f;
		m_blur_scale.set(scale, -scale).div(12.f);
	}

	{
		// pip AO + IL must run for the true-PiP SVP or its shadows go near-black (no ambient/indirect
		// fill), the legacy fake-SVP frame still skips them (stock !IsSVPFrame) so off is unchanged
		if (Device.true_pip_on || !Device.m_SecondViewport.IsSVPFrame())
		{
			// Clear RT
			FLOAT ColorRGBA[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			HW.pContext->ClearRenderTargetView(rt_ssfx_temp->pRT, ColorRGBA);
			HW.pContext->ClearRenderTargetView(rt_ssfx_temp2->pRT, ColorRGBA);

			if (use_native_gtao)
			{
				tm_beg(svp_stats::SEC_C_AO);
				ID3D11ShaderResourceView* posSrv = rt_Position ? rt_Position->pTexture->get_SRView() : nullptr;
				ID3D11ShaderResourceView* mvSrv = rt_ssfx_motion_vectors ? rt_ssfx_motion_vectors->pTexture->get_SRView() : nullptr;
				m_native_gfx->DispatchGTAO(posSrv, mvSrv, RImplementation.o.dx10_msaa != 0,
					Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp);
				if (m_native_gfx->HasGtaoThisFrame())
				{
					const u32 gw = Device.m_rt_view.dwWidth;
					const u32 gh = Device.m_rt_view.dwHeight;
					if (RImplementation.o.ssfx_ao)
					{
						// combine_1.ps samples ssfx_ao from r2_RT_ssfx_temp (see blender_combine.cpp)
						if (rt_ssfx_temp) m_native_gfx->ExportGTAO(rt_ssfx_temp->pRT, gw, gh);
						native_gtao_consumed_in_combine1 = true;
					}
					else if (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra && ps_r_ssao > 0 && rt_ssao_temp)
					{
						m_native_gfx->ExportGTAO(rt_ssao_temp->pRT, gw, gh);
						native_gtao_consumed_in_combine1 = true;
					}
				}
				tm_end(svp_stats::SEC_C_AO);
			}
			else if (RImplementation.o.ssfx_ao && ps_ssfx_ao.y > 0)
			{
				ssfx_PrevPos_Requiered = true;
				tm_beg(svp_stats::SEC_C_AO);
				phase_ssfx_ao(); // [SSFX] - New AO Phase
				tm_end(svp_stats::SEC_C_AO);
			}

			// Global Illumination mutual exclusion:
			// World-Space 3D Radiance GI (main pass) supersedes Screen-Space Hi-Z SSGI so both never run
			// simultaneously. SSGI acts as the fallback when World GI is off (or on True PIP SVP).
			// When either native GI pass is active, legacy phase_ssfx_il() is skipped and rt_ssfx_il is cleared once.
			const bool isSvpNow = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;
			const bool use_native_world_gi = (!isSvpNow && ps_r4_native_graphics && ps_r4_native_world_gi &&
				ps_r4_native_world_gi_intensity > 0.001f && m_native_world_gi &&
				m_native_gfx && m_native_gfx->HasHiZThisFrame() && rt_Position && rt_Color && rt_Accumulator);
			const bool use_native_ssgi = (!use_native_world_gi && ps_r4_native_graphics && ps_r4_native_ssgi &&
				m_native_gfx && m_native_gfx->HasHiZThisFrame());

			if (use_native_world_gi || use_native_ssgi)
			{
				if (rt_ssfx_il && !m_ssfx_il_cleared)
				{
					FLOAT ZeroIL[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					HW.pContext->ClearRenderTargetView(rt_ssfx_il->pRT, ZeroIL);
					m_ssfx_il_cleared = true;
				}
			}

			if (use_native_world_gi)
			{
				tm_beg(svp_stats::SEC_C_IL);
				ID3D11ShaderResourceView* posSrv = rt_Position->pTexture->get_SRView();
				ID3D11ShaderResourceView* diffuseSrv = rt_Color->pTexture->get_SRView();
				ID3D11ShaderResourceView* accumSrv = rt_Accumulator->pTexture->get_SRView();
				ID3D11ShaderResourceView* mvSrv = rt_ssfx_motion_vectors ? rt_ssfx_motion_vectors->pTexture->get_SRView() : nullptr;
				ID3D11ShaderResourceView* dynLightsSrv = (m_native_lighting && m_native_lighting->HasClustersThisFrame())
					? m_native_lighting->GetClusterLightSrv() : nullptr;
				const u32 dynLightCount = (m_native_lighting && m_native_lighting->HasClustersThisFrame())
					? m_native_lighting->GetClusterLightCount() : 0u;
				m_native_world_gi->Dispatch(
					m_native_gfx->GetRenderGraph(),
					posSrv, diffuseSrv, accumSrv, mvSrv,
					m_native_gfx->GetSTBNBlueNoiseSrv(),
					dynLightsSrv, dynLightCount,
					Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight,
					RImplementation.o.dx10_msaa != 0,
					false);
				if (m_native_world_gi->HasGIThisFrame() && m_native_gfx->GetGtaoSrv())
				{
					m_native_world_gi->ApplyToAccumulator(
						m_native_gfx->GetRenderGraph(),
						rt_Accumulator->pRT,
						posSrv, diffuseSrv, m_native_gfx->GetGtaoSrv(),
						Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight,
						RImplementation.o.dx10_msaa != 0);
				}
				tm_end(svp_stats::SEC_C_IL);
			}
			else if (use_native_ssgi)
			{
				tm_beg(svp_stats::SEC_C_IL);
				ID3D11ShaderResourceView* posSrv = rt_Position ? rt_Position->pTexture->get_SRView() : nullptr;
				ID3D11ShaderResourceView* accumSrv = rt_Accumulator ? rt_Accumulator->pTexture->get_SRView() : nullptr;
				ID3D11ShaderResourceView* diffuseSrv = rt_Color ? rt_Color->pTexture->get_SRView() : nullptr;
				ID3D11ShaderResourceView* mvSrv = rt_ssfx_motion_vectors ? rt_ssfx_motion_vectors->pTexture->get_SRView() : nullptr;
				m_native_gfx->DispatchSSGI(posSrv, accumSrv, diffuseSrv, mvSrv, RImplementation.o.dx10_msaa != 0, isSvpNow);
				if (m_native_gfx->HasSsgiThisFrame() && rt_Accumulator)
				{
					m_native_gfx->ApplySSGIToAccumulator(rt_Accumulator->pRT, posSrv, diffuseSrv,
						Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0);
				}
				tm_end(svp_stats::SEC_C_IL);
			}
			else if (RImplementation.o.ssfx_il && ps_ssfx_il.y > 0)
			{
				m_ssfx_il_cleared = false;
				ssfx_PrevPos_Requiered = true;
				tm_beg(svp_stats::SEC_C_IL);
				phase_ssfx_il(); // [SSFX] - New IL Phase
				tm_end(svp_stats::SEC_C_IL);
			}
		}
	}

	FLOAT ColorRGBA[4] = {0.0f, 0.0f, 0.0f, 0.0f};
	// low/hi RTs
	if (!RImplementation.o.dx10_msaa)
	{
		HW.pContext->ClearRenderTargetView(rt_Generic_0->pRT, ColorRGBA);
		HW.pContext->ClearRenderTargetView(rt_Generic_1->pRT, ColorRGBA);
		u_setrt(rt_Generic_0, rt_Generic_1, rt_Heat, HW.pBaseZB);	//--DSR-- HeatVision
	}
	else
	{
		HW.pContext->ClearRenderTargetView(rt_Generic_0_r->pRT, ColorRGBA);
		HW.pContext->ClearRenderTargetView(rt_Generic_1_r->pRT, ColorRGBA);
		u_setrt(rt_Generic_0_r, rt_Generic_1_r, rt_Heat, RImplementation.Target->rt_MSAADepth->pZRT);	//--DSR-- HeatVision
	}
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	BOOL split_the_scene_to_minimize_wait = FALSE;
	if (ps_r2_ls_flags.test(R2FLAG_EXP_SPLIT_SCENE)) split_the_scene_to_minimize_wait = TRUE;

	// draw skybox
	if (1)
	{
		//	Moved to shader!
		//RCache.set_ColorWriteEnable					();
		//	Moved to shader!
		//RCache.set_Z(FALSE);

		// nvg clouds prescale by s_tonemap in the vs and the svp meter mismeasures packed channels,
		// pin the svp sky pass to the main view adaptation so the scope clouds match the eye view
		extern Fvector4 ps_dev_param_8;
		const bool svp_nvg_sky = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp
			&& ps_dev_param_8.x >= 1.f && RImplementation.TargetMain && this != RImplementation.TargetMain;
		if (svp_nvg_sky && ps_r__svp_stats)
			++svp_stats_nvg_sky;
		if (svp_nvg_sky)
			t_LUM_dest->surface_set(RImplementation.TargetMain->rt_LUM_pool[0]->pSurface);

		tm_beg(svp_stats::SEC_C_SKY);
		g_pGamePersistent->Environment().RenderSky();

		//	Igor: Render clouds before compine without Z-test
		//	to avoid siluets. HOwever, it's a bit slower process.
		g_pGamePersistent->Environment().RenderClouds();
		tm_end(svp_stats::SEC_C_SKY);

		if (svp_nvg_sky)
			t_LUM_dest->surface_set(rt_LUM_pool[1]->pSurface);

		//	Moved to shader!
		//RCache.set_Z(TRUE);
	}

	// 
	//if (RImplementation.o.bug)	{
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00); // stencil should be >= 1
	if (RImplementation.o.nvstencil)
	{
		u_stencil_optimize(CRenderTarget::SO_Combine);
		RCache.set_ColorWriteEnable();
	}
	//}

	// calc m-blur matrices
	/*Fmatrix m_previous, m_current;
	Fvector2 m_blur_scale;
	{
		static Fmatrix m_saved_viewproj;

		// (new-camera) -> (world) -> (old_viewproj)
		m_previous.mul(m_saved_viewproj, Device.m_rt_view.mInvView);
		m_current.set(Device.m_rt_view.mProject);
		m_saved_viewproj.set(Device.m_rt_view.mFullTransform);
		float scale = ps_r2_mblur / 2.f;
		m_blur_scale.set(scale, -scale).div(12.f);
	}*/

	// Draw full-screen quad textured with our scene image
	tm_beg(svp_stats::SEC_C_COMBINE1);
	if (!_menu_pp)
	{
		PIX_EVENT(combine_1);
		// Compute params
		CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
		const auto& RE = Device.m_rt_env;
		const Fvector3 amb_src = RE.valid ? RE.ambient : envdesc.ambient;
		const Fvector4 hemi_src = RE.valid ? RE.hemi_color : envdesc.hemi_color;
		const Fvector3 fog_src = RE.valid ? RE.fog_color : envdesc.fog_color;
		const float weight_src = RE.valid ? RE.weight : envdesc.weight;
		const float minamb = 0.001f;
		Fvector4 ambclr = {
			_max(amb_src.x * 2, minamb), _max(amb_src.y * 2, minamb),
			_max(amb_src.z * 2, minamb), 0
		};
		ambclr.mul(ps_r2_sun_lumscale_amb + g_pGamePersistent->nv_shader_data.lum_factor);

		Fvector4 envclr = {
			hemi_src.x * 2 + EPS, hemi_src.y * 2 + EPS, hemi_src.z * 2 + EPS,
			weight_src
		};

		Fvector4 fogclr = { fog_src.x, fog_src.y, fog_src.z, 0 };
		envclr.x *= 2 * ps_r2_sun_lumscale_hemi;
		envclr.y *= 2 * ps_r2_sun_lumscale_hemi;
		envclr.z *= 2 * ps_r2_sun_lumscale_hemi;
		Fvector4 sunclr, sundir;

		const float cur_fov = Device.m_rt_view.fFOV;
		float fSSAONoise = 2.0f;
		fSSAONoise *= tan(deg2rad(67.5f / 2.0f));
		fSSAONoise /= tan(deg2rad(cur_fov / 2.0f));

		float fSSAOKernelSize = 150.0f;
		fSSAOKernelSize *= tan(deg2rad(67.5f / 2.0f));
		fSSAOKernelSize /= tan(deg2rad(cur_fov / 2.0f));


		// sun-params
		{
			light* fuckingsun = (light*)RImplementation.Lights.sun_adapted._get();
			Fvector L_dir, L_clr;
			float L_spec;
			L_clr.set(fuckingsun->color.r, fuckingsun->color.g, fuckingsun->color.b);
			L_spec = u_diffuse2s(L_clr);
			Device.m_rt_view.mView.transform_dir(L_dir, fuckingsun->direction);
			L_dir.normalize();

			sunclr.set(L_clr.x, L_clr.y, L_clr.z, L_spec);
			sundir.set(L_dir.x, L_dir.y, L_dir.z, 0);
		}

		/*
		// Fill VB
		//float	_w					= float(Device.m_rt_view.dwWidth);
		//float	_h					= float(Device.m_rt_view.dwHeight);
		//p0.set						(.5f/_w, .5f/_h);
		//p1.set						((_w+.5f)/_w, (_h+.5f)/_h );
		//p0.set						(.5f/_w, .5f/_h);
		//p1.set						((_w+.5f)/_w, (_h+.5f)/_h );

		// Fill vertex buffer
		Fvector4* pv				= (Fvector4*)	RCache.Vertex.Lock	(4,g_combine_VP->vb_stride,Offset);
		//pv->set						(hclip(EPS,		_w),	hclip(_h+EPS,	_h),	p0.x, p1.y);	pv++;
		//pv->set						(hclip(EPS,		_w),	hclip(EPS,		_h),	p0.x, p0.y);	pv++;
		//pv->set						(hclip(_w+EPS,	_w),	hclip(_h+EPS,	_h),	p1.x, p1.y);	pv++;
		//pv->set						(hclip(_w+EPS,	_w),	hclip(EPS,		_h),	p1.x, p0.y);	pv++;
		pv->set						(-1,	1,	0, 1);	pv++;
		pv->set						(-1,	-1,	0, 0);	pv++;
		pv->set						(1,		1,	1, 1);	pv++;
		pv->set						(1,		-1,	1, 0);	pv++;
		RCache.Vertex.Unlock		(4,g_combine_VP->vb_stride);
		*/

		// Fill VB
		float scale_X = float(Device.m_rt_view.dwWidth) / float(TEX_jitter);
		float scale_Y = float(Device.m_rt_view.dwHeight) / float(TEX_jitter);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(-1, 1, 0, 1, 0, 0, scale_Y);
		pv++;
		pv->set(-1, -1, 0, 0, 0, 0, 0);
		pv++;
		pv->set(1, 1, 1, 1, 0, scale_X, scale_Y);
		pv++;
		pv->set(1, -1, 1, 0, 0, scale_X, 0);
		pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		dxEnvDescriptorMixerRender& envdescren = *(dxEnvDescriptorMixerRender*)(&*envdesc.m_pDescriptorMixer);
		const STextureList& env_textures = (CRenderThread::IsOnRenderThread() && envdescren.rt_snapshot_valid)
			? envdescren.rt_sky_r_textures_env
			: envdescren.sky_r_textures_env;

		// Setup textures
		ID3DBaseTexture* e0 = (_menu_pp || env_textures.size() < 1 || !env_textures[0].second) ? 0 : env_textures[0].second->surface_get();
		ID3DBaseTexture* e1 = (_menu_pp || env_textures.size() < 2 || !env_textures[1].second) ? 0 : env_textures[1].second->surface_get();
		t_envmap_0->surface_set(e0);
		_RELEASE(e0);
		t_envmap_1->surface_set(e1);
		_RELEASE(e1);

		// Draw
		RCache.set_Element(s_combine->E[0]);
		//RCache.set_Geometry			(g_combine_VP		);
		RCache.set_Geometry(g_combine);

		RCache.set_c("m_v2w", Device.m_rt_view.mInvView);
		RCache.set_c("L_ambient", ambclr);

		RCache.set_c("Ldynamic_color", sunclr);
		RCache.set_c("Ldynamic_dir", sundir);

		RCache.set_c("env_color", envclr);
		RCache.set_c("fog_color", fogclr);

		RCache.set_c("ssao_noise_tile_factor", fSSAONoise);
		RCache.set_c("ssao_kernel_size", fSSAOKernelSize);

		if (!RImplementation.o.dx10_msaa)
			RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
		else
		{
			RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x01, 0x81, 0);
			RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
			if (RImplementation.o.dx10_msaa_opt)
			{
				RCache.set_Element(s_combine_msaa[0]->E[0]);
				RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x81, 0x81, 0);
				RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
			}
			else
			{
				for (u32 i = 0; i < RImplementation.o.dx10_msaa_samples; ++i)
				{
					RCache.set_Element(s_combine_msaa[i]->E[0]);
					StateManager.SetSampleMask(u32(1) << i);
					RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x81, 0x81, 0);
					RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
				}
				StateManager.SetSampleMask(0xffffffff);
			}
			RCache.set_Stencil(FALSE, D3DCMP_EQUAL, 0x01, 0xff, 0);
		}
	}
	tm_end(svp_stats::SEC_C_COMBINE1);

	// Standalone Jimenez multi-bounce colored XeGTAO composite when combine_1 did not read an AO RT
	if (use_native_gtao && !native_gtao_consumed_in_combine1 && !_menu_pp && m_native_gfx->HasGtaoThisFrame())
	{
		ID3D11RenderTargetView* sceneRtv = RImplementation.o.dx10_msaa ? rt_Generic_0_r->pRT : rt_Generic_0->pRT;
		m_native_gfx->ApplyGTAOStandalone(sceneRtv,
			rt_Position->pTexture->get_SRView(),
			rt_Color->pTexture->get_SRView(),
			rt_Accumulator->pTexture->get_SRView(),
			Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0);
	}

	// Native Physically-Based Sky Atmosphere + 3D Volumetric Clouds + Distant Aerial Perspective
	// Composited BEFORE rt_Generic_temp copy + SSR + Water so wet puddles and water reflect live drifting 3D clouds
	const bool svp_pass = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;
	if (ps_r4_native_graphics && (ps_r4_native_sky || ps_r4_native_clouds) && !_menu_pp &&
		m_native_gfx && m_native_gfx->HasHiZThisFrame() && rt_Position)
	{
		if (ps_r4_native_clouds && !m_native_gfx->HasCloudsThisFrame())
			m_native_gfx->DispatchCloudsAndShadows(false, svp_pass);

		ID3D11RenderTargetView* sceneRtv = RImplementation.o.dx10_msaa ? rt_Generic_0_r->pRT : rt_Generic_0->pRT;
		ID3D11ShaderResourceView* tmSrv = rt_LUM_pool[0] ? rt_LUM_pool[0]->pTexture->get_SRView() : nullptr;
		m_native_gfx->ApplySkyAndCloudsToScene(sceneRtv,
			rt_Position->pTexture->get_SRView(),
			tmSrv,
			Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight,
			RImplementation.o.dx10_msaa != 0, svp_pass);
	}

	//Copy previous rt
	svp_copy_begin(SVP_CP_SCENE, rt_copy_bytes(rt_Generic_temp));
	if (!RImplementation.o.dx10_msaa)
		HW.pContext->CopyResource(rt_Generic_temp->pTexture->surface_get(), rt_Generic_0->pTexture->surface_get());
	else
		HW.pContext->CopyResource(rt_Generic_temp->pTexture->surface_get(), rt_Generic_0_r->pTexture->surface_get());
	svp_copy_end(SVP_CP_SCENE);

	// rt_Generic_temp now mirrors rt_Generic_0, every writer below flags it so the refresh copy can drop
	bool gen0_dirty = false;

	// pip the SVP runs SSR + water like the main view, off and legacy fake SVP keep the stock skip
	// pip the deferred SSR runs on the scope at levels 0/1 (reflective surfaces), skipped at 2 (matte)
	// r__ssfx_ssr_enable is the only off switch, the o.ssfx_ssr flag is shader presence and never clears
	const bool ssr_allowed = ps_r__ssfx_ssr_enable
		&& ((svp_pass && ps_r__svp_skip_ssr < 2) || !Device.m_SecondViewport.IsSVPFrame());
	const bool use_native_ssr = (ps_r4_native_graphics && ps_r4_native_ssr && ssr_allowed
		&& m_native_gfx && m_native_gfx->HasHiZThisFrame());
	bool native_ssr_pending = false;
	if (use_native_ssr)
	{
		tm_beg(svp_stats::SEC_C_SSR);
		ID3D11ShaderResourceView* posSrv = rt_Position ? rt_Position->pTexture->get_SRView() : nullptr;
		ID3D11ShaderResourceView* diffuseSrv = rt_Color ? rt_Color->pTexture->get_SRView() : nullptr;
		ID3D11ShaderResourceView* sceneSrv = rt_Generic_temp ? rt_Generic_temp->pTexture->get_SRView() : nullptr;
		ID3D11ShaderResourceView* mvSrv = rt_ssfx_motion_vectors ? rt_ssfx_motion_vectors->pTexture->get_SRView() : nullptr;
		// Bind live high-res skybox cubemaps (sky_r_textures) instead of diffuse hemi irradiance maps
		// so off-screen puddle and surface reflections show crisp sky & clouds matching the live weather dome.
		ID3D11ShaderResourceView* env0Srv = t_envmap_0 ? t_envmap_0->get_SRView() : nullptr;
		ID3D11ShaderResourceView* env1Srv = t_envmap_1 ? t_envmap_1->get_SRView() : nullptr;
		if (!_menu_pp && g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
		{
			CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
			dxEnvDescriptorMixerRender& envdescren = *(dxEnvDescriptorMixerRender*)(&*envdesc.m_pDescriptorMixer);
			const STextureList& sky_textures = (CRenderThread::IsOnRenderThread() && envdescren.rt_snapshot_valid)
				? envdescren.rt_sky_r_textures
				: envdescren.sky_r_textures;
			if (sky_textures.size() >= 1 && sky_textures[0].second && sky_textures[0].second->get_SRView())
				env0Srv = sky_textures[0].second->get_SRView();
			if (sky_textures.size() >= 2 && sky_textures[1].second && sky_textures[1].second->get_SRView())
				env1Srv = sky_textures[1].second->get_SRView();
		}
		ID3D11ShaderResourceView* tmSrv = rt_LUM_pool[0] ? rt_LUM_pool[0]->pTexture->get_SRView() : nullptr;
		CNativeWorldGI* wgiSrc = (RImplementation.TargetMain && RImplementation.TargetMain->m_native_world_gi)
			? RImplementation.TargetMain->m_native_world_gi : m_native_world_gi;
		const bool hasWgiIbl = (!svp_pass && wgiSrc && wgiSrc->HasClipmapValid());
		m_native_gfx->DispatchSSR(posSrv, diffuseSrv, sceneSrv, mvSrv, env0Srv, env1Srv, tmSrv,
			RImplementation.o.dx10_msaa != 0, svp_pass,
			hasWgiIbl ? wgiSrc->GetSpecFallbackCB() : nullptr,
			hasWgiIbl ? wgiSrc->GetClipmapRadSrv(0) : nullptr,
			hasWgiIbl ? wgiSrc->GetClipmapRadSrv(1) : nullptr);
		native_ssr_pending = m_native_gfx->HasSsrThisFrame();
		tm_end(svp_stats::SEC_C_SSR);
	}
	else if (RImplementation.o.ssfx_ssr && ssr_allowed)
	{
		ssfx_PrevPos_Requiered = true;
		tm_beg(svp_stats::SEC_C_SSR);
		phase_ssfx_ssr(); // [SSFX] - New SSR Phase
		tm_end(svp_stats::SEC_C_SSR);
		gen0_dirty = true; // the ssr combine pass composites straight into rt_Generic_0
	}

	// Fused 4-in-1 Native Scene Composite (SSR + Sun GGX/Foliage SSS + Clustered GGX + POM Self-Shadowing)
	// Reads G-Buffer once and writes rt_Generic_0 once instead of 4 sequential fullscreen passes.
	// When only SSR is active, take the lightweight single-SRV ApplySSRToScene path instead of binding 11 SRVs.
	const bool sun_active = (m_native_gfx && m_native_gfx->GetRenderGraph().GetViewContext().bSunActive);
	const bool want_pbr = (ps_r4_native_graphics && (ps_r4_native_pbr_lighting || ps_r4_native_foliage_sss > 0.001f));
	const bool want_cluster = (ps_r4_native_graphics && ps_r4_native_pbr_lighting && ps_r4_clustered_lights && !svp_pass &&
		m_native_lighting && m_native_lighting->HasClustersThisFrame());
	const bool want_pom = (ps_r4_native_graphics && ps_r4_native_pom && ps_r4_native_pom_strength > 0.001f && !svp_pass);
	const bool want_night_contact = (ps_r4_native_graphics && ps_r4_native_contact_shadows && !svp_pass &&
		!sun_active && m_native_gfx && m_native_gfx->HasContactShadowsThisFrame());

	if ((native_ssr_pending || want_pbr || want_cluster || want_pom || want_night_contact) &&
		m_native_gfx && m_native_gfx->HasHiZThisFrame() && rt_Position && rt_Color)
	{
		ID3D11RenderTargetView* targetRtv = RImplementation.o.dx10_msaa ? rt_Generic_0_r->pRT : rt_Generic_0->pRT;
		if (native_ssr_pending && !want_pbr && !want_cluster && !want_pom && !want_night_contact)
		{
			m_native_gfx->ApplySSRToScene(targetRtv, Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight);
			gen0_dirty = true;
		}
		else
		{
			ID3D11ShaderResourceView* contactSrv = m_native_gfx->HasContactShadowsThisFrame()
				? m_native_gfx->GetContactShadowSrv() : nullptr;
			ID3D11ShaderResourceView* ssrSrv = native_ssr_pending ? m_native_gfx->GetSsrSrv() : nullptr;
			ID3D11ShaderResourceView* gtaoSrv = m_native_gfx->HasGtaoThisFrame()
				? m_native_gfx->GetGtaoSrv() : nullptr;
			ID3D11ShaderResourceView* puddleMaskSrv = m_native_gfx->HasWetnessThisFrame()
				? m_native_gfx->GetPuddleMaskSrv() : nullptr;

			const bool fusedOk = (m_native_lighting != nullptr) && m_native_lighting->ApplyFusedSceneComposite(
				m_native_gfx->GetRenderGraph(),
				targetRtv,
				rt_Position->pTexture->get_SRView(),
				rt_Color->pTexture->get_SRView(),
				contactSrv,
				ssrSrv,
				gtaoSrv,
				puddleMaskSrv,
				want_pbr,
				want_cluster,
				want_pom,
				Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight,
				RImplementation.o.dx10_msaa != 0);

			if (fusedOk)
			{
				gen0_dirty = true;
			}
			else
			{
				if (native_ssr_pending)
				{
					m_native_gfx->ApplySSRToScene(targetRtv, Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight);
					gen0_dirty = true;
				}
				if (want_pbr && m_native_lighting)
				{
					m_native_lighting->ApplyPBRLightingToScene(
						m_native_gfx->GetRenderGraph(), targetRtv,
						rt_Position->pTexture->get_SRView(), rt_Color->pTexture->get_SRView(), contactSrv,
						Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0);
					gen0_dirty = true;
				}
				if (want_cluster && m_native_lighting)
				{
					m_native_lighting->ApplyClusteredLightingToScene(
						m_native_gfx->GetRenderGraph(), targetRtv,
						rt_Position->pTexture->get_SRView(), rt_Color->pTexture->get_SRView(),
						Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0);
					gen0_dirty = true;
				}
				if (want_pom && m_native_lighting)
				{
					m_native_lighting->ApplyPOMReliefToScene(
						m_native_gfx->GetRenderGraph(), targetRtv,
						rt_Position->pTexture->get_SRView(), rt_Color->pTexture->get_SRView(),
						m_native_gfx->GetHiZSrv(),
						Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0);
					gen0_dirty = true;
				}
			}
		}
	}

	const bool use_native_water = (ps_r4_native_graphics && ps_r4_native_water
		&& m_native_gfx && m_native_gfx->HasHiZThisFrame());

	// SSS24: Dynamic rain ripples simulation (runs once per frame on main whenever water, terrain puddles, or wet surfaces consume it)
	{
		const bool use_native_wet_here = (ps_r4_native_graphics && ps_r4_native_wetness && m_native_gfx && rt_Position && rt_Color);
		const bool need_ssfx_ripples = (!use_native_water && RImplementation.o.ssfx_water)
			|| (!use_native_wet_here && (RImplementation.o.ssfx_terrain || ps_r2_ls_flags.test(R3FLAG_DYN_WET_SURF)));
		if (!svp_pass && RImplementation.o.ssfx_rain_ripples && need_ssfx_ripples)
			phase_ssfx_rain_ripples();
	}

	if (use_native_water)
	{
		tm_beg(svp_stats::SEC_C_WATER);
		if (!RImplementation.o.dx10_msaa)
			u_setrt(rt_Generic_0, 0, 0, HW.pBaseZB);
		else
			u_setrt(rt_Generic_0_r, 0, 0, rt_MSAADepth->pZRT);

		if (!RImplementation.GMBase.RGraph.mapWater.empty())
		{
			CNativeGraphics* rainSrc = (RImplementation.TargetMain && RImplementation.TargetMain->m_native_gfx)
				? RImplementation.TargetMain->m_native_gfx : m_native_gfx;
			ID3D11Texture2D* sceneTex = static_cast<ID3D11Texture2D*>(RImplementation.o.dx10_msaa
				? rt_Generic_0_r->pTexture->surface_get() : rt_Generic_0->pTexture->surface_get());
			ID3D11RenderTargetView* sceneRtv = RImplementation.o.dx10_msaa ? rt_Generic_0_r->pRT : rt_Generic_0->pRT;
			ID3D11DepthStencilView* depthDsv = RImplementation.o.dx10_msaa ? rt_MSAADepth->pZRT : HW.pBaseZB;
			ID3D11ShaderResourceView* posSrv = rt_Position ? rt_Position->pTexture->get_SRView() : nullptr;

			// Bind the live skybox cubemaps (sky_r_textures) rather than the diffuse hemi irradiance maps
			// (t_envmap_0/1) so off-screen water reflection fallbacks match the actual skybox & clouds.
			ID3D11ShaderResourceView* env0Srv = t_envmap_0 ? t_envmap_0->get_SRView() : nullptr;
			ID3D11ShaderResourceView* env1Srv = t_envmap_1 ? t_envmap_1->get_SRView() : nullptr;
			if (!_menu_pp && g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
			{
				CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
				dxEnvDescriptorMixerRender& envdescren = *(dxEnvDescriptorMixerRender*)(&*envdesc.m_pDescriptorMixer);
				const STextureList& sky_textures = (CRenderThread::IsOnRenderThread() && envdescren.rt_snapshot_valid)
					? envdescren.rt_sky_r_textures
					: envdescren.sky_r_textures;
				if (sky_textures.size() >= 1 && sky_textures[0].second && sky_textures[0].second->get_SRView())
					env0Srv = sky_textures[0].second->get_SRView();
				if (sky_textures.size() >= 2 && sky_textures[1].second && sky_textures[1].second->get_SRView())
					env1Srv = sky_textures[1].second->get_SRView();
			}

			ID3D11ShaderResourceView* tmSrv = rt_LUM_pool[0] ? rt_LUM_pool[0]->pTexture->get_SRView() : nullptr;
			ID3D11ShaderResourceView* rainOccSrv = (rainSrc && rainSrc->HasRainOcclusion()) ? rainSrc->GetRainOccSrv() : nullptr;
			const Fmatrix& rainOccVp = rainSrc ? rainSrc->GetRainOcclusionViewProj() : Fidentity;
			const bool rainOccValid = (rainSrc && rainSrc->HasRainOcclusion());

			if (m_native_gfx->RenderWater(sceneTex, sceneRtv, depthDsv, posSrv, env0Srv, env1Srv, tmSrv,
				rainOccSrv, rainOccVp, rainOccValid,
				Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight,
				RImplementation.o.dx10_msaa != 0, svp_pass, !svp_pass))
			{
				gen0_dirty = true;
			}
			_RELEASE(sceneTex);
		}
		else if (ps_r__pp_lean != 0)
		{
			svp_stats_lean_flags |= svp_stats::LEAN_WATER;
		}
		tm_end(svp_stats::SEC_C_WATER);
	}
	else
	{
		// Refresh rt_Generic_temp if native passes (SSR/PBR/Clustered/POM) modified rt_Generic_0
		// so external/fallback water reflections and refractions see the exact lit scene.
		if (gen0_dirty && !RImplementation.GMBase.RGraph.mapWater.empty())
		{
			svp_copy_begin(SVP_CP_SCENE, rt_copy_bytes(rt_Generic_temp));
			ID3DBaseTexture* dstTex = rt_Generic_temp->pTexture->surface_get();
			ID3DBaseTexture* srcTex = (!RImplementation.o.dx10_msaa ? rt_Generic_0 : rt_Generic_0_r)->pTexture->surface_get();
			HW.pContext->CopyResource(dstTex, srcTex);
			_RELEASE(dstTex);
			_RELEASE(srcTex);
			svp_copy_end(SVP_CP_SCENE);
		}

		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();

		// pip water SSR only at level 0 (the reflective water below needs it, the SSS shader discards it
		// otherwise), always on the main
		const bool water_chain = RImplementation.o.ssfx_water
			&& ((svp_pass && ps_r__svp_skip_ssr == 0) || !Device.m_SecondViewport.IsSVPFrame());
		// lean drops the whole chain with no water in the graph, one clear on the way in kills the stale reflection
		const bool lean_water = (ps_r__pp_lean != 0) && RImplementation.GMBase.RGraph.mapWater.empty();
		if (water_chain && lean_water)
		{
			if (!m_lean_water_cleared)
			{
				FLOAT ClearWater[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
				HW.pContext->ClearRenderTargetView(rt_ssfx_water->pRT, ClearWater);
				m_lean_water_cleared = true;
			}
			svp_stats_lean_flags |= svp_stats::LEAN_WATER;
		}
		tm_beg(svp_stats::SEC_C_WATER);
		if (water_chain && !lean_water)
		{
			m_lean_water_cleared = false;
			FLOAT ColorRGBA[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			HW.pContext->ClearRenderTargetView(rt_ssfx_temp->pRT, ColorRGBA);
			HW.pContext->ClearRenderTargetView(rt_ssfx_temp2->pRT, ColorRGBA);

			if (!RImplementation.o.dx10_msaa)
				u_setrt(rt_ssfx_temp, 0, 0, 0);
			else
				u_setrt(rt_ssfx_temp, 0, 0, 0);

			float w = float(Device.m_rt_view.dwWidth);
			float h = float(Device.m_rt_view.dwHeight);

			// Clamp water SSR divisor >= 1.0 so presets with invalid ssr_res > 1 (e.g. ssfx_water.x = 0.5)
			// never set an oversized viewport that clips 75% of the water SSR render target.
			const float water_res = _max(ps_ssfx_water.x, 1.0f);
			set_viewport_size(HW.pContext, w / water_res, h / water_res);

			// Render Water SSR
			RCache.set_xform_world(Fidentity);
			RImplementation.GMBase.r_dsgraph_render_water_ssr();

			// Restore Viewport
			set_viewport_size(HW.pContext, w, h);

			// Save Frame
			svp_copy_begin(SVP_CP_SCENE, rt_copy_bytes(rt_ssfx_water));
			HW.pContext->CopyResource(rt_ssfx_water->pTexture->surface_get(), rt_ssfx_temp->pTexture->surface_get());
			svp_copy_end(SVP_CP_SCENE);

			// Water SSR Blur
			phase_ssfx_water_blur();

			// Water waves (shared world-space RT; updated once per frame on main pass)
			if (!svp_pass)
				phase_ssfx_water_waves();
		}

		if (!RImplementation.o.dx10_msaa)
			u_setrt(rt_Generic_0, 0, 0, HW.pBaseZB);
		else
			u_setrt(rt_Generic_0_r, 0, 0, rt_MSAADepth->pZRT);

		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();

		// Final water rendering ( All the code above can be omitted if the Water module isn't installed )
		// pip the SSS water shader flattens the scope water (ssfx_issvp), force_water_reflect turns the
		// reflection back on for the SVP draw at level 0, do not clear the shared mapWater (main pass needs it)
		Device.m_SecondViewport.force_water_reflect = svp_pass && (ps_r__svp_skip_ssr == 0);
		RCache.set_xform_world(Fidentity);
		const u32 water_calls0 = RCache.stat.calls;
		RImplementation.GMBase.r_dsgraph_render_water(!svp_pass);
		if (RCache.stat.calls != water_calls0)
			gen0_dirty = true;
		Device.m_SecondViewport.force_water_reflect = false;
		tm_end(svp_stats::SEC_C_WATER);
	}

	tm_beg(svp_stats::SEC_C_RAIN);
	{
		if (RImplementation.o.ssfx_rain)
		{
			phase_ssfx_rain(); // Render a small color buffer to do the refraction and more

			if (!RImplementation.o.dx10_msaa)
				u_setrt(rt_Generic_0, 0, rt_ssfx_motion_vectors, HW.pBaseZB);
			else
				u_setrt(rt_Generic_0_r, 0, rt_ssfx_motion_vectors, rt_MSAADepth->pZRT);
		}

		// covers rain particles and dry-weather thunderbolts alike, both draw into rt_Generic_0
		const u32 last_calls0 = RCache.stat.calls;
		g_pGamePersistent->Environment().RenderLast(); // rain/thunder-bolts
		if (RCache.stat.calls != last_calls0)
			gen0_dirty = true;
	}
	tm_end(svp_stats::SEC_C_RAIN);

	/*if (ssfx_PrevPos_Requiered)
		HW.pContext->CopyResource(rt_ssfx_prevPos->pTexture->surface_get(), rt_Position->pTexture->surface_get());*/

	// Update rt_Generic_temp ( rain and water )
	const bool want_fwd_particle_lights = (!svp_pass && !RImplementation.o.dx10_msaa && !_menu_pp &&
		ps_r4_native_graphics && ps_r4_clustered_lights && m_native_gfx && m_native_gfx->HasHiZThisFrame() &&
		m_native_lighting && m_native_lighting->HasClustersThisFrame() && rt_Position && rt_Generic_temp && rt_Generic);

	// lean drops the refresh only when no writer touched rt_Generic_0 since the copy above
	const bool lean_glass = (ps_r__pp_lean != 0) && !gen0_dirty;
	if (RImplementation.o.ssfx_glass && lean_glass)
		svp_stats_lean_flags |= svp_stats::LEAN_GLASS;
	if ((RImplementation.o.ssfx_glass && !lean_glass) || want_fwd_particle_lights)
	{
		svp_copy_begin(SVP_CP_SCENE, rt_copy_bytes(rt_Generic_temp));
		ID3DBaseTexture* dstTex = rt_Generic_temp->pTexture->surface_get();
		ID3DBaseTexture* srcTex = (!RImplementation.o.dx10_msaa ? rt_Generic_0 : rt_Generic_0_r)->pTexture->surface_get();
		HW.pContext->CopyResource(dstTex, srcTex);
		_RELEASE(dstTex);
		_RELEASE(srcTex);
		svp_copy_end(SVP_CP_SCENE);
	}

	// Forward rendering
	tm_beg(svp_stats::SEC_C_FWD);
	{
		PIX_EVENT(Forward_rendering);

		//--DSR-- HeatVision_start
		if (!RImplementation.o.dx10_msaa)
			u_setrt(rt_Generic_0, rt_Heat, rt_ssfx_motion_vectors, HW.pBaseZB); // LDR RT
		else
			u_setrt(rt_Generic_0_r, rt_Heat, rt_ssfx_motion_vectors, RImplementation.Target->rt_MSAADepth->pZRT); // LDR RT
		//--DSR-- HeatVision_end

		RCache.set_CullMode(CULL_CCW);
		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();
		//	TODO: DX10: CHeck this!
		//g_pGamePersistent->Environment().RenderClouds	();
		const u32 fwd_calls0 = RCache.stat.calls;
		RImplementation.render_forward();

		// Forward+ Clustered Dynamic Lighting on World Smoke, Gunsmoke, Campfire Plumes & Translucent Particles
		if (want_fwd_particle_lights && RCache.stat.calls != fwd_calls0)
		{
			ID3DBaseTexture* dstTex = rt_Generic->pTexture->surface_get();
			ID3DBaseTexture* srcTex = rt_Generic_0->pTexture->surface_get();
			HW.pContext->CopyResource(dstTex, srcTex);
			_RELEASE(dstTex);
			_RELEASE(srcTex);
			m_native_lighting->ApplyForwardParticleLighting(
				m_native_gfx->GetRenderGraph(),
				rt_Generic_0->pRT,
				rt_Position->pTexture->get_SRView(),
				rt_Generic_temp->pTexture->get_SRView(),
				rt_Generic->pTexture->get_SRView(),
				Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight);
		}

		if (_menu_pp && g_pGamePersistent) g_pGamePersistent->OnRenderPPUI_main(); // PP-UI
	}
	tm_end(svp_stats::SEC_C_FWD);

	//	Igor: for volumetric lights
	//	combine light volume here
	// pip r__svp_skip_volumetric drops god rays on the scope pass (subtle at magnification)
	if (!(svp_pass && ps_r__svp_skip_volumetric))
	{
		if (ps_r4_native_graphics && ps_r4_volumetric_froxels && !svp_pass && m_froxels)
		{
			ID3D11RenderTargetView* targetRtv = RImplementation.o.dx10_msaa ? rt_Generic_0_r->pRT : rt_Generic_0->pRT;
			m_froxels->ApplyToScene(targetRtv, rt_Position->pTexture->get_SRView(),
				rt_LUM_pool[0]->pTexture->get_SRView(),
				Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0);
		}
		else if (ps_r4_native_graphics && ps_r4_volumetric_froxels && svp_pass && RImplementation.TargetMain && RImplementation.TargetMain->m_froxels)
		{
			// Zero-cost True PIP scope volumetric fog & god rays via reprojection into TargetMain's solved 3D froxel volume
			ID3D11RenderTargetView* targetRtv = RImplementation.o.dx10_msaa ? rt_Generic_0_r->pRT : rt_Generic_0->pRT;
			Fmatrix svpInvVP;
			svpInvVP.invert(Device.m_rt_view.mFullTransform);
			ID3D11ShaderResourceView* mainTmSrv = RImplementation.TargetMain->rt_LUM_pool[0]
				? RImplementation.TargetMain->rt_LUM_pool[0]->pTexture->get_SRView()
				: rt_LUM_pool[0]->pTexture->get_SRView();
			RImplementation.TargetMain->m_froxels->ApplyToScene(
				targetRtv, rt_Position->pTexture->get_SRView(), mainTmSrv,
				Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, RImplementation.o.dx10_msaa != 0,
				&svpInvVP, &Device.m_rt_view.vCameraPosition, &Device.m_rt_view.vCameraDirection);
		}
		else if (RImplementation.o.ssfx_volumetric)
		{
			if (m_bHasActiveVolumetric || m_bHasActiveVolumetric_spot)
				phase_combine_volumetric();
		}
		else
		{
			if (m_bHasActiveVolumetric)
				phase_combine_volumetric();
		}
	}

	// Perform blooming filter and distortion if needed
	RCache.set_Stencil(FALSE);

	if (RImplementation.o.dx10_msaa)
	{
		// we need to resolve rt_Generic_1 into rt_Generic_1_r
		HW.pContext->ResolveSubresource(rt_Generic_1->pTexture->surface_get(), 0,
		                                rt_Generic_1_r->pTexture->surface_get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
		HW.pContext->ResolveSubresource(rt_Generic_0->pTexture->surface_get(), 0,
		                                rt_Generic_0_r->pTexture->surface_get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
	}

	phase_bus(ShaderBus::stage_scene);

	bus_readback_capture(ShaderBus::readback_scene, rt_Generic_0->pSurface);
	// for msaa we need a resolved color buffer - Holger
	tm_beg(svp_stats::SEC_C_BLOOM);
	phase_bloom(); // HDR RT invalidated here
	tm_end(svp_stats::SEC_C_BLOOM);

	//RImplementation.rmNormal();
	//u_setrt(rt_Generic_1,0,0,HW.pBaseZB);

	// Distortion filter
	BOOL bDistort = RImplementation.o.distortion_enabled; // This can be modified
	{
		if ((
			0 == RImplementation.GMBase.RGraph.mapStaticSorted.Distort.size() &&
			0 == RImplementation.GMBase.RGraph.mapDynamicSorted.Distort.size() &&
			0 == RImplementation.GMBase.RGraph.mapHUDSorted.Distort.size()
			) && !_menu_pp
		)		
			bDistort = FALSE;
		if (bDistort)
		{
			PIX_EVENT(render_distort_objects);
			FLOAT ColorRGBA[4] = {127.0f / 255.0f, 127.0f / 255.0f, 0.0f, 127.0f / 255.0f};
			if (!RImplementation.o.dx10_msaa)
			{
				u_setrt(rt_Generic_1, 0, 0, HW.pBaseZB); // Now RT is a distortion mask
				HW.pContext->ClearRenderTargetView(rt_Generic_1->pRT, ColorRGBA);
			}
			else
			{
				u_setrt(rt_Generic_1_r, 0, 0, RImplementation.Target->rt_MSAADepth->pZRT);
				// Now RT is a distortion mask
				HW.pContext->ClearRenderTargetView(rt_Generic_1_r->pRT, ColorRGBA);
			}
			RCache.set_CullMode(CULL_CCW);
			RCache.set_Stencil(FALSE);
			RCache.set_ColorWriteEnable();
			//CHK_DX(HW.pDevice->Clear	( 0L, NULL, D3DCLEAR_TARGET, color_rgba(127,127,0,127), 1.0f, 0L));
			RImplementation.GMBase.r_dsgraph_render_distort();
			if (g_pGamePersistent) g_pGamePersistent->OnRenderPPUI_PP(); // PP-UI
			// pip the composited lens must not warp, stamp the mask neutral over its footprint
			if (ps_r__svp_distort_guard && Device.true_pip_on && this == RImplementation.TargetMain
				&& Device.IsRenderSVPActive()
				&& !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
			{
				if (ps_r__svp_stats) ++svp_stats_distort_guard; // overlay proof the distort guard stamped
				svp_ledger_distort_guard = 1;
				EnsureScopeShaders();
				draw_scope(s_svp_distort_stamp, []() { RCache.set_c("scope_phase", 0); });
			}
		}
	}

	/*
	   if( RImplementation.o.dx10_msaa )
	   {
	      // we need to resolve rt_Generic_1 into rt_Generic_1_r
	      if( bDistort )
	         HW.pDevice->ResolveSubresource( rt_Generic_1_r->pTexture->surface_get(), 0, rt_Generic_1->pTexture->surface_get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM );
	   }
	   */
	RCache.set_Stencil(FALSE);




	// Mutual exclusion: Native 3D Froxel Volumetrics replace both legacy screen-space sunshafts
	// and legacy multi-pass fog scattering so they never double-run on top of each other.
	const bool native_froxels_active = (ps_r4_native_graphics && ps_r4_volumetric_froxels &&
		((!svp_pass && m_froxels) || (svp_pass && RImplementation.TargetMain && RImplementation.TargetMain->m_froxels)));
	const bool native_post_ready = (ps_r4_native_graphics && !_menu_pp && !svp_pass &&
		m_native_gfx && m_native_gfx->HasHiZThisFrame() && m_native_post != nullptr);
	const bool native_dof_active = (native_post_ready && ps_r4_native_dof != 0 && ps_r4_native_dof_strength > 0.01f);
	const bool native_mblur_active = (native_post_ready && ps_r4_native_mblur != 0 && ps_r4_native_mblur_strength > 0.01f);
	const bool native_visor_active = (native_post_ready && ps_r4_native_visor_rain != 0 && ps_r4_native_visor_rain_strength > 0.01f);
	const bool native_bloom_active = (ps_r4_native_graphics && ps_r4_native_bloom && m_native_gfx &&
		m_native_gfx->HasHiZThisFrame() && rt_Generic_0 != nullptr);

	if (!_menu_pp && !native_froxels_active)
	{
		if (ps_sunshafts_mode == R2SS_SCREEN_SPACE || ps_sunshafts_mode == R2SS_COMBINE_SUNSHAFTS)
		{
			tm_beg(svp_stats::SEC_C_SUNSHAFT);
			phase_sunshafts();
			tm_end(svp_stats::SEC_C_SUNSHAFT);
		}
	}

	const bool run_legacy_fog_scat = (!native_froxels_active && RImplementation.o.ssfx_fog && ps_ssfx_fog_scattering > 0);
	if (run_legacy_fog_scat)
	{
		tm_beg(svp_stats::SEC_C_FOG);
		phase_ssfx_fog_scattering();
		tm_end(svp_stats::SEC_C_FOG);
	}

	// pip with DLSS on, skip the SVP engine AA/post so rt_Generic_0$svp stays aliased + jittered for the
	// eval (DLSS does its own reconstruction), main + off + gate-0 keep the stock AA path unchanged
	const bool svp_dlss_skip_aa = (ps_r__svp_dlss != 0 && Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp);
	const bool native_temporal_wanted = (ps_r4_native_graphics != 0) &&
		((ps_r4_upscaler >= 2) || (ps_r4_upscaler == 1 && ps_r4_native_taa != 0));
	const bool native_taa_ready = (native_temporal_wanted && m_native_gfx && m_native_gfx->HasHiZThisFrame());
	const bool legacy_taa_wanted = (ps_r4_native_graphics == 0) && RImplementation.o.ssfx_taa && (ps_ssfx_taa.x > 0);

	// pip the SVP runs TAA before motion blur + the lens paint so it reprojects with the SVP's own
	// motion vectors, the main view keeps its TAA at the end (below)
	if ((native_taa_ready || legacy_taa_wanted) &&
		Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp && !svp_dlss_skip_aa)
	{
		phase_ssfx_taa();
	}

	// pip r__svp_skip_motionblur drops motion blur on the scope pass, magnified blur is an artifact
	if (!native_mblur_active && RImplementation.o.ssfx_motionblur && ps_ssfx_motionblur.y > 0 && !svp_dlss_skip_aa
		&& !(svp_pass && ps_r__svp_skip_motionblur))
	{
		phase_ssfx_motion_blur();
	}

	// pip composite the lens once on the MAIN view only, whenever a 3DSS scope is aimed under true_pip
	// (magnified or a 1x reflex/eyepiece was captured), true_pip off keeps the stock scope_3D_fake_enabled gate.
	// When true_pip is OFF and DLSS / FSR / Native TAA is active, defer legacy 3DSS reticle rendering until
	// AFTER upscaling/TAA so the scope samples the crisp display-res reconstructed image instead of digitally
	// stretching a low-res render target and letting TAA/DLSS smear the zoomed interior and reticle.
	const bool isMainTarget = (this == RImplementation.TargetMain);
	const bool svp_pass_now = Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp;
	const bool hwUpscalerReady = (isMainTarget && !svp_pass_now && ps_r4_upscaler >= 2 &&
		CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler) && !RImplementation.o.dx10_msaa);
	const bool isScaledMain = (isMainTarget && !svp_pass_now && IsScaled() && rt_scene_aa && rt_scene_final);
	const bool defer_legacy_3dss = (isMainTarget && !Device.true_pip_on && scope_3D_fake_enabled
		&& m_native_gfx && (isScaledMain || native_taa_ready || hwUpscalerReady));

	if (isMainTarget && !defer_legacy_3dss
		&& (scope_3D_fake_enabled
			|| (Device.true_pip_on
				&& (Device.IsRenderSVPActive()
					|| !RImplementation.GMBase.RGraph.mapReflexHUDSorted.empty()
					|| !RImplementation.GMBase.RGraph.mapTransparentHUDSorted.empty()
					|| !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty()))))
	{
		svp_stats::cpu_begin(svp_stats::CPU_LENS);
		phase_3DSSReticle(); // Redotix99 3D Shader Based Scopes / pip true-PiP lens composite
		svp_stats::cpu_end(svp_stats::CPU_LENS);
	}

	extern Fvector4 ps_dev_param_8;
	const bool nvg_or_hv = (ps_r2_nightvision > 0 || ps_r2_heatvision > 0 || floorf(ps_dev_param_8.x) >= 1.0f);
	const bool run_legacy_dof = (!native_dof_active && ps_r2_ls_flags.test(R2FLAG_DOF) && !(svp_pass_now && ps_r__svp_skip_dof));
	const bool run_legacy_pp_bloom = (!RImplementation.o.ssfx_bloom && !native_bloom_active);
	const bool scope_needs_blur = (scope_fake_enabled || Device.IsRenderSVPActive() || !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty());

	// Only run the 6-pass pyramid phase_blur() when an active consumer actually reads rt_blur_2/4/8
	// (legacy DoF, legacy fog scattering, NVG, legacy pp_bloom, or active scope shaders).
	const bool need_phase_blur = (run_legacy_dof || run_legacy_fog_scat || run_legacy_pp_bloom || nvg_or_hv || scope_needs_blur);
	if (need_phase_blur && ((Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp) || !Device.m_SecondViewport.IsSVPFrame()))
	{
		tm_beg(svp_stats::SEC_C_BLUR);
		phase_blur();
		tm_end(svp_stats::SEC_C_BLUR);
	}

	//Compute bloom (new)
	if (native_bloom_active)
	{
		if (RImplementation.o.ssfx_bloom && rt_ssfx_bloom1)
			HW.pContext->ClearRenderTargetView(rt_ssfx_bloom1->pRT, ColorRGBA);

		if ((Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp && ps_r__svp_bloom)
			|| !Device.m_SecondViewport.IsSVPFrame())
		{
			tm_beg(svp_stats::SEC_C_BLOOM);
			const bool hdr10_bloom = (RImplementation.o.dx11_hdr10 && ps_r4_hdr10_bloom_on);
			if (!nvg_or_hv && !hdr10_bloom && !_menu_pp)
			{
				m_native_gfx->DispatchAndExportBloom(
					rt_Generic_0->pTexture->get_SRView(),
					rt_Generic_0->pRT,
					Device.m_rt_view.dwWidth,
					Device.m_rt_view.dwHeight,
					svp_pass);
			}
			tm_end(svp_stats::SEC_C_BLOOM);
		}
	}
	else if (RImplementation.o.ssfx_bloom)
	{
		// pip run bloom on the SVP pass too so magnified bright sources flare (per-target buffers)
		if ((Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp && ps_r__svp_bloom)
			|| !Device.m_SecondViewport.IsSVPFrame())
		{
			tm_beg(svp_stats::SEC_C_BLOOM);
			phase_ssfx_bloom();
			tm_end(svp_stats::SEC_C_BLOOM);
		}
		else
			HW.pContext->ClearRenderTargetView(rt_ssfx_bloom1->pRT, ColorRGBA);
	}
	else
	{
		phase_pp_bloom();
	}
	
	// pip dof/lut run in the SVP combine AND again over the composited lens in the main pass, the
	// skip cvars land each exactly once on scope pixels (default 0 keeps the current doubled look)
	if (run_legacy_dof)
	{
		tm_beg(svp_stats::SEC_C_DOF);
		phase_dof();
		tm_end(svp_stats::SEC_C_DOF);
	}

	// lean drops the lut grade and its copy back, only once the resolved shader verifies as a passthrough
	const bool lut_stock_skip = (svp_pass_now && ps_r__svp_skip_lut) != 0;
	const bool lean_lut = (ps_r__pp_lean != 0) && lean_lut_identity();
	if (!lut_stock_skip && lean_lut)
		svp_stats_lean_flags |= svp_stats::LEAN_LUT;
	if (!lut_stock_skip && !lean_lut)
	{
		tm_beg(svp_stats::SEC_C_LUT);
		phase_lut();
		tm_end(svp_stats::SEC_C_LUT);
	}

	// pip the eye side overlays apply once on the main pass
	if(ps_r2_mask_control.x > 0 && !svp_pass_now)
	{
		phase_gasmask_dudv();
		if (ps_r2_drops_control.x > 0 && !native_visor_active)
		{
			phase_gasmask_drops();
		}
	}

	if (ps_r2_nightvision > 0 && !svp_pass_now)
	{
		if (!svp_nvg_pass())
			phase_nightvision();
	}

	//--DSR-- HeatVision_start
	if (ps_r2_heatvision > 0 && !svp_pass_now)
		phase_heatvision();
	//--DSR-- HeatVision_end

	// pip the physical scope renders the sight when the true-PiP SVP is live, the 2D shader-scope
	// overlay (crookr fakescope) would paint its own floating reticle over the rigid image
	if (scope_fake_enabled && !(Device.true_pip_on && Device.IsRenderSVPActive()))
	{
		phase_fakescope(); //crookr
	}

	// main + off path TAA / Hardware Upscaler at the stock position (the true-PiP SVP ran its TAA early, above)
    //SMAA (skip when Native TAA or a hardware temporal upscaler is active so sub-pixel jittered edges stay intact)
	if (ps_smaa_quality && !svp_dlss_skip_aa && !hwUpscalerReady && !native_taa_ready)
	{
        //PIX_EVENT(SMAA);
        phase_smaa();
        RCache.set_Stencil(FALSE);
    }
	
	if ((native_taa_ready || legacy_taa_wanted || hwUpscalerReady || isScaledMain) &&
		!(Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp))
	{
		tm_beg(svp_stats::SEC_C_TAA);
		phase_ssfx_taa();
		tm_end(svp_stats::SEC_C_TAA);
	}

	if (ssfx_PrevPos_Requiered)
	{
		svp_copy_begin(SVP_CP_HIST, rt_copy_bytes(rt_ssfx_prevPos));
		ID3DBaseTexture* dstPrevPos = rt_ssfx_prevPos->pTexture->surface_get();
		ID3DBaseTexture* srcPos = rt_Position->pTexture->surface_get();
		HW.pContext->CopyResource(dstPrevPos, srcPos);
		_RELEASE(dstPrevPos);
		_RELEASE(srcPos);
		svp_copy_end(SVP_CP_HIST);
	}

	// When dynamic render resolution is active, switch to native display resolution after upscaling
	// so post-DLSS 3DSS scopes, AgX, combine_2, phase_pp, and all HUD/UI/ImGui render at 100% display resolution.
	static const shared_str s_rtNameGeneric0(r2_RT_generic0);
	static const shared_str s_rtNameAlbedo(r2_RT_albedo);
	static const shared_str s_rtNameGeneric(r2_RT_generic);
	static const shared_str s_rtNamePos(r2_RT_P);
	if (isScaledMain)
	{
		SwitchToDisplayResolution();
		RCache.override_Texture(s_rtNameGeneric0, rt_scene_aa->pTexture);
		if (rt_upscaled_pos && rt_upscaled_pos->pTexture)
			RCache.override_Texture(s_rtNamePos, rt_upscaled_pos->pTexture);
	}

	// Deferred legacy 3DSS reticle pass (r__svpscope 0 + DLSS/FSR/Native TAA):
	// Renders after upscaling/TAA at full display resolution so scopes sample crisp upscaled pixels
	// and neither the magnified view nor the reticle is smeared by temporal accumulation.
	bool displayDepthCopied = false;
	if (defer_legacy_3dss && !RImplementation.GMBase.RGraph.mapScopeHUDSorted.empty())
	{
		svp_stats::cpu_begin(svp_stats::CPU_LENS);
		if (isScaledMain && rt_scene_aa && rt_scene_final && rt_upscaled_pos)
		{
			static const shared_str s_rtNameGenericTemp("$user$generic_temp");
			static const shared_str s_rtNameGeneric2(r2_RT_generic2);
			static const shared_str s_rtNameHeat("$user$heat");

			if (m_scaledDepthSrv && HW.secret_pBaseZB)
			{
				m_native_gfx->CopyDepthToDsv(m_scaledDepthSrv, HW.secret_pBaseZB, DisplayWidth, DisplayHeight);
				displayDepthCopied = true;
			}
			else if (HW.secret_pBaseZB)
				HW.pContext->ClearDepthStencilView(HW.secret_pBaseZB, D3D_CLEAR_DEPTH | D3D_CLEAR_STENCIL, 1.0f, 0);

			m_native_gfx->CopyTextureToRtv(rt_scene_final->pRT, rt_scene_aa->pTexture->get_SRView(), DisplayWidth, DisplayHeight);

			RCache.override_Texture(s_rtNameGenericTemp, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameGeneric2, rt_upscaled_pos->pTexture);
			if (rt_upscaled_heat && rt_upscaled_heat->pTexture)
				RCache.override_Texture(s_rtNameHeat, rt_upscaled_heat->pTexture);

			u_setrt(rt_scene_aa, rt_upscaled_pos, 0, HW.secret_pBaseZB);
			RCache.set_CullMode(CULL_CCW);
			RCache.set_Stencil(FALSE);
			RCache.set_ColorWriteEnable();

			RImplementation.render_Reticle();

			if (rt_Generic_temp && rt_Generic_temp->pTexture)
				RCache.override_Texture(s_rtNameGenericTemp, rt_Generic_temp->pTexture);
			if (rt_Generic_2 && rt_Generic_2->pTexture)
				RCache.override_Texture(s_rtNameGeneric2, rt_Generic_2->pTexture);
			if (rt_Heat && rt_Heat->pTexture)
				RCache.override_Texture(s_rtNameHeat, rt_Heat->pTexture);
		}
		else
		{
			phase_3DSSReticle();
		}
		svp_stats::cpu_end(svp_stats::CPU_LENS);
	}

	// pip clear the scope capture maps at the main-pass tail after every consumer (lens composite,
	// nvg split, taa mask stamp, deferred legacy 3DSS), unconditional of the taa path
	if (isMainTarget)
	{
		RImplementation.GMBase.RGraph.mapScopeHUDSorted.clear();
		RImplementation.GMBase.RGraph.mapScopeHUDObjective.clear();
		RImplementation.GMBase.RGraph.mapReflexHUDSorted.clear();
		RImplementation.GMBase.RGraph.mapTransparentHUDSorted.clear();
	}

	// Native AgX Filmic Tonemapping (SDR only; automatically defers to HDR10, NVG, and HeatVision)
	// Skip on SVP pass so True PIP scope pixels are tonemapped exactly once on the main pass after lens composite.
	const bool native_agx_enabled = (ps_r4_native_graphics && ps_r4_native_tonemap > 0 &&
		!RImplementation.o.dx11_hdr10 && !_menu_pp &&
		ps_r2_nightvision == 0 && ps_r2_heatvision == 0 &&
		m_native_gfx && m_native_gfx->HasHiZThisFrame() && rt_Generic_0 && rt_Generic);
	const bool use_native_agx = native_agx_enabled && !svp_pass_now;
	if (use_native_agx)
	{
		if (isScaledMain)
		{
			ID3D11Texture2D* agxTmpTex = nullptr;
			ID3D11ShaderResourceView* agxTmpSrv = nullptr;
			if (m_native_gfx->EnsureUpscaleOutput(DisplayWidth, DisplayHeight, RImplementation.o.dx11_hdr10 != 0, &agxTmpTex, &agxTmpSrv))
			{
				ID3DBaseTexture* srcSceneAa = rt_scene_aa->pTexture->surface_get();
				HW.pContext->CopyResource(agxTmpTex, srcSceneAa);
				_RELEASE(srcSceneAa);
				m_native_gfx->ApplyAgXTonemap(rt_scene_aa->pRT, agxTmpSrv,
					DisplayWidth, DisplayHeight,
					ps_r4_native_tonemap, ps_r2_tnmp_exposure);
			}
		}
		else
		{
			ID3DBaseTexture* dstGen = rt_Generic->pTexture->surface_get();
			ID3DBaseTexture* srcGen0 = rt_Generic_0->pTexture->surface_get();
			HW.pContext->CopyResource(dstGen, srcGen0);
			_RELEASE(dstGen);
			_RELEASE(srcGen0);
			m_native_gfx->ApplyAgXTonemap(rt_Generic_0->pRT, rt_Generic->pTexture->get_SRView(),
				Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight,
				ps_r4_native_tonemap, ps_r2_tnmp_exposure);
		}
	}

	// Native Compute Post-Processing: Separable Bokeh ADS DoF, McGuire Tile-Max Motion Blur & Visor Raindrops
	if (ps_r4_native_graphics && !_menu_pp && !svp_pass && m_native_gfx && m_native_gfx->HasHiZThisFrame() && m_native_post)
	{
		ID3D11Texture2D* postSceneTex = static_cast<ID3D11Texture2D*>(isScaledMain
			? rt_scene_aa->pTexture->surface_get()
			: rt_Generic_0->pTexture->surface_get());
		ID3D11ShaderResourceView* postSceneSrv = isScaledMain
			? rt_scene_aa->pTexture->get_SRView()
			: rt_Generic_0->pTexture->get_SRView();
		ID3D11ShaderResourceView* postPosSrv = (isScaledMain && rt_upscaled_pos)
			? rt_upscaled_pos->pTexture->get_SRView()
			: (rt_Position ? rt_Position->pTexture->get_SRView() : nullptr);
		ID3D11ShaderResourceView* postMvSrv = rt_ssfx_motion_vectors
			? rt_ssfx_motion_vectors->pTexture->get_SRView() : nullptr;
		const u32 postW = isScaledMain ? DisplayWidth : Device.m_rt_view.dwWidth;
		const u32 postH = isScaledMain ? DisplayHeight : Device.m_rt_view.dwHeight;
		const bool isPipOn = Device.true_pip_on && Device.IsRenderSVPActive();
		const bool isIndoors = (Device.m_rt_env.hemi_color.magnitude() < 0.04f);

		m_native_post->ExecutePostPasses(
			m_native_gfx->GetRenderGraph(),
			postSceneTex, postSceneSrv, postPosSrv, postMvSrv,
			m_native_gfx->GetSTBNBlueNoiseSrv(),
			postW, postH,
			isScaledMain ? false : (RImplementation.o.dx10_msaa != 0),
			svp_pass, isPipOn, isIndoors);
		_RELEASE(postSceneTex);
	}

	// Post-upscaling 100% native display-resolution HUD screens (3D PDA pda_overlay & :afterupscaling(true) shaders):
	// Rendered after DLSS/FSR/TAA, AgX, DoF, and Motion Blur so text and maps stay razor sharp at full display res
	// while still depth-testing accurately against the PDA bezel and hands.
	if (isMainTarget && !svp_pass_now && !RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.empty())
	{
		PIX_EVENT(HUD_AFTER_UPSCALING);
		if (isScaledMain && rt_scene_aa)
		{
			if (!displayDepthCopied)
			{
				if (m_scaledDepthSrv && HW.secret_pBaseZB && m_native_gfx)
				{
					m_native_gfx->CopyDepthToDsv(m_scaledDepthSrv, HW.secret_pBaseZB, DisplayWidth, DisplayHeight);
					displayDepthCopied = true;
				}
				else if (HW.secret_pBaseZB)
					HW.pContext->ClearDepthStencilView(HW.secret_pBaseZB, D3D_CLEAR_DEPTH | D3D_CLEAR_STENCIL, 1.0f, 0);
			}
			u_setrt(rt_scene_aa, 0, 0, HW.secret_pBaseZB);
		}
		else
		{
			u_setrt(rt_Generic_0, 0, 0, HW.pBaseZB);
		}
		RCache.set_CullMode(CULL_CCW);
		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();
		RImplementation.GMBase.r_dsgraph_render_hud_after_upscaling();
	}
	else if (isMainTarget && !RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.empty())
	{
		RImplementation.GMBase.RGraph.mapHUDAfterUpscaling.clear();
	}

	// PP enabled ?
	//	Render to RT texture to be able to copy RT even in windowed mode.
	BOOL PP_Complex = u_need_PP() | (BOOL)RImplementation.m_bMakeAsyncSS;
	if (_menu_pp) PP_Complex = FALSE;

	// HOLGER - HACK
	PP_Complex = TRUE;

	// Combine everything + perform AA
	if (isScaledMain)
	{
		if (PP_Complex) u_setrt(rt_scene_final, 0, 0, HW.secret_pBaseZB); // Display-res LDR/HDR RT
		else u_setrt(Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, HW.secret_pBaseRT, NULL, NULL, HW.secret_pBaseZB);
	}
	else if (RImplementation.o.dx10_msaa)
	{
		if (PP_Complex) u_setrt(rt_Generic, 0, 0, HW.pBaseZB); // LDR RT
		else u_setrt(Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, HW.pBaseRT,NULL,NULL, HW.pBaseZB);
	}
	else
	{
		if (PP_Complex) u_setrt(rt_Color, 0, 0, HW.pBaseZB); // LDR RT
		else u_setrt(Device.m_rt_view.dwWidth, Device.m_rt_view.dwHeight, HW.pBaseRT,NULL,NULL, HW.pBaseZB);
	}
	//. u_setrt				( Device.m_rt_view.dwWidth,Device.m_rt_view.dwHeight,HW.pBaseRT,NULL,NULL,HW.pBaseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);


	tm_beg(svp_stats::SEC_C_COMBINE2);
	if (1)
	{
		PIX_EVENT(combine_2);
		//
		struct v_aa
		{
			Fvector4 p;
			Fvector2 uv0;
			Fvector2 uv1;
			Fvector2 uv2;
			Fvector2 uv3;
			Fvector2 uv4;
			Fvector4 uv5;
			Fvector4 uv6;
		};

		float _w = float(Device.m_rt_view.dwWidth);
		float _h = float(Device.m_rt_view.dwHeight);
		float ddw = 1.f / _w;
		float ddh = 1.f / _h;
		p0.set(.5f / _w, .5f / _h);
		p1.set((_w + .5f) / _w, (_h + .5f) / _h);

		// Fill vertex buffer
		v_aa* pv = (v_aa*)RCache.Vertex.Lock(4, g_aa_AA->vb_stride, Offset);
		pv->p.set(EPS, float(_h + EPS), EPS, 1.f);
		pv->uv0.set(p0.x, p1.y);
		pv->uv1.set(p0.x - ddw, p1.y - ddh);
		pv->uv2.set(p0.x + ddw, p1.y + ddh);
		pv->uv3.set(p0.x + ddw, p1.y - ddh);
		pv->uv4.set(p0.x - ddw, p1.y + ddh);
		pv->uv5.set(p0.x - ddw, p1.y, p1.y, p0.x + ddw);
		pv->uv6.set(p0.x, p1.y - ddh, p1.y + ddh, p0.x);
		pv++;
		pv->p.set(EPS, EPS, EPS, 1.f);
		pv->uv0.set(p0.x, p0.y);
		pv->uv1.set(p0.x - ddw, p0.y - ddh);
		pv->uv2.set(p0.x + ddw, p0.y + ddh);
		pv->uv3.set(p0.x + ddw, p0.y - ddh);
		pv->uv4.set(p0.x - ddw, p0.y + ddh);
		pv->uv5.set(p0.x - ddw, p0.y, p0.y, p0.x + ddw);
		pv->uv6.set(p0.x, p0.y - ddh, p0.y + ddh, p0.x);
		pv++;
		pv->p.set(float(_w + EPS), float(_h + EPS), EPS, 1.f);
		pv->uv0.set(p1.x, p1.y);
		pv->uv1.set(p1.x - ddw, p1.y - ddh);
		pv->uv2.set(p1.x + ddw, p1.y + ddh);
		pv->uv3.set(p1.x + ddw, p1.y - ddh);
		pv->uv4.set(p1.x - ddw, p1.y + ddh);
		pv->uv5.set(p1.x - ddw, p1.y, p1.y, p1.x + ddw);
		pv->uv6.set(p1.x, p1.y - ddh, p1.y + ddh, p1.x);
		pv++;
		pv->p.set(float(_w + EPS), EPS, EPS, 1.f);
		pv->uv0.set(p1.x, p0.y);
		pv->uv1.set(p1.x - ddw, p0.y - ddh);
		pv->uv2.set(p1.x + ddw, p0.y + ddh);
		pv->uv3.set(p1.x + ddw, p0.y - ddh);
		pv->uv4.set(p1.x - ddw, p0.y + ddh);
		pv->uv5.set(p1.x - ddw, p0.y, p0.y, p1.x + ddw);
		pv->uv6.set(p1.x, p0.y - ddh, p0.y + ddh, p1.x);
		pv++;
		RCache.Vertex.Unlock(4, g_aa_AA->vb_stride);

		//	Set up variable


		// Draw COLOR
		if (!RImplementation.o.dx10_msaa)
		{
			if (ps_r2_ls_flags.test(R2FLAG_AA)) RCache.set_Element(s_combine->E[bDistort ? 3 : 1]);
				// look at blender_combine.cpp
			else RCache.set_Element(s_combine->E[bDistort ? 4 : 2]); // look at blender_combine.cpp
		}
		else
		{
			if (ps_r2_ls_flags.test(R2FLAG_AA)) RCache.set_Element(s_combine_msaa[0]->E[bDistort ? 3 : 1]);
				// look at blender_combine.cpp
			else RCache.set_Element(s_combine_msaa[0]->E[bDistort ? 4 : 2]); // look at blender_combine.cpp
		}
		RCache.set_c("e_barrier", ps_r2_aa_barier.x, ps_r2_aa_barier.y, ps_r2_aa_barier.z, 0);
		RCache.set_c("e_weights", ps_r2_aa_weight.x, ps_r2_aa_weight.y, ps_r2_aa_weight.z, 0);
		RCache.set_c("e_kernel", ps_r2_aa_kernel, ps_r2_aa_kernel, ps_r2_aa_kernel, 0);
		RCache.set_c("m_current", Matrix_current);
		RCache.set_c("m_previous", Matrix_previous);
		RCache.set_c("m_blur", m_blur_scale.x, m_blur_scale.y, 0, 0);
		/////lvutner		
		RCache.set_c("mask_control", ps_r2_mask_control.x, ps_r2_mask_control.y, ps_r2_mask_control.z, ps_r2_mask_control.w);

		RCache.set_c("tnmp_a", ps_r2_tnmp_a);
		RCache.set_c("tnmp_b", ps_r2_tnmp_b);
		RCache.set_c("tnmp_c", ps_r2_tnmp_c);
		RCache.set_c("tnmp_d", ps_r2_tnmp_d);
		RCache.set_c("tnmp_e", ps_r2_tnmp_e);
		RCache.set_c("tnmp_f", ps_r2_tnmp_f);
		RCache.set_c("tnmp_w", ps_r2_tnmp_w);

		RCache.set_c("tnmp_exposure", ps_r2_tnmp_exposure);
		RCache.set_c("tnmp_gamma", ps_r2_tnmp_gamma);
		RCache.set_c("tnmp_onoff", native_agx_enabled ? 0.0f : ps_r2_tnmp_onoff);

		//////////

		RCache.set_Geometry(g_aa_AA);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
	tm_end(svp_stats::SEC_C_COMBINE2);
	RCache.set_Stencil(FALSE);

	if (RImplementation.o.dx11_hdr10 && !isScaledMain) {
		// TODO: we should be able to avoid a copy if both are enabled
		if (ps_r4_hdr10_bloom_on) {
			ID3DBaseTexture* dstG0 = rt_Generic_0->pTexture->surface_get();
			ID3DBaseTexture* srcCol = rt_Color->pTexture->surface_get();
			HW.pContext->CopyResource(dstG0, srcCol);
			_RELEASE(dstG0);
			_RELEASE(srcCol);
			phase_hdr10_bloom(); // samples from rt_Generic_0, writes to rt_Color
		}
		if (ps_r4_hdr10_flare_on) {
			ID3DBaseTexture* dstG0 = rt_Generic_0->pTexture->surface_get();
			ID3DBaseTexture* srcCol = rt_Color->pTexture->surface_get();
			HW.pContext->CopyResource(dstG0, srcCol);
			_RELEASE(dstG0);
			_RELEASE(srcCol);
			phase_hdr10_lens_flare(); // samples from rt_Generic_0, writes to rt_Color
		}
	}

	//	if FP16-BLEND !not! supported - draw flares here, overwise they are already in the bloom target
	/* if (!RImplementation.o.fp16_blend)*/
	if (ps_r2_anomaly_flags.test(R2_AN_FLAG_FLARES) && ps_r2_heatvision == 0) //--DSR-- HeatVision
		g_pGamePersistent->Environment().RenderFlares(); // lens-flares

	phase_bus(ShaderBus::stage_post);

	//	PP-if required
	// pip the svp pass skips phase_pp, it writes the real backbuffer
	if (PP_Complex && !(Device.true_pip_on && Device.m_SecondViewport.m_render_pass_is_svp))
	{
		static const shared_str s_rtNameSceneFinal(r2_RT_scene_final);
		static const shared_str s_rtNameSceneAA(r2_RT_scene_aa);
		if (isScaledMain)
		{
			RCache.override_Texture(s_rtNameAlbedo, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameGeneric, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameSceneFinal, rt_scene_final->pTexture);
			RCache.override_Texture(s_rtNameSceneAA, rt_scene_aa->pTexture);
		}
		else if (isMainTarget)
		{
			// Ensure shader packs sampling $user$scene_final / $user$scene_aa see the unscaled targets cleanly
			ref_rt& finalSrc = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;
			if (finalSrc && finalSrc->pTexture)
				RCache.override_Texture(s_rtNameSceneFinal, finalSrc->pTexture);
			if (rt_Generic_0 && rt_Generic_0->pTexture)
				RCache.override_Texture(s_rtNameSceneAA, rt_Generic_0->pTexture);
		}
		PIX_EVENT(phase_pp);
		tm_beg(svp_stats::SEC_C_COMBINE2);
		phase_pp();
		tm_end(svp_stats::SEC_C_COMBINE2);
	}

	if (isScaledMain)
	{
		RCache.override_Texture(s_rtNameGeneric0, rt_Generic_0->pTexture);
		RCache.override_Texture(s_rtNameAlbedo, rt_Color->pTexture);
		RCache.override_Texture(s_rtNameGeneric, rt_Generic->pTexture);
		if (rt_Position && rt_Position->pTexture)
			RCache.override_Texture(s_rtNamePos, rt_Position->pTexture);
	}

	//	Re-adapt luminance
	RCache.set_Stencil(FALSE);

	//*** exposure-pipeline-clear
	{
		std::swap(rt_LUM_pool[0], rt_LUM_pool[1]);
		t_LUM_src->surface_set(NULL);
		t_LUM_dest->surface_set(NULL);
	}

#ifdef DEBUG
	RCache.set_CullMode	( CULL_CCW );
	static	xr_vector<Fplane>		saved_dbg_planes;
	if (bDebug)		saved_dbg_planes= dbg_planes;
	else			dbg_planes		= saved_dbg_planes;
	if (1) for (u32 it=0; it<dbg_planes.size(); it++)
	{
		Fplane&		P	=	dbg_planes[it];
		Fvector		zero	;
		zero.mul	(P.n,P.d);
		
		Fvector             L_dir,L_up=P.n,L_right;
		L_dir.set           (0,0,1);                if (_abs(L_up.dotproduct(L_dir))>.99f)  L_dir.set(1,0,0);
		L_right.crossproduct(L_up,L_dir);           L_right.normalize       ();
		L_dir.crossproduct  (L_right,L_up);         L_dir.normalize         ();

		Fvector				p0,p1,p2,p3;
		float				sz	= 100.f;
		p0.mad				(zero,L_right,sz).mad	(L_dir,sz);
		p1.mad				(zero,L_right,sz).mad	(L_dir,-sz);
		p2.mad				(zero,L_right,-sz).mad	(L_dir,-sz);
		p3.mad				(zero,L_right,-sz).mad	(L_dir,+sz);
		RCache.dbg_DrawTRI	(Fidentity,p0,p1,p2,0xffffffff);
		RCache.dbg_DrawTRI	(Fidentity,p2,p3,p0,0xffffffff);
	}

	static	xr_vector<dbg_line_t>	saved_dbg_lines;
	if (bDebug)		saved_dbg_lines	= dbg_lines;
	else			dbg_lines		= saved_dbg_lines;
	if (1) for (u32 it=0; it<dbg_lines.size(); it++)
	{
		RCache.dbg_DrawLINE		(Fidentity,dbg_lines[it].P0,dbg_lines[it].P1,dbg_lines[it].color);
	}
#endif

	// ********************* Debug
	/*
	if (0)		{
		u32		C					= color_rgba	(255,255,255,255);
		float	_w					= float(Device.m_rt_view.dwWidth)/3;
		float	_h					= float(Device.m_rt_view.dwHeight)/3;

		// draw light-spheres
#ifdef DEBUG
		if (0) for (u32 it=0; it<dbg_spheres.size(); it++)
		{
			Fsphere				S	= dbg_spheres[it].first;
			Fmatrix				M;	
			u32				ccc		= dbg_spheres[it].second.get();
			M.scale					(S.R,S.R,S.R);
			M.translate_over		(S.P);
			RCache.dbg_DrawEllipse	(M,ccc);
			RCache.dbg_DrawAABB		(S.P,.05f,.05f,.05f,ccc);
		}
#endif
		// Draw quater-screen quad textured with our direct-shadow-map-image
		if (1) 
		{
			u32							IX=0,IY=1;
			p0.set						(.5f/_w, .5f/_h);
			p1.set						((_w+.5f)/_w, (_h+.5f)/_h );

			// Fill vertex buffer
			FVF::TL* pv					= (FVF::TL*) RCache.Vertex.Lock	(4,g_combine->vb_stride,Offset);
			pv->set						((IX+0)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p0.x, p1.y);	pv++;
			pv->set						((IX+0)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p0.x, p0.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p1.x, p1.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p1.x, p0.y);	pv++;
			RCache.Vertex.Unlock		(4,g_combine->vb_stride);

			// Draw COLOR
			RCache.set_Shader			(s_combine_dbg_0);
			RCache.set_Geometry			(g_combine);
			RCache.Render				(D3DPT_TRIANGLELIST,Offset,0,4,0,2);
		}

		// Draw quater-screen quad textured with our accumulator
		if (0)
		{
			u32							IX=1,IY=1;
			p0.set						(.5f/_w, .5f/_h);
			p1.set						((_w+.5f)/_w, (_h+.5f)/_h );

			// Fill vertex buffer
			FVF::TL* pv					= (FVF::TL*) RCache.Vertex.Lock	(4,g_combine->vb_stride,Offset);
			pv->set						((IX+0)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p0.x, p1.y);	pv++;
			pv->set						((IX+0)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p0.x, p0.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p1.x, p1.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p1.x, p0.y);	pv++;
			RCache.Vertex.Unlock		(4,g_combine->vb_stride);

			// Draw COLOR
			RCache.set_Shader			(s_combine_dbg_1);
			RCache.set_Geometry			(g_combine);
			RCache.Render				(D3DPT_TRIANGLELIST,Offset,0,4,0,2);
		}
	}
	*/
#ifdef DEBUG
	dbg_spheres.clear	();
	dbg_lines.clear		();
	dbg_planes.clear	();
#endif
	bus_readback_capture(ShaderBus::readback_backbuffer, nullptr);
}

void CRenderTarget::phase_wallmarks()
{
	// Targets
	RCache.set_RT(NULL, 2);
	RCache.set_RT(NULL, 1);
	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Color,NULL,NULL, HW.pBaseZB);
	else
		u_setrt(rt_Color,NULL,NULL, rt_MSAADepth->pZRT);
	// Stencil	- draw only where stencil >= 0x1
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
}

void CRenderTarget::phase_combine_volumetric()
{
	PIX_EVENT(phase_combine_volumetric);
	u32 Offset = 0;
	//Fvector2	p0,p1;

	//	TODO: DX10: Remove half pixel offset here

	//u_setrt(rt_Generic_0,0,0,HW.pBaseZB );			// LDR RT
	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Generic_0, rt_Generic_1, 0, HW.pBaseZB);
	else
		u_setrt(rt_Generic_0_r, rt_Generic_1_r, 0, RImplementation.Target->rt_MSAADepth->pZRT);
	//	Sets limits to both render targets
	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
	{
		// Fill VB
		//float scale_X = float(Device.m_rt_view.dwWidth) / float(TEX_jitter);
		//float scale_Y = float(Device.m_rt_view.dwHeight) / float(TEX_jitter);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(-1, 1, 0, 1, 0, 0, 1); pv++;
		pv->set(-1, -1, 0, 0, 0, 0, 0); pv++;
		pv->set(1, 1, 1, 1, 0, 1, 1); pv++;
		pv->set(1, -1, 1, 0, 0, 1, 0); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw
		RCache.set_Element(s_combine_volumetric->E[0]);
		//RCache.set_Geometry			(g_combine_VP		);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
	RCache.set_ColorWriteEnable();
}
