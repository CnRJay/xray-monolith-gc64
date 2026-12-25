////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_monster_detail_path_manager.cpp
//	Created 	: 01.11.2005
//  Modified 	: 22.11.2005
//	Author		: Dmitriy Iassenev
//	Description : ALife monster detail path manager class
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "alife_monster_detail_path_manager.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_time_manager.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "game_graph.h"
#include "level_graph.h"
#include "game_level_cross_table.h"
#include "alife_smart_terrain_task.h"
#include "alife_graph_registry.h"
#include "graph_engine.h"
#include "alife_monster_brain.h"
#include "alife_world_engine.h"

CALifeMonsterDetailPathManager::CALifeMonsterDetailPathManager(object_type* object)
{
	VERIFY(object);
	m_object = object;
	m_last_update_time = 0;
	m_destination.m_game_vertex_id = this->object().get_object().m_tGraphID;
	m_destination.m_level_vertex_id = this->object().get_object().m_tNodeID;
	m_destination.m_position = this->object().get_object().o_Position;
	m_walked_distance = 0.f;
}

void CALifeMonsterDetailPathManager::target(const GameGraph::_GRAPH_ID& game_vertex_id, const u32& level_vertex_id,
                                            const Fvector& position)
{
	VERIFY(ai().game_graph().valid_vertex_id(game_vertex_id));
	VERIFY(
		(ai().game_graph().vertex(game_vertex_id)->level_id() != ai().alife().graph().level().level_id()) || ai().
		level_graph().valid_vertex_id(level_vertex_id));
	VERIFY(
		(ai().game_graph().vertex(game_vertex_id)->level_id() != ai().alife().graph().level().level_id()) || (ai().
			cross_table().vertex(level_vertex_id).game_vertex_id() == game_vertex_id));
	VERIFY(
		(ai().game_graph().vertex(game_vertex_id)->level_id() != ai().alife().graph().level().level_id()) || ai().
		level_graph().inside(level_vertex_id,position));

	m_destination.m_game_vertex_id = game_vertex_id;
	m_destination.m_level_vertex_id = level_vertex_id;
	m_destination.m_position = position;

	//	Msg								("[%6d][%s][%f][%f][%f]",Device.dwTimeGlobal,object().name_replace(),VPUSH(m_destination.m_position));
}

void CALifeMonsterDetailPathManager::target(const GameGraph::_GRAPH_ID& game_vertex_id)
{
	VERIFY(ai().game_graph().valid_vertex_id(game_vertex_id));
	target(game_vertex_id, ai().game_graph().vertex(game_vertex_id)->level_vertex_id(),
	       ai().game_graph().vertex(game_vertex_id)->level_point());
}

void CALifeMonsterDetailPathManager::target(const CALifeSmartTerrainTask& task)
{
	target(task.game_vertex_id(), task.level_vertex_id(), task.position());
}

void CALifeMonsterDetailPathManager::target(const CALifeSmartTerrainTask* task)
{
	if (!task)
		return;
	//	Msg								("[%6d][%s][%s]",Device.dwTimeGlobal,object().name_replace(),*task->patrol_path_name());
	target(*task);
}

bool CALifeMonsterDetailPathManager::completed() const
{
	if (m_destination.m_game_vertex_id != object().get_object().m_tGraphID)
		return (false);

	if (m_destination.m_level_vertex_id != object().get_object().m_tNodeID)
		return (false);

	return (true);
}

bool CALifeMonsterDetailPathManager::actual() const
{
	if (failed())
		return (false);

	if (m_destination.m_game_vertex_id != m_path.front())
		return (false);

	return (true);
}

bool CALifeMonsterDetailPathManager::failed() const
{
	return (m_path.empty());
}

void CALifeMonsterDetailPathManager::update()
{
	ALife::_TIME_ID current_time = ai().alife().time_manager().game_time();
	if (current_time <= m_last_update_time)
		return;

	//	if (ai().game_graph().vertex(object().m_tGraphID)->level_id() == ai().level_graph().level_id())
	//		Msg							("[detail::update][%6d][%s]",Device.dwTimeGlobal,object().name_replace());

	ALife::_TIME_ID time_delta = current_time - m_last_update_time;
	update(time_delta);
	// we advisedly "lost" time we need to process a query to avoid some undesirable effects
	m_last_update_time = ai().alife().time_manager().game_time();
}

void CALifeMonsterDetailPathManager::make_inactual()
{
	m_path.clear();
}

void CALifeMonsterDetailPathManager::replan()
{
	if (!completed() && !failed())
		actualize();
}

