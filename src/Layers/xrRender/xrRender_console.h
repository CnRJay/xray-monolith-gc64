#ifndef xrRender_consoleH
#define xrRender_consoleH
#pragma once

// Common
extern ECORE_API float ps_ssfx_fog_scattering;
extern ECORE_API Fvector4 ps_ssfx_motionblur;
extern ECORE_API Fvector4 ps_ssfx_taa;

extern ECORE_API Fvector4 ps_ssfx_rain_drops_setup;
extern ECORE_API int ps_ssfx_terrain_grass_align;
extern ECORE_API int ps_ssfx_terrain_pom_refine;
extern ECORE_API int ps_ssfx_pom_refine;
extern ECORE_API int ps_ssfx_terrain_grass_align;
extern ECORE_API float ps_ssfx_terrain_grass_slope;
extern ECORE_API int ps_ssfx_bloom_use_presets;
extern ECORE_API Fvector4 ps_ssfx_bloom_2;
extern ECORE_API Fvector4 ps_ssfx_sss_quality;
extern ECORE_API Fvector4 ps_ssfx_sss;

extern ECORE_API int ps_ssfx_il_quality;
extern ECORE_API int ps_ssfx_ao_quality;
extern ECORE_API Fvector3 ps_ssfx_water_quality;
extern ECORE_API Fvector4 ps_ssfx_il;
extern ECORE_API Fvector4 ps_ssfx_ao;
extern ECORE_API Fvector4 ps_ssfx_water;

extern ECORE_API int ps_ssfx_ssr_quality;
extern ECORE_API Fvector4 ps_ssfx_ssr;
extern ECORE_API Fvector4 ps_ssfx_ssr_2;
extern ECORE_API Fvector4 ps_ssfx_terrain_quality;
extern ECORE_API Fvector3 ps_ssfx_shadows;
extern ECORE_API Fvector4 ps_ssfx_volumetric;

extern ECORE_API Fvector4 ps_ssfx_wind_grass;
extern ECORE_API Fvector4 ps_ssfx_wind_trees;

extern ECORE_API Fvector4 ps_ssfx_rain_1;
extern ECORE_API Fvector4 ps_ssfx_rain_2;
extern ECORE_API Fvector4 ps_ssfx_rain_3;
extern ECORE_API Fvector4 ps_ssfx_grass_shadows;
extern ECORE_API Fvector3 ps_ssfx_shadow_cascades;
extern ECORE_API Fvector4 ps_ssfx_grass_interactive;
extern ECORE_API Fvector4 ps_ssfx_int_grass_params_1;
extern ECORE_API Fvector4 ps_ssfx_int_grass_params_2;

extern ECORE_API u32 ps_r_sun_shafts; //=	0;
extern ECORE_API xr_token qsun_shafts_token[];

extern ECORE_API u32 ps_r_ssao; //	=	0;
extern ECORE_API xr_token qssao_token[];

extern ECORE_API u32 ps_r_ssao_mode;
extern ECORE_API xr_token qssao_mode_token[];

extern ECORE_API u32 ps_r_sun_quality; //	=	0;
extern ECORE_API xr_token qsun_quality_token[];

extern ECORE_API u32 ps_smaa_quality;
extern ECORE_API xr_token smaa_quality_token[];

extern ECORE_API u32 ps_r3_msaa; //	=	0;
extern ECORE_API xr_token qmsaa_token[];

extern ECORE_API u32 ps_r3_msaa_atest; //=	0;
extern ECORE_API xr_token qmsaa__atest_token[];

extern ECORE_API u32 ps_r3_minmax_sm; //	=	0;
extern ECORE_API xr_token qminmax_sm_token[];

extern ENGINE_API int ps_r__Supersample;
extern ECORE_API int ps_r__LightSleepFrames;

extern ECORE_API float ps_r__Detail_l_ambient;
extern ECORE_API float ps_r__Detail_l_aniso;
extern ECORE_API float ps_r__Detail_density;
extern ECORE_API float ps_r__Detail_height;
extern ECORE_API float ps_r__Detail_density_knee;
extern ECORE_API float ps_r__Detail_density_curve;
extern ECORE_API int ps_r__detail_instancing;

