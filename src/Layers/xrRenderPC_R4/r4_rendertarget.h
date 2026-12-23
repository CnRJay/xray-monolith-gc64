#pragma once

#include <functional>
#include "../xrRender/ColorMapManager.h"
#include "../xrRender/light_db.h"
#include "../xrRender/r__dsgraph_types.h"
#include "SvpDlss.h"
#include "../../xrEngine/shader_bus.h"
class light;
class CVolumetricFroxels;
class CNativeGraphics;
class CNativeLighting;
class CNativeWindField;
class CNativeWorldGI;

// pip SVP scene render extent for the color/depth/MV targets, full display-res (svp_height) at gate 0
// so r__svp_render_scale is inert until the DLSS scaffolding is active (r__svp_dlss != 0)
u32 svp_render_extent();

//#define DU_SPHERE_NUMVERTEX 92
//#define DU_SPHERE_NUMFACES	180
//#define DU_CONE_NUMVERTEX	18
//#define DU_CONE_NUMFACES	32
//	no less than 2
#define	VOLUMETRIC_SLICES	100

class CRenderTarget : public IRender_Target
{
private:
	u32 dwWidth;
	u32 dwHeight;
	u32 dwAccumulatorClearMark;
	ref_rt* m_remap_generic0_rt = nullptr;
	ref_rt* m_remap_generic_rt = nullptr;
public:
	enum eStencilOptimizeMode
	{
		SO_Light = 0,
		//	Default
		SO_Combine,
		//	Default
	};

	u32 dwLightMarkerID;
	//
	IBlender* b_occq;
	IBlender* b_accum_mask;
	IBlender* b_accum_direct;
	IBlender* b_accum_point;
	IBlender* b_accum_spot;
	IBlender* b_accum_reflected;
	IBlender* b_bloom;
	IBlender* b_luminance;
	IBlender* b_combine;
	IBlender* b_sunshafts;
	IBlender* b_postprocess_msaa;
	IBlender* b_bloom_msaa;
	IBlender* b_combine_msaa[8];
	IBlender* b_accum_mask_msaa[8];
	IBlender* b_accum_spot_msaa[8];
	IBlender* b_accum_direct_msaa[8];
	IBlender* b_accum_direct_volumetric_msaa[8];
	IBlender* b_accum_direct_volumetric_sun_msaa[8];
	IBlender* b_accum_volumetric_msaa[8];
	IBlender* b_accum_point_msaa[8];
	IBlender* b_accum_reflected_msaa[8];
	IBlender* b_ssao;
	IBlender* b_ssao_msaa[8];

	IBlender* b_hdr10_bloom_downsample;
	IBlender* b_hdr10_bloom_blur;
	IBlender* b_hdr10_bloom_upsample;
	
	IBlender* b_hdr10_lens_flare_downsample;
	IBlender* b_hdr10_lens_flare_fgen;
	IBlender* b_hdr10_lens_flare_blur;
	IBlender* b_hdr10_lens_flare_upsample;

	IBlender* b_blur;
	IBlender* b_dof;
	IBlender* b_pp_bloom;
	IBlender* b_gasmask_drops;
	IBlender* b_gasmask_dudv;
	IBlender* b_nightvision;
	IBlender* b_fakescope; //crookr
	IBlender* b_heatvision; //--DSR-- HeatVision
	IBlender* b_lut;
	IBlender* b_smaa;
	// compute shader for hdao
	IBlender* b_hdao_cs;
	IBlender* b_hdao_msaa_cs;

	// [SSS Stuff]
	IBlender* b_ssfx_fog_scattering;
	IBlender* b_ssfx_motion_blur;
	IBlender* b_ssfx_taa;
	IBlender* b_ssfx_rain;
	IBlender* b_ssfx_water_blur;
	IBlender* b_ssfx_bloom_downsample;
	IBlender* b_ssfx_bloom_upsample;
	IBlender* b_ssfx_bloom;
	IBlender* b_ssfx_bloom_lens;
	IBlender* b_ssfx_sss_ext;
	IBlender* b_ssfx_sss;
	IBlender* b_ssfx_ssr;
	IBlender* b_ssfx_volumetric_blur;
	IBlender* b_ssfx_ao;
	IBlender* b_ssfx_terrain;

#ifdef DEBUG
	struct		dbg_line_t		{
		Fvector	P0,P1;
		u32		color;
	};
	xr_vector<std::pair<Fsphere,Fcolor> >		dbg_spheres;
	xr_vector<dbg_line_t>										dbg_lines;
	xr_vector<Fplane>												dbg_planes;
#endif

