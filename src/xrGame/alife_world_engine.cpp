////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_world_engine.cpp
//	Created 	: 24.12.2026
//	Author		: NextRay-Engine
//	Description : NextRay A-Life World Engine implementation
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "alife_world_engine.h"
#include "alife_simulator.h"
#include "alife_simulator_base.h"
#include "alife_object_registry.h"
#include "alife_graph_registry.h"
#include "alife_time_manager.h"
#include "alife_monster_brain.h"
#include "alife_monster_movement_manager.h"
#include "alife_monster_detail_path_manager.h"
#include "alife_online_offline_group_brain.h"
#include "ai_space.h"
#include "ai_object_location.h"
#include "game_graph.h"
#include "level_graph.h"
#include "game_level_cross_table.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "xrServer_Objects_ALife_Items.h"
#include "relation_registry.h"
#include "date_time.h"
#include "Level.h"
#include "Explosive.h"
#include "CustomMonster.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/monsters/basemonster/base_monster.h"
#include "memory_manager.h"
#include "enemy_manager.h"
#include "danger_manager.h"
#include "danger_object.h"
#include "../xrServerEntities/ai_sounds.h"
#include "../xrServerEntities/script_engine.h"
#include "../xrEngine/IGame_Persistent.h"
#include "../xrEngine/Environment.h"
#include <luabind/wrapper_base.hpp>
#include <luabind/detail/object_rep.hpp>

#include <cmath>
#include <cstring>

BOOL g_alife_overhaul        = TRUE;
BOOL g_alife_continuous_move = TRUE;
BOOL g_alife_formation_spawn = TRUE;
BOOL g_alife_memory_persist  = TRUE;
BOOL g_alife_danger_routing  = TRUE;
BOOL g_alife_event_bus       = TRUE;
BOOL g_alife_distant_gunfire = TRUE;
BOOL g_alife_squad_comms     = TRUE;
BOOL g_alife_sidecar_save    = TRUE;

namespace
{
	constexpr u32 kSidecarMagic   = 0x4C41524Eu; // 'NRAL'
	constexpr u32 kSidecarVersion = 1u;

	// Decay half-lives in game-time seconds
	constexpr float kCombatHalfLifeSec       = 15.f * 60.f;  // 15 game minutes
	constexpr float kStalkerDeathHalfLifeSec = 90.f * 60.f;  // 90 game minutes
	constexpr float kMutantDeathHalfLifeSec  = 60.f * 60.f;  // 60 game minutes
	constexpr float kCorpseScentHalfLifeSec  = 45.f * 60.f;  // 45 game minutes

	constexpr float kLn2 = 0.69314718f;

	// Memory & diversion durations in game-time milliseconds
	constexpr ALife::_TIME_ID kTacticalMemoryWindowMs  = 180ull * 1000ull; // 3 game minutes
	constexpr ALife::_TIME_ID kFormationSnapshotWindow = 180ull * 1000ull;
	constexpr ALife::_TIME_ID kPowerCacheTtlMs         = 15ull * 1000ull;
	constexpr ALife::_TIME_ID kDiversionDurationMs     = 120ull * 1000ull;
	constexpr ALife::_TIME_ID kDiversionCooldownMs     = 90ull * 1000ull;
	constexpr ALife::_TIME_ID kEventMaxAgeGameMs       = 300ull * 1000ull;
	constexpr u32 kDistressCooldownRealMs              = 12000u;

	float decay_factor(float dt_sec, float half_life_sec)
	{
		if (dt_sec <= 0.f || half_life_sec <= 0.f)
			return 1.f;
		const float exponent = -(kLn2 * dt_sec) / half_life_sec;
		if (exponent < -12.f)
			return 0.f;
		return std::exp(exponent);
	}

	bool sound_file_exists_in_fs(LPCSTR path_no_ext, string_path& out_clean)
	{
		if (!path_no_ext || !path_no_ext[0])
			return false;

		string_path lower_name;
		xr_strcpy(lower_name, path_no_ext);
		xr_strlwr(lower_name);
		if (LPSTR ext = strext(lower_name))
			*ext = 0;

		string_path with_ext;
		strconcat(sizeof(with_ext), with_ext, lower_name, ".ogg");
		if (FS.exist("$game_sounds$", with_ext))
		{
			xr_strcpy(out_clean, lower_name);
			return true;
		}
		return false;
	}

	bool try_resolve_sound_token(LPCSTR token, string_path& out_sound)
	{
		if (!token || !token[0])
			return false;

		if (sound_file_exists_in_fs(token, out_sound))
			return true;

		// Anomaly / G.A.M.M.A. layered sound sections (e.g. snd_shoot = wpn_ak74_snd_shoot)
		if (pSettings && pSettings->section_exist(token))
		{
			static const LPCSTR kLayerKeys[] = {
				"snd_3_layer", "snd_2_layer", "snd_1_layer", "snd_4_layer", "snd_1_layer1"
			};
			for (LPCSTR key : kLayerKeys)
			{
				if (!pSettings->line_exist(token, key))
					continue;
				LPCSTR raw = pSettings->r_string(token, key);
				if (!raw || !raw[0])
					continue;
				string_path item;
				_GetItem(raw, 0, item);
				if (sound_file_exists_in_fs(item, out_sound))
					return true;
			}
		}

		return false;
	}

	s16 get_server_community(const CSE_Abstract* obj)
	{
		if (!obj)
			return -1;
		const CSE_ALifeTraderAbstract* trader = smart_cast<const CSE_ALifeTraderAbstract*>(obj);
		if (!trader)
			return -1;
		return static_cast<s16>(trader->Community());
	}

	bool are_communities_allied(s16 c1, s16 c2)
	{
		if (c1 < 0 || c2 < 0)
			return false;
		if (c1 == c2)
			return true;
		const CHARACTER_GOODWILL rel = RELATION_REGISTRY().GetCommunityRelation(
			static_cast<CHARACTER_COMMUNITY_INDEX>(c1),
			static_cast<CHARACTER_COMMUNITY_INDEX>(c2));
		// Strictly positive relation so neutral factions (rel == 0) do not share tactical radio/reinforcements
		return rel > 0;
	}

	bool is_vertex_allowed_for_group(const CGameGraph* gg,
	                                 const CSE_ALifeOnlineOfflineGroup* group,
	                                 GameGraph::_GRAPH_ID gv)
	{
		if (!gg || !group || !gg->valid_vertex_id(gv))
			return false;
		if (!gg->accessible(gv))
			return false;

		const auto& terrain = group->m_tpaTerrain;
		if (terrain.empty())
			return true;

		const u8* vtype = gg->vertex(gv)->vertex_type();
		for (const auto& tp : terrain)
		{
			if (gg->mask(tp.tMask, vtype))
				return true;
		}
		return false;
	}

	float extract_weapon_hit_power(LPCSTR section)
	{
		if (!section || !pSettings || !pSettings->section_exist(section))
			return 0.35f;
		if (!pSettings->line_exist(section, "hit_power"))
			return 0.35f;
		LPCSTR raw = pSettings->r_string(section, "hit_power");
		if (!raw || !raw[0])
			return 0.35f;
		string64 first;
		_GetItem(raw, 0, first);
		const float val = static_cast<float>(atof(first));
		return (val > 0.01f && _valid(val)) ? val : 0.35f;
	}

	bool csv_contains_exact_token(LPCSTR csv, LPCSTR needle)
	{
		if (!csv || !csv[0] || !needle || !needle[0])
			return false;
		const int count = _GetItemCount(csv);
		string128 item;
		for (int i = 0; i < count; ++i)
		{
			_GetItem(csv, i, item);
			if (xr_strcmp(item, needle) == 0)
				return true;
		}
		return false;
	}

	void make_sidecar_path(LPCSTR save_name_with_ext, string_path& out_path)
	{
		string_path base;
		xr_strcpy(base, save_name_with_ext ? save_name_with_ext : "");
		if (LPSTR ext = strext(base))
			*ext = 0;
		string_path sidecar_name;
		strconcat(sizeof(sidecar_name), sidecar_name, base, ".nralife");
		FS.update_path(out_path, "$game_saves$", sidecar_name);
	}
}

CALifeWorldEngine::CALifeWorldEngine(const CALifeSimulatorBase* alife)
	: m_alife(alife)
{
	m_events.reserve(kMaxWorldEvents);
	m_comms_relays.reserve(kMaxCommsRelays);
	m_pending_shots.reserve(kMaxPendingShots);
}

CALifeWorldEngine::~CALifeWorldEngine()
{
	clear();
}

void CALifeWorldEngine::clear()
{
	m_has_active_heat.store(false, std::memory_order_release);

	{
		xrSRWLockGuard fguard(m_field_lock);
		m_vertex_field.clear();
	}

	{
		xrCriticalSectionGuard guard(m_lock);
		m_entity_memory.clear();
		m_squad_memory.clear();
		m_formation_snapshots.clear();
		m_combat_lock_until_ms.clear();
		m_last_gunfire_vertex_ms.clear();
		m_last_distress_ms.clear();
		m_events.clear();
		m_squad_diversions.clear();
		m_last_replan_game_time.clear();
		m_comms_relays.clear();
		m_pending_shots.clear();
		m_power_cache.clear();
		m_autonomy_override.clear();
		m_last_distant_burst_ms = 0;

		if (::Sound)
		{
			for (u32 i = 0; i < kDistantSoundPoolSize; ++i)
			{
				if (m_distant_sound_pool[i]._feedback())
					m_distant_sound_pool[i].stop();
				m_distant_sound_pool[i].destroy();
			}
		}
	}
}

void CALifeWorldEngine::on_game_graph_ready()
{
	xrSRWLockGuard fguard(m_field_lock);
	ensure_field_sized_locked();
}

void CALifeWorldEngine::on_object_unregistered(ALife::_OBJECT_ID id)
{
	xrCriticalSectionGuard guard(m_lock);
	m_entity_memory.erase(id);
	m_squad_memory.erase(id);
	m_formation_snapshots.erase(id);
	m_combat_lock_until_ms.erase(id);
	m_squad_diversions.erase(id);
	m_last_replan_game_time.erase(id);
	m_power_cache.erase(id);
	m_autonomy_override.erase(id);
	m_last_distress_ms.erase(id);
}

ALife::_TIME_ID CALifeWorldEngine::current_game_time() const
{
	if (!m_alife || !m_alife->initialized())
		return 0;
	return m_alife->time_manager().game_time();
}

void CALifeWorldEngine::ensure_field_sized_locked()
{
	const CGameGraph* gg = ai().get_game_graph();
	if (!gg)
		return;
	const u32 count = gg->header().vertex_count();
	if (m_vertex_field.size() != count)
		m_vertex_field.assign(count, ALifeWorld::SVertexField{});
}

void CALifeWorldEngine::decay_vertex_locked(ALifeWorld::SVertexField& f, ALife::_TIME_ID now) const
{
	if (f.last_update_time == 0 || now <= f.last_update_time)
	{
		f.last_update_time = now;
		return;
	}
	const float dt_sec = float(now - f.last_update_time) * 0.001f;
	f.combat_heat        *= decay_factor(dt_sec, kCombatHalfLifeSec);
	f.stalker_death_heat *= decay_factor(dt_sec, kStalkerDeathHalfLifeSec);
	f.mutant_death_heat  *= decay_factor(dt_sec, kMutantDeathHalfLifeSec);
	f.corpse_scent       *= decay_factor(dt_sec, kCorpseScentHalfLifeSec);

	if (f.combat_heat < 1e-4f)        f.combat_heat = 0.f;
	if (f.stalker_death_heat < 1e-4f) f.stalker_death_heat = 0.f;
	if (f.mutant_death_heat < 1e-4f)  f.mutant_death_heat = 0.f;
	if (f.corpse_scent < 1e-4f)       f.corpse_scent = 0.f;
	if (f.is_empty())
	{
		f.last_killer_kind = ALifeWorld::eKillerNone;
		f.last_victim_community = -1;
	}
	f.last_update_time = now;
}

