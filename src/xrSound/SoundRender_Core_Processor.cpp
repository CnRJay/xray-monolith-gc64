#include "stdafx.h"
#pragma hdrstop

#include "cl_intersect.h"
#include "SoundRender_Core.h"
#include "SoundRender_Emitter.h"
#include "SoundRender_TargetA.h"
#include "SoundRender_Source.h"
#include "SoundRender_CoreA.h"

CSoundRender_Emitter* CSoundRender_Core::i_play(ref_sound* S, BOOL _loop, float delay)
{
	PROF_EVENT("CSoundRender_Core::i_play", PROF_CAT(Audio));
	VERIFY(S->_p->feedback==0);
	CSoundRender_Emitter* E = xr_new<CSoundRender_Emitter>();
	S->_p->feedback = E;
	E->start(S, _loop, delay);
	s_emitters.push_back(E);
	return E;
}

void CSoundRender_Core::update(const Fvector& P, const Fvector& D, const Fvector& N)
{
	PROF_EVENT("CSoundRender_Core::update", PROF_CAT(Audio));
	u32 it;

	if (0 == bReady) return;

	if (bPendingDeviceListRefresh.exchange(false, std::memory_order_acq_rel))
	{
		refresh_devices();
	}
	if (bPendingDefaultDeviceSwitch.exchange(false, std::memory_order_acq_rel))
	{
		default_device_changed();
	}

	bLocked = TRUE;
	float new_tm = Timer.GetElapsed_sec();
	fTimer_Delta = new_tm - fTimer_Value;
	//.	float dt					= float(Timer_Delta)/1000.f;
	float dt_sec = fTimer_Delta;
	fTimer_Value = new_tm;

	s_emitters_u ++;
	m_occlusion_queries = 0;
	m_occlusion_query_time_ticks = 0;
	{
		constexpr u32 kOcclusionTimeBudgetUs = 2000;
		const u32 target_count = static_cast<u32>(s_targets.size());
		m_occlusion_query_budget = _min(128u, _max(64u, (target_count + 1u) / 2u));
		m_occlusion_query_time_budget_ticks = CPU::qpc_freq
			? (CPU::qpc_freq * kOcclusionTimeBudgetUs / 1000000ull)
			: 0ull;
	}

	// Firstly update emitters, which are now being rendered
	//Msg	("! update: r-emitters");
	for (it = 0; it < s_targets.size(); it++)
	{
		CSoundRender_Target* T = s_targets[it];
		CSoundRender_Emitter* E = T->get_emitter();
		if (E)
		{
			E->update(dt_sec);
			E->marker = s_emitters_u;
			E = T->get_emitter(); // update can stop itself
			if (E) T->priority = E->priority();
			else T->priority = -1;
		}
		else
		{
			T->priority = -1;
		}
	}

	// Update emitters + O(N) in-place compaction (replaces O(N^2) vector erase loop)
	u32 emitter_write = 0;
	for (it = 0; it < s_emitters.size(); ++it)
	{
		CSoundRender_Emitter* pEmitter = s_emitters[it];
		if (pEmitter->marker != s_emitters_u)
		{
			pEmitter->update(dt_sec);
			pEmitter->marker = s_emitters_u;
		}
		if (!pEmitter->isPlaying())
		{
			xr_delete(pEmitter);
			continue;
		}
		if (emitter_write != it)
			s_emitters[emitter_write] = pEmitter;
		++emitter_write;
	}
	if (emitter_write != s_emitters.size())
		s_emitters.resize(emitter_write);

	PROF_TAG("sound emitters", s_emitters.size());

	// Get currently rendering emitters + budgeted incremental buffer priming with rotating cursor
	s_targets_defer.clear();
	m_target_buffers_primed = 0;
	m_target_prime_time_ticks = 0;
	{
		constexpr u32 kPrimeTimeBudgetUs = 3000;
		m_target_prime_time_budget_ticks = CPU::qpc_freq
			? (CPU::qpc_freq * kPrimeTimeBudgetUs / 1000000ull)
			: 0ull;
	}

	const u32 target_count_for_update = static_cast<u32>(s_targets.size());
	const u32 target_update_start = target_count_for_update ? (s_targets_pu % target_count_for_update) : 0u;
	u32 prime_cursor_advance = 1;
	for (u32 offset = 0; offset < target_count_for_update; ++offset)
	{
		const u32 idx = (target_update_start + offset) % target_count_for_update;
		CSoundRender_Target* T = s_targets[idx];
		if (T->get_emitter() && T->get_Rendering())
		{
			T->fill_parameters();
			const u32 primed_before = m_target_buffers_primed;
			T->update();
			if (m_target_buffers_primed != primed_before)
				prime_cursor_advance = offset + 1;
		}
	}
	if (target_count_for_update)
		s_targets_pu = (target_update_start + prime_cursor_advance) % target_count_for_update;

	// Preserve stable target order for physical starts and parameter commits.
	for (it = 0; it < s_targets.size(); ++it)
	{
		CSoundRender_Target* T = s_targets[it];
		if (T->get_emitter() && !T->get_Rendering())
			s_targets_defer.push_back(T);
	}

	// Commit parameters from pending targets
	if (!s_targets_defer.empty())
	{
		//Msg	("! update: start render - commit");
		s_targets_defer.erase(std::unique(s_targets_defer.begin(), s_targets_defer.end()), s_targets_defer.end());
		for (it = 0; it < s_targets_defer.size(); it++)
			s_targets_defer[it]->fill_parameters();
	}

	// update EFX
	if (m_is_supported)
	{
		bool refresh_env = (bListenerMoved != FALSE) || (!psSoundEfxDynamicReverb && m_dynamic_env_valid);
		m_dynamic_env_timer -= dt_sec;
		if (psSoundEfxDynamicReverb && !bUserEnvironment && !reverb_overwrite &&
			(m_dynamic_env_timer <= 0.f || P.distance_to_sqr(m_dynamic_env_pos) > 0.25f))
		{
			refresh_env = true;
		}

		if (refresh_env)
		{
			bListenerMoved = FALSE;
			e_target_ptr = get_environment(P);
			if (!e_target_ptr)
				e_target_ptr = &e_identity;

			// Only synthesize dynamic raycasted room reverb when the listener is NOT inside an authored
			// senvironment reverb zone (preserves X-18/underground/modded reverb zones 100%).
			const bool has_authored_reverb =
				bUserEnvironment ||
				reverb_overwrite ||
				(e_target_ptr != &e_identity && e_target_ptr->Room > 0.05f);

			if (!has_authored_reverb && psSoundEfxDynamicReverb && geom_MODEL != nullptr)
			{
				if (m_dynamic_env_timer <= 0.f || !m_dynamic_env_valid || P.distance_to_sqr(m_dynamic_env_pos) > 0.25f)
				{
					m_dynamic_env_valid = update_dynamic_environment(P);
					m_dynamic_env_pos = P;
					m_dynamic_env_timer = 0.15f;
				}
				if (m_dynamic_env_valid)
					e_target_ptr = &e_dynamic;
			}
			else
			{
				m_dynamic_env_valid = false;
			}
		}

		// demonized: Interpolate from e_current to 95% of e_target in close to exact time
		constexpr float percent = 0.95f;
		float alpha = (snd_efx_environment_change_time > EPS_S)
			? (1.0f - std::exp(std::log(1.0f - percent) * dt_sec / snd_efx_environment_change_time))
			: 1.0f;
		clamp(alpha, 0.f, 1.f);
		//Msg("interpolating from e_current to e_target %.2f", std::min(e_current.Reverb, e_target_ptr->Reverb) / std::max(e_current.Reverb, e_target_ptr->Reverb));
		e_current.lerp(e_current, *e_target_ptr, alpha);

		set_listener(e_current);
		commit();
	}

	// update listener
	update_listener(P, D, N, dt_sec);

	// Start rendering of pending targets
	if (!s_targets_defer.empty())
	{
		CSoundRender_CoreA* Core = (CSoundRender_CoreA*)this;
		//Msg	("! update: start render");
		for (it = 0; it < s_targets_defer.size(); it++)
		{
			CSoundRender_TargetA* Ptr = (CSoundRender_TargetA*)s_targets_defer[it];
			Ptr->SetSlot(m_is_supported ? Core->slot : u32(-1));
			Ptr->render();
		}
	}

	// Events
	update_events();

	bLocked = FALSE;
}

