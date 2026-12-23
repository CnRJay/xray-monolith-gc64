#pragma once

// ============================================================================
// xrRenderPC_R5 — DX12 Console Commands (Delegates Full CVar Set to xrRender_console)
// ============================================================================

#include "../xrRender/xrRender_console.h"

extern int ps_r5_debug_layer;
extern int ps_r5_async_compute;
extern int ps_r5_async_ao_gi;
extern int ps_r5_mesh_shaders;
extern int ps_r5_enhanced_barriers;
extern int ps_r5_directstorage;
extern int ps_r5_mt_cmdlist;
extern int ps_r5_dxr;
extern int ps_r5_dxr_shadows;
extern int ps_r5_dxr_sun_replace;
extern int ps_r5_dxr_ao;
extern int ps_r5_dxr_reflections;
extern int ps_r5_dxr_gi;
extern int ps_r5_dxr_gi_replace;
extern float ps_r5_dxr_gi_boost;
extern float ps_r5_dxr_gi_bounce;
extern int ps_r5_dxr_dyn_lights;
extern int ps_r5_dxr_dynamic_tlas;
extern int ps_r5_dxr_quality;
extern int ps_r5_gpu_driven_gbuf;
extern int ps_r5_dlss_rr;
extern int ps_r5_dlss_fg;
extern int ps_r5_fsr_fg;

void xrRenderR5_initconsole();