void CALifeWorldEngine::add_vertex_heat(GameGraph::_GRAPH_ID gv,
                                        float combat,
                                        float stalker_death,
                                        float mutant_death,
                                        float corpse,
                                        ALifeWorld::EKillerKind killer_kind,
                                        s16 victim_community,
                                        ALife::_TIME_ID now,
                                        bool bleed_neighbors)
{
	combat        = (_valid(combat) && combat > 0.f) ? _min(combat, 10.f) : 0.f;
	stalker_death = (_valid(stalker_death) && stalker_death > 0.f) ? _min(stalker_death, 10.f) : 0.f;
	mutant_death  = (_valid(mutant_death) && mutant_death > 0.f) ? _min(mutant_death, 10.f) : 0.f;
	corpse        = (_valid(corpse) && corpse > 0.f) ? _min(corpse, 10.f) : 0.f;
	if (combat <= 0.f && stalker_death <= 0.f && mutant_death <= 0.f && corpse <= 0.f)
		return;

	const CGameGraph* gg = ai().get_game_graph();
	if (!gg)
		return;

	xrSRWLockGuard fguard(m_field_lock);
	ensure_field_sized_locked();
	if (gv >= m_vertex_field.size())
		return;

	auto apply_to = [&](u32 vid, float scale)
	{
		if (vid >= m_vertex_field.size())
			return;
		ALifeWorld::SVertexField& f = m_vertex_field[vid];
		decay_vertex_locked(f, now);
		f.combat_heat        = _min(f.combat_heat + combat * scale, 10.f);
		f.stalker_death_heat = _min(f.stalker_death_heat + stalker_death * scale, 10.f);
		f.mutant_death_heat  = _min(f.mutant_death_heat + mutant_death * scale, 10.f);
		f.corpse_scent       = _min(f.corpse_scent + corpse * scale, 10.f);
		if (scale >= 0.99f)
		{
			if (killer_kind != ALifeWorld::eKillerNone)
				f.last_killer_kind = killer_kind;
			if (victim_community >= 0)
				f.last_victim_community = victim_community;
		}
	};

	apply_to(gv, 1.f);

	if (bleed_neighbors)
	{
		const u8 src_level = gg->vertex(gv)->level_id();
		CGameGraph::const_iterator I, E;
		gg->begin(gv, I, E);
		for (; I != E; ++I)
		{
			const GameGraph::_GRAPH_ID nb = (*I).vertex_id();
			if (nb < m_vertex_field.size() && gg->vertex(nb)->level_id() == src_level)
				apply_to(nb, 0.35f);
		}
	}

	m_has_active_heat.store(true, std::memory_order_release);
}

void CALifeWorldEngine::push_event_locked(const ALifeWorld::SWorldEvent& ev)
{
	if (m_events.size() >= kMaxWorldEvents)
		m_events.erase(m_events.begin());
	m_events.push_back(ev);
}

bool CALifeWorldEngine::is_nocturnal_mutant_section(LPCSTR section)
{
	if (!section || !section[0])
		return false;
	return strstr(section, "bloodsucker") != nullptr ||
	       strstr(section, "chimera") != nullptr ||
	       strstr(section, "snork") != nullptr ||
	       strstr(section, "dog") != nullptr ||
	       strstr(section, "cat") != nullptr ||
	       strstr(section, "psy_dog") != nullptr ||
	       strstr(section, "karlik") != nullptr ||
	       strstr(section, "burer") != nullptr ||
	       strstr(section, "controller") != nullptr ||
	       strstr(section, "poltergeist") != nullptr;
}

bool CALifeWorldEngine::resolve_weapon_distant_sound(LPCSTR weapon_section, string_path& out_sound)
{
	if (weapon_section && pSettings && pSettings->section_exist(weapon_section))
	{
		static const LPCSTR kSoundKeys[] = { "snd_shoot_distant", "snd_shoot_dist", "snd_shoot" };
		for (LPCSTR key : kSoundKeys)
		{
			if (!pSettings->line_exist(weapon_section, key))
				continue;
			LPCSTR raw = pSettings->r_string(weapon_section, key);
			if (!raw || !raw[0])
				continue;
			string_path token;
			_GetItem(raw, 0, token);
			if (try_resolve_sound_token(token, out_sound))
				return true;
		}
	}

	// Safe fallback candidates across vanilla CoP / Anomaly / G.A.M.M.A.
	static const LPCSTR kFallbacks[] = {
		"weapons\\ak74\\ak74_shoot",
		"weapons\\n_ak74_shot",
		"weapons\\ak74_shot_0",
		"weapons\\lr300_shoot",
		"weapons\\pm_shoot"
	};
	for (LPCSTR fb : kFallbacks)
	{
		if (sound_file_exists_in_fs(fb, out_sound))
			return true;
	}
	return false;
}

// ============================================================================
// Pillar 1: Continuity, Formation-Aware Switching & Tactical Memory
// ============================================================================

void CALifeWorldEngine::record_squad_offline(CSE_ALifeOnlineOfflineGroup* group, const Fvector& forward_dir)
{
	if (!g_alife_overhaul || !g_alife_formation_spawn || !group)
		return;

	const auto& members = group->squad_members();
	if (members.size() <= 1)
		return;

	ALifeWorld::SSquadFormationSnapshot snap;
	snap.recorded_game_time = current_game_time();
	snap.forward_dir = forward_dir;
	snap.forward_dir.y = 0.f;
	if (snap.forward_dir.square_magnitude() > EPS_S)
		snap.forward_dir.normalize();
	else
		snap.forward_dir.set(0.f, 0.f, 1.f);

	const Fvector anchor = group->o_Position;
	snap.members.reserve(members.size());
	for (const auto& kv : members)
	{
		const CSE_ALifeMonsterAbstract* m = kv.second;
		if (!m || !m->g_Alive())
			continue;
		Fvector off;
		off.sub(m->o_Position, anchor);
		const float mag = off.magnitude();
		if (mag > 8.f)
			off.mul(8.f / mag);
		snap.members.push_back({ kv.first, off });
	}

	xrCriticalSectionGuard guard(m_lock);
	m_formation_snapshots[group->ID] = std::move(snap);
}

void CALifeWorldEngine::apply_squad_formation_online(CSE_ALifeOnlineOfflineGroup* group, const Fvector& travel_dir)
{
	if (!g_alife_overhaul || !g_alife_formation_spawn || !group)
		return;
	// Do not shuffle squads stationed at smart terrain jobs / camps
	if (group->brain().movement().detail().completed())
		return;
	if (!is_squad_eligible_for_world_engine(group))
		return;

	const auto& members = group->squad_members();
	if (members.size() <= 1)
		return;

	const CLevelGraph* lg = ai().get_level_graph();
	const CGameLevelCrossTable* ct = ai().get_cross_table();
	const CGameGraph* gg = ai().get_game_graph();
	if (!lg || !ct || !gg)
		return;

	// Only operate on the currently loaded level
	if (!gg->valid_vertex_id(group->m_tGraphID))
		return;
	if (gg->vertex(group->m_tGraphID)->level_id() != lg->level_id())
		return;

	CSE_ALifeMonsterAbstract* commander = (*members.begin()).second;
	if (!commander)
		return;

	u32 base_node = commander->m_tNodeID;
	if (!lg->valid_vertex_id(base_node))
	{
		if (lg->valid_vertex_position(commander->o_Position))
			base_node = lg->vertex_id(commander->o_Position);
		else
			base_node = gg->vertex(group->m_tGraphID)->level_vertex_id();
	}
	if (!lg->valid_vertex_id(base_node))
		return;

	const Fvector base_pos = lg->vertex_position(base_node);
	const GameGraph::_GRAPH_ID base_gv = ct->vertex(base_node).game_vertex_id();

	// Resolve actor position for proximity guard (never push a member closer to player if nearby)
	bool has_actor = false;
	Fvector actor_pos = {0.f, 0.f, 0.f};
	float base_actor_dist_sqr = flt_max;
	if (m_alife && m_alife->initialized() && m_alife->graph().actor())
	{
		has_actor = true;
		actor_pos = m_alife->graph().actor()->o_Position;
		base_actor_dist_sqr = actor_pos.distance_to_sqr(base_pos);
	}

	// Pull recent formation snapshot if available
	ALifeWorld::SSquadFormationSnapshot snap;
	bool has_snap = false;
	{
		xrCriticalSectionGuard guard(m_lock);
		auto it = m_formation_snapshots.find(group->ID);
		if (it != m_formation_snapshots.end())
		{
			const ALife::_TIME_ID now = current_game_time();
			if (now >= it->second.recorded_game_time &&
			    (now - it->second.recorded_game_time) <= kFormationSnapshotWindow)
			{
				snap = it->second;
				has_snap = true;
			}
			m_formation_snapshots.erase(it);
		}
	}

	// Determine forward/right formation axes
	Fvector fwd = travel_dir;
	fwd.y = 0.f;
	if (fwd.square_magnitude() < EPS_S && has_snap)
		fwd = snap.forward_dir;
	if (fwd.square_magnitude() < EPS_S)
		fwd.set(-std::sin(commander->o_Angle.y), 0.f, std::cos(commander->o_Angle.y));
	if (fwd.square_magnitude() > EPS_S)
		fwd.normalize();
	else
		fwd.set(0.f, 0.f, 1.f);

	const Fvector right = { fwd.z, 0.f, -fwd.x };
	const float heading_yaw = std::atan2(-fwd.x, fwd.z);

	// Bounded walkable BFS around base_node (never crosses walls/fences/locked doors!)
	struct SBfsNode
	{
		u32 node_id;
		u8 depth;
	};
	constexpr u32 kMaxBfsNodes = 48;
	constexpr u8 kMaxBfsDepth = 6;

	xr_vector<u32> reachable;
	reachable.reserve(kMaxBfsNodes);
	xr_vector<SBfsNode> queue;
	queue.reserve(kMaxBfsNodes);

	reachable.push_back(base_node);
	queue.push_back({ base_node, 0 });

	for (size_t qi = 0; qi < queue.size() && reachable.size() < kMaxBfsNodes; ++qi)
	{
		const SBfsNode cur = queue[qi];
		if (cur.depth >= kMaxBfsDepth)
			continue;

		CLevelGraph::const_iterator I, E;
		lg->begin(cur.node_id, I, E);
		for (; I != E && reachable.size() < kMaxBfsNodes; ++I)
		{
			const u32 nb = lg->value(cur.node_id, I);
			if (!lg->valid_vertex_id(nb) || !lg->is_accessible(nb))
				continue;
			if (std::find(reachable.begin(), reachable.end(), nb) != reachable.end())
				continue;

			const Fvector nb_pos = lg->vertex_position(nb);
			if (_abs(nb_pos.y - base_pos.y) > 1.8f)
				continue;
			if (ct->vertex(nb).game_vertex_id() != base_gv)
				continue;

			reachable.push_back(nb);
			queue.push_back({ nb, static_cast<u8>(cur.depth + 1) });
		}
	}

	if (reachable.size() <= 1)
		return;

	xr_vector<u32> claimed;
	claimed.reserve(members.size());
	claimed.push_back(base_node);
	commander->o_Angle.y = heading_yaw;

	u32 member_idx = 0;
	for (const auto& kv : members)
	{
		CSE_ALifeMonsterAbstract* m = kv.second;
		if (!m || m == commander || m->m_bOnline || !m->g_Alive())
			continue;
		++member_idx;

		Fvector desired_pos = base_pos;
		bool used_saved = false;
		if (has_snap)
		{
			for (const auto& sm : snap.members)
			{
				if (sm.id == kv.first && sm.offset.square_magnitude() > 0.25f)
				{
					desired_pos.add(base_pos, sm.offset);
					used_saved = true;
					break;
				}
			}
		}
		if (!used_saved)
		{
			const int row = (member_idx + 1) / 2;
			const float side = (member_idx & 1u) ? -1.f : 1.f;
			const float back_dist = 1.8f * float(row);
			const float side_dist = 1.4f * side * float((row > 1) ? 1.25f : 1.0f);
			desired_pos.mad(base_pos, fwd, -back_dist);
			desired_pos.mad(right, side_dist);
		}

		u32 best_node = u32(-1);
		float best_score = flt_max;

		for (u32 cand : reachable)
		{
			if (std::find(claimed.begin(), claimed.end(), cand) != claimed.end())
				continue;

			const Fvector cand_pos = lg->vertex_position(cand);

			if (has_actor && base_actor_dist_sqr < (50.f * 50.f))
			{
				if (actor_pos.distance_to_sqr(cand_pos) + 1.f < base_actor_dist_sqr)
					continue;
			}

			bool too_close = false;
			for (u32 used_node : claimed)
			{
				if (cand_pos.distance_to_sqr(lg->vertex_position(used_node)) < (1.1f * 1.1f))
				{
					too_close = true;
					break;
				}
			}
			if (too_close)
				continue;

			const float score = cand_pos.distance_to_sqr(desired_pos);
			if (score < best_score)
			{
				best_score = score;
				best_node = cand;
			}
		}

		if (best_node != u32(-1))
		{
			claimed.push_back(best_node);
			m->m_tNodeID = best_node;
			m->o_Position = lg->vertex_position(best_node);
			m->o_Angle.y = heading_yaw;
		}
	}
}