extern ECORE_API float ps_r__Tree_w_rot;
extern ECORE_API float ps_r__Tree_w_speed;
extern ECORE_API float ps_r__Tree_w_amp;
extern ECORE_API float ps_r__Tree_SBC; // scale bias correct
extern ECORE_API Fvector ps_r__Tree_Wave;
// vertex cache plus overdraw reorder of the tree index ranges, read once at level load
extern ECORE_API int ps_r__tree_ib_reorder;

extern ECORE_API float ps_r__WallmarkTTL;
extern ECORE_API float ps_r__WallmarkSHIFT;
extern ECORE_API float ps_r__WallmarkSHIFT_V;

extern ECORE_API float ps_r__GLOD_ssa_start;
extern ECORE_API float ps_r__GLOD_ssa_end;
extern ECORE_API float ps_r__LOD;
//.extern ECORE_API	float		ps_r__LOD_Power		;
extern ECORE_API float ps_r__ssaDISCARD;
extern ECORE_API float ps_r__ssaDONTSORT;
extern ECORE_API float ps_r__ssaHZBvsTEX;
extern ECORE_API int ps_r__tf_Anisotropic;
extern ECORE_API float ps_r__tf_Mipbias;

enum
{
	RFLAG_NO_RAM_TEXTURES = (1 << 0),
	RFLAG_HOM_DYNAMIC = (1 << 1),
};

extern ECORE_API Flags32 ps_r__common_flags;

// R1
extern ECORE_API float ps_r1_ssaLOD_A;
extern ECORE_API float ps_r1_ssaLOD_B;
extern ECORE_API float ps_r1_lmodel_lerp;
extern ECORE_API float ps_r1_dlights_clip;
extern ECORE_API float ps_r1_pps_u;
extern ECORE_API float ps_r1_pps_v;

// R1-specific
extern ECORE_API int ps_r1_GlowsPerFrame; // r1-only
extern ECORE_API Flags32 ps_r1_flags; // r1-only

extern ECORE_API float ps_r1_fog_luminance; //1.f r1-only
extern ECORE_API int ps_r1_SoftwareSkinning; // r1-only

enum
{
	R1FLAG_DLIGHTS = (1 << 0),
};

// R2
extern ECORE_API float ps_r2_ssaLOD_A;
extern ECORE_API float ps_r2_ssaLOD_B;
extern ECORE_API BOOL ps_r2_particle_dt;