void CALifeMonsterDetailPathManager::actualize()
{
	GameGraph::_GRAPH_ID old_next_gv = GameGraph::_GRAPH_ID(-1);
	float old_walked = m_walked_distance;
	if (m_path.size() > 1)
		old_next_gv = (GameGraph::_GRAPH_ID)m_path[m_path.size() - 2];

	m_path.clear();

	typedef GraphEngineSpace::CGameVertexParams CGameVertexParams;
	CGameVertexParams temp = CGameVertexParams(object().m_tpaTerrain);
	if (g_alife_overhaul && g_alife_danger_routing)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (const CALifeWorldEngine* we = sim->get_world_engine())
			{
				const ALifeWorld::SRoutingProfile prof = we->build_routing_profile(&object().get_object());
				temp.m_danger_weight = prof.danger_weight;
				temp.m_combat_weight = prof.combat_weight;
				temp.m_community_index = prof.community_index;
				temp.m_is_mutant = prof.is_mutant;
			}
		}
	}
	bool failed =
		!ai().graph_engine().search(
			ai().game_graph(),
			object().get_object().m_tGraphID,
			m_destination.m_game_vertex_id,
			&m_path,
			temp
		);

#ifdef DEBUG
	if (failed) {
		Msg							("! %s couldn't build game path from",object().get_object().name_replace());
		{
			const CGameGraph::CVertex	*vertex = ai().game_graph().vertex(object().get_object().m_tGraphID);
			Msg						(
				"! [%d][%s][%f][%f][%f]",
				object().get_object().m_tGraphID,
				*ai().game_graph().header().level(
					vertex->level_id()
				).name(),
				VPUSH(vertex->level_point())
			);
			Msg						("! game_graph_mask -> [ %d, %d, %d, %d]", vertex->vertex_type()[0], vertex->vertex_type()[1], vertex->vertex_type()[2], vertex->vertex_type()[3]);
		}
		
		{
			const CGameGraph::CVertex	*vertex = ai().game_graph().vertex(m_destination.m_game_vertex_id);
			Msg						(
				"! [%d][%s][%f][%f][%f]",
				m_destination.m_game_vertex_id,
				*ai().game_graph().header().level(
					vertex->level_id()
				).name(),
				VPUSH(vertex->level_point())
			);
			Msg						("! game_graph_mask -> [ %d, %d, %d, %d]", vertex->vertex_type()[0], vertex->vertex_type()[1], vertex->vertex_type()[2], vertex->vertex_type()[3]);
		}
		Msg						("! List of available game_graph masks:");
		xr_vector<GameGraph::STerrainPlace>::iterator I = object().m_tpaTerrain.begin();
		xr_vector<GameGraph::STerrainPlace>::iterator E = object().m_tpaTerrain.end();
		for ( ; I != E; ++I) {
			Msg							("! [%d , %d , %d , %d]",(*I).tMask[0],(*I).tMask[1],(*I).tMask[2],(*I).tMask[3]);
		};
	}
#endif
	if (failed)
		return;

	VERIFY(!m_path.empty());

	if (m_path.size() == 1)
	{
		VERIFY(m_path.back() == object().get_object().m_tGraphID);
		return;
	}

	std::reverse(m_path.begin(), m_path.end());
	VERIFY(m_path.back() == object().get_object().m_tGraphID);

	if (m_path.size() > 1 && (GameGraph::_GRAPH_ID)m_path[m_path.size() - 2] == old_next_gv)
		m_walked_distance = old_walked;
	else
		m_walked_distance = 0.f;
}

void CALifeMonsterDetailPathManager::update(const ALife::_TIME_ID& time_delta)
{
	// first update has enormous time delta, therefore just skip it
	if (!m_last_update_time)
		return;

	if (completed())
		return;

	if (!actual())
	{
		actualize();

		if (failed())
			return;
	}

	follow_path(time_delta);
}

void CALifeMonsterDetailPathManager::setup_current_speed()
{
	float base_speed;
	if (ai().game_graph().vertex(object().get_object().m_tGraphID)->level_id() == ai().level_graph().level_id())
		base_speed = object().m_fCurrentLevelGoingSpeed;
	else
		base_speed = object().m_fGoingSpeed;

	if (g_alife_overhaul && g_alife_danger_routing)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (const CALifeWorldEngine* we = sim->get_world_engine())
				base_speed *= we->compute_offline_speed_multiplier(&object().get_object());
		}
	}
	speed(base_speed);
}

