////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_stalker.cpp
//	Created 	: 25.02.2003
//  Modified 	: 25.02.2003
//	Author		: Dmitriy Iassenev
//	Description : AI Behaviour for monster "Stalker"
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "ai_stalker.h"
#include "../ai_monsters_misc.h"
#include "../../weapon.h"
#include "../../hit.h"
#include "../../phdestroyable.h"
#include "../../CharacterPhysicsSupport.h"
#include "../../script_entity_action.h"
#include "../../game_level_cross_table.h"
#include "../../game_graph.h"
#include "../../inventory.h"
#include "../../artefact.h"
#include "../../phmovementcontrol.h"
#include "../../../xrServerEntities/xrserver_objects_alife_monsters.h"
#include "../../cover_evaluators.h"
#include "../../xrserver.h"
#include "../../xr_level_controller.h"
#include "../../../Include/xrRender/Kinematics.h"
#include "../../../xrServerEntities/character_info.h"
#include "../../actor.h"
#include "../../relation_registry.h"
#include "../../stalker_animation_manager.h"
#include "../../stalker_planner.h"
#include "../../script_game_object.h"
#include "../../detail_path_manager.h"
#include "../../agent_manager.h"
#include "../../agent_corpse_manager.h"
#include "../../object_handler_planner.h"
#include "../../object_handler_space.h"
#include "../../memory_manager.h"
#include "../../sight_manager.h"
#include "../../ai_object_location.h"
#include "../../stalker_movement_manager_smart_cover.h"
#include "../../entitycondition.h"
#include "../../../xrServerEntities/script_engine.h"
#include "ai_stalker_impl.h"
#include "../../sound_player.h"
#include "../../stalker_sound_data.h"
#include "../../stalker_sound_data_visitor.h"
#include "ai_stalker_space.h"
#include "../../mt_config.h"
#include "../../effectorshot.h"
#include "../../visual_memory_manager.h"
#include "../../enemy_manager.h"
#include "../../../xrServerEntities/alife_human_brain.h"
#include "profiler.h"
#include "../../BoneProtections.h"
#include "../../stalker_animation_names.h"
#include "../../stalker_decision_space.h"
#include "../../agent_member_manager.h"
#include "../../location_manager.h"
#include "smart_cover_animation_selector.h"
#include "smart_cover_animation_planner.h"
#include "smart_cover_planner_target_selector.h"
#include "../../../xrEngine/CameraBase.h"
#include "../../alife_simulator.h"
#include "../../alife_object_registry.h"
#include "../../alife_world_engine.h"

#ifdef DEBUG
#	include "../../level.h"
#	include "../../map_location.h"
#	include "../../map_manager.h"
#endif // DEBUG

using namespace StalkerSpace;

extern int g_AI_inactive_time;

// Console cvar g_ai_unlimited_ammo gates the stalker infinite-ammo path. Default 1 = vanilla.
int g_ai_unlimited_ammo = 1;

CAI_Stalker::CAI_Stalker() :
	m_sniper_update_rate(false),
	m_sniper_fire_mode(false),
	m_aim_min_speed(-1.f),
	m_aim_min_angle(-1.f),
	m_aim_max_angle(-1.f),
	m_aim_predict_time(-1.f),
	m_fire_queue_size_k(-1.f),
	m_fire_queue_interval_k(-1.f),
	m_take_items_enabled(true),
	m_death_sound_enabled(true),
	m_movement_hold(false)
{
	m_pPhysics_support = NULL;
	m_animation_manager = NULL;
	m_brain = NULL;
	m_sight_manager = NULL;
	m_weapon_shot_effector = NULL;
	m_sound_user_data_visitor = 0;
	m_movement_manager = 0;
	m_group_behaviour = true;
	m_boneHitProtection = NULL;
	m_power_fx_factor = flt_max;
	m_wounded = false;
#ifdef DEBUG
	m_debug_planner					= 0;
	m_dbg_hud_draw					= false;
#endif // DEBUG
	m_registered_in_combat_on_migration = false;

	m_anomaly_detect_start_time = 0;
	m_anomaly_detect_suppress_until = 0;

	// LookAtActor feature
	savedOrientation.set(0.f, 0.f, 0.f);
	m_flinch_angles.set(0.f, 0.f, 0.f);
	m_flinch_vel.set(0.f, 0.f, 0.f);
	m_flinch_last_time = 0;
	dTimeFSeen = Device.dwTimeGlobal + 1000;
	dTimeNfSeen = Device.dwTimeGlobal + 1000;

#ifdef HOLDERCUSTOM_NEW
	m_holder = nullptr;
#endif
}

CAI_Stalker::~CAI_Stalker()
{
	xr_delete(m_pPhysics_support);
	xr_delete(m_animation_manager);
	xr_delete(m_brain);
	xr_delete(m_sight_manager);
	xr_delete(m_weapon_shot_effector);
	xr_delete(m_sound_user_data_visitor);
}

void CAI_Stalker::reinit()
{
	CObjectHandler::reinit(this);
	sight().reinit();
	CCustomMonster::reinit();
	animation().reinit();
	//	movement().reinit				();

	//загрузка спецевической звуковой схемы для сталкера согласно m_SpecificCharacter
	sound().sound_prefix(SpecificCharacter().sound_voice_prefix());

#ifdef DEBUG_MEMORY_MANAGER
	size_t								start = 0;
	if (g_bMEMO)
		start						= Memory.mem_usage();
#endif // DEBUG_MEMORY_MANAGER

	LoadSounds(*cNameSect());

#ifdef DEBUG_MEMORY_MANAGER
	if (g_bMEMO)
		Msg					("CAI_Stalker::LoadSounds() : %lld",Memory.mem_usage() - start);
#endif // DEBUG_MEMORY_MANAGER

	m_pPhysics_support->in_Init();

	m_best_item_to_kill = 0;
	m_best_item_value = 0.f;
	m_best_ammo = 0;
	m_best_found_item_to_kill = 0;
	m_best_found_ammo = 0;
	m_item_actuality = false;
	m_sell_info_actuality = false;

	m_ce_close = xr_new<CCoverEvaluatorCloseToEnemy>(&movement().restrictions());
	m_ce_far = xr_new<CCoverEvaluatorFarFromEnemy>(&movement().restrictions());
	m_ce_best = xr_new<CCoverEvaluatorBest>(&movement().restrictions());
	m_ce_angle = xr_new<CCoverEvaluatorAngle>(&movement().restrictions());
	m_ce_safe = xr_new<CCoverEvaluatorSafe>(&movement().restrictions());
	m_ce_ambush = xr_new<CCoverEvaluatorAmbush>(&movement().restrictions());

	m_ce_close->set_inertia(3000);
	m_ce_far->set_inertia(3000);
	m_ce_best->set_inertia(1000);
	m_ce_angle->set_inertia(5000);
	m_ce_safe->set_inertia(1000);
	m_ce_ambush->set_inertia(3000);

	m_can_kill_enemy = false;
	m_can_kill_member = false;
	m_pick_distance = 0.f;
	m_pick_frame_id = 0;

	m_weapon_shot_random_seed = s32(Level().timeServer_Async());

	m_best_cover = 0;
	m_best_cover_actual = false;
	m_best_cover_value = flt_max;

	m_throw_actual = false;
	m_computed_object_position = Fvector().set(flt_max,flt_max,flt_max);
	m_computed_object_direction = Fvector().set(flt_max,flt_max,flt_max);

	m_throw_target_position = Fvector().set(flt_max,flt_max,flt_max);
	m_throw_ignore_object = 0;

	m_throw_position = Fvector().set(flt_max,flt_max,flt_max);
	m_throw_velocity = Fvector().set(flt_max,flt_max,flt_max);

	m_throw_collide_position = Fvector().set(flt_max,flt_max,flt_max);
	m_throw_enabled = false;

	m_last_throw_time = 0;

	m_can_throw_grenades = true;
	m_throw_time_interval = 20000;

	brain().CStalkerPlanner::m_storage.set_property(StalkerDecisionSpace::eWorldPropertyCriticallyWounded, false);

	{
		m_critical_wound_weights.clear();
		//		LPCSTR							weights = pSettings->r_string(cNameSect(),"critical_wound_weights");
		LPCSTR weights = SpecificCharacter().critical_wound_weights();
		string16 temp;
		for (int i = 0, n = _GetItemCount(weights); i < n; ++i)
			m_critical_wound_weights.push_back((float)atof(_GetItem(weights, i, temp)));
	}

	m_update_rotation_on_frame = false;
}