bool CSoundRender_Core::update_dynamic_environment(const Fvector& P)
{
	if (!geom_MODEL)
		return false;

	// 8 hemispherical + cardinal acoustic probe rays (weighted toward ceiling/sky to separate indoor vs outdoor)
	struct SProbeRay
	{
		Fvector dir;
		float weight;
	};
	static const SProbeRay kProbeRays[8] = {
		{ {  0.000f,  1.000f,  0.000f }, 2.2f }, // straight up (roof/sky test)
		{ {  0.577f,  0.577f,  0.577f }, 1.2f }, // upper diagonal NE
		{ { -0.577f,  0.577f,  0.577f }, 1.2f }, // upper diagonal NW
		{ {  0.000f,  0.707f, -0.707f }, 1.2f }, // upper diagonal S
		{ {  1.000f,  0.100f,  0.000f }, 1.0f }, // +X wall
		{ { -1.000f,  0.100f,  0.000f }, 1.0f }, // -X wall
		{ {  0.000f,  0.100f,  1.000f }, 1.0f }, // +Z wall
		{ {  0.000f,  0.100f, -1.000f }, 1.0f }, // -Z wall
	};
	constexpr float kMaxProbeDist = 28.f;

	float total_weight = 0.f;
	float hit_weight = 0.f;
	float dist_sum = 0.f;
	float sky_hit = 0.f;

	for (int i = 0; i < 8; ++i)
	{
		Fvector dir = kProbeRays[i].dir;
		dir.normalize_safe();
		total_weight += kProbeRays[i].weight;

#ifdef _EDITOR
		ETOOLS::ray_options(CDB::OPT_ONLYNEAREST | CDB::OPT_CULL);
		ETOOLS::ray_query(geom_MODEL, P, dir, kMaxProbeDist);
		const u32 r_cnt = ETOOLS::r_count();
		const CDB::RESULT* res = r_cnt ? ETOOLS::r_begin() : nullptr;
#else
		geom_DB.ray_options(CDB::OPT_ONLYNEAREST | CDB::OPT_CULL);
		geom_DB.ray_query(geom_MODEL, P, dir, kMaxProbeDist);
		const u32 r_cnt = geom_DB.r_count();
		const CDB::RESULT* res = r_cnt ? geom_DB.r_begin() : nullptr;
#endif
		if (res && res->range > 0.1f)
		{
			hit_weight += kProbeRays[i].weight;
			dist_sum += res->range * kProbeRays[i].weight;
			if (i == 0)
				sky_hit = 1.f;
		}
	}

	const float raw_enclosure = (total_weight > EPS_S) ? (hit_weight / total_weight) : 0.f;
	// Require roof coverage or substantial surrounding walls so open outdoor courtyards stay dry
	const float enclosure = clampr((raw_enclosure - 0.30f) / 0.65f, 0.f, 1.f) * (sky_hit > 0.5f ? 1.f : 0.45f);
	if (enclosure <= 0.02f)
	{
		e_dynamic.set_identity();
		return false;
	}

	const float avg_dist = (hit_weight > EPS_S) ? clampr(dist_sum / hit_weight, 1.5f, kMaxProbeDist) : 6.f;
	const float size_t = clampr((avg_dist - 2.f) / (kMaxProbeDist - 2.f), 0.f, 1.f);

	e_dynamic.set_identity();
	e_dynamic.version = sndenv_ver_extended;
	// Scale reverb gain gently with enclosure so small wooden shacks stay subtle and concrete halls bloom naturally
	e_dynamic.Room = clampr(enclosure * (0.28f + 0.24f * size_t), 0.f, 0.55f);
	e_dynamic.RoomHF = clampr(0.75f - 0.25f * size_t, 0.35f, 0.85f);
	e_dynamic.RoomLF = 0.85f;
	e_dynamic.Density = clampr(0.65f + 0.35f * size_t, 0.5f, 1.0f);
	e_dynamic.EnvironmentDiffusion = clampr(0.70f + 0.25f * enclosure, 0.5f, 1.0f);
	e_dynamic.DecayTime = clampr(0.45f + 2.15f * size_t, 0.35f, 2.8f);
	e_dynamic.DecayHFRatio = clampr(0.55f + 0.25f * (1.f - size_t), 0.4f, 0.85f);
	e_dynamic.DecayLFRatio = 0.90f;
	e_dynamic.Reflections = clampr(enclosure * (0.45f + 0.35f * (1.f - size_t)), 0.f, 0.90f);
	e_dynamic.ReflectionsDelay = clampr((avg_dist * 2.f) / 343.f, 0.005f, 0.06f);
	e_dynamic.Reverb = clampr(enclosure * (0.40f + 0.65f * size_t), 0.f, 1.15f);
	e_dynamic.ReverbDelay = clampr(0.012f + 0.038f * size_t, 0.01f, 0.06f);
	e_dynamic.AirAbsorptionHF = 0.994f;
	e_dynamic.RoomRolloffFactor = 0.f;
	e_dynamic.clamp();
	return true;
}