	ID3D11RenderTargetView* baseRT;
	ID3D11DepthStencilView* baseZB;
	ref_rt rt_baseRT;
	ref_rt rt_baseZB;
	xr_vector<std::pair<ref_texture, ref_rt>> RenderTargetRemaps;
	int m_remap_generic0_idx = -1;
	int m_remap_generic_idx = -1;

	// MRT-path
	ref_rt rt_Depth; // Z-buffer like - initial depth
	ref_rt rt_MSAADepth; // z-buffer for MSAA deferred shading
	ref_rt rt_Generic_0_r; // MRT generic 0
	ref_rt rt_Generic_1_r; // MRT generic 1
	ref_rt rt_Generic;
	ref_rt rt_Position; // 64bit,	fat	(x,y,z,?)				(eye-space)
	ref_rt rt_Color; // 64/32bit,fat	(r,g,b,specular-gloss)	(or decompressed MET-8-8-8-8)

	//--DSR-- HeatVision_start
	ref_rt rt_Heat;
	//--DSR-- HeatVision_end

	//
	ref_rt rt_Accumulator; // 64bit		(r,g,b,specular)
	ref_rt rt_Accumulator_temp; // only for HW which doesn't feature fp16 blend
	ref_rt rt_sunshafts_0; // ss0
	ref_rt rt_sunshafts_1; // ss1
	ref_rt rt_Generic_0; // 32bit		(r,g,b,a)				// post-process, intermidiate results, etc.
	ref_rt rt_Generic_1; // 32bit		(r,g,b,a)				// post-process, intermidiate results, etc.

	resptr_core<CRT, resptrcode_crt> rt_Generic_temp;

	ref_rt rt_secondVP;	// 32bit		(r,g,b,a) --//#SM+#-- +SecondVP+
	ID3DTexture2D* m_svp_nb_mip_surf = nullptr; // pip mip-prefiltered svp color for near-blur
	D3D_TEXTURE2D_DESC m_svp_nb_mip_desc = {};
	ref_texture m_svp_nb_mip_tex; // pip holds the all-mip srv for GenerateMips
	ref_rt rt_svp_nb_q4;    // 1/4-res max near-field CoC (R16F)
	ref_rt rt_svp_nb_tile0; // 1/16-res (16x16 px) tile max CoC / final dilated CoC (R16F)
	ref_rt rt_svp_nb_tile1; // 1/16-res horizontal-dilated CoC scratch (R16F)
	ref_rt rt_svp_gun;      // half-size weapon lifted out of the scope image, with mips
	ref_rt rt_svp_gun_size; // half-size blur radius of that weapon
	ref_rt rt_svp_gun_blur; // half-size blurred weapon with its opacity
	ref_rt rt_svp_gun_tmp;  // copy of the positions or motion vectors while they are filled
	u32 m_svp_gun_frame = u32(-1);
	int m_svp_gun_mode = 0;
	float m_svp_gun_opacity = 1.f;
	bool m_svp_gun_split = false;


	ref_rt rt_fakescope;	// crookr fakescope

	ref_rt rt_dof;
	ref_rt rt_ui_pda;
	ref_rt rt_ui_3d_icons;
	ref_rt rt_ui_3d_icons_raw;
	ref_rt rt_ui_3d_icons_raw_msaa;
	ref_rt rt_ui_3d_icons_depth;

	ref_rt rt_blur_h_2;
	ref_rt rt_blur_2;

	ref_rt rt_blur_h_4;
	ref_rt rt_blur_4;

	ref_rt rt_blur_h_8;
	ref_rt rt_blur_8;

	ref_rt rt_pp_bloom;

	ref_rt rt_smaa_edgetex;
	ref_rt rt_smaa_blendtex;