void CAI_Stalker::LoadSounds(LPCSTR section)
{
	LPCSTR head_bone_name = pSettings->r_string(section, "bone_head");
	sound().add(pSettings->r_string(section, "sound_death"), 100, SOUND_TYPE_MONSTER_DYING, 0,
	            u32(eStalkerSoundMaskDie), eStalkerSoundDie, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_anomaly_death"), 100, SOUND_TYPE_MONSTER_DYING, 0,
	            u32(eStalkerSoundMaskDieInAnomaly), eStalkerSoundDieInAnomaly, head_bone_name, 0);
	sound().add(pSettings->r_string(section, "sound_hit"), 100, SOUND_TYPE_MONSTER_INJURING, 1,
	            u32(eStalkerSoundMaskInjuring), eStalkerSoundInjuring, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_friendly_fire"), 100, SOUND_TYPE_MONSTER_INJURING, 1,
	            u32(eStalkerSoundMaskInjuringByFriend), eStalkerSoundInjuringByFriend, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_panic_human"), 100, SOUND_TYPE_MONSTER_TALKING, 2,
	            u32(eStalkerSoundMaskPanicHuman), eStalkerSoundPanicHuman, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_panic_monster"), 100, SOUND_TYPE_MONSTER_TALKING, 2,
	            u32(eStalkerSoundMaskPanicMonster), eStalkerSoundPanicMonster, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_grenade_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 3,
	            u32(eStalkerSoundMaskGrenadeAlarm), eStalkerSoundGrenadeAlarm, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_friendly_grenade_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 3,
	            u32(eStalkerSoundMaskFriendlyGrenadeAlarm), eStalkerSoundFriendlyGrenadeAlarm, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_tolls"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
	            u32(eStalkerSoundMaskTolls), eStalkerSoundTolls, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
	            u32(eStalkerSoundMaskWounded), eStalkerSoundWounded, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_alarm"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskAlarm), eStalkerSoundAlarm, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_attack_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskAttackNoAllies), eStalkerSoundAttackNoAllies, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_attack_allies_single_enemy"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskAttackAlliesSingleEnemy), eStalkerSoundAttackAlliesSingleEnemy, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_attack_allies_several_enemies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskAttackAlliesSeveralEnemies), eStalkerSoundAttackAlliesSeveralEnemies,
	            head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_backup"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskBackup), eStalkerSoundBackup, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_detour"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskDetour), eStalkerSoundDetour, head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_search1_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskSearch1NoAllies), eStalkerSoundSearch1NoAllies, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_search1_with_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskSearch1WithAllies), eStalkerSoundSearch1WithAllies, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_enemy_lost_no_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskEnemyLostNoAllies), eStalkerSoundEnemyLostNoAllies, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_enemy_lost_with_allies"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskEnemyLostWithAllies), eStalkerSoundEnemyLostWithAllies, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_humming"), 100, SOUND_TYPE_MONSTER_TALKING, 6,
	            u32(eStalkerSoundMaskHumming), eStalkerSoundHumming, head_bone_name, 0);
	sound().add(pSettings->r_string(section, "sound_need_backup"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
	            u32(eStalkerSoundMaskNeedBackup), eStalkerSoundNeedBackup, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_running_in_danger"), 100, SOUND_TYPE_MONSTER_TALKING, 6,
	            u32(eStalkerSoundMaskMovingInDanger), eStalkerSoundRunningInDanger, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	//	sound().add						(pSettings->r_string(section,"sound_walking_in_danger"),			100, SOUND_TYPE_MONSTER_TALKING,	6, u32(eStalkerSoundMaskMovingInDanger),			eStalkerSoundWalkingInDanger,			head_bone_name, xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_kill_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskKillWounded), eStalkerSoundKillWounded, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_enemy_critically_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
	            u32(eStalkerSoundMaskEnemyCriticallyWounded), eStalkerSoundEnemyCriticallyWounded, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_enemy_killed_or_wounded"), 100, SOUND_TYPE_MONSTER_TALKING, 4,
	            u32(eStalkerSoundMaskEnemyKilledOrWounded), eStalkerSoundEnemyKilledOrWounded, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
	sound().add(pSettings->r_string(section, "sound_throw_grenade"), 100, SOUND_TYPE_MONSTER_TALKING, 5,
	            u32(eStalkerSoundMaskKillWounded), eStalkerSoundThrowGrenade, head_bone_name,
	            xr_new<CStalkerSoundData>(this));
}

void CAI_Stalker::reload(LPCSTR section)
{
#ifdef DEBUG_MEMORY_MANAGER
	size_t									start = 0;
	if (g_bMEMO)
		start							= Memory.mem_usage();
#endif // DEBUG_MEMORY_MANAGER

	brain().setup(this);

#ifdef DEBUG_MEMORY_MANAGER
	if (g_bMEMO)
		Msg					("brain().setup() : %lld",Memory.mem_usage() - start);
#endif // DEBUG_MEMORY_MANAGER

	CCustomMonster::reload(section);
	if (!already_dead())
		CStepManager::reload(section);

	//	if (!already_dead())
	CObjectHandler::reload(section);

	if (!already_dead())
		sight().reload(section);

	if (!already_dead())
		movement().reload(section);

	m_disp_walk_stand = pSettings->r_float(section, "disp_walk_stand");
	m_disp_walk_crouch = pSettings->r_float(section, "disp_walk_crouch");
	m_disp_run_stand = pSettings->r_float(section, "disp_run_stand");
	m_disp_run_crouch = pSettings->r_float(section, "disp_run_crouch");
	m_disp_stand_stand = pSettings->r_float(section, "disp_stand_stand");
	m_disp_stand_crouch = pSettings->r_float(section, "disp_stand_crouch");
	m_disp_stand_stand_zoom = pSettings->r_float(section, "disp_stand_stand_zoom");
	m_disp_stand_crouch_zoom = pSettings->r_float(section, "disp_stand_crouch_zoom");

	m_can_select_weapon = true;

	LPCSTR queue_sect = pSettings->r_string(*cNameSect(), "fire_queue_section");
	if (xr_strcmp(queue_sect, "") && pSettings->section_exist(queue_sect))
	{
		m_pstl_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_min_queue_size_far", 1);
		m_pstl_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_max_queue_size_far", 1);
		m_pstl_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_min_queue_interval_far",
		                                               1000);
		m_pstl_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_max_queue_interval_far",
		                                               1250);

		m_pstl_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_min_queue_size_medium", 2);
		m_pstl_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_max_queue_size_medium", 4);
		m_pstl_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "pstl_min_queue_interval_medium", 750);
		m_pstl_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "pstl_max_queue_interval_medium", 1000);

		m_pstl_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_min_queue_size_close", 3);
		m_pstl_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_max_queue_size_close", 5);
		m_pstl_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_min_queue_interval_close",
		                                                 500);
		m_pstl_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "pstl_max_queue_interval_close",
		                                                 750);


		m_shtg_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_min_queue_size_far", 1);
		m_shtg_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_max_queue_size_far", 1);
		m_shtg_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_min_queue_interval_far",
		                                               1250);
		m_shtg_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_max_queue_interval_far",
		                                               1500);

		m_shtg_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_min_queue_size_medium", 1);
		m_shtg_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_max_queue_size_medium", 1);
		m_shtg_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "shtg_min_queue_interval_medium", 750);
		m_shtg_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "shtg_max_queue_interval_medium", 1250);

		m_shtg_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_min_queue_size_close", 1);
		m_shtg_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_max_queue_size_close", 1);
		m_shtg_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_min_queue_interval_close",
		                                                 500);
		m_shtg_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "shtg_max_queue_interval_close",
		                                                 1000);


		m_snp_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_min_queue_size_far", 1);
		m_snp_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_max_queue_size_far", 1);
		m_snp_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_min_queue_interval_far", 3000);
		m_snp_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_max_queue_interval_far", 4000);

		m_snp_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_min_queue_size_medium", 1);
		m_snp_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_max_queue_size_medium", 1);
		m_snp_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_min_queue_interval_medium",
		                                                 3000);
		m_snp_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_max_queue_interval_medium",
		                                                 4000);

		m_snp_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_min_queue_size_close", 1);
		m_snp_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_max_queue_size_close", 1);
		m_snp_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_min_queue_interval_close",
		                                                3000);
		m_snp_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "snp_max_queue_interval_close",
		                                                4000);

		m_mchg_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_min_queue_size_far", 1);
		m_mchg_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_max_queue_size_far", 6);
		m_mchg_min_queue_interval_far =
			READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_min_queue_interval_far", 500);
		m_mchg_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_max_queue_interval_far",
		                                               1000);

		m_mchg_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_min_queue_size_medium", 4);
		m_mchg_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_max_queue_size_medium", 6);
		m_mchg_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "mchg_min_queue_interval_medium", 500);
		m_mchg_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "mchg_max_queue_interval_medium", 750);

		m_mchg_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_min_queue_size_close", 4);
		m_mchg_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_max_queue_size_close", 10);
		m_mchg_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_min_queue_interval_close",
		                                                 300);
		m_mchg_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "mchg_max_queue_interval_close",
		                                                 500);


		m_auto_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_min_queue_size_far", 1);
		m_auto_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_max_queue_size_far", 6);
		m_auto_min_queue_interval_far =
			READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_min_queue_interval_far", 500);
		m_auto_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_max_queue_interval_far",
		                                               1000);

		m_auto_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_min_queue_size_medium", 4);
		m_auto_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_max_queue_size_medium", 6);
		m_auto_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "auto_min_queue_interval_medium", 500);
		m_auto_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, queue_sect,
		                                                  "auto_max_queue_interval_medium", 750);

		m_auto_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_min_queue_size_close", 4);
		m_auto_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_max_queue_size_close", 10);
		m_auto_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_min_queue_interval_close",
		                                                 300);
		m_auto_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, queue_sect, "auto_max_queue_interval_close",
		                                                 500);


		//		m_pstl_queue_fire_dist_close		= READ_IF_EXISTS(pSettings,r_float,queue_sect,"pstl_queue_fire_dist_close", 15.0f);
		m_pstl_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "pstl_queue_fire_dist_med", 15.0f);
		m_pstl_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "pstl_queue_fire_dist_far", 30.0f);
		//		m_shtg_queue_fire_dist_close		= READ_IF_EXISTS(pSettings,r_float,queue_sect,"shtg_queue_fire_dist_close", 15.0f);
		m_shtg_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "shtg_queue_fire_dist_med", 15.0f);
		m_shtg_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "shtg_queue_fire_dist_far", 30.0f);
		//		m_snp_queue_fire_dist_close			= READ_IF_EXISTS(pSettings,r_float,queue_sect,"snp_queue_fire_dist_close", 15.0f);
		m_snp_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "snp_queue_fire_dist_med", 15.0f);
		m_snp_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "snp_queue_fire_dist_far", 30.0f);
		//		m_mchg_queue_fire_dist_close			= READ_IF_EXISTS(pSettings,r_float,queue_sect,"mchg_queue_fire_dist_close", 15.0f);
		m_mchg_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "mchg_queue_fire_dist_med", 15.0f);
		m_mchg_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "mchg_queue_fire_dist_far", 30.0f);
		//		m_auto_queue_fire_dist_close		= READ_IF_EXISTS(pSettings,r_float,queue_sect,"auto_queue_fire_dist_close", 15.0f);
		m_auto_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, queue_sect, "auto_queue_fire_dist_med", 15.0f);
		m_auto_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, queue_sect, "auto_queue_fire_dist_far", 30.0f);
	}
	else
	{
		m_pstl_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_min_queue_size_far", 1);
		m_pstl_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_max_queue_size_far", 1);
		m_pstl_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_min_queue_interval_far",
		                                               1000);
		m_pstl_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_max_queue_interval_far",
		                                               1250);

		m_pstl_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_min_queue_size_medium", 2);
		m_pstl_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_max_queue_size_medium", 4);
		m_pstl_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "pstl_min_queue_interval_medium", 750);
		m_pstl_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "pstl_max_queue_interval_medium", 1000);

		m_pstl_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_min_queue_size_close", 3);
		m_pstl_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "pstl_max_queue_size_close", 5);
		m_pstl_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "pstl_min_queue_interval_close", 500);
		m_pstl_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "pstl_max_queue_interval_close", 750);


		m_shtg_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_min_queue_size_far", 1);
		m_shtg_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_max_queue_size_far", 1);
		m_shtg_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_min_queue_interval_far",
		                                               1250);
		m_shtg_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_max_queue_interval_far",
		                                               1500);

		m_shtg_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_min_queue_size_medium", 1);
		m_shtg_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_max_queue_size_medium", 1);
		m_shtg_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "shtg_min_queue_interval_medium", 750);
		m_shtg_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "shtg_max_queue_interval_medium", 1250);

		m_shtg_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_min_queue_size_close", 1);
		m_shtg_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "shtg_max_queue_size_close", 1);
		m_shtg_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "shtg_min_queue_interval_close", 500);
		m_shtg_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "shtg_max_queue_interval_close", 1000);


		m_snp_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_min_queue_size_far", 1);
		m_snp_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_max_queue_size_far", 1);
		m_snp_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_min_queue_interval_far",
		                                              3000);
		m_snp_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_max_queue_interval_far",
		                                              4000);

		m_snp_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_min_queue_size_medium", 1);
		m_snp_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_max_queue_size_medium", 1);
		m_snp_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "snp_min_queue_interval_medium", 3000);
		m_snp_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "snp_max_queue_interval_medium", 4000);

		m_snp_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_min_queue_size_close", 1);
		m_snp_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_max_queue_size_close", 1);
		m_snp_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_min_queue_interval_close",
		                                                3000);
		m_snp_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "snp_max_queue_interval_close",
		                                                4000);

		m_mchg_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_min_queue_size_far", 1);
		m_mchg_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_max_queue_size_far", 6);
		m_mchg_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_min_queue_interval_far",
		                                               500);
		m_mchg_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_max_queue_interval_far",
		                                               1000);

		m_mchg_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_min_queue_size_medium", 4);
		m_mchg_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_max_queue_size_medium", 6);
		m_mchg_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "mchg_min_queue_interval_medium", 500);
		m_mchg_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "mchg_max_queue_interval_medium", 750);

		m_mchg_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_min_queue_size_close", 4);
		m_mchg_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "mchg_max_queue_size_close", 10);
		m_mchg_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "mchg_min_queue_interval_close", 300);
		m_mchg_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "mchg_max_queue_interval_close", 500);

		m_auto_min_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_min_queue_size_far", 1);
		m_auto_max_queue_size_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_max_queue_size_far", 6);
		m_auto_min_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_min_queue_interval_far",
		                                               500);
		m_auto_max_queue_interval_far = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_max_queue_interval_far",
		                                               1000);

		m_auto_min_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_min_queue_size_medium", 4);
		m_auto_max_queue_size_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_max_queue_size_medium", 6);
		m_auto_min_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "auto_min_queue_interval_medium", 500);
		m_auto_max_queue_interval_medium = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                  "auto_max_queue_interval_medium", 750);

		m_auto_min_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_min_queue_size_close", 4);
		m_auto_max_queue_size_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(), "auto_max_queue_size_close", 10);
		m_auto_min_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "auto_min_queue_interval_close", 300);
		m_auto_max_queue_interval_close = READ_IF_EXISTS(pSettings, r_u32, *cNameSect(),
		                                                 "auto_max_queue_interval_close", 500);

		//		m_pstl_queue_fire_dist_close		= READ_IF_EXISTS(pSettings,r_float,*cNameSect(),"pstl_queue_fire_dist_close", 15.0f);
		m_pstl_queue_fire_dist_med =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "pstl_queue_fire_dist_med", 15.0f);
		m_pstl_queue_fire_dist_far =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "pstl_queue_fire_dist_far", 30.0f);
		//		m_shtg_queue_fire_dist_close		= READ_IF_EXISTS(pSettings,r_float,*cNameSect(),"shtg_queue_fire_dist_close", 15.0f);
		m_shtg_queue_fire_dist_med =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "shtg_queue_fire_dist_med", 15.0f);
		m_shtg_queue_fire_dist_far =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "shtg_queue_fire_dist_far", 30.0f);
		//		m_snp_queue_fire_dist_close			= READ_IF_EXISTS(pSettings,r_float,*cNameSect(),"snp_queue_fire_dist_close", 15.0f);
		m_snp_queue_fire_dist_med = READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "snp_queue_fire_dist_med", 15.0f);
		m_snp_queue_fire_dist_far = READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "snp_queue_fire_dist_far", 30.0f);
		//		m_mchg_queue_fire_dist_close			= READ_IF_EXISTS(pSettings,r_float,*cNameSect(),"mchg_queue_fire_dist_close", 15.0f);
		m_mchg_queue_fire_dist_med =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "mchg_queue_fire_dist_med", 15.0f);
		m_mchg_queue_fire_dist_far =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "mchg_queue_fire_dist_far", 30.0f);
		//		m_auto_queue_fire_dist_close		= READ_IF_EXISTS(pSettings,r_float,**cNameSect(),"auto_queue_fire_dist_close", 15.0f);
		m_auto_queue_fire_dist_med =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "auto_queue_fire_dist_med", 15.0f);
		m_auto_queue_fire_dist_far =
			READ_IF_EXISTS(pSettings, r_float, *cNameSect(), "auto_queue_fire_dist_far", 30.0f);
	}
	m_power_fx_factor = pSettings->r_float(section, "power_fx_factor");
}

