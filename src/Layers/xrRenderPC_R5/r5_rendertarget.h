#pragma once

// ============================================================================
// xrRenderPC_R5 — Native DX12 Deferred Render Target Pipeline
// ============================================================================

#include "../xrRender/ColorMapManager.h"
#include "../xrRender/light_db.h"
#include "../xrRender/r__dsgraph_types.h"
#include "../xrRenderPC_R4/r2_types.h"
#include <functional>
#include <memory>

class light;
class CNativeGraphics;
class CNativeLighting;
class CNativeWorldGI;
class CVolumetricFroxels;
class CNativeWindField;
namespace xrDX12 { class CDx12ShaderModule; class CDx12NativeTexture2D; }

u32 svp_render_extent();

#define VOLUMETRIC_SLICES 100

class CRenderTarget : public IRender_Target
{
private:
	u32 dwWidth = 0;
	u32 dwHeight = 0;
	u32 dwAccumulatorClearMark = 0;

public:
	enum eStencilOptimizeMode
	{
		SO_Light = 0,
		SO_Combine,
	};

	u32 dwLightMarkerID = 5;

	// Core deferred blenders
	IBlender* b_occq = nullptr;
	IBlender* b_accum_mask = nullptr;
	IBlender* b_accum_direct = nullptr;
	IBlender* b_accum_point = nullptr;
	IBlender* b_accum_spot = nullptr;
	IBlender* b_accum_reflected = nullptr;
	IBlender* b_bloom = nullptr;
	IBlender* b_luminance = nullptr;
	IBlender* b_combine = nullptr;
	IBlender* b_sunshafts = nullptr;
	IBlender* b_ssao = nullptr;
	IBlender* b_blur = nullptr;
	IBlender* b_dof = nullptr;
	IBlender* b_pp_bloom = nullptr;
	IBlender* b_gasmask_drops = nullptr;
	IBlender* b_gasmask_dudv = nullptr;
	IBlender* b_nightvision = nullptr;
	IBlender* b_fakescope = nullptr;
	IBlender* b_heatvision = nullptr;
	IBlender* b_lut = nullptr;
	IBlender* b_smaa = nullptr;

	// HDR10 blenders
	IBlender* b_hdr10_bloom_downsample = nullptr;
	IBlender* b_hdr10_bloom_blur = nullptr;
	IBlender* b_hdr10_bloom_upsample = nullptr;
	IBlender* b_hdr10_lens_flare_downsample = nullptr;
	IBlender* b_hdr10_lens_flare_fgen = nullptr;
	IBlender* b_hdr10_lens_flare_blur = nullptr;
	IBlender* b_hdr10_lens_flare_upsample = nullptr;

	// SSS 24 blenders
	IBlender* b_ssfx_fog_scattering = nullptr;
	IBlender* b_ssfx_motion_blur = nullptr;
	IBlender* b_ssfx_taa = nullptr;
	IBlender* b_ssfx_rain = nullptr;
	IBlender* b_ssfx_water_blur = nullptr;
	IBlender* b_ssfx_bloom = nullptr;
	IBlender* b_ssfx_bloom_lens = nullptr;
	IBlender* b_ssfx_bloom_downsample = nullptr;
	IBlender* b_ssfx_bloom_upsample = nullptr;
	IBlender* b_ssfx_sss_ext = nullptr;
	IBlender* b_ssfx_sss = nullptr;
	IBlender* b_ssfx_ssr = nullptr;
	IBlender* b_ssfx_volumetric_blur = nullptr;
	IBlender* b_ssfx_ao = nullptr;
	IBlender* b_ssfx_terrain = nullptr;

	// MSAA stub slots (always nullptr in DX12, kept for shared light.cpp compatibility)
	IBlender* b_accum_spot_msaa[8]{};
	IBlender* b_accum_volumetric_msaa[8]{};

#ifdef DEBUG
	struct dbg_line_t { Fvector P0, P1; u32 color; };
	xr_vector<std::pair<Fsphere, Fcolor>> dbg_spheres;
	xr_vector<dbg_line_t>                 dbg_lines;
	xr_vector<Fplane>                     dbg_planes;
#endif