	//	Igor: for volumetric lights
	ref_rt rt_Generic_2; // 32bit		(r,g,b,a)				// post-process, intermidiate results, etc.
	ref_rt rt_Bloom_1; // 32bit, dim/4	(r,g,b,?)
	ref_rt rt_Bloom_2; // 32bit, dim/4	(r,g,b,?)
	ref_rt rt_LUM_64; // 64bit, 64x64,	log-average in all components
	ref_rt rt_LUM_8; // 64bit, 8x8,		log-average in all components

	ref_rt rt_LUM_pool[2]; // 1xfp32,1x1,		exp-result -> scaler
	ref_texture t_LUM_src; // source
	ref_texture t_LUM_dest; // destination & usage for current frame

	// HDR10
	ref_rt rt_HDR10_HalfRes[2];

	// env
	ref_texture t_envmap_0; // env-0
	ref_texture t_envmap_1; // env-1
	ref_texture t_reticle; // pip per-lens reticle art bound for the scope color shader ($user$reticle)

	// smap
	ref_rt rt_smap_surf; // 32bit,		color
	ref_rt rt_smap_depth; // 24(32) bit,	depth
	ref_rt rt_smap_cache; // persistent 2x1 static light shadow depth cache page (main target only)
	ID3D11VertexShader* smap_cache_clear_vs = nullptr;
	ID3D11PixelShader* smap_cache_copy_ps = nullptr;
	ID3D11Buffer* smap_cache_copy_cb = nullptr;
	ID3D11DepthStencilState* smap_cache_clear_depth = nullptr;
	ID3D11RasterizerState* smap_cache_clear_raster = nullptr;
	ref_rt rt_smap_depth_mid; // cached middle sun cascade shadowmap
	ref_rt rt_smap_depth_far; // cached far sun cascade shadowmap
	ref_rt rt_smap_depth_minmax; //	is used for min/max sm
	//	TODO: DX10: CHeck if we need old-style SMAP
	//	IDirect3DSurface9*			rt_smap_ZB;		//

	// Screen Space Shaders Stuff
	ref_rt rt_tempzb;
	ref_rt rt_scope_opening; // 3DSS lens opening mask, main target with PIP off
	ref_rt rt_ssfx;
	ref_rt rt_ssfx_temp;
	ref_rt rt_ssfx_temp2;
	ref_rt rt_ssfx_temp3;

	ref_rt rt_ssfx_accum;
	//ref_rt rt_ssfx_hud; // DEPRECATED
	ref_rt rt_ssfx_ssr;
	ref_rt rt_ssfx_water;
	ref_rt rt_ssfx_water_waves;
	ref_rt rt_ssfx_ao;
	ref_rt rt_ssfx_il;

	ref_rt rt_ssfx_sss;
	ref_rt rt_ssfx_sss_ext;
	ref_rt rt_ssfx_sss_ext2;
	ref_rt rt_ssfx_sss_tmp;
	ref_rt rt_ssfx_bloom1;
	ref_rt rt_ssfx_bloom_emissive;
	ref_rt rt_ssfx_bloom_lens;
	ref_rt rt_ssfx_rain;
	ref_rt rt_ssfx_volumetric;
	ref_rt rt_ssfx_volumetric_tmp;

	ref_rt rt_ssfx_bloom_tmp2;
	ref_rt rt_ssfx_bloom_tmp4;
	ref_rt rt_ssfx_bloom_tmp8;
	ref_rt rt_ssfx_bloom_tmp16;
	ref_rt rt_ssfx_bloom_tmp32;
	ref_rt rt_ssfx_bloom_tmp64;

	ref_rt rt_ssfx_bloom_tmp32_2;
	ref_rt rt_ssfx_bloom_tmp16_2;
	ref_rt rt_ssfx_bloom_tmp8_2;
	ref_rt rt_ssfx_bloom_tmp4_2;

	ref_rt rt_ssfx_taa;
	ref_rt rt_ssfx_prev_frame;
	ref_rt rt_ssfx_motion_vectors;

	ref_rt rt_ssfx_prevPos;

	// Display-resolution upscaler targets & shader-pack compatibility RTs
	ref_rt rt_scene_aa;
	ref_rt rt_scene_final;
	ref_rt rt_upscaled_pos;
	ref_rt rt_upscaled_pos_copy;
	ref_rt rt_upscaled_heat;
	ref_rt rt_3dssmask;
	ref_rt rt_ssfx_rain_ripples;
	ref_rt rt_ssfx_rain_ripples_prev;
	ref_rt rt_ssfx_water_waves_tmp;
	ref_rt rt_ssfx_pos_special;
	ref_rt rt_ssfx_terrain_height;