void CAI_Stalker::Die(CObject* who)
{
	m_flinch_angles.set(0.f, 0.f, 0.f);
	m_flinch_vel.set(0.f, 0.f, 0.f);
	m_flinch_last_time = 0;
	m_look_at_actor_visible.store(false, std::memory_order_relaxed);
	m_look_at_actor_active.store(false, std::memory_order_release);

	movement().on_death();

	notify_on_wounded_or_killed(who);

	SelectAnimation(XFORM().k, movement().detail().direction(), movement().speed());

	if (m_death_sound_enabled)
	{
		//sound().set_sound_mask		((u32)eStalkerSoundMaskDie);
		if (is_special_killer(who))
			sound().play(eStalkerSoundDieInAnomaly);
		else
			sound().play(eStalkerSoundDie);
	}

	m_hammer_is_clutched = m_clutched_hammer_enabled && !CObjectHandler::planner()
	                                                     .m_storage.property(ObjectHandlerSpace::eWorldPropertyStrapped)
		&& !::Random.randI(0, 2);

	inherited::Die(who);
#ifdef HOLDERCUSTOM_NEW
	detach_Holder();
#endif

	//запретить использование слотов в инвенторе
	inventory().SetSlotsUseful(false);

	if (inventory().GetActiveSlot() == NO_ACTIVE_SLOT)
		return;

	CInventoryItem* active_item = inventory().ActiveItem();
	if (!active_item)
		return;

	CWeapon* weapon = smart_cast<CWeapon*>(active_item);
	if (!weapon)
		return;

	{
		TIItemContainer::iterator I = inventory().m_all.begin();
		TIItemContainer::iterator E = inventory().m_all.end();
		for (; I != E; ++I)
		{
			if (std::find(weapon->m_ammoTypes.begin(), weapon->m_ammoTypes.end(), (*I)->object().cNameSect()) == weapon
			                                                                                                     ->
			                                                                                                     m_ammoTypes
			                                                                                                     .end())
				continue;

			NET_Packet packet;
			u_EventGen(packet, GE_DESTROY, (*I)->object().ID());
			u_EventSend(packet);
		}
	}
}

void CAI_Stalker::Load(LPCSTR section)
{
	CCustomMonster::Load(section);
	CObjectHandler::Load(section);
	sight().Load(section);

	// skeleton physics
	m_pPhysics_support->in_Load(section);

	m_can_select_items = !!pSettings->r_bool(section, "can_select_items");
}