	ID3DRenderTargetView* baseRT = nullptr;
	ID3DDepthStencilView* baseZB = nullptr;
	ref_rt rt_baseRT;
	ref_rt rt_baseZB;
	ref_rt rt_scaledDepth;
	ref_rt m_svp_nb_mip_rt;
	ref_rt rt_svp_nb_q4;
	ref_rt rt_svp_nb_tile0;
	ref_rt rt_svp_nb_tile1;
	ref_rt rt_svp_gun;      // half-size weapon lifted out of the scope image, with mips
	ref_rt rt_svp_gun_size; // half-size blur radius of that weapon
	ref_rt rt_svp_gun_blur; // half-size blurred weapon with its opacity
	ref_rt rt_svp_gun_tmp;  // copy of the positions or motion vectors while they are filled
	u32 m_svp_gun_frame = u32(-1);
	int m_svp_gun_mode = 0;
	float m_svp_gun_opacity = 1.f;
	bool m_svp_gun_split = false;
	xr_vector<std::pair<ref_texture, ref_rt>> RenderTargetRemaps;

	// Display-resolution upscaler & 3DSS targets (Main only)
	ref_rt rt_scene_aa;
	ref_rt rt_scene_final;
	ref_rt rt_upscaled_pos;
	ref_rt rt_upscaled_pos_copy;
	ref_rt rt_upscaled_heat;
	ref_rt rt_3dssmask;

	// Core G-Buffer & Lighting RTs
	ref_rt rt_Depth;
	ref_rt rt_Position;
	ref_rt rt_Color;
	ref_rt rt_Heat;
	ref_rt rt_Accumulator;
	ref_rt rt_Accumulator_temp;
	ref_rt rt_Generic_0;
	ref_rt rt_Generic_1;
	ref_rt rt_Generic;
	ref_rt rt_Generic_2;
	ref_rt rt_dxr_lights; // dedicated unshadowed DXR dynamic-light irradiance RT (avoids rt_Generic_2 volumetric collision)
	ref_rt rt_Generic_temp;
	ref_rt rt_Generic_0_r;
	ref_rt rt_Generic_1_r;
	ref_rt rt_secondVP;
	ref_rt rt_fakescope;
	ref_rt rt_dof;
	ref_rt rt_ui_pda;
	ref_rt rt_ui_3d_icons;
	ref_rt rt_ui_3d_icons_raw;
	ref_rt rt_ui_3d_icons_depth;
	ref_rt rt_blur_h_2, rt_blur_2;
	ref_rt rt_blur_h_4, rt_blur_4;
	ref_rt rt_blur_h_8, rt_blur_8;
	ref_rt rt_pp_bloom;
	ref_rt rt_sunshafts_0, rt_sunshafts_1;
	ref_rt rt_smaa_edgetex, rt_smaa_blendtex;
	ref_rt rt_Bloom_1, rt_Bloom_2;
	ref_rt rt_HDR10_HalfRes[2];
	ref_rt rt_LUM_64, rt_LUM_8;
	ref_rt rt_LUM_pool[2];
	ref_texture t_LUM_src;
	ref_texture t_LUM_dest;
	ref_texture t_envmap_0;
	ref_texture t_envmap_1;
	ref_texture t_reticle;

	// Shadow Maps
	ref_rt rt_smap_surf;
	ref_rt rt_smap_depth;
	ref_rt rt_smap_depth_mid;
	ref_rt rt_smap_depth_far;
	ref_rt rt_smap_rain; // cached static rain wetness roof shadowmap (main target only)
	ref_rt rt_smap_cache; // persistent 2x1 static light shadow depth cache page (main target only)
	ref_rt rt_smap_depth_minmax;

	// Neutral-cleared named mod/SSFX compatibility RTs
	ref_rt rt_tempzb;
	ref_rt rt_ssao_temp;
	ref_rt rt_half_depth;
	ref_rt rt_ssfx;
	ref_rt rt_ssfx_temp;
	ref_rt rt_ssfx_temp2;
	ref_rt rt_ssfx_temp3;
	ref_rt rt_ssfx_accum;
	ref_rt rt_ssfx_ssr;
	ref_rt rt_ssfx_water;
	ref_rt rt_ssfx_water_waves;
	ref_rt rt_ssfx_water_waves_tmp;
	ref_rt rt_ssfx_ao;
	ref_rt rt_ssfx_il;
	ref_rt rt_ssfx_sss;
	ref_rt rt_ssfx_sss_ext;
	ref_rt rt_ssfx_sss_ext2;
	ref_rt rt_ssfx_sss_tmp;
	ref_rt rt_ssfx_bloom1;
	ref_rt rt_ssfx_bloom_emissive;
	ref_rt rt_ssfx_bloom_lens;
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
	ref_rt rt_ssfx_volumetric;
	ref_rt rt_ssfx_volumetric_tmp;
	ref_rt rt_ssfx_rain;
	ref_rt rt_ssfx_rain_ripples;
	ref_rt rt_ssfx_rain_ripples_prev;
	ref_rt rt_ssfx_pos_special;
	ref_rt rt_ssfx_prevPos;
	ref_rt rt_ssfx_terrain_height;
	ref_rt rt_ssfx_motion_vectors;
	ref_rt rt_ssfx_taa;
	ref_rt rt_ssfx_prev_frame;