	// Dynamic render-resolution depth buffer (SRV-readable R24G8_TYPELESS for DLSS / FSR)
	u32 DisplayWidth = 0;
	u32 DisplayHeight = 0;
	ID3D11Texture2D* m_scaledDepthTex = nullptr;
	ID3D11DepthStencilView* m_scaledDepthDsv = nullptr;
	ID3D11ShaderResourceView* m_scaledDepthSrv = nullptr;

	bool IsScaled() const { return DisplayWidth > 0 && DisplayHeight > 0 && (Width != DisplayWidth || Height != DisplayHeight); }
	bool m_post_display_res = false;
	ID3D11Texture2D* GetHardwareDepthTex() const;
	void SwitchToDisplayResolution();

	ref_shader s_ssfx_water;
	ref_shader s_ssfx_ice;
	ref_shader s_ssfx_water_blur;
	ref_shader s_scope_opening_depth;
	u32 m_scope_opening_frame = u32(-1);
	ref_shader s_ssfx_water_ssr;
	ref_shader s_ssfx_ao;
	ref_shader s_ssfx_special_pos;
	ref_shader s_ssfx_terrain;
	//ref_shader s_ssfx_hud[5]; // SSS23: DEPRECATED

	Fmatrix Matrix_previous, Matrix_current;
	Fmatrix Matrix_HUD_previous, Matrix_HUD_current;
	Fvector3 Position_previous;
	//bool RVelocity;

	ref_rt rt_bus_mask; // shader bus mask, R32F, tag times 2^-24
	ref_rt rt_bus_object_id; // shader bus object ids, R32F, id + 1 times 2^-24
	ref_rt rt_bus_mask_layer; // shader bus mask layer, R32F, layer bits times 2^-24
	ref_rt rt_bus_particle_mask; // shader bus particle tags, R32F, tag times 2^-24
	ref_rt rt_bus_cover_mask; // shader bus forward and hidden coverage tags, R32F, tag times 2^-24
	ref_rt rt_bus_cover_object_id; // shader bus forward and hidden coverage ids, R32F, id + 1 times 2^-24
	ref_rt rt_bus_cover_layer; // shader bus forward and hidden coverage layer, R32F, layer bits times 2^-24
	ref_rt rt_bus_hidden_depth; // shader bus hidden coverage depth, D24S8, the scene depth and hidden tagged objects
	ref_shader s_bus_hidden_resolve; // the scene depth into the hidden coverage depth inside a rectangle
	ref_geom& bus_quad() { return g_combine; } // the screen quad geometry, for the bus passes drawn outside the target
	ref_ps s_bus_mask;
	ref_ps s_bus_mask_particle;
	ref_ps s_bus_mask_particle_add;
	ref_ps s_bus_mask_particle_alpha_add;
	ref_ps s_bus_mask_cutout;
	ref_ps s_bus_mask_blend;
	ID3DBlendState* bs_bus_mask = nullptr;
	bool bs_bus_mask_ready = false;

	ref_shader s_ssfx_dumb;