static u32 g_saved_event_count = 0;

void CSoundRender_Core::update_events()
{
	PROF_EVENT("CSoundRender_Core::update_events", PROF_CAT(Audio));
	g_saved_event_count = s_events.size();
	for (u32 it = 0; it < s_events.size(); it++)
	{
		if (!Handler)
			break;
		event& E = s_events[it];
		Handler(E.first, E.second);
	}
	s_events.clear_not_free();
}

void CSoundRender_Core::statistic(CSound_stats* dest, CSound_stats_ext* ext)
{
	if (dest)
	{
		dest->_rendered = 0;
		for (u32 it = 0; it < s_targets.size(); it++)
		{
			CSoundRender_Target* T = s_targets[it];
			if (T->get_emitter() && T->get_Rendering()) dest->_rendered++;
		}
		dest->_simulated = s_emitters.size();
		dest->_cache_hits = cache._stat_hit;
		dest->_cache_misses = cache._stat_miss;
		dest->_events = g_saved_event_count;
		cache.stats_clear();
	}
	if (ext)
	{
		for (u32 it = 0; it < s_emitters.size(); it++)
		{
			CSoundRender_Emitter* _E = s_emitters[it];
			CSound_stats_ext::SItem _I;
			_I._3D = !_E->b2D;
			_I._rendered = !!_E->target;
			_I.params = _E->p_source;
			_I.volume = _E->smooth_volume;
			if (_E->owner_data)
			{
				_I.name = _E->source()->fname;
				_I.game_object = _E->owner_data->g_object;
				_I.game_type = _E->owner_data->g_type;
				_I.type = _E->owner_data->s_type;
			}
			else
			{
				_I.game_object = 0;
				_I.game_type = 0;
				_I.type = st_Effect;
			}
			ext->append(_I);
		}
	}
}