	// Shader Bus v8 mask, coverage, hidden depth & particle targets (lazily created in r__dsgraph_bus_mask.h)
	ref_rt rt_bus_mask;
	ref_rt rt_bus_object_id;
	ref_rt rt_bus_mask_layer;
	ref_rt rt_bus_particle_mask;
	ref_rt rt_bus_cover_mask;
	ref_rt rt_bus_cover_object_id;
	ref_rt rt_bus_cover_layer;
	ref_rt rt_bus_hidden_depth;
	ref_shader s_bus_hidden_resolve;
	ref_geom& bus_quad() { return g_combine; }
	ref_ps s_bus_mask;
	ref_ps s_bus_mask_particle;
	ref_ps s_bus_mask_particle_add;
	ref_ps s_bus_mask_particle_alpha_add;
	ref_ps s_bus_mask_cutout;
	ref_ps s_bus_mask_blend;
	D3D12_BLEND_DESC bs_bus_mask{};
	bool bs_bus_mask_ready = false;

	// Shaders & Geometries
	ref_shader s_occq;
	ref_shader s_accum_mask;
	ref_shader s_accum_direct;
	ref_shader s_accum_direct_volumetric;
	ref_shader s_accum_point;
	ref_shader s_accum_spot;
	ref_shader s_accum_reflected;
	ref_shader s_accum_volume;
	ref_shader s_bloom;
	ref_shader s_luminance;
	ref_shader s_combine;
	ref_shader s_combine_volumetric;
	ref_shader s_sunshafts;
	ref_shader s_ssao;
	ref_shader s_blur;
	ref_shader s_dof;
	ref_shader s_pp_bloom;
	ref_shader s_gasmask_drops;
	ref_shader s_gasmask_dudv;
	ref_shader s_nightvision;
	ref_shader s_fakescope;
	ref_shader s_heatvision;
	ref_shader s_lut;
	ref_shader s_smaa;
	ref_shader s_hdr10_bloom_downsample;
	ref_shader s_hdr10_bloom_blur;
	ref_shader s_hdr10_bloom_upsample;
	ref_shader s_hdr10_lens_flare_downsample;
	ref_shader s_hdr10_lens_flare_fgen;
	ref_shader s_hdr10_lens_flare_blur;
	ref_shader s_hdr10_lens_flare_upsample;
	ref_shader s_rain;
	ref_shader s_ssfx_fog_scattering;
	ref_shader s_ssfx_motion_blur;
	ref_shader s_ssfx_taa;
	ref_shader s_ssfx_rain;
	ref_shader s_ssfx_bloom;
	ref_shader s_ssfx_bloom_lens;
	ref_shader s_ssfx_bloom_downsample;
	ref_shader s_ssfx_bloom_upsample;
	ref_shader s_ssfx_sss_ext;
	ref_shader s_ssfx_sss;
	ref_shader s_ssfx_ssr;
	ref_shader s_ssfx_volumetric_blur;
	ref_shader s_ssfx_water_ssr;
	ref_shader s_ssfx_water;
	ref_shader s_ssfx_ice;
	ref_shader s_ssfx_water_blur;
	ref_shader s_ssfx_ao;
	ref_shader s_ssfx_special_pos;
	ref_shader s_ssfx_terrain;
	ref_shader s_bloom_dbg_1;
	ref_shader s_bloom_dbg_2;
	ref_shader s_bloom_dbg_3;
	ref_shader s_menu;
	ref_shader s_postprocess;
	ref_shader s_ui_icons[6];
	ref_shader s_ui_3d_icons_postprocess;

