#pragma once

// ============================================================================
// xrRenderPC_R5 — DX12 Console Commands (Delegates Full CVar Set to xrRender_console)
// ============================================================================

#include "../xrRender/xrRender_console.h"

extern int ps_r5_debug_layer;
extern int ps_r5_async_compute;
extern int ps_r5_mesh_shaders;
extern int ps_r5_enhanced_barriers;
extern int ps_r5_dlss_fg;
extern int ps_r5_fsr_fg;

void xrRenderR5_initconsole();