BOOL CAI_Stalker::net_Spawn(CSE_Abstract* DC)
{
#ifdef DEBUG_MEMORY_MANAGER
	size_t								start = 0;
	if (g_bMEMO)
		start						= Memory.mem_usage();
#endif // DEBUG_MEMORY_MANAGER

	CSE_Abstract* e = (CSE_Abstract*)(DC);
	CSE_ALifeHumanStalker* tpHuman = smart_cast<CSE_ALifeHumanStalker*>(e);
	R_ASSERT(tpHuman);


	//static bool first_time			= true;
	//if ( first_time ) {
	//	tpHuman->o_Position.z		-= 3.f;
	//	first_time					= false;
	//}

	m_group_behaviour = !!tpHuman->m_flags.test(CSE_ALifeObject::flGroupBehaviour);

	if (!CObjectHandler::net_Spawn(DC) || !inherited::net_Spawn(DC))
		return (FALSE);

	set_money(tpHuman->m_dwMoney, false);

#ifdef DEBUG_MEMORY_MANAGER
	size_t									_start = 0;
	if (g_bMEMO)
		_start							= Memory.mem_usage();
#endif // DEBUG_MEMORY_MANAGER

	animation().reload();

#ifdef DEBUG_MEMORY_MANAGER
	if (g_bMEMO)
		Msg					("CStalkerAnimationManager::reload() : %lld",Memory.mem_usage() - _start);
#endif // DEBUG_MEMORY_MANAGER

	movement().m_head.current.yaw = movement().m_head.target.yaw = movement().m_body.current.yaw = movement()
	                                                                                               .m_body.target.yaw =
		angle_normalize_signed(-tpHuman->o_torso.yaw);
	movement().m_body.current.pitch = movement().m_body.target.pitch = 0;

	if (ai().game_graph().valid_vertex_id(tpHuman->m_tGraphID))
		ai_location().game_vertex(tpHuman->m_tGraphID);

	if (ai().game_graph().valid_vertex_id(tpHuman->m_tNextGraphID) && movement().restrictions().accessible(
		ai().game_graph().vertex(
			     tpHuman->m_tNextGraphID)->
		     level_point()))
		movement().set_game_dest_vertex(tpHuman->m_tNextGraphID);

	R_ASSERT2(
		ai().get_game_graph() &&
		ai().get_level_graph() &&
		ai().get_cross_table() &&
		(ai().level_graph().level_id() != u32(-1)),
		"There is no AI-Map, level graph, cross table, or graph is not compiled into the game graph!"
	);

	setEnabled(TRUE);


	if (!Level().CurrentViewEntity())
		Level().SetEntity(this);

	if (!g_Alive())
		sound().set_sound_mask(u32(eStalkerSoundMaskDie));

	//загрузить иммунитеты из модельки сталкера
	IKinematics* pKinematics = smart_cast<IKinematics*>(Visual());
	VERIFY(pKinematics);
	CInifile* ini = pKinematics->LL_UserData();
	if (ini)
	{
		if (ini->section_exist("immunities"))
		{
			LPCSTR imm_sect = ini->r_string("immunities", "immunities_sect");
			conditions().LoadImmunities(imm_sect, pSettings);
		}

		if (ini->line_exist("bone_protection", "bones_protection_sect"))
		{
			m_boneHitProtection = xr_new<SBoneProtections>();
			m_boneHitProtection->reload(ini->r_string("bone_protection", "bones_protection_sect"), pKinematics);
		}
	}

	//вычислить иммунета в зависимости от ранга
	static float novice_rank_immunity = pSettings->r_float("ranks_properties", "immunities_novice_k");
	static float expirienced_rank_immunity = pSettings->r_float("ranks_properties", "immunities_experienced_k");

	static float novice_rank_visibility = pSettings->r_float("ranks_properties", "visibility_novice_k");
	static float expirienced_rank_visibility = pSettings->r_float("ranks_properties", "visibility_experienced_k");

	static float novice_rank_dispersion = pSettings->r_float("ranks_properties", "dispersion_novice_k");
	static float expirienced_rank_dispersion = pSettings->r_float("ranks_properties", "dispersion_experienced_k");


	CHARACTER_RANK_VALUE rank = Rank();
	clamp(rank, 0, 100);
	float rank_k = float(rank) / 100.f;
	m_fRankImmunity = novice_rank_immunity + (expirienced_rank_immunity - novice_rank_immunity) * rank_k;
	m_fRankVisibility = novice_rank_visibility + (expirienced_rank_visibility - novice_rank_visibility) * rank_k;
	m_fRankDisperison = expirienced_rank_dispersion + (novice_rank_dispersion - expirienced_rank_dispersion) * (1 -
		rank_k);

	if (!fis_zero(SpecificCharacter().panic_threshold()))
		m_panic_threshold = SpecificCharacter().panic_threshold();

	sight().setup(CSightAction(SightManager::eSightTypeCurrentDirection));

#ifdef _DEBUG
	if (ai().get_alife() && !Level().MapManager().HasMapLocation("debug_stalker",ID())) {
		CMapLocation				*map_location = 
			Level().MapManager().AddMapLocation(
				"debug_stalker",
				ID()
			);

		map_location->SetHint		(cName());
	}
#endif // _DEBUG

#ifdef DEBUG_MEMORY_MANAGER
	if (g_bMEMO) {
		Msg							("CAI_Stalker::net_Spawn() : %lld",Memory.mem_usage() - start);
	}
#endif // DEBUG_MEMORY_MANAGER

	if (SpecificCharacter().terrain_sect().size())
	{
		movement().locations().Load(*SpecificCharacter().terrain_sect());
	}

	sight().update();
	Exec_Look(.001f);

	m_pPhysics_support->in_NetSpawn(e);

	m_flinch_angles.set(0.f, 0.f, 0.f);
	m_flinch_vel.set(0.f, 0.f, 0.f);
	m_flinch_last_time = Device.dwTimeGlobal;

	// Reset cached LookAtActor state (head tracking runs inside CStalkerAnimationManager's callback_rotation)
	savedOrientation.set(0.f, 0.f, 0.f);
	LookAtActorLuaResult.store(true, std::memory_order_relaxed);
	m_look_at_actor_visible.store(false, std::memory_order_relaxed);
	m_look_at_actor_active.store(false, std::memory_order_release);

	if (g_Alive())
	{
		// Re-seed recent tactical/combat memory when switching back online
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (CALifeWorldEngine* we = sim->get_world_engine())
			{
				ALife::_OBJECT_ID squad_id = ALife::INVALID_OBJECT_ID;
				if (const CSE_ALifeMonsterAbstract* se = smart_cast<const CSE_ALifeMonsterAbstract*>(sim->objects().object(ID(), true)))
					squad_id = se->m_group_id;
				we->apply_online_tactical_memory(this, squad_id);
			}
		}
	}

	return (TRUE);
}

void CAI_Stalker::net_Destroy()
{
	// Persist combat/danger memory before client AI memory is torn down on offline switch
	if (g_Alive())
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (CALifeWorldEngine* we = sim->get_world_engine())
			{
				ALife::_OBJECT_ID squad_id = ALife::INVALID_OBJECT_ID;
				if (const CSE_ALifeMonsterAbstract* se = smart_cast<const CSE_ALifeMonsterAbstract*>(sim->objects().object(ID(), true)))
					squad_id = se->m_group_id;
				we->record_online_tactical_state(this, squad_id);
			}
		}
	}

#ifdef HOLDERCUSTOM_NEW
	detach_Holder();
#endif
	inherited::net_Destroy();
	CInventoryOwner::net_Destroy();
	m_pPhysics_support->in_NetDestroy();

	xr_delete(m_ce_close);
	xr_delete(m_ce_far);
	xr_delete(m_ce_best);
	xr_delete(m_ce_angle);
	xr_delete(m_ce_safe);
	xr_delete(m_ce_ambush);
	xr_delete(m_boneHitProtection);
}

void CAI_Stalker::net_Save(NET_Packet& P)
{
	inherited::net_Save(P);
	m_pPhysics_support->in_NetSave(P);
}

BOOL CAI_Stalker::net_SaveRelevant()
{
	return (inherited::net_SaveRelevant() || BOOL(PPhysicsShell() != NULL));
}

void CAI_Stalker::net_Export(NET_Packet& P)
{
	R_ASSERT(Local());

	// export last known packet
	if (NET.empty()) {
		Msg("![CAI_Stalker::net_Export] net_update deque is empty for %s, section %s, id %d, crash", cName().c_str(), cNameSect().c_str(), ID());
		R_ASSERT(!NET.empty());
	}
	net_update& N = NET.back();
	//	P.w_float						(inventory().TotalWeight());
	//	P.w_u32							(m_dwMoney);

	P.w_float(GetfHealth());

	P.w_u32(N.dwTimeStamp);
	P.w_u8(0);
	P.w_vec3(N.p_pos);
	P.w_float /*w_angle8*/(N.o_model);
	P.w_float /*w_angle8*/(N.o_torso.yaw);
	P.w_float /*w_angle8*/(N.o_torso.pitch);
	P.w_float /*w_angle8*/(N.o_torso.roll);
	P.w_u8(u8(g_Team()));
	P.w_u8(u8(g_Squad()));
	P.w_u8(u8(g_Group()));


	float f1 = 0;
	GameGraph::_GRAPH_ID l_game_vertex_id = ai_location().game_vertex_id();
	P.w(&l_game_vertex_id, sizeof(l_game_vertex_id));
	P.w(&l_game_vertex_id, sizeof(l_game_vertex_id));
	//	P.w						(&f1,						sizeof(f1));
	//	P.w						(&f1,						sizeof(f1));
	if (ai().game_graph().valid_vertex_id(l_game_vertex_id))
	{
		f1 = Position().distance_to(ai().game_graph().vertex(l_game_vertex_id)->level_point());
		P.w(&f1, sizeof(f1));
		f1 = Position().distance_to(ai().game_graph().vertex(l_game_vertex_id)->level_point());
		P.w(&f1, sizeof(f1));
	}
	else
	{
		P.w(&f1, sizeof(f1));
		P.w(&f1, sizeof(f1));
	}

	P.w_stringZ(m_sStartDialog);
}

