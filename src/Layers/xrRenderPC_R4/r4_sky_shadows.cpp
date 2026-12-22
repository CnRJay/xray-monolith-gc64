#include "stdafx.h"
#include "r4_native_graphics.h"

// Depth maps of the static level seen from points spread over the sky. One is redrawn per frame at most,
// and only once the camera has moved away from where it was drawn.
static const float sky_map_size = 96.f;
static const float sky_map_height = 200.f;
static const float sky_map_depth = 280.f;
static const float sky_map_max_move = 6.f;

void CRender::extract_sky_map()
{
	m_sky_map = -1;
	if (!ps_r4_native_graphics || !ps_r4_native_sky_shadows || o.dx10_msaa || ps_ssfx_is_underground ||
		!pOutdoorSector || !TargetMain || !TargetMain->m_native_gfx)
		return;

	const auto& sky = TargetMain->m_native_gfx->m_sky;
	const u32 count = CNativeGraphics::SKY_MAPS;
	const Fvector& cam = Device.vCameraPosition;
	for (u32 n = 1; n <= count && m_sky_map < 0; ++n)
	{
		const u32 i = (sky.last + n) % count;
		if (sky.xform[i]._44 == 0.f || sky.center[i].distance_to_sqr(cam) > _sqr(sky_map_max_move))
			m_sky_map = i;
	}
	if (m_sky_map < 0)
		return;

	// Golden angle spiral over the sky, skipping the lowest few degrees
	const float y = 0.1f + 0.9f * (m_sky_map + 0.5f) / count;
	const float r = _sqrt(1.f - y * y);
	const float a = m_sky_map * 2.39996f;
	Fvector dir = { -r * _cos(a), -y, -r * _sin(a) };
	Fvector eye;
	eye.mad(cam, dir, -sky_map_height);

	Fmatrix view, project;
	view.build_camera_dir(eye, dir, Fvector().set(0, 0, 1));
	D3DXMatrixOrthoLH((D3DXMATRIX*)&project, sky_map_size, sky_map_size, 0.f, sky_map_depth);
	m_sky_map_xform.mul(project, view);
	m_sky_map_center = cam;

	CFrustum frustum;
	frustum.CreateFromMatrix(m_sky_map_xform, FRUSTUM_P_LRTB | FRUSTUM_P_FAR);

	phase = PHASE_SMAP;
	GMSkyMap.clear();
	GMSkyMap.traverse(pOutdoorSector, frustum, eye, m_sky_map_xform);
	GMSkyMap.r_dsgraph_capture_static();
	phase = PHASE_NORMAL;
}

void CRender::submit_sky_map()
{
	if (m_sky_map < 0 || !TargetMain->m_native_gfx->EnsureSkyMaps())
		return;

	PIX_EVENT(SKY_SHADOW_MAP);
	auto& sky = TargetMain->m_native_gfx->m_sky;
	RCache.set_RT(nullptr, 0);
	RCache.set_RT(nullptr, 1);
	RCache.set_RT(nullptr, 2);
	RCache.set_ZB(sky.dsv[m_sky_map]);
	HW.pContext->ClearDepthStencilView(sky.dsv[m_sky_map], D3D_CLEAR_DEPTH, 1.f, 0);
	D3D_VIEWPORT vp = { 0, 0, float(CNativeGraphics::SKY_MAP_RES), float(CNativeGraphics::SKY_MAP_RES), 0, 1 };
	HW.pContext->RSSetViewports(1, &vp);
	RCache.set_Stencil(FALSE);

	phase = PHASE_SMAP;
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Fidentity);
	RCache.set_xform_project(m_sky_map_xform);
	RCache.arm_smap_null_ps(true);
	GMSkyMap.r_dsgraph_render_graph(0);
	RCache.arm_smap_null_ps(false);
	phase = PHASE_NORMAL;

	sky.xform[m_sky_map] = m_sky_map_xform;
	sky.center[m_sky_map] = m_sky_map_center;
	sky.last = m_sky_map;
	m_sky_map = -1;

	RCache.set_ZB(nullptr);
	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(Device.m_rt_view.mView);
	RCache.set_xform_project(Device.m_rt_view.mProject);
	rmNormal();
}