// R2-specific
extern ECORE_API Flags32 ps_r2_ls_flags; // r2-only
extern ECORE_API Flags32 ps_r2_ls_flags_ext;
extern ECORE_API Flags32 ps_r2_anomaly_flags;
extern ECORE_API float ps_r2_df_parallax_h; // r2-only
extern ECORE_API float ps_r2_df_parallax_range; // r2-only
extern ECORE_API float ps_r2_gmaterial; // r2-only
extern ECORE_API float ps_r2_tonemap_middlegray; // r2-only
extern ECORE_API float ps_r2_tonemap_adaptation; // r2-only
extern ECORE_API float ps_r2_tonemap_low_lum; // r2-only
extern ECORE_API float ps_r2_tonemap_amount; // r2-only
extern ECORE_API float ps_r2_ls_bloom_kernel_scale; // r2-only	// gauss
extern ECORE_API float ps_r2_ls_bloom_kernel_g; // r2-only	// gauss
extern ECORE_API float ps_r2_ls_bloom_kernel_b; // r2-only	// bilinear
extern ECORE_API float ps_r2_ls_bloom_threshold; // r2-only
extern ECORE_API float ps_r2_ls_bloom_speed; // r2-only
extern ECORE_API float ps_r2_ls_dsm_kernel; // r2-only
extern ECORE_API float ps_r2_ls_psm_kernel; // r2-only
extern ECORE_API float ps_r2_ls_ssm_kernel; // r2-only
extern ECORE_API Fvector ps_r2_aa_barier; // r2-only
extern ECORE_API Fvector ps_r2_aa_weight; // r2-only
extern ECORE_API float ps_r2_aa_kernel; // r2-only
extern ECORE_API float ps_r2_mblur; // .5f
extern ECORE_API int ps_r2_GI_depth; // 1..5
extern ECORE_API int ps_r2_GI_photons; // 8..256
extern ECORE_API float ps_r2_GI_clip; // EPS
extern ECORE_API float ps_r2_GI_refl; // .9f
extern ECORE_API float ps_r2_ls_depth_scale; // 1.0f
extern ECORE_API float ps_r2_ls_depth_bias; // -0.0001f
extern ECORE_API float ps_r2_ls_squality; // 1.0f
extern ECORE_API float ps_r2_sun_near; // 10.0f
extern ECORE_API float ps_r2_sun_near_border; // 1.0f
extern ECORE_API float ps_r2_sun_tsm_projection; // 0.2f
extern ECORE_API float ps_r2_sun_tsm_bias; // 0.0001f
extern ECORE_API float ps_r2_sun_depth_far_scale; // 1.00001f
extern ECORE_API float ps_r2_sun_depth_far_bias; // -0.0001f
extern ECORE_API float ps_r2_sun_depth_near_scale; // 1.00001f
extern ECORE_API float ps_r2_sun_depth_near_bias; // -0.0001f
extern ECORE_API float ps_r2_sun_lumscale; // 0.5f
extern ECORE_API float ps_r2_sun_lumscale_hemi; // 1.0f
extern ECORE_API float ps_r2_sun_lumscale_amb; // 1.0f
extern ECORE_API Fvector3 ps_r2_sun_lumscale_color;
extern ECORE_API float ps_r2_zfill; // .1f

extern ECORE_API float ps_r2_dhemi_sky_scale; // 1.5f
extern ECORE_API float ps_r2_dhemi_light_scale; // 1.f
extern ECORE_API float ps_r2_dhemi_light_flow; // .1f
extern ECORE_API int ps_r2_dhemi_count; // 5
extern ECORE_API int ps_r2_shadow_omnipart_vischeck;
extern ECORE_API float ps_r2_slight_fade; // 1.f
extern ECORE_API float ps_r2_shadow_lod_min; // 1.f
extern ECORE_API int ps_r2_wait_sleep;
extern ECORE_API int ps_r2_qsync;
////lvutner
extern ECORE_API Fvector4 ps_r2_mask_control; // r2-only
extern ECORE_API Fvector ps_r2_drops_control; // r2-only
extern ECORE_API int ps_r2_nightvision;
extern ECORE_API int scope_fake_enabled; //crookr
extern ECORE_API int scope_3D_fake_enabled; // Redotix99: for 3D Shader Based Scopes
#include "svp_console.h"
extern ECORE_API Fvector4 scope_objective_lens_offset;
extern ECORE_API int r__gpu_markers;
extern ECORE_API int r__shader_debug;
extern ECORE_API int ps_r2_heatvision;			//--DSR-- HeatVision
extern ECORE_API int heat_vision_cooldown;		//--DSR-- HeatVision
extern ECORE_API float heat_vision_cooldown_time;	//--DSR-- HeatVision
extern ECORE_API int heat_vision_zombie_cold;	//--DSR-- HeatVision
extern ECORE_API float ps_r2_ss_sunshafts_length;
extern ECORE_API float ps_r2_ss_sunshafts_radius;
extern u32 ps_sunshafts_mode;

extern ECORE_API float hud_fov_aim_factor;
extern ECORE_API int interpolation_based_scope_zoom;

//--DSR-- SilencerOverheat_start
extern ECORE_API float sil_glow_max_temp;
extern ECORE_API float sil_glow_shot_temp;
extern ECORE_API float sil_glow_cool_temp_rate;
extern ECORE_API Fvector sil_glow_color;
//--DSR-- SilencerOverheat_end