	// pip scope lens glue shaders, created lazily (never at init) so a setup without the PiP mod is unaffected
	ref_shader s_scope_color_write;
	ref_shader s_scope_depth_write;
	ref_shader s_scope_debug; // pip r__scope_debug on-screen multi-view inspector overlay
	ref_shader s_scope_lensfx; // pip r__svp_lensfx additive lens FX (CA, distortion, exit-pupil dimming)
	ref_shader s_svp_nearblur; // pip near-field defocus on the scope image (svpscope 2)
	ref_shader s_svp_nearblur_tile; // pip 16x16 tile max-CoC reduction + dilation prepass
	ref_shader s_svp_gun_pattern; // see-through weapon in the scope image
	ref_shader s_svp_gun_extract;
	ref_shader s_svp_gun_blur;
	ref_shader s_svp_gun_fill_color;
	ref_shader s_svp_gun_fill_data;
	ref_shader s_svp_gun_composite;
	ref_shader s_svp_distort_stamp; // pip neutral distort-mask stamp over the composited lens
	ref_shader s_svp_taa_stamp; // pip raw taa skip mask over the composited lens
	// Pre-created texture alias handles (initialized on Main Thread in EnsureScopeShaders)
	ref_texture t_svp_nearblur_src;
	ref_texture t_svp_nearblur_pos;
	ref_texture t_svp_nearblur_tile;
	ref_texture t_svp_secondvp;
	ref_texture t_svp_generic2;
	ref_texture t_svp_heat;
	ref_texture t_svp_tonemap;
	bool m_scope_shaders_ready = false;
	// taa history seeds from the current frame on the next resolve, true at creation and on scope edges
	bool m_taa_seed_history = true;
	bool m_svp_dlss_built = false; // pip this SVP target was built with the DLSS gate on (toggle-recreate key)
	// lean gate one-shot clear, the water reflection buffer gets wiped once on entering the skip
	bool m_lean_water_cleared = false;
	void EnsureScopeShaders();
	void phase_scope_debug(); // pip draw the scope debug overlay (main+SVP views, ssfx, smap), main only

	//	Igor: for async screenshots
	ID3DTexture2D* t_ss_async; //32bit		(r,g,b,a) is situated in the system memory

	// Textures
	ID3DTexture3D* t_material_surf;
	ref_texture t_material;

	ID3DTexture2D* t_noise_surf [TEX_jitter_count];
	ref_texture t_noise [TEX_jitter_count];
	ID3DTexture2D* t_noise_surf_mipped;
	ref_texture t_noise_mipped;

private:
	// OCCq

	ref_shader s_occq;
	ref_shader s_sunshafts;
	// SSAO
	ref_rt rt_ssao_temp;
	ref_rt rt_half_depth;
	ref_shader s_ssao;
	ref_shader s_ssao_msaa[8];
	ref_shader s_hdao_cs;
	ref_shader s_hdao_cs_msaa;



	// Accum
	ref_shader s_accum_mask;
	ref_shader s_accum_direct;
	ref_shader s_accum_direct_volumetric;
	ref_shader s_accum_direct_volumetric_minmax;
	ref_shader s_accum_point;
	ref_shader s_accum_spot;
	ref_shader s_accum_reflected;
	ref_shader s_accum_volume;
	ref_shader s_blur;
	ref_shader s_dof;
	ref_shader s_pp_bloom;
	ref_shader s_gasmask_drops;
	ref_shader s_gasmask_dudv;
	ref_shader s_nightvision;
	ref_shader s_fakescope; //crookr
	ref_shader s_distort;
	ref_shader s_heatvision; //--DSR-- HeatVision
	ref_shader s_smaa;

	ref_shader s_lut;
	//	generate min/max
	ref_shader s_create_minmax_sm;

	//	DX10 Rain
	ref_shader s_rain;

	ref_shader s_rain_msaa[8]; // up to 8 shaders for DX10.0 support
	ref_shader s_accum_direct_volumetric_msaa[8];
	ref_shader s_accum_mask_msaa[8];
	ref_shader s_accum_direct_msaa[8];
	ref_shader s_mark_msaa_edges;
	ref_shader s_accum_point_msaa[8];
	ref_shader s_accum_spot_msaa[8];
	ref_shader s_accum_reflected_msaa[8];
	ref_shader s_accum_volume_msaa[8];

	// Screen Space Shaders Stuff
	ref_shader s_ssfx_fog_scattering;
	ref_shader s_ssfx_motion_blur;
	ref_shader s_ssfx_taa;
	ref_shader s_ssfx_rain;
	ref_shader s_ssfx_bloom;
	ref_shader s_ssfx_bloom_lens;
	ref_shader s_ssfx_bloom_upsample;
	ref_shader s_ssfx_bloom_downsample;
	ref_shader s_ssfx_sss_ext;
	ref_shader s_ssfx_sss;

	ref_shader s_ssfx_ssr;
	ref_shader s_ssfx_volumetric_blur;

	ref_geom g_accum_point;
	ref_geom g_accum_spot;
	ref_geom g_accum_omnipart;
	ref_geom g_accum_volumetric;

	ID3DVertexBuffer* g_accum_point_vb;
	ID3DIndexBuffer* g_accum_point_ib;

