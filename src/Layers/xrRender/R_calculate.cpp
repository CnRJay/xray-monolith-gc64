#include "stdafx.h"
#include "../../xrEngine/customhud.h"

float g_fSCREEN;

extern float r_dtex_range;
extern float r_ssaDISCARD;
extern float r_ssaDONTSORT;
extern float r_ssaLOD_A;
extern float r_ssaLOD_B;
extern float r_ssaHZBvsTEX;
extern float r_ssaGLOD_start, r_ssaGLOD_end;

void CRender::Calculate()
{
	// once per frame, gates the hybrid IsSVPFrame and the legacy SVP paths. true PiP is DX11-only, so it
	// stays off on the DX10/9/8 renderers even if r__svpscope is set, otherwise the shared scope capture
	// would divert the lens meshes into PiP maps those renderers never render or clear
#if defined(USE_DX11) || defined(USE_DX12)
	Device.true_pip_on = (scope_svp_enabled != 0);
#else
	Device.true_pip_on = false;
#endif

	// Transfer to global space to avoid deep pointer access
	IRender_Target* T = getTarget();
	float fov_factor = _sqr(90.f / Device.fFOV);
	u32 screen_w = T->get_width();
	u32 screen_h = T->get_height();
#if RENDER == R_R4 || RENDER == R_R5
	// Under hardware upscaling (DLSS/FSR), compute SSA/LOD thresholds against display resolution
	// rather than the downscaled internal buffer so mid/far grass and LODs are not prematurely culled.
	if (TargetMain && TargetMain->IsScaled() && TargetMain->DisplayWidth > 0 && TargetMain->DisplayHeight > 0)
	{
		screen_w = TargetMain->DisplayWidth;
		screen_h = TargetMain->DisplayHeight;
	}
#endif
	g_fSCREEN = float(screen_w * screen_h) * fov_factor * (EPS_S + ps_r__LOD);
	r_ssaDISCARD = _sqr(ps_r__ssaDISCARD) / g_fSCREEN;
	r_ssaDONTSORT = _sqr(ps_r__ssaDONTSORT / 3) / g_fSCREEN;
	r_ssaLOD_A = _sqr(ps_r2_ssaLOD_A / 3) / g_fSCREEN;
	r_ssaLOD_B = _sqr(ps_r2_ssaLOD_B / 3) / g_fSCREEN;
	r_ssaGLOD_start = _sqr(ps_r__GLOD_ssa_start / 3) / g_fSCREEN;
	r_ssaGLOD_end = _sqr(ps_r__GLOD_ssa_end / 3) / g_fSCREEN;
	r_ssaHZBvsTEX = _sqr(ps_r__ssaHZBvsTEX / 3) / g_fSCREEN;
	r_dtex_range = ps_r2_df_parallax_range * g_fSCREEN / (1024.f * 768.f);

	// Detect camera-sector
	if (!vLastCameraPos.similar(Device.vCameraPosition, EPS_S))
	{
		CSector* pSector = (CSector*)detectLastSector(Device.vCameraPosition);
		if (pSector && (pSector != pLastSector))
			g_pGamePersistent->OnSectorChanged(translateSector(pSector));

		if (0 == pSector) pSector = pLastSector;
		pLastSector = pSector;
		vLastCameraPos.set(Device.vCameraPosition);
	}

	Lights.Update();
}