float CSoundRender_Core::get_occlusion_to(const Fvector& hear_pt, const Fvector& snd_pt, float dispersion)
{
	PROF_EVENT("CSoundRender_Core::get_occlusion_to", PROF_CAT(Audio));
	float occ_value = 1.f;

	if (0 != geom_SOM)
	{
		// Calculate RAY params
		Fvector pos, dir;
		pos.random_dir();
		pos.mul(dispersion);
		pos.add(snd_pt);
		dir.sub(pos, hear_pt);
		float range = dir.magnitude();
		if (range <= EPS_S)
			return occ_value;
		dir.div(range);

#ifdef _EDITOR
		ETOOLS::ray_options		(CDB::OPT_CULL);
		ETOOLS::ray_query		(geom_SOM,hear_pt,dir,range);
		u32 r_cnt				= ETOOLS::r_count();
		CDB::RESULT*	_B 		= ETOOLS::r_begin();
#else
		geom_DB.ray_options(CDB::OPT_CULL);
		geom_DB.ray_query(geom_SOM, hear_pt, dir, range);
		u32 r_cnt = geom_DB.r_count();
		CDB::RESULT* _B = geom_DB.r_begin();
#endif
		if (0 != r_cnt)
		{
			for (u32 k = 0; k < r_cnt; k++)
			{
				CDB::RESULT* R = _B + k;
				occ_value *= *(float*)&R->dummy;
			}
		}
	}
	return occ_value;
}

