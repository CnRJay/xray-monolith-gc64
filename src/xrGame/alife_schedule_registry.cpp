////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_schedule_registry.cpp
//	Created 	: 15.01.2003
//  Modified 	: 12.05.2004
//	Author		: Dmitriy Iassenev
//	Description : ALife schedule registry
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "alife_schedule_registry.h"

CALifeScheduleRegistry::~CALifeScheduleRegistry()
{
}

void CALifeScheduleRegistry::add(CSE_ALifeDynamicObject* object)
{
	CSE_ALifeSchedulable* schedulable = smart_cast<CSE_ALifeSchedulable*>(object);
	if (!schedulable)
		return;

	if (!schedulable->need_update(object))
		return;

	inherited::add(object->ID, schedulable);
	if (object->cast_smart_zone())
		m_smart_runtime.try_emplace(object->ID, SSmartRuntime{});
}

void CALifeScheduleRegistry::remove(CSE_ALifeDynamicObject* object, bool no_assert)
{
	CSE_ALifeSchedulable* schedulable = smart_cast<CSE_ALifeSchedulable*>(object);
	if (!schedulable)
		return;

	inherited::remove(object->ID, no_assert || !schedulable->need_update(object));
	m_smart_runtime.erase(object->ID);
}

void CALifeScheduleRegistry::update()
{
	if (empty())
		return;

	start_timer();
	++m_cycle_count;
	VERIFY(next() != m_objects.end());

	constexpr u32 kSlowThresholdUs = 8000u;
	constexpr u32 kCooldownMs = 250u;
	constexpr u32 kMaxCooldownMs = 30000u;
	constexpr u32 kHardDeferMs = 500u;

	const u32 total_objects = static_cast<u32>(m_objects.size());
	const u32 update_limit = _max(m_objects_per_update, u32(1));
	const float effective_time_limit = (m_objects_per_update < total_objects && m_time_limit > 0.f) ? m_time_limit : 0.f;
	u32 scanned = 0;
	u32 updated = 0;

	while (!m_objects.empty() && scanned < total_objects && updated < update_limit && !time_over())
	{
		if (updated && effective_time_limit > 0.f && m_timer.GetElapsed_sec() >= effective_time_limit)
			break;
		_iterator current = next();
		if (current == m_objects.end())
			break;
		update_next();
		++scanned;

		CSE_ALifeSchedulable* const scheduled_object = current->second;
		if (!scheduled_object || scheduled_object->m_schedule_counter == m_cycle_count)
			continue;

		scheduled_object->m_schedule_counter = m_cycle_count;
		CSE_Abstract* const base = scheduled_object->base();
		const ALife::_OBJECT_ID object_id = base ? base->ID : ALife::_OBJECT_ID(-1);
		const bool smart_object = base && base->cast_smart_zone();

		if (smart_object)
		{
			auto runtime = m_smart_runtime.find(object_id);
			if (runtime != m_smart_runtime.end())
			{
				SSmartRuntime& state = runtime->second;
				if (static_cast<s32>(Device.dwTimeGlobal - state.next_allowed_time) < 0)
					continue;

				if (state.ewma_cost_us >= kSlowThresholdUs && m_max_process_time > 0.f && !m_first_update)
				{
					const float rem_sec = m_max_process_time - m_timer.GetElapsed_sec();
					const u32 rem_us = rem_sec > 0.f ? static_cast<u32>(rem_sec * 1000000.f) : 0u;
					const u32 reserve_us = _min(_max(state.ewma_cost_us, kSlowThresholdUs), 20000u);
					if (rem_us < reserve_us)
					{
						if (!state.budget_defer_started)
							state.budget_defer_started = Device.dwTimeGlobal ? Device.dwTimeGlobal : 1u;
						if ((Device.dwTimeGlobal - state.budget_defer_started) < kHardDeferMs)
						{
							if (state.budget_defers < u16(-1))
								++state.budget_defers;
							continue;
						}
					}
					state.budget_defer_started = 0;
					state.budget_defers = 0;
				}
			}
		}

		const u64 started_ticks = (smart_object && CPU::qpc_freq) ? CPU::QPC() : 0ull;
		START_PROFILE("ALife/scheduled/update", PROF_CAT(AI))
			scheduled_object->update();
		STOP_PROFILE
		++updated;

		if (!started_ticks)
			continue;

		const u32 actual_cost_us = static_cast<u32>(_min<u64>(
			((CPU::QPC() - started_ticks) * 1000000ull) / CPU::qpc_freq, u32(-1)));

		const auto still_present = m_objects.find(object_id);
		if (still_present == m_objects.end() || still_present->second != scheduled_object)
			continue;

		SSmartRuntime& runtime = m_smart_runtime[object_id];
		runtime.budget_defer_started = 0;
		runtime.budget_defers = 0;
		runtime.last_cost_us = actual_cost_us;
		runtime.ewma_cost_us = runtime.ewma_cost_us
			? static_cast<u32>((static_cast<u64>(runtime.ewma_cost_us) * 7ull + actual_cost_us) / 8ull)
			: actual_cost_us;

		if (actual_cost_us < kSlowThresholdUs)
		{
			if (runtime.slow_strikes)
				--runtime.slow_strikes;
			continue;
		}

		if (runtime.slow_strikes < u16(-1))
			++runtime.slow_strikes;

		u32 cooldown = kCooldownMs;
		if (actual_cost_us >= 250000u)      cooldown = _max(cooldown, 5000u);
		else if (actual_cost_us >= 128000u) cooldown = _max(cooldown, 3000u);
		else if (actual_cost_us >= 32000u)  cooldown = _max(cooldown, 1000u);
		else if (actual_cost_us >= 16000u)  cooldown = _max(cooldown, 750u);
		else                                cooldown = _max(cooldown, 500u);

		const u32 shift = _min<u32>(runtime.slow_strikes > 0 ? runtime.slow_strikes - 1u : 0u, 3u);
		if (shift && cooldown <= (u32(-1) >> shift))
			cooldown <<= shift;
		cooldown = _min(cooldown, kMaxCooldownMs);
		runtime.next_allowed_time = Device.dwTimeGlobal + cooldown + (object_id % 33u);

		// One heavy smart-terrain spike already exhausted the slice; stop stacking more A-Life work.
		break;
	}

	m_first_update = false;
}