extern ECORE_API Fvector dsr_test;
extern ECORE_API Fvector dsr_test1;
extern ECORE_API Fvector dsr_test2;

extern ECORE_API Fvector4 ps_shader_scope_params;

extern ECORE_API float ps_r2_tnmp_a; // r2-only
extern ECORE_API float ps_r2_tnmp_b; // r2-only
extern ECORE_API float ps_r2_tnmp_c; // r2-only
extern ECORE_API float ps_r2_tnmp_d; // r2-only
extern ECORE_API float ps_r2_tnmp_e; // r2-only
extern ECORE_API float ps_r2_tnmp_f; // r2-only
extern ECORE_API float ps_r2_tnmp_w; // r2-only
extern ECORE_API float ps_r2_tnmp_exposure; // r2-only
extern ECORE_API float ps_r2_tnmp_gamma; // r2-only
extern ECORE_API float ps_r2_tnmp_onoff; // r2-only

extern ECORE_API float ps_r4_full_detail_distance_scale; // r4-only

/* --- HDR10 parameters --- */
extern ECORE_API float ps_r4_hdr10_whitepoint_nits; // r4-only
extern ECORE_API float ps_r4_hdr10_ui_nits; 		// r4-only
extern ECORE_API int   ps_r4_hdr10_pda;  			// r4-only (NOTE: this is a hack to not double HDR tonemap the 3D PDA)
extern ECORE_API int   ps_r4_hdr10_on; 			  	// r4-only
extern ECORE_API float ps_r4_hdr10_pda_intensity; 	// r4-only

extern ECORE_API int   ps_r4_hdr10_tonemapper;    		 // r4-only
extern ECORE_API int   ps_r4_hdr10_tonemap_mode;  		 // r4-only
extern ECORE_API float ps_r4_hdr10_exposure;      		 // r4-only
extern ECORE_API float ps_r4_hdr10_contrast;      		 // r4-only
extern ECORE_API float ps_r4_hdr10_contrast_middle_gray; // r4-only
extern ECORE_API float ps_r4_hdr10_saturation;    		 // r4-only
extern ECORE_API float ps_r4_hdr10_brightness;			 // r4-only
extern ECORE_API float ps_r4_hdr10_gamma;				 // r4-only
extern ECORE_API float ps_r4_hdr10_ui_saturation;		 // r4-only

extern ECORE_API int   ps_r4_hdr10_bloom_on;		  // r4-only
extern ECORE_API int   ps_r4_hdr10_bloom_blur_passes; // r4-only
extern ECORE_API float ps_r4_hdr10_bloom_blur_scale;       // r4-only
extern ECORE_API float ps_r4_hdr10_bloom_intensity;   // r4-only

extern ECORE_API int      ps_r4_hdr10_flare_on; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_threshold; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_power; // r4-only
extern ECORE_API int      ps_r4_hdr10_flare_ghosts; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_ghost_dispersal; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_center_falloff; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_halo_scale; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_halo_ca; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_ghost_ca; // r4-only
extern ECORE_API int      ps_r4_hdr10_flare_blur_passes; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_blur_scale; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_ghost_intensity; // r4-only
extern ECORE_API float    ps_r4_hdr10_flare_halo_intensity; // r4-only
extern ECORE_API Fvector3 ps_r4_hdr10_flare_lens_color; // r4-only

extern ECORE_API int   ps_r4_hdr10_sun_on; // r4-only
extern ECORE_API float ps_r4_hdr10_sun_intensity;  // r4-only
extern ECORE_API float ps_r4_hdr10_sun_inner_radius; // r4-only
extern ECORE_API float ps_r4_hdr10_sun_outer_radius; // r4-only
extern ECORE_API float ps_r4_hdr10_sun_dawn_begin; // r4-only
extern ECORE_API float ps_r4_hdr10_sun_dawn_end;   // r4-only
extern ECORE_API float ps_r4_hdr10_sun_dusk_begin; // r4-only
extern ECORE_API float ps_r4_hdr10_sun_dusk_end;   // r4-only
/* --- HDR10 parameters --- */