void CALifeWorldEngine::record_online_tactical_state(CCustomMonster* monster, ALife::_OBJECT_ID squad_id)
{
	if (!g_alife_overhaul || !g_alife_memory_persist || !monster || !monster->g_Alive())
		return;
	if (!m_alife || !m_alife->initialized())
		return;

	const CEntityAlive* enemy = nullptr;
	const CDangerObject* danger = nullptr;
	if (CBaseMonster* bm = smart_cast<CBaseMonster*>(monster))
	{
		enemy = bm->EnemyMan.get_enemy();
	}
	else if (CAI_Stalker* st = smart_cast<CAI_Stalker*>(monster))
	{
		enemy = st->memory().enemy().selected();
		danger = st->memory().danger().selected();
	}
	const bool wounded = (monster->GetfHealth() < 0.45f);

	if (!enemy && !danger && !wounded)
		return;

	ALifeWorld::STacticalMemory mem;
	mem.recorded_game_time = current_game_time();
	mem.recorded_real_ms = Device.dwTimeGlobal;
	mem.wounded = wounded;
	if (const CLevelGraph* lg = ai().get_level_graph())
		mem.level_id = static_cast<u8>(lg->level_id());

	if (enemy && !enemy->getDestroy())
	{
		mem.last_threat_pos = enemy->Position();
		mem.last_enemy_id = enemy->ID();
		mem.threat_level = 1.0f;
		mem.in_combat = true;
	}
	else if (danger)
	{
		mem.last_threat_pos = danger->position();
		mem.last_enemy_id = (danger->object() && !danger->object()->getDestroy())
			? danger->object()->ID()
			: ALife::INVALID_OBJECT_ID;
		mem.threat_level = 0.65f;
		mem.in_combat = false;
	}
	else
	{
		mem.last_threat_pos = monster->Position();
		mem.threat_level = 0.35f;
		mem.in_combat = false;
	}

	xrCriticalSectionGuard guard(m_lock);
	m_entity_memory[monster->ID()] = mem;
	if (squad_id != ALife::INVALID_OBJECT_ID)
	{
		auto it = m_squad_memory.find(squad_id);
		if (it == m_squad_memory.end() || mem.threat_level >= it->second.threat_level ||
		    mem.recorded_game_time > it->second.recorded_game_time)
		{
			m_squad_memory[squad_id] = mem;
		}
	}
}

void CALifeWorldEngine::apply_online_tactical_memory(CCustomMonster* monster, ALife::_OBJECT_ID squad_id)
{
	if (!g_alife_overhaul || !g_alife_memory_persist || !monster || !monster->g_Alive())
		return;
	if (!m_alife || !m_alife->initialized())
		return;

	const CLevelGraph* lg = ai().get_level_graph();
	if (!lg)
		return;
	const u8 cur_level = static_cast<u8>(lg->level_id());
	const ALife::_TIME_ID now = current_game_time();

	ALifeWorld::STacticalMemory mem;
	bool found = false;

	{
		xrCriticalSectionGuard guard(m_lock);
		auto it = m_entity_memory.find(monster->ID());
		if (it != m_entity_memory.end())
		{
			if (it->second.level_id == cur_level &&
			    now >= it->second.recorded_game_time &&
			    (now - it->second.recorded_game_time) <= kTacticalMemoryWindowMs)
			{
				mem = it->second;
				found = true;
			}
			m_entity_memory.erase(it);
		}
		if (!found && squad_id != ALife::INVALID_OBJECT_ID)
		{
			auto sit = m_squad_memory.find(squad_id);
			if (sit != m_squad_memory.end())
			{
				if (sit->second.level_id == cur_level &&
				    now >= sit->second.recorded_game_time &&
				    (now - sit->second.recorded_game_time) <= kTacticalMemoryWindowMs)
				{
					mem = sit->second;
					found = true;
				}
				else
				{
					m_squad_memory.erase(sit);
				}
			}
		}
	}

	if (!found || mem.threat_level < 0.4f)
		return;

	if (monster->Position().distance_to_sqr(mem.last_threat_pos) > (140.f * 140.f))
		return;

	const CEntityAlive* live_enemy = nullptr;
	if (mem.last_enemy_id != ALife::INVALID_OBJECT_ID && g_pGameLevel)
	{
		CObject* obj = Level().Objects.net_Find(mem.last_enemy_id);
		if (obj && !obj->getDestroy())
		{
			const CEntityAlive* ea = smart_cast<const CEntityAlive*>(obj);
			if (ea && ea->g_Alive() && monster->is_relation_enemy(ea))
				live_enemy = ea;
		}
	}

	if (CBaseMonster* bm = smart_cast<CBaseMonster*>(monster))
	{
		// Mutants use SoundMemory rather than CCustomMonster::memory().danger()
		bm->SoundMemory.HearSound(
			live_enemy,
			SOUND_TYPE_WEAPON_SHOOTING,
			mem.last_threat_pos,
			1.0f,
			Device.dwTimeGlobal
		);
		return;
	}

	CAI_Stalker* st = smart_cast<CAI_Stalker*>(monster);
	if (!st)
		return;

	// Vanilla invariant: eDangerTypeEnemySound always has a non-null object; fall back to eDangerTypeAttackSound otherwise
	const CDangerObject::EDangerType dtype = (mem.in_combat || !live_enemy)
		? CDangerObject::eDangerTypeAttackSound
		: CDangerObject::eDangerTypeEnemySound;

	st->memory().danger().add(CDangerObject(
		live_enemy,
		mem.last_threat_pos,
		Device.dwTimeGlobal,
		dtype,
		CDangerObject::eDangerPerceiveTypeSound
	));
}

void CALifeWorldEngine::touch_combat_lock(ALife::_OBJECT_ID entity_or_squad_id, u32 duration_ms)
{
	if (!g_alife_overhaul || !g_alife_memory_persist || entity_or_squad_id == ALife::INVALID_OBJECT_ID)
		return;
	const u32 until = Device.dwTimeGlobal + duration_ms;
	xrCriticalSectionGuard guard(m_lock);
	u32& cur = m_combat_lock_until_ms[entity_or_squad_id];
	if (static_cast<s32>(until - cur) > 0 || cur == 0)
		cur = until;
}

bool CALifeWorldEngine::is_combat_locked(ALife::_OBJECT_ID entity_or_squad_id) const
{
	if (!g_alife_overhaul || !g_alife_memory_persist || entity_or_squad_id == ALife::INVALID_OBJECT_ID)
		return false;
	xrCriticalSectionGuard guard(m_lock);
	auto it = m_combat_lock_until_ms.find(entity_or_squad_id);
	if (it == m_combat_lock_until_ms.end())
		return false;
	return static_cast<s32>(it->second - Device.dwTimeGlobal) > 0;
}

// ============================================================================
// Pillar 2: Living Zone Memory & Danger-Weighted A* Routing
// ============================================================================

float CALifeWorldEngine::get_vertex_danger(GameGraph::_GRAPH_ID gv) const
{
	if (!m_has_active_heat.load(std::memory_order_acquire))
		return 0.f;
	const ALife::_TIME_ID now = current_game_time();
	ALifeWorld::SVertexField copy;
	{
		xrSRWLockGuard fguard(m_field_lock, true);
		if (gv >= m_vertex_field.size())
			return 0.f;
		copy = m_vertex_field[gv];
	}
	if (copy.is_empty())
		return 0.f;
	decay_vertex_locked(copy, now);
	return copy.combat_heat + copy.stalker_death_heat * 1.5f + copy.mutant_death_heat * 0.5f;
}

float CALifeWorldEngine::get_vertex_combat_heat(GameGraph::_GRAPH_ID gv) const
{
	if (!m_has_active_heat.load(std::memory_order_acquire))
		return 0.f;
	const ALife::_TIME_ID now = current_game_time();
	ALifeWorld::SVertexField copy;
	{
		xrSRWLockGuard fguard(m_field_lock, true);
		if (gv >= m_vertex_field.size())
			return 0.f;
		copy = m_vertex_field[gv];
	}
	if (copy.is_empty())
		return 0.f;
	decay_vertex_locked(copy, now);
	return copy.combat_heat;
}

float CALifeWorldEngine::get_vertex_corpse_scent(GameGraph::_GRAPH_ID gv) const
{
	if (!m_has_active_heat.load(std::memory_order_acquire))
		return 0.f;
	const ALife::_TIME_ID now = current_game_time();
	ALifeWorld::SVertexField copy;
	{
		xrSRWLockGuard fguard(m_field_lock, true);
		if (gv >= m_vertex_field.size())
			return 0.f;
		copy = m_vertex_field[gv];
	}
	if (copy.is_empty())
		return 0.f;
	decay_vertex_locked(copy, now);
	return copy.corpse_scent;
}

void CALifeWorldEngine::add_vertex_danger(GameGraph::_GRAPH_ID gv, float amount, bool is_mutant)
{
	if (!g_alife_overhaul || !_valid(amount) || amount <= 0.f)
		return;
	amount = clampr(amount, 0.f, 10.f);
	const ALife::_TIME_ID now = current_game_time();
	add_vertex_heat(
		gv,
		amount * 0.6f,
		is_mutant ? 0.f : amount,
		is_mutant ? amount : 0.f,
		0.f,
		is_mutant ? ALifeWorld::eKillerMutant : ALifeWorld::eKillerHuman,
		-1,
		now,
		true
	);
}

