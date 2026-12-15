#include "stdafx.h"
#include "../xrRender/r__occlusion.h"

// ============================================================================
// xrRenderDX12 — Hardware Occlusion Query Bridge
// ============================================================================
// Sprint 13.2: Safe conservative non-blocking implementation (returns visible)
// while Intel MOC + CHOM handle full software occlusion culling. Sprint 13.3+
// replaces light occlusion with Hi-Z compute culling.

R_occlusion::R_occlusion() : enabled(FALSE) {}
R_occlusion::~R_occlusion() { occq_destroy(); }

void R_occlusion::occq_create(u32 /*limit*/)
{
	enabled = FALSE;
}

void R_occlusion::occq_destroy()
{
	enabled = FALSE;
	pool.clear();
	used.clear();
	fids.clear();
}

u32 R_occlusion::occq_begin(u32& ID)
{
	ID = iInvalidHandle;
	return 0;
}

void R_occlusion::occq_end(u32& /*ID*/)
{
}

R_occlusion::occq_try_result R_occlusion::occq_try_get(u32 /*ID*/)
{
	return { true, 1 };
}

R_occlusion::occq_result R_occlusion::occq_get(u32& ID)
{
	ID = iInvalidHandle;
	return 1;
}

void R_occlusion::occq_close(u32& ID)
{
	ID = iInvalidHandle;
}

void R_occlusion::occq_refresh() {}
void R_occlusion::occq_stats() {}