extern ECORE_API float ps_r2_img_exposure; // r2-only
extern ECORE_API float ps_r2_img_gamma; // r2-only
extern ECORE_API float ps_r2_img_saturation; // r2-only
extern ECORE_API Fvector ps_r2_img_cg; // r2-only
extern ECORE_API Fvector4 ps_dev_param_7;
extern ECORE_API float ps_r4_atlas_resolution; // r4-only
extern ECORE_API int ps_r4_atlas;
extern ECORE_API int ps_r4_atlas_width;
extern ECORE_API int ps_r4_atlas_height;
extern ECORE_API u32 ps_r4_atlas_msaa;

extern ECORE_API int ps_r4_volumetric_froxels;
extern ECORE_API int ps_r4_volumetric_quality;
extern ECORE_API float ps_r4_volumetric_range;
extern ECORE_API float ps_r4_volumetric_density;
extern ECORE_API float ps_r4_volumetric_anisotropy;
extern ECORE_API float ps_r4_volumetric_temporal;

extern ECORE_API int ps_r4_native_graphics;
extern ECORE_API int ps_r4_native_gtao;
extern ECORE_API int ps_r4_native_gtao_quality;
extern ECORE_API float ps_r4_native_gtao_radius;
extern ECORE_API float ps_r4_native_gtao_intensity;
extern ECORE_API int ps_r4_native_contact_shadows;
extern ECORE_API int ps_r4_native_contact_shadows_quality;
extern ECORE_API float ps_r4_native_contact_shadows_len;
extern ECORE_API float ps_r4_native_contact_shadows_strength;
extern ECORE_API int ps_r4_native_ssr;
extern ECORE_API int ps_r4_native_ssr_quality;
extern ECORE_API float ps_r4_native_ssr_intensity;
extern ECORE_API float ps_r4_native_ssr_max_roughness;
extern ECORE_API float ps_r4_puddle_level_scale;
extern ECORE_API int ps_r4_native_taa;
extern ECORE_API float ps_r4_native_rcas_sharpness;
extern ECORE_API int ps_r4_native_bloom;
extern ECORE_API float ps_r4_native_bloom_intensity;
extern ECORE_API float ps_r4_native_bloom_threshold;
extern ECORE_API int ps_r4_reflex;
extern ECORE_API int ps_r4_low_latency; // 0 = Off, 1 = On (DXGI Waitable Swapchain, max latency 2), 2 = Ultra (max latency 1)
extern ECORE_API int ps_r4_native_preset;
extern ECORE_API int ps_r4_native_exposure;
extern ECORE_API float ps_r4_native_interior_darkness;
extern ECORE_API int ps_r4_native_shadow_stab;
extern ECORE_API int ps_r__anim_lod;
extern ECORE_API int ps_r__anim_smooth_blend;
extern ECORE_API float ps_r4_volumetric_multiscatter;
extern ECORE_API float ps_r4_volumetric_height_fog;
extern ECORE_API int ps_r4_clustered_lights;
extern ECORE_API int ps_r4_static_shadow_cache;
extern ECORE_API int ps_r4_native_wind;
extern ECORE_API float ps_r4_native_wind_strength;
extern ECORE_API int ps_r__simd_avx2;
extern ECORE_API int ps_r4_upscaler;
extern ECORE_API int ps_r4_upscaler_quality;
extern ECORE_API int ps_r4_dlss_preset;
extern ECORE_API int ps_r4_upscaler_automipmap;
extern ECORE_API int ps_r4_shader_cache;
extern ECORE_API int ps_r4_shader_prewarm;
extern ECORE_API int ps_r4_tex_stream;
extern ECORE_API int ps_r4_tex_stream_budget_mb;
extern ECORE_API int ps_r4_tex_stream_upload_mb;
extern ECORE_API int ps_r4_tex_stream_tail_res;
extern ECORE_API int ps_r4_tex_stream_stats;
extern ECORE_API int ps_r4_tex_stream_screen_size;
extern ECORE_API int ps_r4_tex_compress;
extern ECORE_API int ps_r4_gpu_grass_cull;
extern ECORE_API int ps_r4_gpu_grass_hiz;
extern ECORE_API int ps_r4_gpu_grass_lod;
extern ECORE_API int ps_r4_gpu_grass_resident;
extern ECORE_API int ps_r4_dithered_lod;
extern ECORE_API int ps_r4_meshlets;
extern ECORE_API int ps_r4_meshlets_hiz;
extern ECORE_API int ps_r4_meshlets_cone;

