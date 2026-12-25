////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_world_engine.h
//	Created 	: 24.12.2026
//	Author		: NextRay-Engine
//	Description : NextRay A-Life World Engine (continuity, danger field,
//                event bus, distant acoustics, squad comms, gear evaluator)
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "alife_space.h"
#include "game_graph_space.h"
#include "../xrCore/xrSyncronize.h"
#include <atomic>

class CALifeSimulatorBase;
class CSE_ALifeDynamicObject;
class CSE_ALifeMonsterAbstract;
class CSE_ALifeHumanAbstract;
class CSE_ALifeOnlineOfflineGroup;
class CSE_ALifeCreatureAbstract;
class CSE_ALifeItemWeapon;
class CCustomMonster;
class CAI_Stalker;
class CBaseMonster;
class CEntityAlive;
class CObject;

// Runtime cvars (all registered in console_commands.cpp)
extern BOOL g_alife_overhaul;
extern BOOL g_alife_continuous_move;
extern BOOL g_alife_formation_spawn;
extern BOOL g_alife_memory_persist;
extern BOOL g_alife_danger_routing;
extern BOOL g_alife_event_bus;
extern BOOL g_alife_distant_gunfire;
extern BOOL g_alife_squad_comms;
extern BOOL g_alife_sidecar_save;

namespace ALifeWorld
{
	enum EWorldEventType : u8
	{
		eEventNone = 0,
		eEventGunfire = 1,
		eEventExplosion = 2,
		eEventDeath = 3,
		eEventDistress = 4
	};

	enum EKillerKind : u8
	{
		eKillerNone = 0,
		eKillerHuman = 1,
		eKillerMutant = 2,
		eKillerAnomaly = 3
	};

	struct SVertexField
	{
		float combat_heat = 0.f;
		float stalker_death_heat = 0.f;
		float mutant_death_heat = 0.f;
		float corpse_scent = 0.f;
		u8 last_killer_kind = eKillerNone;
		s16 last_victim_community = -1;
		ALife::_TIME_ID last_update_time = 0;

		bool is_empty() const
		{
			return combat_heat < 1e-3f &&
			       stalker_death_heat < 1e-3f &&
			       mutant_death_heat < 1e-3f &&
			       corpse_scent < 1e-3f;
		}
	};

	struct SWorldEvent
	{
		EWorldEventType type = eEventNone;
		EKillerKind killer_kind = eKillerNone;
		GameGraph::_GRAPH_ID graph_id = GameGraph::_GRAPH_ID(-1);
		u8 level_id = u8(-1);
		Fvector position = {0.f, 0.f, 0.f};
		float intensity = 0.f;       // 0..2 scale
		float hearing_range = 0.f;   // meters
		s16 actor_community = -1;    // community of shooter/victim/distressed stalker
		ALife::_OBJECT_ID source_id = ALife::INVALID_OBJECT_ID;
		ALife::_TIME_ID game_time = 0;
		u32 real_time_ms = 0;
	};

	struct STacticalMemory
	{
		Fvector last_threat_pos = {0.f, 0.f, 0.f};
		ALife::_OBJECT_ID last_enemy_id = ALife::INVALID_OBJECT_ID;
		float threat_level = 0.f;
		u8 level_id = u8(-1);
		bool in_combat = false;
		bool wounded = false;
		ALife::_TIME_ID recorded_game_time = 0;
		u32 recorded_real_ms = 0;
	};

	struct SSquadFormationSnapshot
	{
		struct SMemberOffset
		{
			ALife::_OBJECT_ID id = ALife::INVALID_OBJECT_ID;
			Fvector offset = {0.f, 0.f, 0.f};
		};
		xr_vector<SMemberOffset> members;
		Fvector forward_dir = {0.f, 0.f, 1.f};
		ALife::_TIME_ID recorded_game_time = 0;
	};

	struct SSquadDiversion
	{
		GameGraph::_GRAPH_ID target_graph_id = GameGraph::_GRAPH_ID(-1);
		u32 target_level_vertex_id = u32(-1);
		Fvector target_position = {0.f, 0.f, 0.f};
		ALife::_TIME_ID expires_game_time = 0;
		ALife::_TIME_ID cooldown_until_game_time = 0;
		bool is_scavenge = false;
		bool is_reinforce = false;
	};