	// True PIP scope glue shaders & named texture aliases (lazily initialized in EnsureScopeShaders)
	ref_shader s_scope_color_write;
	ref_shader s_scope_depth_write;
	ref_shader s_scope_debug;
	ref_shader s_scope_lensfx;
	ref_shader s_svp_nearblur;
	ref_shader s_svp_nearblur_tile;
	ref_shader s_svp_gun_pattern; // see-through weapon in the scope image
	ref_shader s_svp_gun_extract;
	ref_shader s_svp_gun_blur;
	ref_shader s_svp_gun_fill_color;
	ref_shader s_svp_gun_fill_data;
	ref_shader s_svp_gun_composite;
	ref_shader s_svp_distort_stamp;
	ref_shader s_svp_taa_stamp;
	ref_texture t_svp_nearblur_src;
	ref_texture t_svp_nearblur_pos;
	ref_texture t_svp_nearblur_tile;
	ref_texture t_svp_secondvp;
	ref_texture t_svp_generic2;
	ref_texture t_svp_heat;
	ref_texture t_svp_tonemap;
	bool m_scope_shaders_ready = false;
	bool m_svp_dlss_built = false;

	ref_geom g_combine;
	ref_geom g_combine_VP;
	ref_geom g_combine_2UV;
	ref_geom g_combine_cuboid;
	ref_geom g_bloom_build;
	ref_geom g_bloom_filter;
	ref_geom g_aa_blur;
	ref_geom g_aa_AA;
	ref_geom g_accum_point;
	ref_geom g_accum_spot;
	ref_geom g_accum_omnipart;
	ref_geom g_accum_volumetric;
	ref_geom g_KD;
	ref_geom g_postprocess;

	ID3DVertexBuffer* g_accum_point_vb = nullptr;
	ID3DIndexBuffer*  g_accum_point_ib = nullptr;
	ID3DVertexBuffer* g_accum_omnip_vb = nullptr;
	ID3DIndexBuffer*  g_accum_omnip_ib = nullptr;
	ID3DVertexBuffer* g_accum_spot_vb = nullptr;
	ID3DIndexBuffer*  g_accum_spot_ib = nullptr;
	ID3DVertexBuffer* g_accum_volumetric_vb = nullptr;
	ID3DIndexBuffer*  g_accum_volumetric_ib = nullptr;

	// Textures (material & jitter)
	ref_texture t_material;
	ref_texture t_noise[TEX_jitter_count];
	ref_texture t_noise_mipped;

	// Post-process & luminance state (staged on Game Thread, snapshotted for Render Thread)
	struct SPostprocessState
	{
		float      blur = 0.0f;
		float      gray = 0.0f;
		float      duality_h = 0.0f;
		float      duality_v = 0.0f;
		float      noise = 0.0f;
		float      noise_scale = 1.0f;
		float      noise_fps = 1.0f;
		u32        color_base = color_rgba(127, 127, 127, 0);
		u32        color_gray = color_rgba(85, 85, 85, 0);
		Fvector    color_add{ 0.0f, 0.0f, 0.0f };
		float      cm_influence = 0.0f;
		float      cm_interpolate = 0.0f;
		shared_str cm_tex0;
		shared_str cm_tex1;
	};
	SPostprocessState m_pp_staged;
	SPostprocessState m_pp_render;

	float f_bloom_factor = 0.5f;
	float im_noise_time = 0.0f;
	u32   im_noise_shift_w = 0;
	u32   im_noise_shift_h = 0;
	ColorMapManager color_map_manager;

	// Dimensions (display & render)
	u32 Width = 0;
	u32 Height = 0;
	u32 DisplayWidth = 0;
	u32 DisplayHeight = 0;
	bool isMain = true;
	bool m_isScaled = false;
	bool b_menu_pp = false;

	// HUD / TAA jitter (consumed by Blender_Recorder_StandartBinding)
	Fvector2 m_taa_jitter{ 0.0f, 0.0f };
	Fvector2 m_taa_jitter_prev{ 0.0f, 0.0f };

	// Native DX12 Compute Graphics Stack (1:1 DX11 parity)
	CNativeGraphics*   m_native_gfx = nullptr;
	CNativeLighting*   m_native_lighting = nullptr;
	CNativeWorldGI*    m_native_world_gi = nullptr;
	CVolumetricFroxels* m_froxels = nullptr;
	CNativeWindField*  m_native_wind = nullptr;
	xrDX12::CDx12NativeTexture2D* m_fsrHudLessTex = nullptr;
	bool               m_taa_seed_history = false;
	bool               m_ssfx_il_cleared = false;
	uint64_t           m_asyncAoGiFence = 0; // async batch holding this frame's AO and GI gather