void CAI_Stalker::net_Import(NET_Packet& P)
{
	R_ASSERT(Remote());
	net_update N;

	u8 flags;

	P.r_float();
	set_money(P.r_u32(), false);

	float health;
	P.r_float(health);
	SetfHealth(health);
	//	fEntityHealth = health;

	P.r_u32(N.dwTimeStamp);
	P.r_u8(flags);
	P.r_vec3(N.p_pos);
	P.r_float /*r_angle8*/(N.o_model);
	P.r_float /*r_angle8*/(N.o_torso.yaw);
	P.r_float /*r_angle8*/(N.o_torso.pitch);
	P.r_float /*r_angle8*/(N.o_torso.roll);
	id_Team = P.r_u8();
	id_Squad = P.r_u8();
	id_Group = P.r_u8();


	GameGraph::_GRAPH_ID graph_vertex_id = movement().game_dest_vertex_id();
	P.r(&graph_vertex_id, sizeof(GameGraph::_GRAPH_ID));
	graph_vertex_id = ai_location().game_vertex_id();
	P.r(&graph_vertex_id, sizeof(GameGraph::_GRAPH_ID));

	if (NET.empty() || (NET.back().dwTimeStamp < N.dwTimeStamp))
	{
		NET.push_back(N);
		NET_WasInterpolating = TRUE;
	}

	P.r_float();
	P.r_float();

	P.r_stringZ(m_sStartDialog);

	setVisible(TRUE);
	setEnabled(TRUE);
}

void CAI_Stalker::update_object_handler()
{
	PROF_EVENT("AI: [Stalker] Update Handler", PROF_CAT(AI));
	if (!g_Alive())
		return;

	try
	{
		try
		{
			CObjectHandler::update();
		}
#ifdef DEBUG
		catch (::luabind::cast_failed &message) {
			Msg						("! Expression \"%s\" from ::luabind::object to %s",message.what(),message.info()->name());
			throw;
		}
#endif
		catch (std::exception& message)
		{
			Msg("! Expression \"%s\"", message.what());
			throw;
		}
		catch (...)
		{
			throw;
		}
	}
	catch (...)
	{
		CObjectHandler::set_goal(eObjectActionIdle);
		CObjectHandler::update();
	}
}

void CAI_Stalker::create_anim_mov_ctrl(CBlend* b, Fmatrix* start_pose, bool local_animation)
{
	inherited::create_anim_mov_ctrl(b, start_pose, local_animation);
}

void CAI_Stalker::destroy_anim_mov_ctrl()
{
	inherited::destroy_anim_mov_ctrl();

	if (!g_Alive())
		return;

	if (getDestroy())
		return;

	movement().m_head.current.yaw = movement().m_body.current.yaw;
	movement().m_head.current.pitch = movement().m_body.current.pitch;
	movement().m_head.target.yaw = movement().m_body.current.yaw;
	movement().m_head.target.pitch = movement().m_body.current.pitch;

	movement().cleanup_after_animation_selector();
	movement().update(0);
}

#if XRCORE_PROFILER == PROFILER_OPTICK
// Stalker client updates since the level last tagged the count
std::atomic<u32> g_prof_stalker_updates = 0;
#endif

void CAI_Stalker::UpdateCL()
{
#if XRCORE_PROFILER == PROFILER_OPTICK
	++g_prof_stalker_updates;
#endif
	{
		{
			VERIFY2(PPhysicsShell()||getEnabled(), *cName());

			if (g_Alive())
			{
				update_hit_flinch();
				update_look_at_actor_cache(false);

				if (CObjectHandler::planner().initialized())
				{
					update_object_handler();
				}

				if (
					(movement().speed(character_physics_support()->movement()) > EPS_L)
					&&
					(eMovementTypeStand != movement().movement_type())
					&&
					(eMentalStateDanger == movement().mental_state())
				)
				{
					if (
						(eBodyStateStand == movement().body_state())
						&&
						(eMovementTypeRun == movement().movement_type())
					)
					{
						sound().play(eStalkerSoundRunningInDanger);
					}
					else
					{
						//				sound().play	(eStalkerSoundWalkingInDanger);
					}
				}
			}

			{
				inherited::UpdateCL();
			}

			{
				m_pPhysics_support->in_UpdateCL();
			}

			if (g_Alive())
			{
				{
					VERIFY(!m_pPhysicsShell);
					try
					{
						sight().update();
					}
					catch (...)
					{
						sight().setup(CSightAction(SightManager::eSightTypeCurrentDirection));
						sight().update();
					}

					Exec_Look(client_update_fdelta());
				}

				{
					CStepManager::update(false);
				}

				{
					if (weapon_shot_effector().IsActive())
						weapon_shot_effector().Update();
				}
			}
#ifdef DEBUG
	debug_text	();
#endif
		}
	}
}

void CAI_Stalker::PHHit(SHit& H)
{
	m_pPhysics_support->in_Hit(H, false);
}

CPHDestroyable* CAI_Stalker::ph_destroyable()
{
	return smart_cast<CPHDestroyable*>(character_physics_support());
}

#include "../../enemy_manager.h"

BOOL NPCsLookAtActor = TRUE;
float NPCsLookAtActorMinDistance = 3.5f;
void CAI_Stalker::shedule_Update(u32 DT)
{
	PROF_EVENT("CAI_Stalker::shedule_Update", PROF_CAT(AI));
	// Optimization update
//	if (Device.dwFrame % 2) return;

	START_PROFILE("stalker", PROF_CAT(AI))
		START_PROFILE("stalker/schedule_update", PROF_CAT(AI))
			VERIFY2(getEnabled()||PPhysicsShell(), *cName());

			if (!CObjectHandler::planner().initialized())
			{
				START_PROFILE("stalker/client_update/object_handler", PROF_CAT(AI))
					update_object_handler();
				STOP_PROFILE
			}
			//	if (Position().distance_to(Level().CurrentEntity()->Position()) <= 50.f)
			//		Msg				("[%6d][SH][%s]",Device.dwTimeGlobal,*cName());
			// Queue shrink
			VERIFY(_valid(Position()));
			u32 dwTimeCL = Level().timeServer() - NET_Latency;
			VERIFY(!NET.empty());
			while ((NET.size() > 2) && (NET[1].dwTimeStamp < dwTimeCL)) NET.pop_front();

			Fvector vNewPosition = Position();
			VERIFY(_valid(Position()));
			// *** general stuff
			float dt = float(DT) / 1000.f;

            CScriptEntity::process_sound_callbacks();

			if (g_Alive())
			{
				animation().play_delayed_callbacks();

#ifndef USE_SCHEDULER_IN_AGENT_MANAGER
				// group may have no agent manager if this stalker is not registered in it (e.g. revived corpse)
				if (CAgentManager* manager = get_agent_manager())
					manager->update();
#endif // USE_SCHEDULER_IN_AGENT_MANAGER

				//		bool			check = !!memory().enemy().selected();
#if 0//def DEBUG
		memory().visual().check_visibles();
#endif
				START_PROFILE("stalker/schedule_update/vision", PROF_CAT(AI))
					Exec_Visibility();
				STOP_PROFILE

				START_PROFILE("stalker/schedule_update/memory", PROF_CAT(AI))
					START_PROFILE("stalker/schedule_update/memory/process", PROF_CAT(AI))
						process_enemies();
					STOP_PROFILE

					START_PROFILE("stalker/schedule_update/memory/update", PROF_CAT(AI))
						memory().update(dt);
					STOP_PROFILE

				STOP_PROFILE

				update_look_at_actor_cache(true);
			}

			START_PROFILE("stalker/schedule_update/inherited", PROF_CAT(AI))
				inherited::inherited::shedule_Update(DT);
			STOP_PROFILE

			if (Remote())
			{
			}
			else
			{
				// here is monster AI call
				VERIFY(_valid(Position()));
				m_fTimeUpdateDelta = dt;
				Device.Statistic->AI_Think.Begin();
				if (GetScriptControl())
					ProcessScripts();
				else
#ifdef DEBUG
			if (Device.dwFrame > (spawn_time() + g_AI_inactive_time))
#endif
					Think();
				m_dwLastUpdateTime = Device.dwTimeGlobal;
				Device.Statistic->AI_Think.End();
				VERIFY(_valid(Position()));

				// Look and action streams
				float temp = conditions().health();
				if (temp > 0)
				{
					START_PROFILE("stalker/schedule_update/feel_touch", PROF_CAT(AI))
						Fvector C;
						float R;
						Center(C);
						R = Radius();
						feel_touch_update(C, R);
					STOP_PROFILE

					START_PROFILE("stalker/schedule_update/net_update", PROF_CAT(AI))
						net_update uNext;
						uNext.dwTimeStamp = Level().timeServer();
						uNext.o_model = movement().m_body.current.yaw;
						uNext.o_torso = movement().m_head.current;
						uNext.p_pos = vNewPosition;
						uNext.fHealth = GetfHealth();
						NET.push_back(uNext);
					STOP_PROFILE
				}
				else
				{
					START_PROFILE("stalker/schedule_update/net_update", PROF_CAT(AI))
						net_update uNext;
						uNext.dwTimeStamp = Level().timeServer();
						uNext.o_model = movement().m_body.current.yaw;
						uNext.o_torso = movement().m_head.current;
						uNext.p_pos = vNewPosition;
						uNext.fHealth = GetfHealth();
						NET.push_back(uNext);
					STOP_PROFILE
				}
			}
			VERIFY(_valid(Position()));

			START_PROFILE("stalker/schedule_update/inventory_owner", PROF_CAT(AI))
				UpdateInventoryOwner(DT);
			STOP_PROFILE

			//#ifdef DEBUG
			//	if (psAI_Flags.test(aiALife)) {
			//		smart_cast<CSE_ALifeHumanStalker*>(ai().alife().objects().object(ID()))->check_inventory_consistency();
			//	}
			//#endif

			START_PROFILE("stalker/schedule_update/physics", PROF_CAT(Physics))
				VERIFY(_valid(Position()));
				m_pPhysics_support->in_shedule_Update(DT);
				VERIFY(_valid(Position()));
			STOP_PROFILE
		STOP_PROFILE
	STOP_PROFILE
}