	struct SSquadCommsRelay
	{
		Fvector sender_pos = {0.f, 0.f, 0.f};
		Fvector enemy_pos = {0.f, 0.f, 0.f};
		ALife::_OBJECT_ID enemy_id = ALife::INVALID_OBJECT_ID;
		s16 sender_community = -1;
		int sender_team = -1;
		int sender_squad = -1;
		u32 deliver_after_ms = 0;
		u32 expires_ms = 0;
	};

	struct SPendingDistantShot
	{
		Fvector position = {0.f, 0.f, 0.f};
		shared_str sound_path;
		float volume = 0.45f;
		u32 play_time_ms = 0;
	};

	struct SRoutingProfile
	{
		float danger_weight = 0.f;
		float combat_weight = 0.f;
		s16 community_index = -1;
		bool is_mutant = false;
	};

	struct SPowerCacheEntry
	{
		float power = 10.f;
		ALife::_TIME_ID cached_game_time = 0;
	};
}

class CALifeWorldEngine
{
public:
	static constexpr u32 kMaxWorldEvents = 64;
	static constexpr u32 kMaxCommsRelays = 32;
	static constexpr u32 kMaxPendingShots = 24;
	static constexpr u32 kDistantSoundPoolSize = 8;

private:
	const CALifeSimulatorBase* m_alife = nullptr;
	mutable xrCriticalSection m_lock;
	mutable xrSRWLock m_field_lock;
	std::atomic<bool> m_has_active_heat{false};

	// Pillar 1: Continuity, formation snapshots, tactical memory, combat lock
	xr_unordered_flat_map<ALife::_OBJECT_ID, ALifeWorld::STacticalMemory> m_entity_memory;
	xr_unordered_flat_map<ALife::_OBJECT_ID, ALifeWorld::STacticalMemory> m_squad_memory;
	xr_unordered_flat_map<ALife::_OBJECT_ID, ALifeWorld::SSquadFormationSnapshot> m_formation_snapshots;
	xr_unordered_flat_map<ALife::_OBJECT_ID, u32> m_combat_lock_until_ms;

	// Pillar 2: Per-game-vertex danger/activity/scent field (guarded exclusively by m_field_lock)
	xr_vector<ALifeWorld::SVertexField> m_vertex_field;
	xr_unordered_flat_map<u32, u32> m_last_gunfire_vertex_ms; // rate limit per vertex (guarded by m_lock)
	xr_unordered_flat_map<ALife::_OBJECT_ID, u32> m_last_distress_ms; // rate limit per distress source (guarded by m_lock)

	// Pillar 3: Event bus, roaming diversions, online squad comms, distant gunfire
	xr_vector<ALifeWorld::SWorldEvent> m_events;
	xr_unordered_flat_map<ALife::_OBJECT_ID, ALifeWorld::SSquadDiversion> m_squad_diversions;
	xr_unordered_flat_map<ALife::_OBJECT_ID, ALife::_TIME_ID> m_last_replan_game_time;
	xr_vector<ALifeWorld::SSquadCommsRelay> m_comms_relays;
	xr_vector<ALifeWorld::SPendingDistantShot> m_pending_shots;
	u32 m_last_distant_burst_ms = 0;
	ref_sound m_distant_sound_pool[kDistantSoundPoolSize];
	u32 m_distant_sound_cursor = 0;

	// Pillar 4: Gear combat power cache + per-squad autonomy opt-out
	mutable xr_unordered_flat_map<ALife::_OBJECT_ID, ALifeWorld::SPowerCacheEntry> m_power_cache;
	xr_unordered_flat_map<ALife::_OBJECT_ID, bool> m_autonomy_override;

private:
	void ensure_field_sized_locked();
	void decay_vertex_locked(ALifeWorld::SVertexField& f, ALife::_TIME_ID now) const;
	void add_vertex_heat(GameGraph::_GRAPH_ID gv, float combat, float stalker_death, float mutant_death,
	                     float corpse, ALifeWorld::EKillerKind killer_kind, s16 victim_community,
	                     ALife::_TIME_ID now, bool bleed_neighbors);
	void push_event_locked(const ALifeWorld::SWorldEvent& ev);
	ALife::_TIME_ID current_game_time() const;
	float compute_entity_power_uncached(const CSE_ALifeDynamicObject* obj) const;
	static bool resolve_weapon_distant_sound(LPCSTR weapon_section, string_path& out_sound);
	static bool is_nocturnal_mutant_section(LPCSTR section);
	bool is_squad_eligible_for_world_engine(const CSE_ALifeOnlineOfflineGroup* group) const;

public:
	explicit CALifeWorldEngine(const CALifeSimulatorBase* alife);
	~CALifeWorldEngine();