float CSoundRender_Core::get_occlusion(Fvector& P, float R, Fvector* occ)
{
	PROF_EVENT("CSoundRender_Core::get_occlusion", PROF_CAT(Audio));
	float occ_value = 1.f;

	// Calculate RAY params
	Fvector base = listener_position();
	Fvector pos, dir;
	float range;
	pos.random_dir();
	pos.mul(R);
	pos.add(P);
	dir.sub(pos, base);
	range = dir.magnitude();
	if (range <= EPS_S)
		return occ_value;
	dir.div(range);

	if (0 != geom_MODEL)
	{
		bool bNeedFullTest = true;
		// 1. Check cached polygon
		float _u, _v, _range;
		if (CDB::TestRayTri(base, dir, occ, _u, _v, _range, true))
			if (_range > 0 && _range < range)
			{
				occ_value = psSoundOcclusionScale;
				bNeedFullTest = false;
			}
		// 2. Polygon doesn't picked up - real database query
		if (bNeedFullTest)
		{
#ifdef _EDITOR
			ETOOLS::ray_options		(CDB::OPT_ONLYFIRST);
			ETOOLS::ray_query		(geom_MODEL,base,dir,range);
			if (0!=ETOOLS::r_count()){ 
				// cache polygon
				const CDB::RESULT*	R = ETOOLS::r_begin			();
#else
			geom_DB.ray_options(CDB::OPT_ONLYFIRST);
			geom_DB.ray_query(geom_MODEL, base, dir, range);
			if (0 != geom_DB.r_count())
			{
				// cache polygon
				const CDB::RESULT* R = geom_DB.r_begin();
#endif
				const CDB::TRI& T = geom_MODEL->get_tris()[R->id];
				const Fvector* V = geom_MODEL->get_verts();
				occ[0].set(V[T.verts[0]]);
				occ[1].set(V[T.verts[1]]);
				occ[2].set(V[T.verts[2]]);
				occ_value = psSoundOcclusionScale;
			}
		}

		// 3. Multi-ray partial diffraction around doorways/pillars/corners (2 side offsets +/-0.35m)
		if (psSoundEfxMultiRayOcc && range > 1.5f)
		{
			Fvector side;
			side.set(-dir.z, 0.f, dir.x);
			const float side_len = side.magnitude();
			if (side_len > EPS_S)
			{
				side.div(side_len);
				side.mul(0.35f);
				float occ_sum = occ_value;
				for (int s = -1; s <= 1; s += 2)
				{
					Fvector target_pt;
					target_pt.mad(P, side, float(s));
					Fvector sdir;
					sdir.sub(target_pt, base);
					const float srange = sdir.magnitude();
					if (srange <= EPS_S)
					{
						occ_sum += 1.f;
						continue;
					}
					sdir.div(srange);
					float socc = 1.f;
					float su, sv, sr;
					if (CDB::TestRayTri(base, sdir, occ, su, sv, sr, true) && sr > 0.f && sr < srange)
					{
						socc = psSoundOcclusionScale;
					}
					else
					{
#ifdef _EDITOR
						ETOOLS::ray_options(CDB::OPT_ONLYFIRST);
						ETOOLS::ray_query(geom_MODEL, base, sdir, srange);
						if (0 != ETOOLS::r_count())
							socc = psSoundOcclusionScale;
#else
						geom_DB.ray_options(CDB::OPT_ONLYFIRST);
						geom_DB.ray_query(geom_MODEL, base, sdir, srange);
						if (0 != geom_DB.r_count())
							socc = psSoundOcclusionScale;
#endif
					}
					occ_sum += socc;
				}
				occ_value = occ_sum / 3.f;
			}
		}
	}
	if (0 != geom_SOM)
	{
#ifdef _EDITOR
		ETOOLS::ray_options		(CDB::OPT_CULL);
		ETOOLS::ray_query		(geom_SOM,base,dir,range);
		u32 r_cnt				= ETOOLS::r_count();
        CDB::RESULT*	_B 		= ETOOLS::r_begin();
#else
		geom_DB.ray_options(CDB::OPT_CULL);
		geom_DB.ray_query(geom_SOM, base, dir, range);
		u32 r_cnt = geom_DB.r_count();
		CDB::RESULT* _B = geom_DB.r_begin();
#endif
		if (0 != r_cnt)
		{
			for (u32 k = 0; k < r_cnt; k++)
			{
				CDB::RESULT* R = _B + k;
				occ_value *= *(float*)&R->dummy;
			}
		}
	}
	return occ_value;
}