float CAI_Stalker::Radius() const
{
	float R = inherited::Radius();
	CWeapon* W = smart_cast<CWeapon*>(inventory().ActiveItem());
	if (W) R += W->Radius();
	return R;
}

void CAI_Stalker::spawn_supplies()
{
	inherited::spawn_supplies();
	CObjectHandler::spawn_supplies();
}

void CAI_Stalker::Think()
{
	START_PROFILE("stalker/schedule_update/think", PROF_CAT(AI))
		u32 update_delta = Device.dwTimeGlobal - m_dwLastUpdateTime;

		START_PROFILE("stalker/schedule_update/think/brain", PROF_CAT(AI))
			try
			{
				brain().update(update_delta);
			}
			/*catch (::luabind::cast_failed &message) 
			{
				Msg						("! Expression \"%s\" from ::luabind::object to %s", message.what(), message.info()->name());
			}
			catch (std::exception &message) 
			{
				Msg						("! Expression \"%s\"",message.what());
			}*/
			catch (...) 
			{
				//Msg						("! unknown exception occured");
			}
		STOP_PROFILE

		START_PROFILE("stalker/schedule_update/think/movement", PROF_CAT(Navigation))
			if (!g_Alive())
				return;

			//	try {
			movement().update(update_delta);
			//	}
#if 0//def DEBUG
	catch (::luabind::cast_failed &message) {
		Msg						("! Expression \"%s\" from ::luabind::object to %s",message.what(),message.info()->name());
		movement().initialize	();
		movement().update		(update_delta);
		throw;
	}
	catch (std::exception &message) {
		Msg						("! Expression \"%s\"",message.what());
		movement().initialize	();
		movement().update		(update_delta);
		throw;
	}
	catch (...) {
		Msg						("! unknown exception occured");
		movement().initialize	();
		movement().update		(update_delta);
		throw;
	}
#endif // DEBUG

		STOP_PROFILE
	STOP_PROFILE
}

void CAI_Stalker::SelectAnimation(const Fvector& view, const Fvector& move, float speed)
{
	if (!Device.Paused())
		animation().update();
}

const SRotation CAI_Stalker::Orientation() const
{
	return (movement().m_head.current);
}

const MonsterSpace::SBoneRotation& CAI_Stalker::head_orientation() const
{
	return (movement().head_orientation());
}

CAgentManager* CAI_Stalker::get_agent_manager() const
{
	return Level().seniority_holder().team(g_Team()).squad(g_Squad()).group(g_Group()).get_agent_manager();
}

void CAI_Stalker::net_Relcase(CObject* O)
{
	inherited::net_Relcase(O);

	sight().remove_links(O);
	movement().remove_links(O);

	if (O == m_throw_ignore_object)
		m_throw_ignore_object = nullptr;

	const ALife::_OBJECT_ID oid = O->ID();
	if (m_best_item_to_kill && m_best_item_to_kill->object_id() == oid)
	{
		m_best_item_to_kill = nullptr;
		m_item_actuality = false;
	}
	if (m_best_ammo && m_best_ammo->object_id() == oid)
	{
		m_best_ammo = nullptr;
		m_item_actuality = false;
	}
	if (m_best_found_item_to_kill && m_best_found_item_to_kill->object_id() == oid)
	{
		m_best_found_item_to_kill = nullptr;
		m_item_actuality = false;
	}
	if (m_best_found_ammo && m_best_found_ammo->object_id() == oid)
	{
		m_best_found_ammo = nullptr;
		m_item_actuality = false;
	}

	if (m_pPhysics_support)
		m_pPhysics_support->in_NetRelcase(O);

	if (!g_Alive())
		return;

	if (CAgentManager* mgr = get_agent_manager())
		mgr->remove_links(O);
}

CMovementManager* CAI_Stalker::create_movement_manager()
{
	return (m_movement_manager = xr_new<stalker_movement_manager_smart_cover>(this));
}

CSound_UserDataVisitor* CAI_Stalker::create_sound_visitor()
{
	return (m_sound_user_data_visitor = xr_new<CStalkerSoundDataVisitor>(this));
}

CMemoryManager* CAI_Stalker::create_memory_manager()
{
	return (xr_new<CMemoryManager>(this, create_sound_visitor()));
}

DLL_Pure* CAI_Stalker::_construct()
{
#ifdef DEBUG_MEMORY_MANAGER
	size_t									start = 0;
	if (g_bMEMO)
		start							= Memory.mem_usage();
#endif // DEBUG_MEMORY_MANAGER

	m_pPhysics_support = xr_new<CCharacterPhysicsSupport>(CCharacterPhysicsSupport::etStalker, this);
	CCustomMonster::_construct();
	CObjectHandler::_construct();
	CStepManager::_construct();


	m_actor_relation_flags.zero();
	m_animation_manager = xr_new<CStalkerAnimationManager>(this);
	m_brain = xr_new<CStalkerPlanner>();
	m_sight_manager = xr_new<CSightManager>(this);
	m_weapon_shot_effector = xr_new<CWeaponShotEffector>();

#ifdef DEBUG_MEMORY_MANAGER
	if (g_bMEMO)
		Msg								("CAI_Stalker::_construct() : %lld",Memory.mem_usage() - start);
#endif // DEBUG_MEMORY_MANAGER

	return (this);
}

bool CAI_Stalker::use_center_to_aim() const
{
	return (!wounded() && (movement().body_state() != eBodyStateCrouch));
}

void CAI_Stalker::UpdateCamera()
{
	float new_range = eye_range, new_fov = eye_fov;
	Fvector temp = eye_matrix.k;
	if (g_Alive())
	{
		update_range_fov(new_range, new_fov, memory().visual().current_state().m_max_view_distance * eye_range,
		                 eye_fov);
		if (weapon_shot_effector().IsActive())
			temp = weapon_shot_effector_direction(temp);
	}

	g_pGameLevel->Cameras().Update(eye_matrix.c, temp, eye_matrix.j, new_fov, .75f, new_range, 0);
}

bool CAI_Stalker::can_attach(const CInventoryItem* inventory_item) const
{
	if (already_dead())
		return (false);

	return (CObjectHandler::can_attach(inventory_item));
}

void CAI_Stalker::save(NET_Packet& packet)
{
	inherited::save(packet);
	CInventoryOwner::save(packet);
	brain().save(packet);
}

void CAI_Stalker::load(IReader& packet)
{
	inherited::load(packet);
	CInventoryOwner::load(packet);
	brain().load(packet);
}

void CAI_Stalker::load_critical_wound_bones()
{
	fill_bones_body_parts("head", critical_wound_type_head);
	fill_bones_body_parts("torso", critical_wound_type_torso);
	fill_bones_body_parts("hand_left", critical_wound_type_hand_left);
	fill_bones_body_parts("hand_right", critical_wound_type_hand_right);
	fill_bones_body_parts("leg_left", critical_wound_type_leg_left);
	fill_bones_body_parts("leg_right", critical_wound_type_leg_right);
}

void CAI_Stalker::fill_bones_body_parts(LPCSTR bone_id, const ECriticalWoundType& wound_type)
{
	LPCSTR body_parts_section_id = pSettings->r_string(cNameSect(), "body_parts_section_id");
	VERIFY(body_parts_section_id);

	LPCSTR body_part_section_id = pSettings->r_string(body_parts_section_id, bone_id);
	VERIFY(body_part_section_id);

	IKinematics* kinematics = smart_cast<IKinematics*>(Visual());
	VERIFY(kinematics);

	CInifile::Sect& body_part_section = pSettings->r_section(body_part_section_id);
	CInifile::SectCIt I = body_part_section.Data.begin();
	CInifile::SectCIt E = body_part_section.Data.end();
	for (; I != E; ++I)
		m_bones_body_parts.insert(
			std::make_pair(
				kinematics->LL_BoneID((*I).first),
				u32(wound_type)
			)
		);
}

void CAI_Stalker::on_before_change_team()
{
	CAgentManager* mgr = get_agent_manager();
	m_registered_in_combat_on_migration = mgr ? mgr->member().registered_in_combat(this) : false;
}

void CAI_Stalker::on_after_change_team()
{
	if (!m_registered_in_combat_on_migration)
		return;

	if (CAgentManager* mgr = get_agent_manager())
		mgr->member().register_in_combat(this);
}

float CAI_Stalker::shedule_Scale()
{
	if (!sniper_update_rate())
		return (inherited::shedule_Scale());

	return (0.f);
}

void CAI_Stalker::aim_bone_id(shared_str const& bone_id)
{
	//	IKinematics				*kinematics = smart_cast<IKinematics*>(Visual());
	//	VERIFY2					(kinematics->LL_BoneID(bone_id) != BI_NONE, make_string("Cannot find bone %s",bone_id));
	m_aim_bone_id = bone_id;
}

shared_str const& CAI_Stalker::aim_bone_id() const
{
	return (m_aim_bone_id);
}