// Shared 16-phase Halton (2, 3) sub-pixel jitter sequence in [-0.5, +0.5] pixels.
// Shared identically between ssfx_jitter vertex shader constant and DLSS / FSR / Native TAA.
inline void GetUpscalerHalton16Px(u32 frameIndex, float& outJx, float& outJy)
{
	static constexpr float kJx[16] =
	{
		 0.000000f, -0.250000f,  0.250000f, -0.375000f,
		 0.125000f, -0.125000f,  0.375000f, -0.437500f,
		 0.062500f, -0.187500f,  0.312500f, -0.312500f,
		 0.187500f, -0.062500f,  0.437500f, -0.468750f
	};
	static constexpr float kJy[16] =
	{
		-0.166667f,  0.166667f, -0.388889f, -0.055556f,
		 0.277778f, -0.277778f,  0.055556f,  0.388889f,
		-0.462963f, -0.129630f,  0.203704f, -0.351852f,
		-0.018519f,  0.314815f, -0.240741f,  0.092593f
	};
	const u32 idx = frameIndex & 15u;
	outJx = kJx[idx];
	outJy = kJy[idx];
}

// Exact AMD FSR 3.1 Halton (2, 3) sub-pixel jitter sequence matching ffxFsr3UpscalerGetJitterPhaseCount
// and ffxFsr3UpscalerGetJitterOffset so FSR's internal JitterSequenceLength() and lock lifetime match 1:1.
inline void GetFsr3JitterPx(u32 frameIndex, u32 renderW, u32 displayW, float& outJx, float& outJy)
{
	const float ratio = (renderW > 0u && displayW > renderW) ? (float(displayW) / float(renderW)) : 1.0f;
	const u32 phaseCount = _max(8u, u32(8.0f * ratio * ratio));
	auto halton = [](u32 idx, u32 base) -> float
	{
		float f = 1.0f, r = 0.0f;
		while (idx > 0u)
		{
			f /= float(base);
			r += f * float(idx % base);
			idx /= base;
		}
		return r;
	};
	const u32 seqIdx = (frameIndex % phaseCount) + 1u;
	outJx = halton(seqIdx, 2u) - 0.5f;
	outJy = halton(seqIdx, 3u) - 0.5f;
}

// Tight 4-phase Rotated Grid (RGSS) sub-pixel jitter in [-0.28125, +0.28125] px for Native TAA.
// Converges in 4 frames with zero DC bias and 4 distinct X & Y sub-pixel coordinates for clean
// diagonal power-line/wire AA while keeping a tight ~0.296 px radius so textures stay sharp.
inline void GetNativeTaaJitterPx(u32 frameIndex, float& outJx, float& outJy)
{
	static constexpr float kJx[4] = { -0.09375f,  0.28125f, -0.28125f,  0.09375f };
	static constexpr float kJy[4] = { -0.28125f, -0.09375f,  0.09375f,  0.28125f };
	const u32 idx = frameIndex & 3u;
	outJx = kJx[idx];
	outJy = kJy[idx];
}
extern ECORE_API Fvector4 ps_ssfx_ao_setup1;
extern ECORE_API Fvector4 ps_ssfx_il_setup1;
extern ECORE_API int ps_ssfx_is_underground;
extern ECORE_API Fvector4 ps_ssfx_cascades_resolution;
extern ECORE_API Fvector4 ps_ssfx_cascades_delay;
extern ECORE_API Fvector4 ps_ssfx_ice;
extern ECORE_API Fvector4 ps_ssfx_ice_color_close;
extern ECORE_API Fvector3 ps_ssfx_ice_color_far;
extern ECORE_API Fvector4 ps_ssfx_flowmap_setup;
extern ECORE_API Fvector4 ps_ssfx_dev_1;
extern ECORE_API Fvector4 ps_ssfx_dev_2;
extern ECORE_API Fvector4 ps_ssfx_dev_3;