ALifeWorld::SRoutingProfile CALifeWorldEngine::build_routing_profile(const CSE_ALifeDynamicObject* obj) const
{
	ALifeWorld::SRoutingProfile prof;
	if (!g_alife_overhaul || !g_alife_danger_routing || !obj)
		return prof;

	const CSE_ALifeOnlineOfflineGroup* group = smart_cast<const CSE_ALifeOnlineOfflineGroup*>(obj);
	if (group)
	{
		const auto& members = group->squad_members();
		if (members.empty())
			return prof;

		const CSE_ALifeMonsterAbstract* leader = (*members.begin()).second;
		if (!leader)
			return prof;

		const CSE_ALifeHumanAbstract* human_leader = smart_cast<const CSE_ALifeHumanAbstract*>(leader);
		if (human_leader)
		{
			prof.is_mutant = false;
			prof.community_index = static_cast<s16>(human_leader->Community());

			const float squad_power = evaluate_squad_power(group);
			const float boldness = clampr(squad_power / 120.f, 0.25f, 1.5f);

			float avg_hp = 0.f;
			u32 alive_cnt = 0;
			for (const auto& kv : members)
			{
				if (kv.second && kv.second->g_Alive())
				{
					avg_hp += clampr(kv.second->get_health(), 0.f, 1.f);
					++alive_cnt;
				}
			}
			avg_hp = alive_cnt ? (avg_hp / float(alive_cnt)) : 1.f;
			const float wound_caution = (avg_hp < 0.7f) ? (1.f + (0.7f - avg_hp) * 2.0f) : 1.f;

			prof.danger_weight = clampr((1.8f / boldness) * wound_caution, 0.35f, 3.2f);
			prof.combat_weight = clampr((1.2f / boldness) * wound_caution, 0.20f, 2.5f);
		}
		else
		{
			prof.is_mutant = true;
			prof.danger_weight = 0.9f;
			prof.combat_weight = 1.6f;
		}
		return prof;
	}

	const CSE_ALifeHumanAbstract* human = smart_cast<const CSE_ALifeHumanAbstract*>(obj);
	if (human)
	{
		prof.is_mutant = false;
		prof.community_index = static_cast<s16>(human->Community());
		const float power = evaluate_entity_power(obj);
		const float boldness = clampr(power / 45.f, 0.3f, 1.4f);
		prof.danger_weight = clampr(2.0f / boldness, 0.45f, 3.2f);
		prof.combat_weight = clampr(1.4f / boldness, 0.30f, 2.5f);
	}
	else if (smart_cast<const CSE_ALifeMonsterAbstract*>(obj))
	{
		prof.is_mutant = true;
		prof.danger_weight = 0.8f;
		prof.combat_weight = 1.6f;
	}

	return prof;
}

float CALifeWorldEngine::evaluate_graph_edge_penalty(GameGraph::_GRAPH_ID to_gv,
                                                     float base_dist,
                                                     const ALifeWorld::SRoutingProfile& profile) const
{
	if (!g_alife_overhaul || !g_alife_danger_routing || (profile.danger_weight <= 0.f && profile.combat_weight <= 0.f))
		return 0.f;
	if (!_valid(base_dist) || base_dist <= 0.f || !m_has_active_heat.load(std::memory_order_acquire))
		return 0.f;

	ALifeWorld::SVertexField field;
	{
		xrSRWLockGuard fguard(m_field_lock, true);
		if (to_gv >= m_vertex_field.size())
			return 0.f;
		field = m_vertex_field[to_gv];
	}
	if (field.is_empty())
		return 0.f;

	decay_vertex_locked(field, current_game_time());
	if (field.is_empty())
		return 0.f;

	float penalty_factor = 0.f;
	if (!profile.is_mutant)
	{
		float death_risk = field.stalker_death_heat;
		if (profile.community_index >= 0 && field.last_victim_community == profile.community_index)
			death_risk *= 1.5f;
		penalty_factor = death_risk * 0.45f * profile.danger_weight +
		                 field.combat_heat * 0.35f * profile.combat_weight;
	}
	else
	{
		penalty_factor = field.combat_heat * 0.55f * profile.combat_weight +
		                 field.mutant_death_heat * 0.30f * profile.danger_weight;
	}

	// Strictly non-negative so A* heuristic stays 100% admissible; capped so paths always succeed
	if (!_valid(penalty_factor))
		return 0.f;
	penalty_factor = clampr(penalty_factor, 0.f, 3.5f);
	return base_dist * penalty_factor;
}

float CALifeWorldEngine::compute_offline_speed_multiplier(const CSE_ALifeDynamicObject* obj) const
{
	if (!g_alife_overhaul || !g_alife_danger_routing || !obj || !m_alife || !m_alife->initialized())
		return 1.f;

	float mult = 1.f;
	bool is_human = false;
	bool is_nocturnal = false;
	float avg_hp = 1.f;
	ALife::_OBJECT_ID group_id = ALife::INVALID_OBJECT_ID;

	if (const CSE_ALifeOnlineOfflineGroup* group = smart_cast<const CSE_ALifeOnlineOfflineGroup*>(obj))
	{
		group_id = group->ID;
		const auto& members = group->squad_members();
		if (!members.empty())
		{
			const CSE_ALifeMonsterAbstract* leader = (*members.begin()).second;
			if (leader)
			{
				is_human = (smart_cast<const CSE_ALifeHumanAbstract*>(leader) != nullptr);
				if (!is_human)
					is_nocturnal = is_nocturnal_mutant_section(*leader->s_name);
			}
			float hp_sum = 0.f;
			u32 cnt = 0;
			for (const auto& kv : members)
			{
				if (kv.second && kv.second->g_Alive())
				{
					hp_sum += clampr(kv.second->get_health(), 0.f, 1.f);
					++cnt;
				}
			}
			if (cnt > 0)
				avg_hp = hp_sum / float(cnt);
		}
	}
	else if (const CSE_ALifeHumanAbstract* h = smart_cast<const CSE_ALifeHumanAbstract*>(obj))
	{
		is_human = true;
		avg_hp = clampr(h->get_health(), 0.f, 1.f);
	}
	else if (const CSE_ALifeMonsterAbstract* m = smart_cast<const CSE_ALifeMonsterAbstract*>(obj))
	{
		is_human = false;
		is_nocturnal = is_nocturnal_mutant_section(*m->s_name);
		avg_hp = clampr(m->get_health(), 0.f, 1.f);
	}
	else
	{
		return 1.f;
	}

	// 1. Wounds slow travel smoothly
	if (avg_hp < 0.75f)
		mult *= clampr(0.55f + (avg_hp / 0.75f) * 0.45f, 0.55f, 1.f);

	// 2. Time-of-day rhythm (stalkers cautious at night; nocturnal predators faster at night)
	u32 year = 0, month = 0, day = 0, hours = 12, mins = 0, secs = 0, msecs = 0;
	split_time(current_game_time(), year, month, day, hours, mins, secs, msecs);
	const bool is_night = (hours >= 22 || hours < 5);
	if (is_night)
	{
		if (is_human)
			mult *= 0.80f;
		else if (is_nocturnal)
			mult *= 1.22f;
	}
	else if (!is_human && is_nocturnal)
	{
		mult *= 0.90f;
	}

	// 3. Heavy rain/storms slow human stalkers on the active level
	if (is_human && g_pGamePersistent && g_pGamePersistent->pEnvironment)
	{
		const CEnvDescriptorMixer* env = g_pGamePersistent->Environment().CurrentEnv;
		if (env && env->rain_density > 0.45f)
			mult *= (1.f - 0.16f * clampr((env->rain_density - 0.45f) / 0.55f, 0.f, 1.f));
	}

	// 4. Urgent diversion / reinforcement boosts pace
	if (group_id != ALife::INVALID_OBJECT_ID)
	{
		xrCriticalSectionGuard guard(m_lock);
		auto it = m_squad_diversions.find(group_id);
		if (it != m_squad_diversions.end() && it->second.is_reinforce &&
		    it->second.expires_game_time > current_game_time())
		{
			mult *= 1.30f;
		}
	}

	return clampr(mult, 0.45f, 1.45f);
}

// ============================================================================
// Pillar 3: Sensory Event Bus, Roaming Reactions, Distant Gunfire & Comms
// ============================================================================

void CALifeWorldEngine::on_sound_event(CObject* who, int sound_type, const Fvector& position, float range, float volume)
{
	if (!g_alife_overhaul || !g_alife_event_bus || !m_alife || !m_alife->initialized())
		return;
	if (!_valid(position) || range < 40.f || volume <= 0.05f)
		return;

	const u32 stype = static_cast<u32>(sound_type);
	const bool is_gunshot = ((stype & SOUND_TYPE_WEAPON_SHOOTING) == SOUND_TYPE_WEAPON_SHOOTING);
	const bool is_explosion = ((stype & SOUND_TYPE_OBJECT_EXPLODING) == SOUND_TYPE_OBJECT_EXPLODING) ||
	                          (who && !who->getDestroy() && smart_cast<CExplosive*>(who) != nullptr);
	if (!is_gunshot && !is_explosion)
		return;

	// Suppressed gunfire has low max_ai_distance (~15-35m), so requiring >= 45m preserves suppressor stealth
	if (is_gunshot && !is_explosion && range < 45.f)
		return;

	const CLevelGraph* lg = ai().get_level_graph();
	const CGameLevelCrossTable* ct = ai().get_cross_table();
	if (!lg || !ct || !lg->valid_vertex_position(position))
		return;

	const u32 lvid = lg->vertex_id(position);
	if (!lg->valid_vertex_id(lvid))
		return;

	const GameGraph::_GRAPH_ID gv = ct->vertex(lvid).game_vertex_id();
	const u32 now_ms = Device.dwTimeGlobal;

	s16 shooter_community = -1;
	ALife::_OBJECT_ID source_id = ALife::INVALID_OBJECT_ID;
	if (who && !who->getDestroy())
	{
		source_id = who->ID();
		if (const CSE_ALifeDynamicObject* se = m_alife->objects().object(source_id, true))
			shooter_community = get_server_community(se);
	}

	const ALife::_TIME_ID now_game = current_game_time();
	const float intensity = is_explosion
		? clampr(range / 120.f, 0.9f, 2.0f)
		: clampr((range / 100.f) * volume, 0.35f, 1.4f);

	// Rate-limit per vertex (1200ms for gunshots, 400ms for explosions)
	{
		xrCriticalSectionGuard guard(m_lock);
		auto& last_ms = m_last_gunfire_vertex_ms[gv];
		const u32 min_interval = is_explosion ? 400u : 1200u;
		if (last_ms != 0 && (now_ms - last_ms) < min_interval)
			return;
		last_ms = now_ms;
	}

	add_vertex_heat(
		gv,
		intensity * (is_explosion ? 1.2f : 0.45f),
		0.f, 0.f, 0.f,
		ALifeWorld::eKillerNone,
		-1,
		now_game,
		true
	);

	ALifeWorld::SWorldEvent ev;
	ev.type = is_explosion ? ALifeWorld::eEventExplosion : ALifeWorld::eEventGunfire;
	ev.killer_kind = ALifeWorld::eKillerHuman;
	ev.graph_id = gv;
	ev.level_id = static_cast<u8>(lg->level_id());
	ev.position = position;
	ev.intensity = intensity;
	float rain_damp = 1.f;
	if (g_pGamePersistent && g_pGamePersistent->pEnvironment && g_pGamePersistent->Environment().CurrentEnv)
		rain_damp = 1.f - 0.25f * clampr(g_pGamePersistent->Environment().CurrentEnv->rain_density, 0.f, 1.f);
	ev.hearing_range = clampr((is_explosion ? 340.f : (range * 2.1f)) * rain_damp, 120.f, 360.f);
	ev.actor_community = shooter_community;
	ev.source_id = source_id;
	ev.game_time = now_game;
	ev.real_time_ms = now_ms;

	xrCriticalSectionGuard guard(m_lock);
	push_event_locked(ev);
}