void CAI_Stalker::aim_target(Fvector& result, const CGameObject* object)
{
	VERIFY(m_aim_bone_id.size());

	IKinematics* kinematics = PKinematics(object->Visual());
	VERIFY(kinematics);

	u16 bone_id = kinematics->LL_BoneID(*m_aim_bone_id);
	VERIFY2(bone_id != BI_NONE, make_string("Cannot find bone %s", bone_id));

	kinematics->LL_GetBoneWorldPosition(bone_id, object->XFORM(), result);
}

BOOL CAI_Stalker::AlwaysTheCrow()
{
	VERIFY(character_physics_support ());
	if (character_physics_support()->interactive_motion())
		return TRUE;

	// Keep actively moving stalkers (e.g. companions running long detours out of view)
	// in the crow list so they don't drop to shedule_Update cadence beyond CROW_RADIUS (30m).
	if (g_Alive() && movement().enabled() && !movement().path_completed())
	{
		if (Position().distance_to_sqr(Device.vCameraPosition) < 200.f * 200.f)
			return TRUE;
	}
	return FALSE;
}

smart_cover::cover const* CAI_Stalker::get_current_smart_cover()
{
	if (movement().current_params().cover_id() != movement().target_params().cover_id())
		return 0;

	return movement().current_params().cover();
}

smart_cover::loophole const* CAI_Stalker::get_current_loophole()
{
	if (movement().current_params().cover_id() != movement().target_params().cover_id())
		return 0;

	if (movement().current_params().cover_loophole_id() != movement().target_params().cover_loophole_id())
		return 0;

	return movement().current_params().cover_loophole();
}

bool CAI_Stalker::can_fire_right_now()
{
	if (!ready_to_kill())
		return (false);

	VERIFY(best_weapon());
	CWeapon& best_weapon = smart_cast<CWeapon&>(*this->best_weapon());
	return best_weapon.GetAmmoElapsed() > 0;
}

bool CAI_Stalker::unlimited_ammo()
{
	return g_ai_unlimited_ammo && infinite_ammo() && CObjectHandler::planner().object().g_Alive();
}

void CAI_Stalker::ResetBoneProtections(LPCSTR imm_sect, LPCSTR bone_sect)
{
	IKinematics* pKinematics = renderable.visual ? renderable.visual->dcast_PKinematics() : nullptr;
	if (!pKinematics)
		return;

	CInifile* ini = pKinematics->LL_UserData();
	conditions().LoadImmunities(
		(ini && ini->section_exist("immunities") && ini->line_exist("immunities", "immunities_sect"))
			? ini->r_string("immunities", "immunities_sect")
			: (imm_sect ? imm_sect : "stalker_immunities"), pSettings);

	if (!m_boneHitProtection)
		m_boneHitProtection = xr_new<SBoneProtections>();

	m_boneHitProtection->reload(
		(ini && ini->section_exist("bone_protection") && ini->line_exist("bone_protection", "bones_protection_sect"))
			? ini->r_string("bone_protection", "bones_protection_sect")
			: (bone_sect ? bone_sect : "stalker_damage"), pKinematics);
}

void CAI_Stalker::ChangeVisual(shared_str NewVisual)
{
	if (!NewVisual.size()) return;
	if (cNameVisual().size())
	{
		if (cNameVisual() == NewVisual) return;
	}

	cNameVisual_set(NewVisual);

	IKinematicsAnimated* V = smart_cast<IKinematicsAnimated*>(Visual());
	if (V)
	{
		if (!g_Alive())
		{
			m_pPhysics_support->in_Die(false);
		}
		else
		{
			CStepManager::reload(cNameSect_str());
		}

		CDamageManager::reload(cNameSect_str(), "damage", pSettings);
		ResetBoneProtections(NULL, NULL);
		reattach_items();
		m_pPhysics_support->in_ChangeVisual();
		animation().reload();
		movement().reload(cNameSect_str());
	}

	Visual()->dcast_PKinematics()->CalculateBones_Invalidate();
	Visual()->dcast_PKinematics()->CalculateBones(TRUE);
};

BOOL g_ai_hit_flinch = TRUE;

void CAI_Stalker::apply_hit_flinch(const Fvector& world_dir, float hit_power, u16 bone_id)
{
	if (!g_ai_hit_flinch || !g_Alive() || wounded())
		return;
	if (!_valid(world_dir) || !_valid(hit_power) || !_valid(XFORM()) || hit_power <= EPS_S || world_dir.square_magnitude() < EPS_S)
		return;

	const bool was_idle = (m_flinch_last_time == 0) ||
		(m_flinch_angles.square_magnitude() < 1e-7f && m_flinch_vel.square_magnitude() < 1e-7f);

	Fvector dir = world_dir;
	dir.normalize();

	// Project impact direction into stalker local axes (k = forward, i = right)
	const float local_fwd = dir.dotproduct(XFORM().k);
	const float local_right = dir.dotproduct(XFORM().i);

	const float strength = clampr(0.35f + hit_power * 1.4f, 0.35f, 1.35f);

	// Modulate torso/head reaction by hit zone (head snaps harder, arms twist yaw)
	float pitch_k = 1.0f;
	float yaw_k = 0.45f;
	float roll_k = 0.75f;
	if (IKinematics* K = smart_cast<IKinematics*>(Visual()))
	{
		if (bone_id != BI_NONE && bone_id < K->LL_BoneCount())
		{
			LPCSTR bname = K->LL_BoneName_dbg(bone_id);
			if (bname)
			{
				if (strstr(bname, "head") || strstr(bname, "neck"))
				{
					pitch_k = 1.35f;
					roll_k = 1.15f;
				}
				else if (strstr(bname, "l_upperarm") || strstr(bname, "l_forearm") || strstr(bname, "l_clavicle"))
				{
					yaw_k = 1.1f;
					m_flinch_vel.y += 2.2f * strength;
				}
				else if (strstr(bname, "r_upperarm") || strstr(bname, "r_forearm") || strstr(bname, "r_clavicle"))
				{
					yaw_k = 1.1f;
					m_flinch_vel.y -= 2.2f * strength;
				}
			}
		}
	}

	// Velocity impulse (rad/s) into critically-damped spring
	m_flinch_vel.x += -local_fwd * 4.2f * strength * pitch_k;
	m_flinch_vel.z += local_right * 3.4f * strength * roll_k;
	m_flinch_vel.y += local_right * 1.6f * strength * yaw_k;

	constexpr float kMaxVel = 7.5f;
	clamp(m_flinch_vel.x, -kMaxVel, kMaxVel);
	clamp(m_flinch_vel.y, -kMaxVel, kMaxVel);
	clamp(m_flinch_vel.z, -kMaxVel, kMaxVel);
	if (was_idle)
		m_flinch_last_time = Device.dwTimeGlobal;
}

void CAI_Stalker::update_hit_flinch()
{
	if (!_valid(m_flinch_angles) || !_valid(m_flinch_vel))
	{
		m_flinch_angles.set(0.f, 0.f, 0.f);
		m_flinch_vel.set(0.f, 0.f, 0.f);
		m_flinch_last_time = Device.dwTimeGlobal;
		return;
	}

	if (m_flinch_angles.square_magnitude() < 1e-7f && m_flinch_vel.square_magnitude() < 1e-7f)
	{
		m_flinch_angles.set(0.f, 0.f, 0.f);
		m_flinch_vel.set(0.f, 0.f, 0.f);
		m_flinch_last_time = Device.dwTimeGlobal;
		return;
	}

	const u32 now = Device.dwTimeGlobal;
	const float dt = (m_flinch_last_time && now > m_flinch_last_time)
		? clampr(float(now - m_flinch_last_time) * 0.001f, 0.f, 0.05f)
		: clampr(Device.fTimeDelta, 0.f, 0.05f);
	m_flinch_last_time = now;

	if (dt <= 0.f)
		return;

	// Critically-damped 2nd-order spring (omega = 18 rad/s -> crisp 40ms snap, smooth ~250ms recovery)
	constexpr float omega = 18.f;
	const float e = expf(-omega * dt);
	auto step_axis = [omega, dt, e](float& x, float& v)
	{
		const float temp = (v + omega * x) * dt;
		v = (v - omega * temp) * e;
		x = (x + temp) * e;
		clamp(x, -0.26f, 0.26f);
	};

	step_axis(m_flinch_angles.x, m_flinch_vel.x);
	step_axis(m_flinch_angles.y, m_flinch_vel.y);
	step_axis(m_flinch_angles.z, m_flinch_vel.z);
}

void CAI_Stalker::BoneCallback(CBoneInstance* B)
{
	CAI_Stalker* self = static_cast<CAI_Stalker*>(B->callback_param());
	self->LookAtActor(B);
	if (g_ai_hit_flinch && self->g_Alive() && !self->wounded() && _valid(B->mTransform))
	{
		const Fvector flinch = self->hit_flinch_angles();
		if (_valid(flinch) && flinch.square_magnitude() > 1e-6f)
		{
			Fvector a;
			a.mul(flinch, 0.55f);
			Fmatrix F;
			F.setXYZ(a.x, a.y, a.z);
			if (_valid(F))
			{
				const Fvector pos = B->mTransform.c;
				B->mTransform.mulA_43(F);
				B->mTransform.c = pos;
			}
		}
	}
}