void CALifeMonsterDetailPathManager::follow_path(const ALife::_TIME_ID& time_delta)
{
	VERIFY(!completed());
	VERIFY(!failed());
	VERIFY(actual());
	VERIFY(!m_path.empty());
	if (m_path.back() != object().get_object().m_tGraphID)
	{
		make_inactual();
	}

	if (m_path.size() == 1)
	{
		VERIFY(object().get_object().m_tGraphID == m_destination.m_game_vertex_id);
		m_walked_distance = 0.f;
		object().get_object().m_tNodeID = m_destination.m_level_vertex_id;
		object().get_object().o_Position = m_destination.m_position;
#ifdef DEBUG
		object().m_fDistanceFromPoint	= 0.f;
		object().m_fDistanceToPoint		= 0.f;
		object().m_tNextGraphID			= object().get_object().m_tGraphID;
#endif
		return;
	}

	float last_time_delta = float(time_delta) / 1000.f;
	for (; m_path.size() > 1;)
	{
		setup_current_speed();
		float update_distance = (last_time_delta / ai().alife().time_manager().normal_time_factor()) * speed();

		const GameGraph::_GRAPH_ID cur_gv = object().get_object().m_tGraphID;
		const GameGraph::_GRAPH_ID next_gv = (GameGraph::_GRAPH_ID)m_path[m_path.size() - 2];
		float distance_between = ai().game_graph().distance(cur_gv, next_gv);
		if (distance_between > (update_distance + m_walked_distance))
		{
			m_walked_distance += update_distance;

			// Continuous offline movement on the active level: smoothly advance o_Position & snap
			// m_tNodeID to the navmesh floor along the edge so squads walk cleanly across switch_distance
			// instead of teleporting 100-250m per graph vertex hop.
			if (g_alife_overhaul && g_alife_continuous_move && distance_between > EPS_S)
			{
				const CLevelGraph* lg = ai().get_level_graph();
				const CGameLevelCrossTable* ct = ai().get_cross_table();
				const GameGraph::CVertex* v_cur = ai().game_graph().vertex(cur_gv);
				const GameGraph::CVertex* v_next = ai().game_graph().vertex(next_gv);
				if (lg && ct && v_cur && v_next &&
				    v_cur->level_id() == v_next->level_id() &&
				    v_cur->level_id() == lg->level_id())
				{
					const float t = clampr(m_walked_distance / distance_between, 0.f, 1.f);
					Fvector interp_pos;
					interp_pos.lerp(v_cur->level_point(), v_next->level_point(), t);
					if (lg->valid_vertex_position(interp_pos))
					{
						const u32 cur_node = object().get_object().m_tNodeID;
						const u32 hint_node = (lg->valid_vertex_id(cur_node) &&
						                       ct->vertex(cur_node).game_vertex_id() == cur_gv)
							? cur_node
							: v_cur->level_vertex_id();
						if (lg->valid_vertex_id(hint_node))
						{
							const Fvector hint_pos = lg->vertex_position(hint_node);
							u32 snapped = u32(-1);
							// Walk connected, accessible navmesh nodes so squads never jump across walls/locked doors,
							// and preserve the (m_tGraphID, m_tNodeID) cross-table invariant strictly.
							lg->farthest_vertex_in_direction(hint_node, hint_pos, interp_pos, snapped, nullptr, true);
							if (lg->valid_vertex_id(snapped) && lg->is_accessible(snapped) &&
							    ct->vertex(snapped).game_vertex_id() == cur_gv)
							{
								const Fvector snapped_pos = lg->vertex_position(snapped);
								if (snapped_pos.distance_to_sqr(interp_pos) < (25.f * 25.f) &&
								    _abs(snapped_pos.y - interp_pos.y) < 3.f)
								{
									object().get_object().m_tNodeID = snapped;
									object().get_object().o_Position = snapped_pos;
								}
							}
						}
					}
				}
			}
#ifdef DEBUG
			object().m_fDistanceFromPoint	= m_walked_distance;
			object().m_fDistanceToPoint		= distance_between;
			object().m_tNextGraphID			= next_gv;
#endif
			return;
		}

		update_distance += m_walked_distance;
		update_distance -= distance_between;

		if (speed() <= EPS_S)
			return;

		last_time_delta = update_distance * ai().alife().time_manager().normal_time_factor() / speed();

		m_walked_distance = 0.f;
		m_path.pop_back();
		//		Msg									("%6d %s changes graph point from %d to %d",Device.dwTimeGlobal,object().name_replace(),object().m_tGraphID,(GameGraph::_GRAPH_ID)m_path.back());
		object().get_object().alife().graph().change(&object().get_object(), object().get_object().m_tGraphID,
		                                             (GameGraph::_GRAPH_ID)m_path.back());
		VERIFY(m_path.back() == object().get_object().m_tGraphID);

		object().on_location_change();
		VERIFY(m_path.back() == object().get_object().m_tGraphID);
	}
}

void CALifeMonsterDetailPathManager::on_switch_online()
{
	m_path.clear();
}

void CALifeMonsterDetailPathManager::on_switch_offline()
{
	m_path.clear();
}

Fvector CALifeMonsterDetailPathManager::draw_level_position() const
{
	if (path().empty())
		return (object().get_object().Position());

	u32 path_size = path().size();
	if (path_size == 1)
		return (object().get_object().Position());

	VERIFY(m_path.back() == object().get_object().m_tGraphID);

	const GameGraph::CVertex* current = ai().game_graph().vertex(object().get_object().m_tGraphID);
	const GameGraph::CVertex* next = ai().game_graph().vertex(m_path[path_size - 2]);
	if (current->level_id() != next->level_id())
		return (object().get_object().Position());

	Fvector current_vertex = current->level_point();
	Fvector next_vertex = next->level_point();
	Fvector direction = Fvector().sub(next_vertex, current_vertex);
	direction.normalize();
	return (current_vertex.mad(direction, walked_distance()));
}