void CALifeWorldEngine::on_entity_death(CSE_Abstract* killed, CSE_Abstract* killer)
{
	if (!g_alife_overhaul || !killed || !m_alife || !m_alife->initialized())
		return;

	const CSE_ALifeMonsterAbstract* killed_monster = smart_cast<const CSE_ALifeMonsterAbstract*>(killed);
	if (!killed_monster)
		return;

	const CGameGraph* gg = ai().get_game_graph();
	if (!gg || !gg->valid_vertex_id(killed_monster->m_tGraphID))
		return;

	const bool victim_is_human = (smart_cast<const CSE_ALifeHumanAbstract*>(killed_monster) != nullptr);
	const s16 victim_community = get_server_community(killed_monster);
	const GameGraph::_GRAPH_ID gv = killed_monster->m_tGraphID;
	const u8 level_id = gg->vertex(gv)->level_id();
	const ALife::_TIME_ID now_game = current_game_time();

	ALifeWorld::EKillerKind killer_kind = ALifeWorld::eKillerNone;
	const CSE_ALifeHumanAbstract* human_killer = smart_cast<const CSE_ALifeHumanAbstract*>(killer);
	const CSE_ALifeCreatureActor* actor_killer = smart_cast<const CSE_ALifeCreatureActor*>(killer);
	if (human_killer || actor_killer)
		killer_kind = ALifeWorld::eKillerHuman;
	else if (smart_cast<const CSE_ALifeMonsterAbstract*>(killer))
		killer_kind = ALifeWorld::eKillerMutant;
	else if (smart_cast<const CSE_ALifeAnomalousZone*>(killer))
		killer_kind = ALifeWorld::eKillerAnomaly;

	if (g_alife_danger_routing || g_alife_event_bus)
	{
		add_vertex_heat(
			gv,
			(killer_kind == ALifeWorld::eKillerHuman) ? 0.75f : 0.25f,
			victim_is_human ? 1.0f : 0.f,
			victim_is_human ? 0.f : 1.0f,
			1.0f,
			killer_kind,
			victim_community,
			now_game,
			true
		);
	}

	if (g_alife_event_bus)
	{
		ALifeWorld::SWorldEvent ev;
		ev.type = ALifeWorld::eEventDeath;
		ev.killer_kind = killer_kind;
		ev.graph_id = gv;
		ev.level_id = level_id;
		ev.position = killed_monster->o_Position;
		ev.intensity = victim_is_human ? 1.1f : 0.75f;
		ev.hearing_range = victim_is_human ? 240.f : 200.f;
		ev.actor_community = victim_community;
		ev.source_id = killed_monster->ID;
		ev.game_time = now_game;
		ev.real_time_ms = Device.dwTimeGlobal;

		xrCriticalSectionGuard guard(m_lock);
		push_event_locked(ev);
	}

	// Offline -> Online directional distant gunfire acoustics
	if (g_alife_distant_gunfire && !killed_monster->m_bOnline && human_killer &&
	    m_alife->graph().level_exists() && level_id == m_alife->graph().level().level_id() &&
	    m_alife->graph().actor())
	{
		const Fvector actor_pos = m_alife->graph().actor()->o_Position;
		const Fvector fight_pos = killed_monster->o_Position;
		const float dist = actor_pos.distance_to(fight_pos);
		const float min_dist = _max(110.f, ai().alife().online_distance() * 0.9f);

		if (dist >= min_dist && dist <= 480.f)
		{
			const CSE_ALifeItemWeapon* best_wpn = find_best_weapon(human_killer);
			if (best_wpn)
			{
				const bool suppressed =
					(best_wpn->m_addon_flags.test(CSE_ALifeItemWeapon::eWeaponAddonSilencer)) ||
					(best_wpn->m_silencer_status == ALife::eAddonPermanent);

				if (!suppressed)
				{
					string_path snd_path;
					if (resolve_weapon_distant_sound(*best_wpn->s_name, snd_path))
					{
						const u32 now_ms = Device.dwTimeGlobal;
						xrCriticalSectionGuard guard(m_lock);
						if (m_last_distant_burst_ms == 0 || (now_ms - m_last_distant_burst_ms) >= 4000u)
						{
							m_last_distant_burst_ms = now_ms;
							const u32 shots = 2u + (now_ms % 3u);
							const float atten = clampr(1.f - ((dist - min_dist) / 380.f), 0.18f, 0.75f);
							u32 delay = 0;
							for (u32 s = 0; s < shots && m_pending_shots.size() < kMaxPendingShots; ++s)
							{
								ALifeWorld::SPendingDistantShot ps;
								ps.position = fight_pos;
								ps.position.y += 1.4f;
								ps.sound_path = snd_path;
								ps.volume = atten * (0.85f + 0.15f * float(s & 1u));
								ps.play_time_ms = now_ms + delay;
								m_pending_shots.push_back(ps);
								delay += 110u + ((now_ms + s * 73u) % 130u);
							}
						}
					}
				}
			}
		}
	}
}

void CALifeWorldEngine::on_entity_distress(const CCustomMonster* monster, ALife::_OBJECT_ID squad_id)
{
	if (!g_alife_overhaul || !g_alife_event_bus || !monster || !m_alife || !m_alife->initialized())
		return;

	const ALife::_OBJECT_ID source_id = (squad_id != ALife::INVALID_OBJECT_ID) ? squad_id : monster->ID();
	const u32 now_ms = Device.dwTimeGlobal;

	{
		xrCriticalSectionGuard guard(m_lock);
		u32& last_ms = m_last_distress_ms[source_id];
		if (last_ms != 0 && (now_ms - last_ms) < kDistressCooldownRealMs)
			return;
		last_ms = now_ms;
	}

	const CLevelGraph* lg = ai().get_level_graph();
	const CGameLevelCrossTable* ct = ai().get_cross_table();
	if (!lg || !ct || !lg->valid_vertex_id(monster->ai_location().level_vertex_id()))
		return;

	const GameGraph::_GRAPH_ID gv = ct->vertex(monster->ai_location().level_vertex_id()).game_vertex_id();
	const CSE_ALifeDynamicObject* se = m_alife->objects().object(monster->ID(), true);

	ALifeWorld::SWorldEvent ev;
	ev.type = ALifeWorld::eEventDistress;
	ev.graph_id = gv;
	ev.level_id = static_cast<u8>(lg->level_id());
	ev.position = monster->Position();
	ev.intensity = 1.25f;
	ev.hearing_range = 250.f;
	ev.actor_community = get_server_community(se);
	ev.source_id = source_id;
	ev.game_time = current_game_time();
	ev.real_time_ms = now_ms;

	xrCriticalSectionGuard guard(m_lock);
	push_event_locked(ev);
}

bool CALifeWorldEngine::is_squad_eligible_for_world_engine(const CSE_ALifeOnlineOfflineGroup* group) const
{
	if (!group)
		return false;
	if (group->m_story_id != INVALID_STORY_ID)
		return false;

	// Require generic simulation squads (Anomaly/G.A.M.M.A. marks roaming squads with common = true;
	// story, unique, trader, mechanic, and scripted-target squads omit common or define story_id/target_smart).
	if (!pSettings || !group->s_name.size() || !pSettings->section_exist(group->s_name))
		return false;
	if (!READ_IF_EXISTS(pSettings, r_bool, group->s_name, "common", false))
		return false;
	if (pSettings->line_exist(group->s_name, "story_id") ||
	    pSettings->line_exist(group->s_name, "target_smart"))
		return false;
	if (READ_IF_EXISTS(pSettings, r_bool, group->s_name, "always_arrived", false) ||
	    READ_IF_EXISTS(pSettings, r_bool, group->s_name, "rush", false))
		return false;

	const auto& members = group->squad_members();
	if (members.empty())
		return false;

	for (const auto& kv : members)
	{
		const CSE_ALifeMonsterAbstract* m = kv.second;
		if (!m || !m->g_Alive())
			continue;
		if (m->m_story_id != INVALID_STORY_ID)
			return false;
		if (smart_cast<const CSE_ALifeTrader*>(m) != nullptr)
			return false;
		if (m->s_name.size() && pSettings->section_exist(m->s_name))
		{
			if (READ_IF_EXISTS(pSettings, r_bool, m->s_name, "is_trader", false) ||
			    pSettings->line_exist(m->s_name, "story_id") ||
			    READ_IF_EXISTS(pSettings, r_bool, m->s_name, "unique_npc", false))
				return false;
		}
	}

	// Fast raw Lua state checks for dynamically registered story objects, companions, hostages,
	// and scripted/task target overrides on sim_squad_scripted instances.
	lua_State* L = ai().script_engine().lua();
	if (L)
	{
		const int top = lua_gettop(L);
		auto restore_and_reject = [&]() -> bool
		{
			lua_settop(L, top);
			return false;
		};

		// 1. story_objects.story_id_by_object_id[group->ID / member->ID]
		lua_getglobal(L, "story_objects");
		if (lua_istable(L, -1))
		{
			lua_getfield(L, -1, "story_id_by_object_id");
			if (lua_istable(L, -1))
			{
				lua_rawgeti(L, -1, static_cast<int>(group->ID));
				if (!lua_isnil(L, -1))
					return restore_and_reject();
				lua_pop(L, 1);

				for (const auto& kv : members)
				{
					if (kv.second && kv.second->g_Alive())
					{
						lua_rawgeti(L, -1, static_cast<int>(kv.first));
						if (!lua_isnil(L, -1))
							return restore_and_reject();
						lua_pop(L, 1);
					}
				}
			}
		}
		lua_settop(L, top);

		// 2. axr_companions.companion_squads[group->ID]
		lua_getglobal(L, "axr_companions");
		if (lua_istable(L, -1))
		{
			lua_getfield(L, -1, "companion_squads");
			if (lua_istable(L, -1))
			{
				lua_rawgeti(L, -1, static_cast<int>(group->ID));
				if (lua_toboolean(L, -1))
					return restore_and_reject();
			}
		}
		lua_settop(L, top);

		// 3. axr_task_manager.hostages_by_id[member->ID]
		lua_getglobal(L, "axr_task_manager");
		if (lua_istable(L, -1))
		{
			lua_getfield(L, -1, "hostages_by_id");
			if (lua_istable(L, -1))
			{
				for (const auto& kv : members)
				{
					if (kv.second && kv.second->g_Alive())
					{
						lua_rawgeti(L, -1, static_cast<int>(kv.first));
						if (lua_toboolean(L, -1))
							return restore_and_reject();
						lua_pop(L, 1);
					}
				}
			}
		}
		lua_settop(L, top);

		// 4. Inspect sim_squad_scripted Lua instance table directly (no metamethod calls)
		if (const ::luabind::wrap_base* wb = dynamic_cast<const ::luabind::wrap_base*>(group))
		{
			const auto& self_ref = ::luabind::detail::wrap_access::ref(*wb);
			if (self_ref.state() == L)
			{
				self_ref.get(L);
				if (lua_type(L, -1) == LUA_TUSERDATA)
				{
					const auto* rep = static_cast<const ::luabind::detail::object_rep*>(lua_touserdata(L, -1));
					if (rep && rep->get_lua_table().is_valid())
					{
						rep->get_lua_table().get(L);
						if (lua_istable(L, -1))
						{
							auto raw_field_truthy = [&](const char* key) -> bool
							{
								lua_pushstring(L, key);
								lua_rawget(L, -2);
								const bool truthy = (lua_toboolean(L, -1) != 0);
								lua_pop(L, 1);
								return truthy;
							};

							if (raw_field_truthy("scripted_target") ||
							    raw_field_truthy("task_target_id") ||
							    raw_field_truthy("force_online") ||
							    raw_field_truthy("rush_to_target") ||
							    raw_field_truthy("disabled"))
								return restore_and_reject();

							// If script explicitly cleared self.common = false, respect it
							lua_pushstring(L, "common");
							lua_rawget(L, -2);
							const bool explicitly_non_common = lua_isboolean(L, -1) && !lua_toboolean(L, -1);
							lua_pop(L, 1);
							if (explicitly_non_common)
								return restore_and_reject();
						}
					}
				}
			}
		}
		lua_settop(L, top);
	}

	return true;
}