	// Deferred frame state
	bool     m_bHasActiveVolumetric = false;
	bool     m_bHasActiveVolumetric_spot = false;
	bool     m_ssfx_sss_ext_valid = false;
	bool     m_lean_water_cleared = false;
	bool     m_neutralRTsCleared = false;
	Fmatrix  Matrix_previous = Fidentity;
	Fmatrix  Matrix_current = Fidentity;
	Fvector3 Position_previous{ 0.0f, 0.0f, 0.0f };
	float    f_luminance_adapt = 0.5f;

public:
	CRenderTarget(u32 w, u32 h, bool mainTarget);
	~CRenderTarget() override;

	void SetActive(bool force = false);
	void SnapshotPostprocess();
	bool EnsureDxrLightsRt();
	xrDX12::CDx12NativeTexture2D* EnsureFsrHudLessTex(u32 dispW, u32 dispH, DXGI_FORMAT fmt);
	bool IsScaled() const { return DisplayWidth > 0 && DisplayHeight > 0 && (Width != DisplayWidth || Height != DisplayHeight); }
	bool m_post_display_res = false;
	ID3D12Resource* GetHardwareDepthResource() const;
	xrDX12::CDx12RenderTarget* GetScaledDepthRt() const { return (rt_scaledDepth && rt_scaledDepth->pSurface) ? rt_scaledDepth->pSurface->renderTarget : nullptr; }
	void SwitchToDisplayResolution();
	void SwitchToRenderResolution();
	void EnsureScopeShaders();
	void phase_scope_debug();
	void stamp_svp_corner_mask();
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
	u32  draw_reflex(bool svp = false);
	u32  draw_transparent_hud();
	bool draw_hybrid_reflex();
	void phase_3DSSReticle();