	ID3DVertexBuffer* g_accum_omnip_vb;
	ID3DIndexBuffer* g_accum_omnip_ib;

	ID3DVertexBuffer* g_accum_spot_vb;
	ID3DIndexBuffer* g_accum_spot_ib;

	ID3DVertexBuffer* g_accum_volumetric_vb;
	ID3DIndexBuffer* g_accum_volumetric_ib;

	// Bloom
	ref_geom g_bloom_build;
	ref_geom g_bloom_filter;
	ref_shader s_bloom_dbg_1;
	ref_shader s_bloom_dbg_2;
	ref_shader s_bloom;
	ref_shader s_bloom_msaa;
	float f_bloom_factor;

	// HDR10
	ref_shader s_hdr10_bloom_downsample;
	ref_shader s_hdr10_bloom_blur;
	ref_shader s_hdr10_bloom_upsample;
	
	ref_shader s_hdr10_lens_flare_downsample;
	ref_shader s_hdr10_lens_flare_fgen;
	ref_shader s_hdr10_lens_flare_blur;
	ref_shader s_hdr10_lens_flare_upsample;

	// Luminance
	ref_shader s_luminance;
	float f_luminance_adapt;

	// Combine
	ref_geom g_KD;
	ref_geom g_combine;
	ref_geom g_combine_VP; // xy=p,zw=tc
	ref_geom g_combine_2UV;
	ref_geom g_combine_cuboid;
	ref_geom g_aa_blur;
	ref_geom g_aa_AA;
	ref_shader s_combine_dbg_0;
	ref_shader s_combine_dbg_1;
	ref_shader s_combine_dbg_Accumulator;
	ref_shader s_combine;
	ref_shader s_combine_msaa[8];
	ref_shader s_combine_volumetric;
public:
	ref_shader s_postprocess;
	ref_shader s_postprocess_msaa;
	ref_geom g_postprocess;
	ref_shader s_menu;
	ref_geom g_menu;
	ref_shader s_ui_icons[6];
	ref_shader s_ui_3d_icons_postprocess;
	CNativeGraphics* m_native_gfx = nullptr;
	CNativeLighting* m_native_lighting = nullptr;
	CNativeWindField* m_native_wind = nullptr;
	CNativeWorldGI* m_native_world_gi = nullptr;
	bool m_ssfx_il_cleared = false;

	bool bDistort;
	bool bCaptureScopeLens;

	// The size at creation
	const u32 Width;
	const u32 Height;
private:
	float im_noise_time;
	u32 im_noise_shift_w;
	u32 im_noise_shift_h;

public:
	struct SPostprocessState
	{
		float blur = 0.f;
		float gray = 0.f;
		float duality_h = 0.f;
		float duality_v = 0.f;
		float noise = 0.f;
		float noise_scale = 1.f;
		float noise_fps = 25.f;
		u32 color_base = color_rgba(127, 127, 127, 0);
		u32 color_gray = color_rgba(85, 85, 85, 0);
		Fvector color_add;
		float cm_influence = 0.f;
		float cm_interpolate = 0.f;
		shared_str cm_tex0;
		shared_str cm_tex1;

		SPostprocessState() { color_add.set(0.f, 0.f, 0.f); }
	};

private:
	// Main-thread staged PP state vs Render-thread frozen snapshot (prevents tearing/flashing under r__mt_decouple)
	SPostprocessState m_pp_staged;
	SPostprocessState m_pp_render;
	ColorMapManager color_map_manager;

	//	Igor: used for volumetric lights
	bool m_bHasActiveVolumetric;
	bool m_bHasActiveVolumetric_spot;
public:
	bool m_ssfx_sss_ext_valid = false;
private:

public:
	CRenderTarget();
	CRenderTarget(LPCSTR name, u32 width, u32 height);
	~CRenderTarget();
	void SetActive(bool force = false);
	void accum_point_geom_create();
	void accum_point_geom_destroy();
	void accum_omnip_geom_create();
	void accum_omnip_geom_destroy();
	void accum_spot_geom_create();
	void accum_spot_geom_destroy();
	//	Igor: used for volumetric lights
	void accum_volumetric_geom_create();
	void accum_volumetric_geom_destroy();