bool CALifeWorldEngine::can_squad_react_autonomously(const CSE_ALifeOnlineOfflineGroup* group) const
{
	if (!g_alife_overhaul || !g_alife_event_bus || !group || group->m_bOnline)
		return false;
	if (!group->can_switch_online() || !group->can_switch_offline())
		return false;

	{
		xrCriticalSectionGuard guard(m_lock);
		auto it = m_autonomy_override.find(group->ID);
		if (it != m_autonomy_override.end() && !it->second)
			return false;
	}

	if (!is_squad_eligible_for_world_engine(group))
		return false;

	const auto& members = group->squad_members();
	for (const auto& kv : members)
	{
		const CSE_ALifeMonsterAbstract* m = kv.second;
		if (!m || !m->g_Alive())
			continue;
		if (!m->can_switch_online() || !m->can_switch_offline())
			return false;
	}

	return true;
}

void CALifeWorldEngine::cancel_squad_diversion(ALife::_OBJECT_ID group_id)
{
	if (group_id == ALife::INVALID_OBJECT_ID)
		return;
	const ALife::_TIME_ID now = current_game_time();
	xrCriticalSectionGuard guard(m_lock);
	auto it = m_squad_diversions.find(group_id);
	if (it != m_squad_diversions.end())
	{
		it->second.expires_game_time = 0;
		it->second.cooldown_until_game_time = now + kDiversionCooldownMs;
	}
}

bool CALifeWorldEngine::update_squad_event_diversion(CSE_ALifeOnlineOfflineGroup* group,
                                                     GameGraph::_GRAPH_ID& out_gv,
                                                     u32& out_lvid,
                                                     Fvector& out_pos)
{
	if (!can_squad_react_autonomously(group))
		return false;

	const CGameGraph* gg = ai().get_game_graph();
	if (!gg || !gg->valid_vertex_id(group->m_tGraphID))
		return false;

	if (!m_alife || !m_alife->initialized() || !m_alife->graph().level_exists())
		return false;
	const u8 squad_level = gg->vertex(group->m_tGraphID)->level_id();
	if (squad_level != m_alife->graph().level().level_id())
		return false;

	const ALife::_TIME_ID now = current_game_time();

	// 1. Check existing active diversion or cooldown
	{
		xrCriticalSectionGuard guard(m_lock);
		auto it = m_squad_diversions.find(group->ID);
		if (it != m_squad_diversions.end())
		{
			auto& div = it->second;
			if (div.expires_game_time > now &&
			    is_vertex_allowed_for_group(gg, group, div.target_graph_id) &&
			    gg->vertex(div.target_graph_id)->level_id() == squad_level)
			{
				if (group->m_tGraphID == div.target_graph_id)
				{
					div.expires_game_time = 0;
					div.cooldown_until_game_time = now + kDiversionCooldownMs;
					return false;
				}
				out_gv = div.target_graph_id;
				out_lvid = div.target_level_vertex_id;
				out_pos = div.target_position;
				return true;
			}
			if (div.cooldown_until_game_time > now)
				return false;
		}
	}

	// Only roaming/en-route squads divert; squads already stationed at their smart terrain stay on duty
	if (group->brain().movement().detail().completed())
		return false;

	const CSE_ALifeMonsterAbstract* leader = (*group->squad_members().begin()).second;
	if (!leader)
		return false;

	const bool is_human = (smart_cast<const CSE_ALifeHumanAbstract*>(leader) != nullptr);
	const s16 squad_comm = get_server_community(leader);
	const float squad_power = evaluate_squad_power(group);
	const Fvector squad_pos = group->o_Position;

	xr_vector<ALifeWorld::SWorldEvent> recent;
	{
		xrCriticalSectionGuard guard(m_lock);
		for (const auto& ev : m_events)
		{
			if (ev.level_id != squad_level)
				continue;
			if (now < ev.game_time || (now - ev.game_time) > kEventMaxAgeGameMs)
				continue;
			recent.push_back(ev);
		}
	}
	if (recent.empty())
		return false;

	GameGraph::_GRAPH_ID best_target_gv = GameGraph::_GRAPH_ID(-1);
	bool best_reinforce = false;
	bool best_scavenge = false;
	float best_priority = 0.f;
	bool want_replan = false;

	for (const auto& ev : recent)
	{
		if (!is_vertex_allowed_for_group(gg, group, ev.graph_id) || ev.graph_id == group->m_tGraphID)
			continue;

		const float dist = squad_pos.distance_to(ev.position);
		if (dist > ev.hearing_range || dist < 35.f || dist > 280.f)
			continue;

		const ALife::_TIME_ID age_ms = now - ev.game_time;

		if (is_human)
		{
			const bool allied_event = (ev.actor_community >= 0 && are_communities_allied(squad_comm, ev.actor_community));
			if (allied_event &&
			    (ev.type == ALifeWorld::eEventDistress || ev.type == ALifeWorld::eEventDeath || ev.type == ALifeWorld::eEventGunfire) &&
			    age_ms <= 90ull * 1000ull &&
			    squad_power >= 38.f)
			{
				const float prio = ev.intensity * (1.f - dist / 300.f) * (ev.type == ALifeWorld::eEventDistress ? 1.5f : 1.0f);
				if (prio > best_priority)
				{
					best_priority = prio;
					best_target_gv = ev.graph_id;
					best_reinforce = true;
					best_scavenge = false;
				}
			}
			else if ((ev.type == ALifeWorld::eEventGunfire || ev.type == ALifeWorld::eEventExplosion) &&
			         age_ms <= 45ull * 1000ull &&
			         squad_power < 38.f)
			{
				want_replan = true;
			}
		}
		else
		{
			if (ev.type == ALifeWorld::eEventDeath && age_ms >= 15ull * 1000ull && age_ms <= 180ull * 1000ull)
			{
				const float active_gunfire = get_vertex_combat_heat(ev.graph_id);
				if (active_gunfire < 1.2f)
				{
					const float prio = (1.f - dist / 260.f) * 0.9f;
					if (prio > best_priority)
					{
						best_priority = prio;
						best_target_gv = ev.graph_id;
						best_scavenge = true;
						best_reinforce = false;
					}
				}
			}
		}
	}

	if (want_replan && best_target_gv == GameGraph::_GRAPH_ID(-1))
	{
		bool allow_replan = false;
		{
			xrCriticalSectionGuard guard(m_lock);
			ALife::_TIME_ID& last_replan = m_last_replan_game_time[group->ID];
			if (last_replan == 0 || now < last_replan || (now - last_replan) >= 30ull * 1000ull)
			{
				last_replan = now;
				allow_replan = true;
			}
		}
		if (allow_replan)
			group->brain().movement().detail().replan();
	}

	if (best_target_gv == GameGraph::_GRAPH_ID(-1) || best_priority < 0.25f)
		return false;

	// For tactical human reinforcement, stop 1 accessible graph hop short so they approach cautiously
	GameGraph::_GRAPH_ID approach_gv = best_target_gv;
	if (best_reinforce)
	{
		float best_nb_dist = squad_pos.distance_to(gg->vertex(best_target_gv)->level_point());
		CGameGraph::const_iterator I, E;
		gg->begin(best_target_gv, I, E);
		for (; I != E; ++I)
		{
			const GameGraph::_GRAPH_ID nb = (*I).vertex_id();
			if (gg->vertex(nb)->level_id() != squad_level)
				continue;
			if (!is_vertex_allowed_for_group(gg, group, nb))
				continue;
			const float d = squad_pos.distance_to(gg->vertex(nb)->level_point());
			if (d < best_nb_dist && d > 25.f)
			{
				best_nb_dist = d;
				approach_gv = nb;
			}
		}
	}

	if (!is_vertex_allowed_for_group(gg, group, approach_gv))
		return false;

	const CGameGraph::CVertex* target_v = gg->vertex(approach_gv);
	out_gv = approach_gv;
	out_lvid = target_v->level_vertex_id();
	out_pos = target_v->level_point();

	ALifeWorld::SSquadDiversion div;
	div.target_graph_id = out_gv;
	div.target_level_vertex_id = out_lvid;
	div.target_position = out_pos;
	div.expires_game_time = now + kDiversionDurationMs;
	div.cooldown_until_game_time = div.expires_game_time + kDiversionCooldownMs;
	div.is_reinforce = best_reinforce;
	div.is_scavenge = best_scavenge;

	xrCriticalSectionGuard guard(m_lock);
	m_squad_diversions[group->ID] = div;
	return true;
}

void CALifeWorldEngine::post_online_squad_comms(const CAI_Stalker* sender, const CEntityAlive* enemy)
{
	if (!g_alife_overhaul || !g_alife_squad_comms || !sender || !enemy || !sender->g_Alive() || !enemy->g_Alive())
		return;
	if (sender->getDestroy() || enemy->getDestroy())
		return;

	const u32 now_ms = Device.dwTimeGlobal;
	const s16 comm = static_cast<s16>(sender->Community());

	xrCriticalSectionGuard guard(m_lock);
	for (auto& r : m_comms_relays)
	{
		if (r.sender_team == sender->g_Team() &&
		    r.sender_squad == sender->g_Squad() &&
		    r.enemy_id == enemy->ID() &&
		    static_cast<s32>(r.expires_ms - now_ms) > 0)
		{
			r.enemy_pos = enemy->Position();
			r.expires_ms = now_ms + 8000u;
			return;
		}
	}

	m_comms_relays.erase(
		std::remove_if(m_comms_relays.begin(), m_comms_relays.end(),
			[now_ms](const ALifeWorld::SSquadCommsRelay& r) { return static_cast<s32>(now_ms - r.expires_ms) >= 0; }),
		m_comms_relays.end()
	);
	if (m_comms_relays.size() >= kMaxCommsRelays)
		m_comms_relays.erase(m_comms_relays.begin());

	ALifeWorld::SSquadCommsRelay relay;
	relay.sender_pos = sender->Position();
	relay.enemy_pos = enemy->Position();
	relay.enemy_id = enemy->ID();
	relay.sender_community = comm;
	relay.sender_team = sender->g_Team();
	relay.sender_squad = sender->g_Squad();
	relay.deliver_after_ms = now_ms + 1600u + (now_ms % 900u);
	relay.expires_ms = now_ms + 9000u;
	m_comms_relays.push_back(relay);
}

void CALifeWorldEngine::poll_online_squad_comms(CAI_Stalker* receiver)
{
	if (!g_alife_overhaul || !g_alife_squad_comms || !receiver || !receiver->g_Alive() || receiver->getDestroy())
		return;
	if (receiver->memory().enemy().selected())
		return;

	const u32 now_ms = Device.dwTimeGlobal;
	const s16 recv_comm = static_cast<s16>(receiver->Community());
	const Fvector recv_pos = receiver->Position();
	constexpr float kCommsRangeSqr = 85.f * 85.f;

	ALifeWorld::SSquadCommsRelay matched;
	bool found = false;

	{
		xrCriticalSectionGuard guard(m_lock);
		for (const auto& r : m_comms_relays)
		{
			if (static_cast<s32>(now_ms - r.deliver_after_ms) < 0)
				continue;
			if (static_cast<s32>(now_ms - r.expires_ms) >= 0)
				continue;
			if (r.sender_team == receiver->g_Team() && r.sender_squad == receiver->g_Squad())
				continue;
			if (!are_communities_allied(recv_comm, r.sender_community))
				continue;
			if (recv_pos.distance_to_sqr(r.sender_pos) > kCommsRangeSqr)
				continue;

			matched = r;
			found = true;
			break;
		}
	}

	if (!found || !g_pGameLevel)
		return;

	// Require a still-alive hostile enemy so dead/destroyed targets never cause ghost alerts
	const CEntityAlive* live_enemy = nullptr;
	if (CObject* obj = Level().Objects.net_Find(matched.enemy_id))
	{
		if (!obj->getDestroy())
		{
			const CEntityAlive* ea = smart_cast<const CEntityAlive*>(obj);
			if (ea && ea->g_Alive() && receiver->is_relation_enemy(ea))
				live_enemy = ea;
		}
	}
	if (!live_enemy)
		return;

	receiver->memory().danger().add(CDangerObject(
		live_enemy,
		matched.enemy_pos,
		now_ms,
		CDangerObject::eDangerTypeAttackSound,
		CDangerObject::eDangerPerceiveTypeSound
	));
}