	void on_game_graph_ready();
	void clear();
	void on_object_unregistered(ALife::_OBJECT_ID id);

	// --- Pillar 1: Continuity, Formation Spawn & Combat Lock ---
	void record_squad_offline(CSE_ALifeOnlineOfflineGroup* group, const Fvector& forward_dir);
	void apply_squad_formation_online(CSE_ALifeOnlineOfflineGroup* group, const Fvector& travel_dir);

	void record_online_tactical_state(CCustomMonster* monster, ALife::_OBJECT_ID squad_id);
	void apply_online_tactical_memory(CCustomMonster* monster, ALife::_OBJECT_ID squad_id);

	void touch_combat_lock(ALife::_OBJECT_ID entity_or_squad_id, u32 duration_ms = 12000u);
	bool is_combat_locked(ALife::_OBJECT_ID entity_or_squad_id) const;

	// --- Pillar 2: Zone World Field & Danger-Weighted Routing ---
	float get_vertex_danger(GameGraph::_GRAPH_ID gv) const;
	float get_vertex_combat_heat(GameGraph::_GRAPH_ID gv) const;
	float get_vertex_corpse_scent(GameGraph::_GRAPH_ID gv) const;
	void add_vertex_danger(GameGraph::_GRAPH_ID gv, float amount, bool is_mutant);

	float evaluate_graph_edge_penalty(GameGraph::_GRAPH_ID to_gv, float base_dist,
	                                  const ALifeWorld::SRoutingProfile& profile) const;
	ALifeWorld::SRoutingProfile build_routing_profile(const CSE_ALifeDynamicObject* obj) const;
	float compute_offline_speed_multiplier(const CSE_ALifeDynamicObject* obj) const;

	// --- Pillar 3: Event Bus, Offline Reactions, Distant Gunfire & Squad Comms ---
	void on_sound_event(CObject* who, int sound_type, const Fvector& position, float range, float volume);
	void on_entity_death(CSE_Abstract* killed, CSE_Abstract* killer);
	void on_entity_distress(const CCustomMonster* monster, ALife::_OBJECT_ID squad_id);

	bool can_squad_react_autonomously(const CSE_ALifeOnlineOfflineGroup* group) const;
	bool update_squad_event_diversion(CSE_ALifeOnlineOfflineGroup* group,
	                                  GameGraph::_GRAPH_ID& out_gv,
	                                  u32& out_lvid,
	                                  Fvector& out_pos);
	void cancel_squad_diversion(ALife::_OBJECT_ID group_id);

	void post_online_squad_comms(const CAI_Stalker* sender, const CEntityAlive* enemy);
	void poll_online_squad_comms(CAI_Stalker* receiver);

	// Called on the main thread from CLevel::OnFrame()
	void update_main_thread();

	// --- Pillar 4: Gear-Based Combat Power, Autonomy & Sidecar Persistence ---
	float evaluate_entity_power(ALife::_OBJECT_ID id) const;
	float evaluate_entity_power(const CSE_ALifeDynamicObject* obj) const;
	float evaluate_squad_power(const CSE_ALifeOnlineOfflineGroup* group) const;
	float evaluate_squad_power(ALife::_OBJECT_ID squad_id) const;
	CSE_ALifeItemWeapon* find_best_weapon(const CSE_ALifeHumanAbstract* human, u16* out_ammo = nullptr) const;
	CSE_ALifeDynamicObject* find_best_detector(const CSE_ALifeHumanAbstract* human) const;
	u16 count_available_ammo(const CSE_ALifeHumanAbstract* human, const CSE_ALifeItemWeapon* weapon) const;

	void set_squad_autonomy(ALife::_OBJECT_ID squad_id, bool enabled);
	bool get_squad_autonomy(ALife::_OBJECT_ID squad_id) const;
	u32 get_recent_event_count() const;

	void save_sidecar(LPCSTR save_name_with_ext) const;
	void load_sidecar(LPCSTR save_name_with_ext);
};
