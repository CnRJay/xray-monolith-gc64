#pragma once

#include "../../xrEngine/IRenderable.h"

extern int ps_r4_sun_cascade_debug;

// Decides whether the middle sun cascade can keep last frame's shadow map. Reusing it under a moving
// character makes the character flicker with its own stale shadow, so watch the casters where that shows:
// in view, inside the cascade, and too far away to be lit by the near cascade. Anything else only gets
// its shadow on the ground updated every other frame, like in the far cascade.
class sun_caster_watch
{
	struct caster
	{
		const IRenderable* object;
		Fmatrix xform;
	};
	xr_vector<caster> m_prev, m_now;
	float m_time = 0.f;

	// r4_sun_cascade_debug
	shared_str m_blocker;
	u32 m_reused = 0, m_by_caster = 0, m_by_view = 0, m_by_age = 0;
	u32 m_report_time = 0;

	static shared_str name_of(CObject* object); // next to CRender::note_sun_casters

	// How far the most displaced point of a sphere around the object moved
	static float shift(const Fmatrix& a, const Fmatrix& b, float radius)
	{
		const float turn = a.i.distance_to_sqr(b.i) + a.j.distance_to_sqr(b.j) + a.k.distance_to_sqr(b.k);
		return a.c.distance_to(b.c) + radius * _sqrt(turn);
	}

public:
	// Call when the cascade is redrawn. Compares with the redraw before it. True when nothing moved visibly.
	bool update(const xr_vector<ISpatialShared>& casters, const CFrustum& view, float near_dist, float cascade_size, float smap_size)
	{
		// Slower than 10 cm/s is an idle sway or physics settling. Never let more than half a texel through.
		const float dt = _max(Device.fTimeGlobal - m_time, 0.f);
		const float allowed = _min(_max(0.1f * dt, 0.0005f), 0.5f * cascade_size / _max(smap_size, 1.f));
		m_time = Device.fTimeGlobal;

		bool still = true;
		m_now.clear();
		for (const ISpatialShared& spatial : casters)
		{
			if (!spatial)
				continue;
			const Fsphere& sphere = spatial->spatial.sphere;
			const float dist = sphere.P.distance_to(Device.vCameraPosition);
			if (dist < near_dist || dist - sphere.R > cascade_size)
				continue;
			const IRenderable* object = spatial->dcast_Renderable();
			if (!object)
				continue;

			const size_t slot = m_now.size();
			m_now.push_back({object, object->renderable.xform});
			if (!still || !view.testSphere_dirty(sphere.P, sphere.R))
				continue;

			// The list keeps its order from frame to frame, so the same slot nearly always matches
			const caster* prev = (slot < m_prev.size() && m_prev[slot].object == object) ? &m_prev[slot] : nullptr;
			for (size_t i = 0; !prev && i < m_prev.size(); ++i)
				if (m_prev[i].object == object)
					prev = &m_prev[i];

			if (prev && shift(prev->xform, object->renderable.xform, sphere.R) <= allowed)
				continue;
			still = false;
			if (ps_r4_sun_cascade_debug)
				m_blocker = name_of(spatial->dcast_CObject());
		}
		m_prev.swap(m_now);
		return still;
	}

	// Once a second, log how often the cascade was reused and what stopped it
	void report(bool reused, bool casters_still, bool view_still)
	{
		if (!ps_r4_sun_cascade_debug)
			return;
		if (reused)
			++m_reused;
		else if (!view_still)
			++m_by_view;
		else if (!casters_still)
			++m_by_caster;
		else
			++m_by_age;

		if (Device.dwTimeContinual - m_report_time < 1000)
			return;
		m_report_time = Device.dwTimeContinual;
		Msg("* [SUN] middle cascade: reused %u, redrawn %u on schedule, %u for camera, %u for casters (last: %s)",
			m_reused, m_by_age, m_by_view, m_by_caster, m_by_caster && m_blocker.size() ? m_blocker.c_str() : "none");
		m_reused = m_by_caster = m_by_view = m_by_age = 0;
	}
};
