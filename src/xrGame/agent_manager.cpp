////////////////////////////////////////////////////////////////////////////
//	Module 		: agent_manager.cpp
//	Created 	: 24.05.2004
//  Modified 	: 24.05.2004
//	Author		: Dmitriy Iassenev
//	Description : Agent manager
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "agent_manager.h"
#include "agent_corpse_manager.h"
#include "agent_enemy_manager.h"
#include "agent_explosive_manager.h"
#include "agent_location_manager.h"
#include "agent_member_manager.h"
#include "agent_memory_manager.h"
#include "agent_manager_planner.h"
#include "profiler.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "alife_world_engine.h"
#include "member_order.h"
#include "ai/stalker/ai_stalker.h"
#include "xrServer_Objects_ALife_Monsters.h"

CAgentManager::CAgentManager()
{
	init_scheduler();
	init_components();
}

CAgentManager::~CAgentManager()
{
	VERIFY(member().members().empty());
#ifdef USE_SCHEDULER_IN_AGENT_MANAGER
	remove_scheduler			();
#endif // USE_SCHEDULER_IN_AGENT_MANAGER
	remove_components();
}

void CAgentManager::init_scheduler()
{
#ifdef USE_SCHEDULER_IN_AGENT_MANAGER
	shedule.t_min				= 1000;
	shedule.t_max				= 1000;
	shedule_register			();
#else // USE_SCHEDULER_IN_AGENT_MANAGER
	m_last_update_time = 0;
	m_update_rate = 1000;
#endif // USE_SCHEDULER_IN_AGENT_MANAGER
}

void CAgentManager::init_components()
{
	m_corpse = xr_new<CAgentCorpseManager>(this);
	m_enemy = xr_new<CAgentEnemyManager>(this);
	m_explosive = xr_new<CAgentExplosiveManager>(this);
	m_location = xr_new<CAgentLocationManager>(this);
	m_member = xr_new<CAgentMemberManager>(this);
	m_memory = xr_new<CAgentMemoryManager>(this);
	m_brain = xr_new<CAgentManagerPlanner>();
	brain().setup(this);
}

#ifdef USE_SCHEDULER_IN_AGENT_MANAGER
void CAgentManager::remove_scheduler	()
{
	shedule_unregister			();
}
#endif // USE_SCHEDULER_IN_AGENT_MANAGER

void CAgentManager::remove_components()
{
	xr_delete(m_corpse);
	xr_delete(m_enemy);
	xr_delete(m_explosive);
	xr_delete(m_location);
	xr_delete(m_member);
	xr_delete(m_memory);
	xr_delete(m_brain);
}

void CAgentManager::remove_links(CObject* object)
{
	if (!object)
		return;

	// Deduplicate relcase across squad members on the same frame so N stalkers
	// in the same squad do not run remove_links N times for the same destroyed object.
	const u32 frame = Device.dwFrame;
	if (m_relcase_frame != frame)
	{
		m_relcase_frame = frame;
		m_relcase_object_ids.clear_not_free();
	}
	const u32 id = object->ID();
	auto it = std::lower_bound(m_relcase_object_ids.begin(), m_relcase_object_ids.end(), id);
	if (it != m_relcase_object_ids.end() && *it == id)
		return;
	m_relcase_object_ids.insert(it, id);

	corpse().remove_links(object);
	enemy().remove_links(object);
	explosive().remove_links(object);
	location().remove_links(object);
	member().remove_links(object);
	memory().remove_links(object);
	brain().remove_links(object);
}

void CAgentManager::update_impl()
{
	PROF_EVENT("CAgentManager::update_impl", PROF_CAT(AI));
	VERIFY(!member().members().empty());

	memory().update();
	corpse().update();
	enemy().update();
	explosive().update();
	location().update();
	member().update();
	brain().update();

	if (g_alife_overhaul)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (CALifeWorldEngine* we = sim->get_world_engine())
			{
				const auto& enemies = enemy().enemies();
				if (!enemies.empty())
				{
					const CEntityAlive* primary_enemy = nullptr;
					for (const auto& e : enemies)
					{
						if (e.m_object && !e.m_object->getDestroy() && e.m_object->g_Alive())
						{
							primary_enemy = e.m_object;
							break;
						}
					}
					if (primary_enemy)
					{
						CAI_Stalker* leader = nullptr;
						for (auto* m : member().combat_members())
						{
							if (!m || m->object().getDestroy() || !m->object().g_Alive())
								continue;
							CAI_Stalker* st = &m->object();
							if (!leader)
								leader = st;

							we->touch_combat_lock(st->ID());
							ALife::_OBJECT_ID squad_id = ALife::INVALID_OBJECT_ID;
							if (const CSE_ALifeMonsterAbstract* se = smart_cast<const CSE_ALifeMonsterAbstract*>(
								sim->objects().object(st->ID(), true)))
							{
								squad_id = se->m_group_id;
								if (squad_id != ALife::INVALID_OBJECT_ID)
									we->touch_combat_lock(squad_id);
							}

							if (st->wounded() || st->GetfHealth() < 0.35f)
								we->on_entity_distress(st, squad_id);
						}
						if (leader)
							we->post_online_squad_comms(leader, primary_enemy);
					}
				}
				else if (g_alife_squad_comms)
				{
					// Idle/patrolling squads have empty combat_members(); poll member().members() instead
					for (auto* m : member().members())
					{
						if (!m || m->object().getDestroy() || !m->object().g_Alive() || m->object().wounded())
							continue;
						we->poll_online_squad_comms(&m->object());
					}
				}
			}
		}
	}
}

#ifdef USE_SCHEDULER_IN_AGENT_MANAGER
void CAgentManager::shedule_Update		(u32 time_delta)
{
	START_PROFILE("Agent_Manager")

	ISheduled::shedule_Update	(time_delta);

	update_impl					();

	STOP_PROFILE
}

float CAgentManager::shedule_Scale		()
{
	return						(.5f);
}

#else // USE_SCHEDULER_IN_AGENT_MANAGER

void CAgentManager::update()
{
	if (Device.dwTimeGlobal <= m_last_update_time)
		return;

	if (Device.dwTimeGlobal - m_last_update_time < m_update_rate)
		return;

	m_last_update_time = Device.dwTimeGlobal;
	update_impl();
}

#endif // USE_SCHEDULER_IN_AGENT_MANAGER