	void u_stencil_optimize(eStencilOptimizeMode eSOM = SO_Light);
	void u_compute_texgen_screen(Fmatrix& dest);
	void u_compute_texgen_jitter(Fmatrix& dest);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, const ref_rt& _4, ID3DDepthStencilView* zb);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, ID3DDepthStencilView* zb);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, ID3DDepthStencilView* zb);
	void u_setrt(u32 W, u32 H, ID3DRenderTargetView* _1, ID3DRenderTargetView* _2, ID3DRenderTargetView* _3,
	             ID3DDepthStencilView* zb);
	void u_calc_tc_noise(Fvector2& p0, Fvector2& p1);
	void u_calc_tc_duality_ss(Fvector2& r0, Fvector2& r1, Fvector2& l0, Fvector2& l1);
	BOOL u_need_PP();
	bool u_need_CM();
	void phase_sunshafts();
	void phase_blur();
	void phase_pp_bloom();
	void phase_dof();
	void phase_gasmask_drops();
	void phase_gasmask_dudv();
	void phase_nightvision();
	bool svp_nvg_pass();
	void phase_fakescope(); //crookr
	void phase_heatvision(); //--DSR-- HeatVision
	void phase_3DSSReticle(); // Redotix99: for 3D Shader Based Scopes
	void phase_apply_distortion();
	ref_rt& post_dest_rt();
	void post_commit(ref_rt& dest_rt);
	void phase_svp_capture();
	bool svp_nearblur_pass();
	void svp_gun_fade_begin();
	void svp_gun_fade_end();
	bool svp_gun_blended() const;
	bool svp_gun_hidden() const;
	bool svp_gun_glow_hidden() const;
	void svp_gun_pattern(bool restore);
	void svp_gun_split();
	void svp_gun_composite();
	void draw_scope(ref_shader se, std::function<void()> bind);
	void svp_objective_hud_prepare(bool svp_follows);
	void svp_objective_hud_report();
	void EvalSVP_DLSS(const SvpDlssInputs& in);
	u32 draw_reflex(bool svp = false);
	u32 draw_transparent_hud();
	bool draw_hybrid_reflex();
	void phase_lut();
	void phase_smaa();
	void phase_scene_prepare();
	void phase_scene_begin();
	void phase_scene_end();
	void phase_occq();
	void phase_ssao();
	void phase_hdao();
	void phase_bus(u32 stage);
	void phase_downsamp();
	void phase_wallmarks();
	void phase_smap_direct(light* L, ref_rt smap, u32 sub_phase);
	void phase_smap_direct_tsh(light* L, u32 sub_phase);
	void phase_smap_spot_clear(ref_rt smap);
	void phase_smap_spot(light* L);
	void phase_smap_cache(light* L);
	void smap_cache_blit(light* L);
	void smap_cache_triangle(ID3D11DepthStencilView* dsv, ID3D11PixelShader* ps_new,
		ID3D11ShaderResourceView* srv_new, ID3D11DepthStencilState* depth_state = nullptr);
	void phase_smap_spot_tsh(light* L);
	ID3DRenderTargetView* scope_opening_begin();
	bool scope_opening_ready() const;
	void scope_opening_depth(bool restore);
	void phase_accumulator();
	void phase_vol_accumulator();
	void shadow_direct(light* L, u32 dls_phase);

	// SSS Stuff
	void phase_ssfx_taa();
	void phase_ssfx_motion_blur();
	void phase_ssfx_fog_scattering();
	void phase_ssfx_rain(); // Bloom PP
	void phase_ssfx_bloom(); // Bloom PP
	void phase_ssfx_sss(); // SSS
	void phase_ssfx_sss_ext(light_Package& LP); // SSS Spot lights

	void phase_ssfx_ssr(); // SSR Phase
	void phase_ssfx_volumetric_blur(); // Volumetric Blur
	void phase_ssfx_water_blur(); // Water Blur
	void phase_ssfx_water_waves(); // Water Waves
	void phase_ssfx_ao(); // AO
	void phase_ssfx_il(); // IL
	void phase_ssfx_special_pos(); // SSS24 Special Pos (No-HUD depth + MatID)
	bool phase_ssfx_build_terrain(); // SSS24 Terrain 4-layer height map bake
	void phase_ssfx_rain_ripples(); // SSS24 Dynamic rain ripples simulation
	void set_viewport_size(ID3DDeviceContext* dev, float w, float h);

	// HDR10
	void phase_hdr10_bloom();
	void phase_hdr10_lens_flare();

	//	Generates min/max sm
	void create_minmax_SM();

	void phase_rain();
	void draw_rain(light& RainSetup);

	void mark_msaa_edges();
	void stamp_svp_corner_mask(); // pip zero the geometry stencil in the dead disc corners so the svp lighting skips them

	bool need_to_render_sunshafts();
	bool use_minmax_sm_this_frame();

	BOOL enable_scissor(light* L); // true if intersects near plane
	// conservative screen rect for the light volume, false leaves the draw unscissored
	BOOL compute_light_scissor(light* L, BOOL near_intersect, Irect& R);

	void disable_aniso();

	void draw_volume(light* L);
	void draw_occq_volume(light* L);
	void accum_direct(u32 sub_phase);
	void accum_direct_cascade(u32 sub_phase, Fmatrix& xform, Fmatrix& xform_prev, float fBias);
	void accum_direct_f(u32 sub_phase);
	void accum_direct_lum();
	void accum_direct_blend();
	void accum_direct_volumetric(u32 sub_phase, const u32 Offset, const Fmatrix& mShadow);
	void accum_point(light* L);
	void accum_spot(light* L);
	void accum_reflected(light* L);
	//	Igor: for volumetric lights
	void accum_volumetric(light* L);
	CVolumetricFroxels* m_froxels = nullptr;
	void phase_bloom();
	void phase_luminance();
	void phase_combine();
	void phase_combine_volumetric();
	void phase_ui_3d_icons_postprocess();
	void phase_pp();

	void SnapshotPostprocess();
	const SPostprocessState& GetStagedPostprocess() const { return m_pp_staged; }
	void SetStagedPostprocess(const SPostprocessState& pp) { m_pp_staged = pp; }

	virtual void set_blur(float f) { m_pp_staged.blur = f; }
	virtual void set_gray(float f) { m_pp_staged.gray = f; }
	virtual void set_duality_h(float f) { m_pp_staged.duality_h = _abs(f); }
	virtual void set_duality_v(float f) { m_pp_staged.duality_v = _abs(f); }
	virtual void set_noise(float f) { m_pp_staged.noise = f; }
	virtual void set_noise_scale(float f) { m_pp_staged.noise_scale = f; }
	virtual void set_noise_fps(float f) { m_pp_staged.noise_fps = _abs(f) + EPS_S; }
	virtual void set_color_base(u32 f) { m_pp_staged.color_base = f; }
	virtual void set_color_gray(u32 f) { m_pp_staged.color_gray = f; }
	virtual void set_color_add(const Fvector& f) { m_pp_staged.color_add = f; }

	virtual u32 get_width() { return dwWidth; }
	virtual u32 get_height() { return dwHeight; }

	virtual void set_cm_imfluence(float f) { m_pp_staged.cm_influence = f; }
	virtual void set_cm_interpolate(float f) { m_pp_staged.cm_interpolate = f; }

	virtual void set_cm_textures(const shared_str& tex0, const shared_str& tex1)
	{
		m_pp_staged.cm_tex0 = tex0;
		m_pp_staged.cm_tex1 = tex1;
	}

	//	Need to reset stencil only when marker overflows.
	//	Don't clear when render for the first time
	void reset_light_marker(bool bResetStencil = false);
	void increment_light_marker();

	void DoAsyncScreenshot();

#ifdef DEBUG
	IC void						dbg_addline				(Fvector& P0, Fvector& P1, u32 c)					{
		dbg_lines.push_back		(dbg_line_t());
		dbg_lines.back().P0		= P0;
		dbg_lines.back().P1		= P1;
		dbg_lines.back().color	= c;
	}
	IC void						dbg_addplane			(Fplane& P0,  u32 c)								{
		dbg_planes.push_back(P0);
	}
#else
	IC void dbg_addline(Fvector& P0, Fvector& P1, u32 c)
	{
	}

	IC void dbg_addplane(Fplane& P0, u32 c)
	{
	}
#endif
};