u32 CAI_Stalker::UpdateCL_Period() const
{
	if (!g_Alive())
		return 0;

	const Fvector to_object = Fvector().sub(Position(), Device.vCameraPosition);
	const float distance = to_object.magnitude();

	// Keep actively moving stalkers within long-detour catch-up range at full UpdateCL cadence
	// so companions running around barriers (e.g. Cordon railway bridge) never lose pace out of view.
	if (distance < 200.f && movement().enabled() && !movement().path_completed())
		return 0;

	const bool in_view = to_object.dotproduct(Device.vCameraDirection) > 0.5f * distance; // ~60 deg half-angle
	const float perceived = in_view ? Device.GetPerceivedDist(Position()) : distance;
	if (perceived < (in_view ? 40.f : 30.f))
		return 0;

	return perceived < (in_view ? 100.f : 70.f) ? 33 : 66;
}

void CAI_Stalker::update_look_at_actor_cache(bool update_lua_and_visibility)
{
	CActor* actor = Actor();
	if (!g_Alive() || wounded() || !NPCsLookAtActor || !actor)
	{
		if (update_lua_and_visibility)
			m_look_at_actor_visible.store(false, std::memory_order_relaxed);
		m_look_at_actor_active.store(false, std::memory_order_release);
		return;
	}

	const float distance = actor->Position().distance_to(Position());
	const bool in_distance = _valid(distance) && distance <= NPCsLookAtActorMinDistance;

	if (update_lua_and_visibility)
	{
		if (in_distance)
		{
			::luabind::functor<bool> funct;
			auto luaObject = lua_game_object();
			if (luaObject && ai().script_engine().functor("_G.CNPCBeforeLookAtActor", funct))
				LookAtActorLuaResult.store(funct(luaObject, distance), std::memory_order_relaxed);
		}
		const bool vis = in_distance && memory().visual().visible_right_now(actor);
		m_look_at_actor_visible.store(vis, std::memory_order_relaxed);
	}

	if (!in_distance ||
	    !m_look_at_actor_visible.load(std::memory_order_relaxed) ||
	    !LookAtActorLuaResult.load(std::memory_order_relaxed))
	{
		m_look_at_actor_active.store(false, std::memory_order_release);
		return;
	}

	Fvector cam_pos;
	bool have_pos = false;
	if (actor->HUDview() && actor->cam_FirstEye())
	{
		cam_pos = actor->cam_FirstEye()->Position();
		have_pos = _valid(cam_pos);
	}
	else if (IKinematics* actor_k = actor->Visual() ? smart_cast<IKinematics*>(actor->Visual()) : nullptr)
	{
		Fmatrix actorHead;
		actor_k->Bone_GetAnimPos(actorHead, u16(actor->m_head), u8(-1), false);
		actorHead.mulA_43(actor->XFORM());
		cam_pos = actorHead.c;
		have_pos = _valid(cam_pos);
	}

	if (!have_pos)
	{
		m_look_at_actor_active.store(false, std::memory_order_release);
		return;
	}

	m_look_at_actor_pos_x.store(cam_pos.x, std::memory_order_relaxed);
	m_look_at_actor_pos_y.store(cam_pos.y, std::memory_order_relaxed);
	m_look_at_actor_pos_z.store(cam_pos.z, std::memory_order_relaxed);
	m_look_at_actor_active.store(true, std::memory_order_release);
}

void CAI_Stalker::AdjustHeadOrientation(float targetPitch, float targetYaw, float targetRoll)
{
	if (!_valid(savedOrientation))
		savedOrientation.set(0.f, 0.f, 0.f);
	if (!_valid(targetPitch) || !_valid(targetYaw) || !_valid(targetRoll))
	{
		targetPitch = 0.f;
		targetYaw = 0.f;
		targetRoll = 0.f;
	}
	const float dt = (_valid(Device.fTimeDelta) && Device.fTimeDelta > 0.f) ? Device.fTimeDelta : 0.f;
	savedOrientation.x = angle_inertion(savedOrientation.x, targetPitch, angle_difference(savedOrientation.x, targetPitch), PI_MUL_2, dt);
	savedOrientation.y = angle_inertion(savedOrientation.y, targetYaw, angle_difference(savedOrientation.y, targetYaw), PI_MUL_2, dt);
	savedOrientation.z = angle_inertion(savedOrientation.z, targetRoll, angle_difference(savedOrientation.z, targetRoll), PI_MUL_2, dt);
	if (!_valid(savedOrientation))
		savedOrientation.set(0.f, 0.f, 0.f);
};

void CAI_Stalker::LookAtActorSoftReset(CBoneInstance* headBone)
{
	AdjustHeadOrientation(0.f, 0.f, 0.f);
	if (savedOrientation.square_magnitude() <= 1e-8f)
		return;
	Fmatrix M;
	M.setHPB(VPUSH(savedOrientation));
	if (_valid(M))
		headBone->mTransform.mulB_43(M);
}

void CAI_Stalker::LookAtActor(CBoneInstance* headBone) {
	if (!g_Alive()) return;
	if (wounded()) return;
	if (!_valid(headBone->mTransform) || !_valid(XFORM())) return;
	if (!_valid(savedOrientation))
		savedOrientation.set(0.f, 0.f, 0.f);

	// Read only thread-safe cached state populated on GameThread (no visual memory or Actor()->Visual() access here)
	if (!NPCsLookAtActor || !m_look_at_actor_active.load(std::memory_order_acquire))
		return LookAtActorSoftReset(headBone);

	const Fvector cam_pos = {
		m_look_at_actor_pos_x.load(std::memory_order_relaxed),
		m_look_at_actor_pos_y.load(std::memory_order_relaxed),
		m_look_at_actor_pos_z.load(std::memory_order_relaxed)
	};
	if (!_valid(cam_pos))
		return LookAtActorSoftReset(headBone);

	Fmatrix myHead = headBone->mTransform;
	myHead.mulA_43(XFORM());
	myHead.c.mad(myHead.i, .15f);

	Fvector dir;
	dir.sub(cam_pos, myHead.c);
	if (!_valid(dir) || dir.square_magnitude() < EPS_S)
		return LookAtActorSoftReset(headBone);
	dir.normalize();

	Fmatrix head_world = headBone->mTransform;
	head_world.mulA_43(XFORM());
	Fmatrix head_world_inv;
	head_world_inv.invert(head_world);
	if (!_valid(head_world_inv))
		return LookAtActorSoftReset(headBone);

	Fmatrix target_matrix;
	target_matrix.identity();
	target_matrix.k.set(dir);
	Fvector::generate_orthonormal_basis_normalized(target_matrix.k, target_matrix.i, target_matrix.j);
	target_matrix.j.invert();
	target_matrix.mulA_43(head_world_inv);
	if (!_valid(target_matrix))
		return LookAtActorSoftReset(headBone);

	float raw_yaw, raw_pitch, raw_roll;
	target_matrix.getHPB(raw_pitch, raw_yaw, raw_roll);
	if (!_valid(raw_pitch) || !_valid(raw_yaw) || !_valid(raw_roll))
		return LookAtActorSoftReset(headBone);

	// Evaluate outOfRange BEFORE clamping so cone exits actually reset the head
	const bool outOfRange = !(raw_pitch > -0.75f && raw_pitch < 0.7f) ||
	                        !(raw_yaw > -1.2f && raw_yaw < 1.2f) ||
	                        !(raw_roll > -0.5f && raw_roll < 0.5f);

	float pitch = raw_pitch;
	float yaw = raw_yaw;
	float roll = raw_roll;
	clamp(pitch, -0.75f, 0.7f);
	clamp(yaw, -1.0f, 1.0f);
	clamp(roll, -0.4f, 0.4f);

	const bool inRange = !outOfRange &&
	                     (pitch > -0.7f && pitch < 0.65f) &&
	                     (yaw > -0.9f && yaw < 0.9f) &&
	                     (roll > -0.35f && roll < 0.35f);
	if (inRange && dTimeNfSeen < Device.dwTimeGlobal)
	{
		dTimeFSeen = Device.dwTimeGlobal + 1000;
		AdjustHeadOrientation(pitch, yaw, roll);
	}
	else if (outOfRange && dTimeFSeen < Device.dwTimeGlobal)
	{
		dTimeNfSeen = Device.dwTimeGlobal + 1000;
		AdjustHeadOrientation(0.f, 0.f, 0.f);
	}

	if (savedOrientation.square_magnitude() <= 1e-8f)
		return;

	Fmatrix M;
	M.setHPB(VPUSH(savedOrientation));
	if (_valid(M))
		headBone->mTransform.mulB_43(M);
}

#ifdef HOLDERCUSTOM_NEW
bool CAI_Stalker::attach_Holder(CHolderCustom *holder)
{
	if (holder == NULL)
		return false;
	if (m_holder)
		return false;

#ifdef STATIONARYMGUN_NEW
	CWeaponStatMgun *stm = smart_cast<CWeaponStatMgun *>(holder);
	if (stm)
	{
		if (stm->attach_Actor(cast_game_object()))
		{
			m_holder = holder;

			animation().clear_script_animations();
			movement().set_movement_type(eMovementTypeStand);
			movement().set_mental_state(eMentalStateFree);
			movement().set_body_state(eBodyStateStand);
			stm->UpdateAnimation();
			return true;
		}
		return false;
	}
#endif

	return false;
}

void CAI_Stalker::detach_Holder()
{
	if (m_holder == nullptr)
		return;

#ifdef STATIONARYMGUN_NEW
	CWeaponStatMgun *stm = smart_cast<CWeaponStatMgun *>(m_holder);
	if (stm)
	{
		ForceTransform(Fmatrix().set(XFORM()).translate_over(stm->ExitPosition()));
	}
#endif

	m_holder->detach_Actor();
	m_holder = nullptr;
}

bool CAI_Stalker::use_HolderEx(CHolderCustom *object)
{
	if (object)
	{
		return attach_Holder(object);
	}
	detach_Holder();
	return true;
}
#endif