void CALifeWorldEngine::update_main_thread()
{
	if (!g_alife_overhaul || !g_alife_distant_gunfire || Core.ParamsData.test(ECoreParams::nosound) || !::Sound)
	{
		xrCriticalSectionGuard guard(m_lock);
		if (!m_pending_shots.empty())
			m_pending_shots.clear();
		return;
	}

	const u32 now_ms = Device.dwTimeGlobal;
	xr_vector<ALifeWorld::SPendingDistantShot> due;

	{
		xrCriticalSectionGuard guard(m_lock);
		if (m_pending_shots.empty())
			return;
		for (auto it = m_pending_shots.begin(); it != m_pending_shots.end(); )
		{
			if (static_cast<s32>(now_ms - it->play_time_ms) >= 0)
			{
				due.push_back(*it);
				it = m_pending_shots.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	for (const auto& shot : due)
	{
		if (!shot.sound_path.size())
			continue;

		ref_sound& slot = m_distant_sound_pool[m_distant_sound_cursor % kDistantSoundPoolSize];
		++m_distant_sound_cursor;

		if (slot._feedback())
			slot.stop();
		slot.destroy();
		// sg_Undefined (g_type == 0) suppresses AI sound propagation so distant echoes never feed back into AI or the event bus
		slot.create(*shot.sound_path, st_Effect, sg_Undefined);
		if (slot._handle())
		{
			slot.play_at_pos(nullptr, shot.position, 0, 0.f);
			if (slot._feedback())
			{
				slot.set_volume(shot.volume);
				slot.set_range(35.f, 520.f);
			}
		}
	}
}

// ============================================================================
// Pillar 4: Real Gear-Based Combat Power Evaluator, Autonomy & Sidecar I/O
// ============================================================================

u16 CALifeWorldEngine::count_available_ammo(const CSE_ALifeHumanAbstract* human, const CSE_ALifeItemWeapon* weapon) const
{
	if (!human || !weapon || !m_alife || !m_alife->initialized())
		return 0;

	u32 total = weapon->a_elapsed;
	LPCSTR ammo_list = (pSettings && pSettings->section_exist(*weapon->s_name) &&
	                    pSettings->line_exist(*weapon->s_name, "ammo_class"))
		? pSettings->r_string(*weapon->s_name, "ammo_class")
		: nullptr;

	if (!ammo_list || !ammo_list[0])
		return static_cast<u16>(_min<u32>(total, 65535u));

	const CALifeObjectRegistry& objs = m_alife->objects();
	for (ALife::_OBJECT_ID child_id : human->children)
	{
		const CSE_ALifeDynamicObject* child = objs.object(child_id, true);
		if (!child)
			continue;
		const CSE_ALifeItemAmmo* ammo = smart_cast<const CSE_ALifeItemAmmo*>(child);
		if (!ammo || !ammo->s_name.size())
			continue;
		if (csv_contains_exact_token(ammo_list, *ammo->s_name))
			total += ammo->a_elapsed;
	}

	return static_cast<u16>(_min<u32>(total, 65535u));
}

CSE_ALifeItemWeapon* CALifeWorldEngine::find_best_weapon(const CSE_ALifeHumanAbstract* human, u16* out_ammo) const
{
	if (!human || !m_alife || !m_alife->initialized())
		return nullptr;

	CSE_ALifeItemWeapon* best = nullptr;
	float best_score = -1.f;
	u16 best_ammo = 0;

	const CALifeObjectRegistry& objs = m_alife->objects();
	for (ALife::_OBJECT_ID child_id : human->children)
	{
		CSE_ALifeDynamicObject* child = objs.object(child_id, true);
		if (!child)
			continue;
		CSE_ALifeItemWeapon* wpn = smart_cast<CSE_ALifeItemWeapon*>(child);
		if (!wpn || !wpn->s_name.size())
			continue;

		// Exclude knives, binoculars, and non-firearm CSE_ALifeItemWeapon derivatives without ammo_class
		if (!pSettings || !pSettings->section_exist(*wpn->s_name) ||
		    !pSettings->line_exist(*wpn->s_name, "ammo_class"))
			continue;
		LPCSTR ammo_cls = pSettings->r_string(*wpn->s_name, "ammo_class");
		if (!ammo_cls || !ammo_cls[0])
			continue;

		const float hit = extract_weapon_hit_power(*wpn->s_name);
		const float rpm = pSettings->line_exist(*wpn->s_name, "rpm")
			? pSettings->r_float(*wpn->s_name, "rpm")
			: 240.f;
		const float cond = clampr(wpn->m_fCondition, 0.2f, 1.f);
		const u16 ammo = count_available_ammo(human, wpn);
		const float ammo_factor = (ammo > 0) ? 1.f : 0.15f;

		const float score = hit * std::sqrt(clampr(rpm, 30.f, 1200.f) / 100.f) * cond * ammo_factor;
		if (score > best_score)
		{
			best_score = score;
			best = wpn;
			best_ammo = ammo;
		}
	}

	if (out_ammo)
		*out_ammo = best_ammo;
	return best;
}

CSE_ALifeDynamicObject* CALifeWorldEngine::find_best_detector(const CSE_ALifeHumanAbstract* human) const
{
	if (!human || !m_alife || !m_alife->initialized())
		return nullptr;

	CSE_ALifeDynamicObject* best = nullptr;
	u32 best_tier = 0;

	const CALifeObjectRegistry& objs = m_alife->objects();
	for (ALife::_OBJECT_ID child_id : human->children)
	{
		CSE_ALifeDynamicObject* child = objs.object(child_id, true);
		if (!child)
			continue;
		CSE_ALifeItemDetector* det = child->cast_item_detector();
		if (!det)
			continue;
		const u32 tier = det->ef_detector_type() + 1u;
		if (tier > best_tier)
		{
			best_tier = tier;
			best = det;
		}
	}
	return best;
}

float CALifeWorldEngine::compute_entity_power_uncached(const CSE_ALifeDynamicObject* obj) const
{
	if (!obj)
		return 0.f;

	const CSE_ALifeMonsterAbstract* monster = smart_cast<const CSE_ALifeMonsterAbstract*>(obj);
	if (!monster || !monster->g_Alive())
		return 0.f;

	const float hp_factor = clampr(monster->get_health(), 0.1f, 1.f);

	if (const CSE_ALifeHumanAbstract* human = smart_cast<const CSE_ALifeHumanAbstract*>(monster))
	{
		u16 ammo = 0;
		const CSE_ALifeItemWeapon* best_wpn = find_best_weapon(human, &ammo);
		float weapon_score = 10.f;
		if (best_wpn)
		{
			const float hit = extract_weapon_hit_power(*best_wpn->s_name);
			const float rpm = (pSettings && pSettings->section_exist(*best_wpn->s_name) &&
			                   pSettings->line_exist(*best_wpn->s_name, "rpm"))
				? pSettings->r_float(*best_wpn->s_name, "rpm")
				: 240.f;
			const float cond = clampr(best_wpn->m_fCondition, 0.25f, 1.f);
			const float ammo_k = (ammo >= 15) ? 1.0f : (ammo > 0 ? 0.7f : 0.25f);
			weapon_score = clampr(hit * std::sqrt(clampr(rpm, 30.f, 1200.f) / 100.f) * 18.f * cond * ammo_k, 5.f, 65.f);
		}

		float armor_bonus = 1.0f;
		const CALifeObjectRegistry& objs = m_alife->objects();
		for (ALife::_OBJECT_ID child_id : human->children)
		{
			const CSE_ALifeDynamicObject* child = objs.object(child_id, true);
			if (!child)
				continue;
			if (const CSE_ALifeItemCustomOutfit* outfit = smart_cast<const CSE_ALifeItemCustomOutfit*>(child))
			{
				const float fw = (pSettings && pSettings->section_exist(*outfit->s_name) &&
				                  pSettings->line_exist(*outfit->s_name, "fire_wound_protection"))
					? pSettings->r_float(*outfit->s_name, "fire_wound_protection")
					: 0.25f;
				armor_bonus = _max(armor_bonus, 1.f + clampr(fw, 0.f, 1.2f) * clampr(outfit->m_fCondition, 0.25f, 1.f));
			}
		}

		// Read CSE_ALifeTraderAbstract::m_rank directly (avoids ambiguous Rank() & lazy specific_character() mutation)
		const float rank_val = static_cast<float>(_max<int>(0, human->CSE_ALifeTraderAbstract::m_rank));
		const float rank_k = 0.80f + 0.50f * clampr(rank_val / 25000.f, 0.f, 1.f);

		return weapon_score * armor_bonus * rank_k * hp_factor;
	}

	float base_mutant = 12.f + clampr(monster->m_fHitPower, 0.1f, 3.f) * 14.f;
	LPCSTR sec = *monster->s_name;
	if (sec)
	{
		if (strstr(sec, "gigant") || strstr(sec, "pseudogiant"))  base_mutant = 85.f;
		else if (strstr(sec, "chimera"))                          base_mutant = 75.f;
		else if (strstr(sec, "bloodsucker") || strstr(sec, "controller") || strstr(sec, "burer")) base_mutant = 48.f;
		else if (strstr(sec, "pseudodog") || strstr(sec, "psy_dog") || strstr(sec, "snork"))      base_mutant = 28.f;
		else if (strstr(sec, "boar") || strstr(sec, "lurker"))                                    base_mutant = 24.f;
		else if (strstr(sec, "flesh") || strstr(sec, "dog") || strstr(sec, "cat"))                base_mutant = 14.f;
		else if (strstr(sec, "tushkano") || strstr(sec, "rat"))                                   base_mutant = 5.f;
	}
	return base_mutant * hp_factor;
}

float CALifeWorldEngine::evaluate_entity_power(const CSE_ALifeDynamicObject* obj) const
{
	if (!obj)
		return 0.f;

	const ALife::_TIME_ID now = current_game_time();
	{
		xrCriticalSectionGuard guard(m_lock);
		auto it = m_power_cache.find(obj->ID);
		if (it != m_power_cache.end() && now >= it->second.cached_game_time &&
		    (now - it->second.cached_game_time) <= kPowerCacheTtlMs)
		{
			return it->second.power;
		}
	}

	const float computed = compute_entity_power_uncached(obj);
	xrCriticalSectionGuard guard(m_lock);
	m_power_cache[obj->ID] = { computed, now };
	return computed;
}

float CALifeWorldEngine::evaluate_entity_power(ALife::_OBJECT_ID id) const
{
	if (!m_alife || !m_alife->initialized() || id == ALife::INVALID_OBJECT_ID)
		return 0.f;
	return evaluate_entity_power(m_alife->objects().object(id, true));
}

float CALifeWorldEngine::evaluate_squad_power(const CSE_ALifeOnlineOfflineGroup* group) const
{
	if (!group)
		return 0.f;
	float total = 0.f;
	for (const auto& kv : group->squad_members())
		total += evaluate_entity_power(kv.second);
	return total;
}

float CALifeWorldEngine::evaluate_squad_power(ALife::_OBJECT_ID squad_id) const
{
	if (!m_alife || !m_alife->initialized() || squad_id == ALife::INVALID_OBJECT_ID)
		return 0.f;
	const CSE_ALifeOnlineOfflineGroup* grp = smart_cast<const CSE_ALifeOnlineOfflineGroup*>(
		m_alife->objects().object(squad_id, true));
	return evaluate_squad_power(grp);
}

void CALifeWorldEngine::set_squad_autonomy(ALife::_OBJECT_ID squad_id, bool enabled)
{
	if (squad_id == ALife::INVALID_OBJECT_ID)
		return;
	xrCriticalSectionGuard guard(m_lock);
	m_autonomy_override[squad_id] = enabled;
	if (!enabled)
		m_squad_diversions.erase(squad_id);
}

bool CALifeWorldEngine::get_squad_autonomy(ALife::_OBJECT_ID squad_id) const
{
	xrCriticalSectionGuard guard(m_lock);
	auto it = m_autonomy_override.find(squad_id);
	return (it == m_autonomy_override.end()) ? true : it->second;
}

u32 CALifeWorldEngine::get_recent_event_count() const
{
	xrCriticalSectionGuard guard(m_lock);
	return static_cast<u32>(m_events.size());
}

void CALifeWorldEngine::save_sidecar(LPCSTR save_name_with_ext) const
{
	if (!save_name_with_ext || !save_name_with_ext[0])
		return;

	string_path sidecar_path;
	make_sidecar_path(save_name_with_ext, sidecar_path);

	if (!g_alife_overhaul || !g_alife_sidecar_save)
	{
		if (FS.exist(sidecar_path))
			FS.file_delete(sidecar_path);
		return;
	}

	const CGameGraph* gg = ai().get_game_graph();
	if (!gg)
		return;

	IWriter* w = FS.w_open(sidecar_path);
	if (!w)
		return;

	const ALife::_TIME_ID now = current_game_time();
	const u32 vertex_count = gg->header().vertex_count();

	// Collect snapshots from m_field_lock and m_lock sequentially (never nested)
	xr_vector<std::pair<u32, ALifeWorld::SVertexField>> active_vertices;
	{
		xrSRWLockGuard fguard(m_field_lock, true);
		const u32 field_n = _min<u32>(static_cast<u32>(m_vertex_field.size()), vertex_count);
		for (u32 i = 0; i < field_n; ++i)
		{
			ALifeWorld::SVertexField copy = m_vertex_field[i];
			decay_vertex_locked(copy, now);
			if (!copy.is_empty())
				active_vertices.emplace_back(i, copy);
		}
	}

	xr_vector<std::pair<ALife::_OBJECT_ID, ALifeWorld::STacticalMemory>> active_mems;
	xr_vector<std::pair<ALife::_OBJECT_ID, bool>> autonomy_list;
	{
		xrCriticalSectionGuard guard(m_lock);
		for (const auto& kv : m_entity_memory)
		{
			if (now >= kv.second.recorded_game_time && (now - kv.second.recorded_game_time) <= kTacticalMemoryWindowMs)
				active_mems.emplace_back(kv.first, kv.second);
		}
		autonomy_list.reserve(m_autonomy_override.size());
		for (const auto& kv : m_autonomy_override)
		{
			if (!m_alife || !m_alife->initialized() || m_alife->objects().object(kv.first, true) != nullptr)
				autonomy_list.emplace_back(kv.first, kv.second);
		}
	}

	w->w_u32(kSidecarMagic);
	w->w_u32(kSidecarVersion);
	w->w_u32(vertex_count);
	w->w_u64(now);

	w->w_u32(static_cast<u32>(active_vertices.size()));
	for (const auto& kv : active_vertices)
	{
		w->w_u32(kv.first);
		w->w_float(kv.second.combat_heat);
		w->w_float(kv.second.stalker_death_heat);
		w->w_float(kv.second.mutant_death_heat);
		w->w_float(kv.second.corpse_scent);
		w->w_u8(kv.second.last_killer_kind);
		w->w_s16(kv.second.last_victim_community);
		w->w_u64(kv.second.last_update_time);
	}

	w->w_u32(static_cast<u32>(active_mems.size()));
	for (const auto& kv : active_mems)
	{
		w->w_u32(kv.first);
		w->w_fvector3(kv.second.last_threat_pos);
		w->w_u32(kv.second.last_enemy_id);
		w->w_float(kv.second.threat_level);
		w->w_u8(kv.second.level_id);
		w->w_u8(kv.second.in_combat ? 1 : 0);
		w->w_u8(kv.second.wounded ? 1 : 0);
		w->w_u64(kv.second.recorded_game_time);
	}

	w->w_u32(static_cast<u32>(autonomy_list.size()));
	for (const auto& kv : autonomy_list)
	{
		w->w_u32(kv.first);
		w->w_u8(kv.second ? 1 : 0);
	}

	FS.w_close(w);
}

void CALifeWorldEngine::load_sidecar(LPCSTR save_name_with_ext)
{
	if (!g_alife_overhaul || !g_alife_sidecar_save || !save_name_with_ext || !save_name_with_ext[0])
		return;
	const CGameGraph* gg = ai().get_game_graph();
	if (!gg)
		return;

	string_path sidecar_path;
	make_sidecar_path(save_name_with_ext, sidecar_path);
	if (!FS.exist(sidecar_path))
		return;

	IReader* r = FS.r_open(sidecar_path);
	if (!r)
		return;

	auto close_reader = [&]() { FS.r_close(r); };

	if (r->elapsed() < static_cast<int>(3 * sizeof(u32) + sizeof(u64)))
	{
		close_reader();
		return;
	}

	const u32 magic = r->r_u32();
	const u32 version = r->r_u32();
	const u32 saved_vertex_count = r->r_u32();
	const ALife::_TIME_ID saved_time = r->r_u64();

	const ALife::_TIME_ID cur_time = current_game_time();
	const ALife::_TIME_ID time_diff = (cur_time >= saved_time) ? (cur_time - saved_time) : (saved_time - cur_time);

	if (magic != kSidecarMagic || version != kSidecarVersion ||
	    saved_vertex_count != gg->header().vertex_count() ||
	    (cur_time != 0 && time_diff > 10000ull))
	{
		Msg("~ [NextRay A-Life] Skipping incompatible or stale sidecar '%s' (starting fresh field)", sidecar_path);
		close_reader();
		return;
	}

	auto sanitize_heat = [](float v) -> float { return _valid(v) ? clampr(v, 0.f, 10.f) : 0.f; };
	auto abort_truncated = [&](const char* section_name)
	{
		Msg("! [NextRay A-Life] Truncated sidecar '%s' in %s table; clearing partial state", sidecar_path, section_name);
		{
			xrSRWLockGuard fguard(m_field_lock);
			std::fill(m_vertex_field.begin(), m_vertex_field.end(), ALifeWorld::SVertexField{});
		}
		m_has_active_heat.store(false, std::memory_order_release);
		{
			xrCriticalSectionGuard guard(m_lock);
			m_entity_memory.clear();
			m_autonomy_override.clear();
		}
		close_reader();
	};

	bool loaded_any_heat = false;
	const char* truncated_section = nullptr;
	{
		xrSRWLockGuard fguard(m_field_lock);
		ensure_field_sized_locked();
		std::fill(m_vertex_field.begin(), m_vertex_field.end(), ALifeWorld::SVertexField{});

		if (r->elapsed() < static_cast<int>(sizeof(u32)))
		{
			truncated_section = "vertex_count";
		}
		else
		{
			const u32 v_count = r->r_u32();
			const u64 entry_bytes = u64(sizeof(u32) + 4 * sizeof(float) + sizeof(u8) + sizeof(s16) + sizeof(u64));
			const u64 remaining = r->elapsed() > 0 ? static_cast<u64>(r->elapsed()) : 0ull;
			if (static_cast<u64>(v_count) > remaining / entry_bytes)
			{
				truncated_section = "vertex_field";
			}
			else
			{
				for (u32 i = 0; i < v_count; ++i)
				{
					const u32 vid = r->r_u32();
					ALifeWorld::SVertexField f;
					f.combat_heat           = sanitize_heat(r->r_float());
					f.stalker_death_heat    = sanitize_heat(r->r_float());
					f.mutant_death_heat     = sanitize_heat(r->r_float());
					f.corpse_scent          = sanitize_heat(r->r_float());
					f.last_killer_kind      = r->r_u8();
					f.last_victim_community = r->r_s16();
					f.last_update_time      = r->r_u64();
					if (vid < m_vertex_field.size() && !f.is_empty())
					{
						m_vertex_field[vid] = f;
						loaded_any_heat = true;
					}
				}
			}
		}
	}
	if (truncated_section)
	{
		abort_truncated(truncated_section);
		return;
	}
	m_has_active_heat.store(loaded_any_heat, std::memory_order_release);

	{
		xrCriticalSectionGuard guard(m_lock);
		m_entity_memory.clear();
		m_autonomy_override.clear();

		if (r->elapsed() < static_cast<int>(sizeof(u32)))
		{
			truncated_section = "memory_count";
		}
		else
		{
			const u32 m_count = r->r_u32();
			const u64 mem_bytes = u64(sizeof(u32) + sizeof(Fvector) + sizeof(u32) + sizeof(float) + 3 * sizeof(u8) + sizeof(u64));
			const u64 remaining = r->elapsed() > 0 ? static_cast<u64>(r->elapsed()) : 0ull;
			if (static_cast<u64>(m_count) > remaining / mem_bytes)
			{
				truncated_section = "tactical_memory";
			}
			else
			{
				for (u32 i = 0; i < m_count; ++i)
				{
					const ALife::_OBJECT_ID oid = r->r_u32();
					ALifeWorld::STacticalMemory mem;
					r->r_fvector3(mem.last_threat_pos);
					mem.last_enemy_id      = r->r_u32();
					mem.threat_level       = sanitize_heat(r->r_float());
					mem.level_id           = r->r_u8();
					mem.in_combat          = (r->r_u8() != 0);
					mem.wounded            = (r->r_u8() != 0);
					mem.recorded_game_time = r->r_u64();
					mem.recorded_real_ms   = Device.dwTimeGlobal;
					if (_valid(mem.last_threat_pos) && mem.threat_level > 0.f)
						m_entity_memory[oid] = mem;
				}
			}
		}

		if (!truncated_section)
		{
			if (r->elapsed() < static_cast<int>(sizeof(u32)))
			{
				truncated_section = "autonomy_count";
			}
			else
			{
				const u32 a_count = r->r_u32();
				const u64 a_bytes = u64(sizeof(u32) + sizeof(u8));
				const u64 remaining = r->elapsed() > 0 ? static_cast<u64>(r->elapsed()) : 0ull;
				if (static_cast<u64>(a_count) > remaining / a_bytes)
				{
					truncated_section = "autonomy_override";
				}
				else
				{
					for (u32 i = 0; i < a_count; ++i)
					{
						const ALife::_OBJECT_ID sid = r->r_u32();
						const bool enabled = (r->r_u8() != 0);
						m_autonomy_override[sid] = enabled;
					}
				}
			}
		}
	}

	if (truncated_section)
	{
		abort_truncated(truncated_section);
		return;
	}

	close_reader();
}

float alife_world_evaluate_edge_penalty(GameGraph::_GRAPH_ID to_gv, float base_dist,
                                        float danger_weight, float combat_weight,
                                        s16 community_index, bool is_mutant)
{
	if (!g_alife_overhaul || !g_alife_danger_routing)
		return 0.f;
	const CALifeSimulator* sim = ai().get_alife();
	if (!sim)
		return 0.f;
	const CALifeWorldEngine* we = sim->get_world_engine();
	if (!we)
		return 0.f;

	ALifeWorld::SRoutingProfile prof;
	prof.danger_weight = danger_weight;
	prof.combat_weight = combat_weight;
	prof.community_index = community_index;
	prof.is_mutant = is_mutant;
	return we->evaluate_graph_edge_penalty(to_gv, base_dist, prof);
}