////

//	x - min (0), y - focus (1.4), z - max (100)
extern ECORE_API Fvector3 ps_r2_dof;
extern ECORE_API float ps_r2_dof_sky; //	distance to sky
extern ECORE_API float ps_r2_dof_kernel_size;

extern ECORE_API float ps_r3_dyn_wet_surf_near; // 10.0f
extern ECORE_API float ps_r3_dyn_wet_surf_far; // 30.0f
extern ECORE_API int ps_r3_dyn_wet_surf_sm_res; // 256

extern ECORE_API int opt_static;
extern ECORE_API int opt_dynamic;
extern ECORE_API int ps_r__portal_traverse_stats;
// r__gpu_timeline, GPU timestamps around every PIX_EVENT scope for the gpu_timeline window
extern ECORE_API int ps_r__gpu_timeline;

enum : u64
{
	R2FLAG_SUN = (1ull << 0),
	R2FLAG_SUN_FOCUS = (1ull << 1),
	R2FLAG_SUN_TSM = (1ull << 2),
	R2FLAG_SUN_DETAILS = (1ull << 3),
	R2FLAG_TONEMAP = (1ull << 4),
	R2FLAG_AA = (1ull << 5),
	R2FLAG_GI = (1ull << 6),
	R2FLAG_FASTBLOOM = (1ull << 7),
	R2FLAG_GLOBALMATERIAL = (1ull << 8),
	R2FLAG_ZFILL = (1ull << 9),
	R2FLAG_R1LIGHTS = (1ull << 10),
	R2FLAG_SUN_IGNORE_PORTALS = (1ull << 11),

	R2FLAG_EXP_SPLIT_SCENE = (1ull << 12),
	R2FLAG_EXP_DONT_TEST_UNSHADOWED = (1ull << 13),
	R2FLAG_EXP_DONT_TEST_SHADOWED = (1ull << 14),

	R2FLAG_USE_NVDBT = (1ull << 15),
	R2FLAG_USE_NVSTENCIL = (1ull << 16),

	R2FLAG_EXP_MT_CALC = (1ull << 17),

	R2FLAG_SOFT_WATER = (1ull << 18),
	//	Igor: need restart
	R2FLAG_SOFT_PARTICLES = (1ull << 19),
	//	Igor: need restart
	R2FLAG_VOLUMETRIC_LIGHTS = (1ull << 20),
	R2FLAG_STEEP_PARALLAX = (1ull << 21),
	R2FLAG_DOF = (1ull << 22),

	R1FLAG_DETAIL_TEXTURES = (1ull << 23),

	R2FLAG_DETAIL_BUMP = (1ull << 24),

	R3FLAG_DYN_WET_SURF = (1ull << 25),
	R3FLAG_VOLUMETRIC_SMOKE = (1ull << 26),

	//R3FLAG_MSAA					= (1ull<<28),
	R3FLAG_MSAA_HYBRID = (1ull << 27),
	R3FLAG_MSAA_OPT = (1ull << 28),
	R2FLAG_TERRAIN_PREPASS = (1ull << 29),
	R3FLAG_USE_DX10_1 = (1ull << 30),
	R2FLAG_LIGHTS_DETAILS	= (1ull<<31)
	//R3FLAG_MSAA_ALPHATEST		= (1ull<<31),
};

