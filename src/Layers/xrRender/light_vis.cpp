#include "StdAfx.h"
#include "light.h"
#include "QueryHelper.h"
#include "../../xrEngine/cl_intersect.h"
#if RENDER == R_R4 || RENDER == R_R5
#include "../../xrGame/debug_renderer.h"
#endif

const u32 delay_small_min = 1;
const u32 delay_small_max = 3;
const u32 delay_large_min = 10;
const u32 delay_large_max = 20;
const u32 cullfragments = 4;

#if RENDER == R_R4 || RENDER == R_R5
void light::vis_prepare()
{
	PIX_EVENT(LIGHT_PREPARE);
	if (int(indirect_photons) != ps_r2_GI_photons)
		gi_generate();

	if (!flags.bActive)
	{
		vis.visible = false;
		vis.pending = false;
		return;
	}
	if (!flags.bOccq || flags.bHudMode)
	{
		vis.visible = true;
		vis.pending = false;
		return;
	}

	const bool on_rt = CRenderThread::IsOnRenderThread();
	const u32 frame = on_rt ? Device.m_rt_view.dwFrame : Device.dwFrame;
	const Fvector& cam_pos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;

	// Decoupled ExtractFrame() runs on Main Thread before PART-0 fills the depth buffer;
	// defer the GPU OCCQ draw until Render Thread executes phase_occq() after PART-0.
	if (RImplementation.m_rt_defer_occq)
	{
		xform_calc();
		vis.distance = cam_pos.distance_to(SpatialComponent->spatial.sphere.P);
		return;
	}

	if (frame < vis.frame2test)
		return; // Not time to test

	// Don't issue queries from inside the bounding sphere. CULL_CCW culls all
	// back-facing surfaces from inside, returning 0 fragments and falsely hiding
	// the light when that stale result is later processed with always=false.
	const Fsphere& sp = rt_sphere();
	vis.distance = cam_pos.distance_to(sp.P);
	if (vis.distance < sp.R)
		return;

	const u32 occq_epoch = RImplementation.HWOCC.occq_epoch();
	if (!vis.r4_queries.empty() && vis.query_epoch != occq_epoch)
		vis.r4_queries.clear();

	if (vis.r4_queries.empty())
	{
		vis.queryframe = frame;
		vis.query_epoch = occq_epoch;
	}

	if (frame != vis.queryframe)
		return; // Queries have already been sent

	R_occlusion::occq_try_result r;
	if (!on_rt)
		xform_calc();
	vis.query_order = RImplementation.occq_begin(vis.query_id);
	vis.r4_queries.push_back({ vis.query_id, r });
	RImplementation.Target->draw_occq_volume(this);
	RImplementation.occq_end(vis.query_id);
}