	// RT Binding helpers
	void u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, const ref_rt& _4, ID3DDepthStencilView* zb);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, ID3DDepthStencilView* zb);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, ID3DDepthStencilView* zb);
	void u_setrt(u32 W, u32 H, ID3DRenderTargetView* _1, ID3DRenderTargetView* _2, ID3DRenderTargetView* _3, ID3DDepthStencilView* zb);
	void clear_dsv(ID3DDepthStencilView* dsv, D3D12_CLEAR_FLAGS flags, float depth = 1.0f, u8 stencil = 0);
	void copy_rt(const ref_rt& dst, const ref_rt& src);
	void ensure_neutral_rts_cleared();
	void u_stencil_optimize(eStencilOptimizeMode eSOM = SO_Light);
	void u_compute_texgen_screen(Fmatrix& dest);
	void u_compute_texgen_jitter(Fmatrix& dest);
	void u_calc_tc_noise(Fvector2& p0, Fvector2& p1);
	void u_calc_tc_duality_ss(Fvector2& r0, Fvector2& r1, Fvector2& l0, Fvector2& l1);
	BOOL u_need_PP();
	bool u_need_CM();
	void set_viewport_size(ID3DDeviceContext* /*dev*/, float w, float h);

	void increment_light_marker();
	void reset_light_marker(bool bResetStencil = false);

	// Scene & Lighting Phases
	void phase_scene_prepare();
	void phase_scene_begin();
	void phase_scene_end();
	void phase_occq();
	void phase_wallmarks();
	void phase_smap_direct(light* L, u32 sub_phase);
	void phase_smap_direct(light* L, ref_rt& smap, u32 sub_phase);
	void phase_smap_direct_tsh(light* L, u32 sub_phase);
	void phase_smap_spot_clear();
	void phase_smap_spot_clear(ref_rt& smap);
	void phase_smap_spot(light* L);
	void phase_smap_spot_tsh(light* L);
	void phase_smap_cache(light* L);
	void smap_cache_blit(light* L);
	void phase_accumulator();
	void phase_accumulator_init();
	void phase_vol_accumulator();

	void accum_direct_cascade(u32 sub_phase, Fmatrix& xform, Fmatrix& xform_prev, float fBias);
	void accum_direct_blend();
	void accum_direct_volumetric(u32 sub_phase, const u32 Offset, const Fmatrix& mShadow);
	void accum_point_geom_create();
	void accum_point_geom_destroy();
	void accum_omnip_geom_create();
	void accum_omnip_geom_destroy();
	void accum_spot_geom_create();
	void accum_spot_geom_destroy();
	void accum_volumetric_geom_create();
	void accum_volumetric_geom_destroy();
	void accum_point(light* L);
	void accum_spot(light* L);
	void accum_reflected(light* L);
	void accum_volumetric(light* L);

	void draw_volume(light* L);
	void draw_occq_volume(light* L);
	void enable_dbt_bounds(light* /*L*/) {}
	void disable_aniso() {}

	// Post-processing & Combine
	ref_rt& post_dest_rt();
	void post_commit(ref_rt& dest_rt);
	void phase_sunshafts();
	void phase_blur();
	void phase_pp_bloom();
	void phase_dof();
	void phase_gasmask_drops();
	void phase_gasmask_dudv();
	void phase_nightvision();
	bool svp_nvg_pass();
	void phase_fakescope();
	void phase_heatvision();
	void phase_lut();
	void phase_pp();
	void phase_hdr10_bloom();
	void phase_hdr10_lens_flare();
	void phase_ui_3d_icons_postprocess();
	void phase_bloom();
	void phase_luminance();
	void SyncLiveEnvmapsForDxr();
	void phase_combine();
	void phase_smaa();
	void phase_combine_volumetric();
	void phase_menu_pp();
	void phase_bus(u32 stage);
	void phase_rain();
	void draw_rain(light& RainSetup);
	void phase_ssfx_taa();
	void phase_ssfx_motion_blur();
	void phase_ssfx_fog_scattering();
	void phase_ssfx_rain();
	void phase_ssfx_bloom();
	void phase_ssfx_sss();
	void phase_ssfx_sss_ext(light_Package& LP);
	void phase_ssfx_ssr();
	void phase_ssfx_volumetric_blur();
	void phase_ssfx_water_blur();
	void phase_ssfx_water_waves();
	void phase_ssfx_ao();
	void phase_ssfx_il();
	void phase_ssao();
	void phase_downsamp();
	void phase_ssfx_special_pos();
	bool phase_ssfx_build_terrain();
	void phase_ssfx_rain_ripples();
	void phase_copy_to_backbuffer(const ref_rt& src);
	void InvalidateNativeHistory();

	// Queries / compatibility helpers
	bool need_to_render_sunshafts();
	bool use_minmax_sm_this_frame() { return false; }
	void create_minmax_SM() {}
	void build_textures();
	void clear_rt_neutral(const ref_rt& rt, float r = 0.0f, float g = 0.0f, float b = 0.0f, float a = 0.0f);

	// IRender_Target overrides (stage on Game Thread; SnapshotPostprocess() latches to m_pp_render for Render Thread)
	void set_blur(float f) override { m_pp_staged.blur = f; }
	void set_gray(float f) override { m_pp_staged.gray = f; }
	void set_duality_h(float f) override { m_pp_staged.duality_h = _abs(f); }
	void set_duality_v(float f) override { m_pp_staged.duality_v = _abs(f); }
	void set_noise(float f) override { m_pp_staged.noise = f; }
	void set_noise_scale(float f) override { m_pp_staged.noise_scale = f; }
	void set_noise_fps(float f) override { m_pp_staged.noise_fps = _abs(f) + EPS_S; }
	void set_color_base(u32 f) override { m_pp_staged.color_base = f; }
	void set_color_gray(u32 f) override { m_pp_staged.color_gray = f; }
	void set_color_add(const Fvector& f) override { m_pp_staged.color_add = f; }
	u32  get_width() override { return dwWidth; }
	u32  get_height() override { return dwHeight; }
	void set_cm_imfluence(float f) override { m_pp_staged.cm_influence = f; }
	void set_cm_interpolate(float f) override { m_pp_staged.cm_interpolate = f; }
	void set_cm_textures(const shared_str& tex0, const shared_str& tex1) override { m_pp_staged.cm_tex0 = tex0; m_pp_staged.cm_tex1 = tex1; }

#ifdef DEBUG
	void dbg_addline(Fvector& P0, Fvector& P1, u32 c) { dbg_lines.push_back({ P0, P1, c }); }
	void dbg_addplane(Fplane& P0, u32) { dbg_planes.push_back(P0); }
#else
	void dbg_addline(Fvector&, Fvector&, u32) {}
	void dbg_addplane(Fplane&, u32) {}
#endif
};