enum: u64
{
	R2FLAGEXT_SSAO_BLUR = (1ull << 0),
	R2FLAGEXT_SSAO_OPT_DATA = (1ull << 1),
	R2FLAGEXT_SSAO_HALF_DATA = (1ull << 2),
	R2FLAGEXT_SSAO_HBAO = (1ull << 3),
	R2FLAGEXT_SSAO_HDAO = (1ull << 4),
	R2FLAGEXT_ENABLE_TESSELLATION = (1ull << 5),
	R2FLAGEXT_WIREFRAME = (1ull << 6),
	R_FLAGEXT_HOM_DEPTH_DRAW = (1ull << 7),
	R2FLAGEXT_SUN_ZCULLING = (1ull << 8),
	R2FLAGEXT_SUN_OLD = (1ull << 9),
	R2FLAGEXT_FAST_DETAILS_UPDATE = (1ull << 10),
};

enum
{
	R2SS_VOLUMETRIC = 1,
	R2SS_SCREEN_SPACE,
	R2SS_COMBINE_SUNSHAFTS,
};

enum
{
	R2_AN_FLAG_WATER_REFLECTIONS = (1 << 0),
	R2_AN_FLAG_MBLUR = (1 << 1),
	R2_AN_FLAG_FLARES = (1 << 2),
};

//Rezy: cleanup flags
extern Flags32 psDeviceFlags2;

//Swartz: actor shadow
extern ECORE_API Flags32 ps_actor_shadow_flags;

enum
{
	RFLAG_ACTOR_SHADOW = (1 << 0),
};

//-Swartz

// demonized:
extern ECORE_API BOOL occq_debug;

// Texture eviction system
extern ECORE_API int ps_r__tex_evict_enabled;
extern ECORE_API int ps_r__tex_evict_age_frames;
extern ECORE_API int ps_r__tex_evict_batch_size;
extern ECORE_API int ps_r__tex_evict_interval;

// dxgi swapchain depth, needs vid_restart to apply, flip-discard requires >= 2
extern ECORE_API int ps_r__swapchain_buffers;
// IDXGIDevice1::SetMaximumFrameLatency cap, 0 leaves the driver default
extern ECORE_API int ps_r__max_frame_latency;
// 0 generates the sun minmax shadow map on every cascade like today, 1 skips the cascades no consumer reads
extern ECORE_API int ps_r__sun_minmax_lean;
// 0 binds the shared return zero shader in the sun shadow raster like today, 1 binds none at all
extern ECORE_API int ps_r__smap_null_ps;
// 0 records lod imposters in the shadow graphs like today, 1 skips a push no shadow pass ever draws
extern ECORE_API int ps_r__sun_lod_skip;
// 0 draws cascade grass with no accounting like today, 1 tallies slot sphere runs against the cascade frustum
extern ECORE_API int ps_r__sun_grass_runs;
// 0 draws every cascade grass instance like today, 1 draws only the slot ranges the cascade frustum keeps
extern ECORE_API int ps_r__sun_grass_cull;
// 0 draws cascade grass with the gbuffer element like today, 1 prefers the shadow element when the shader carries one
extern ECORE_API int ps_r__grass_smap_element;
// 0 sorts every render queue on every pass like today, 1 skips a queue that nothing appended to since its last sort
extern ECORE_API int ps_r__dsgraph_sort_memo;
// 0 walks the declaration layout map on every draw like today, 1 reuses the layout while the decl and signature hold
extern ECORE_API int ps_r__dx11_layout_memo;
// 0 draws every non-sun light over the whole frame like today, 1 clips its draws to the projected volume rect
extern ECORE_API int ps_r__light_scissor;
// 0 rebinds the volumetric smap texture and rebuilds the accum_direct_cascade RT every call like today,
// 1 caches the smap resolve after the first hit and skips a provably redundant phase_accumulator rebind
extern ECORE_API int ps_r__light_lean;
// test-Present device loss poll interval in frames, 1 polls every frame like today
extern ECORE_API int ps_r__device_state_interval;
// 0 scans every constant buffer slot on every draw like today, 1 walks only the bound slots, 2 also runs the full scan and reports misses
extern ECORE_API int ps_r__cb_dirty_list;
// Lightweight 1 Hz CSV soak telemetry logger ($logs$\soak_{dx12|dx11}_*.csv)
extern ECORE_API int ps_r__soak_log;

extern void xrRender_initconsole();
extern BOOL xrRender_test_hw();

#endif