void light::vis_update()
{
	const bool on_rt = CRenderThread::IsOnRenderThread();
	const u32 frame = on_rt ? Device.m_rt_view.dwFrame : Device.dwFrame;
	const Fvector& cam_pos = on_rt ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;

	const Fvector& pos = rt_position();
	const Fvector& dir = rt_direction();
	const Fsphere& sp = rt_sphere();

	auto light_to_player = Fvector(cam_pos).sub(pos);
	auto distance = light_to_player.magnitude();
	// Use the spatial bounding sphere (not just apex range) so spot/omnipart lights
	// whose sphere center is offset from position are handled correctly.
	// vis_prepare() skips issuing OCCQ queries whenever cam_pos is inside sp.R, so any light
	// inside sp.R * 1.15f MUST be treated as visible to prevent deadlocking vis.visible == false.
	// Omnidirectional POINT/REFLECTED lights also cover 360 deg (their default direction is (0,-1,0)).
	const float sp_dist = cam_pos.distance_to(sp.P);
	const bool inside_sphere = sp_dist < sp.R * 1.15f;
	const bool inside_dist = sp_dist < sp.R * 1.5f;
	const bool is_omni = (flags.type == IRender_Light::POINT || flags.type == IRender_Light::REFLECTED);
	const bool inside_fov = is_omni || (acos(clampr(light_to_player.normalize_safe().dotproduct(Fvector(dir).normalize_safe()), -1.f, 1.f)) < deg2rad(120.0f * 0.5f));
	const bool critical_dist = distance < 1.0f;

	const bool always = !flags.bOccq || flags.bHudMode || critical_dist || inside_sphere || (inside_dist && inside_fov);

	if (scope_debug >= 3)
	{
		auto p = Fvector(direction).normalize_safe().mul(range).add(position);
		auto c = color_rgba_f(inside_dist && inside_fov, inside_dist && !inside_fov, inside_fov && !inside_dist, 1.0f);
		CDebugRenderer().draw_aabb(p, 0.05f, 0.05f, 0.05f, c, false);
	}

	if (always)
	{
		vis.visible = true;
		vis.visible_frags = float(RImplementation.Target->Width * RImplementation.Target->Height);
	}

	if (vis.r4_queries.empty())
		return;

	if (vis.query_epoch != RImplementation.HWOCC.occq_epoch())
	{
		vis.r4_queries.clear();
		vis.visible = true;
		vis.pending = false;
		return;
	}

	// Non blocking vis check.
	// Possible minor delays with light visibility changes
	for (auto& q : vis.r4_queries)
	{
		if (!q.second.complete)
		{
			auto r = RImplementation.occq_try_get(q.first);
			if (r.complete) q.second = r;
			else return;
		}
	}

	if (!always) vis.visible_frags = 0;
	for (auto& q : vis.r4_queries)
	{
		vis.visible_frags += float(q.second.fragments);
	}
	vis.r4_queries.clear();

	vis.visible = vis.visible_frags > cullfragments;
	vis.pending = false;
	if (vis.visible)
	{
		vis.frame2test = frame + ::Random.randI(delay_large_min, delay_large_max);
	}
	else
	{
		vis.frame2test = frame + 1;
	}
}
#else
void light::vis_prepare()
{
    if (int(indirect_photons) != ps_r2_GI_photons)
        gi_generate();

    //	. test is sheduled for future	= keep old result
    //	. test time comes :)
    //		. camera inside light volume	= visible,	shedule for 'small' interval
    //		. perform testing				= ???,		pending
    if (!flags.bActive)
    {
        vis.visible = false;
        vis.pending = false;
        return;
    }
    if (!flags.bOccq || flags.bHudMode)
    {
        vis.visible = true;
        vis.pending = false;
        return;
    }

    u32 frame = Device.dwFrame;
    if (frame < vis.frame2test)
        return;

    float safe_area = VIEWPORT_NEAR;
    {
        float a0 = deg2rad(Device.fFOV * Device.fASPECT * 0.5f);
        float a1 = deg2rad(Device.fFOV * 0.5f);
        float x0 = VIEWPORT_NEAR / _cos(a0);
        float x1 = VIEWPORT_NEAR / _cos(a1);
        float c = _sqrt(x0 * x0 + x1 * x1);
        safe_area = _max(_max(VIEWPORT_NEAR, _max(x0, x1)), c);
    }

    //Msg	("sc[%f,%f,%f]/c[%f,%f,%f] - sr[%f]/r[%f]",VPUSH(spatial.center),VPUSH(position),spatial.radius,range);
    //Msg	("dist:%f, sa:%f",Device.vCameraPosition.distance_to(spatial.center),safe_area);
    bool skiptest = false;
    if (ps_r2_ls_flags.test(R2FLAG_EXP_DONT_TEST_UNSHADOWED) && !flags.bShadow) skiptest = true;
    if (ps_r2_ls_flags.test(R2FLAG_EXP_DONT_TEST_SHADOWED) && flags.bShadow) skiptest = true;
#ifdef USE_DX11
    //if (ps_ssfx_volumetric.x > 0 && flags.bShadow) skiptest = true; // Temp Fix
#endif

    vis.distance = Device.vCameraPosition.distance_to(SpatialComponent->spatial.sphere.P);

    if (skiptest || vis.distance <= (SpatialComponent->spatial.sphere.R * 1.01f + safe_area + (SpatialComponent->spatial.sphere.R * 0.1f))) // small error
    {
        // small error
        vis.visible = true;
        vis.pending = false;
        vis.frame2test = frame + ::Random.randI(delay_small_min, delay_small_max);
        return;
    }

    // testing
    if (vis.pending)
        return;

    vis.pending = true;
    RCache.set_xform_world(m_xform);
    CHK_DX(BeginQuery(vis.Q));
    //	Hack: Igor. Light is visible if it's frutum is visible. (Only for volumetric)
    //	Hope it won't slow down too much since there's not too much volumetric lights
    //	TODO: sort for performance improvement if this technique hurts
    if ((flags.type == IRender_Light::SPOT) && flags.bShadow && flags.bVolumetric)
        RCache.set_Stencil(FALSE);
    else
        RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
    RImplementation.Target->draw_volume(this);
    CHK_DX(EndQuery(vis.Q));
}

void light::vis_update()
{
    //	. not pending	->>> return (early out)
    //	. test-result:	visible:
    //		. shedule for 'large' interval
    //	. test-result:	invisible:
    //		. shedule for 'next-frame' interval

    if (!vis.pending) return;

    u32 frame = Device.dwFrame;
    R_occlusion::occq_result fragments = 0;
    HRESULT hr = GetData(vis.Q, &fragments, sizeof(fragments), 0x1 /*D3D11_ASYNC_GETDATA_DONOTFLUSH*/);

    vis.pending = hr != S_OK;
    if (hr != S_OK)
    {
        vis.frame2test = frame + 1;
        if (hr != S_FALSE)
        {
            // Fail-open on timeout/device/query errors to avoid popping.
            vis.visible = true;
            vis.pending = false;
            vis.frame2test = frame + ::Random.randI(delay_small_min, delay_small_max);
        }  
        return;
    }
    
    vis.visible = (fragments > cullfragments);
    vis.frame2test = vis.visible ? (frame + ::Random.randI(delay_large_min, delay_large_max)) : (frame + 1);
}
#endif
