////////////////////////////////////////////////////////////////////////////
//	Module 		: sight_manager.cpp
//	Created 	: 27.12.2003
//  Modified 	: 27.12.2003
//	Author		: Dmitriy Iassenev
//	Description : Sight manager
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "sight_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "stalker_movement_manager_smart_cover.h"
#include "profiler.h"
#include "aimers_weapon.h"
#include "aimers_bone.h"
#include "stalker_animation_manager.h"
#include "weapon.h"
#include "CharacterPhysicsSupport.h"

using MonsterSpace::SBoneRotation;

//												head  shoulder  spine
static Fvector const s_danger_factors = {.0f, .50f, .50f};
static Fvector const s_free_factors = {.25f, .25f, .50f};
static float const s_factor_lerp_speed = 1.f;

//#define SIGHT_DEBUG

BOOL g_ai_smooth_anims = 1;
float g_ai_anim_blend_time = 0.22f;
float g_ai_anim_lean_strength = 1.0f;

void CSightManager::reset_smooth_state()
{
	m_body_yaw_vel = 0.f;
	m_body_pitch_vel = 0.f;
	m_head_yaw_vel = 0.f;
	m_head_pitch_vel = 0.f;
	m_prev_move_speed = 0.f;
	m_smooth_accel = 0.f;
	m_smooth_bank = 0.f;
	m_smooth_pitch_lean = 0.f;
	m_smooth_state_init = false;
}

CSightManager::CSightManager(CAI_Stalker* object) :
	inherited(object),
	m_enabled(true),
	m_turning_in_place(false),
	m_aiming_type(aiming_none)
{
	m_current.m_spine.m_rotation = Fidentity;
	m_current.m_shoulder.m_rotation = Fidentity;
	m_current.m_head.m_rotation = Fidentity;
	m_target.m_spine.m_rotation = Fidentity;
	m_target.m_shoulder.m_rotation = Fidentity;
	m_target.m_head.m_rotation = Fidentity;
	reset_smooth_state();
}

void CSightManager::Load(LPCSTR section)
{
}

void CSightManager::reinit()
{
	inherited::reinit();
	m_enabled = true;
	m_turning_in_place = false;

	VERIFY(_valid(s_free_factors));
	m_current.m_head.m_factor = s_free_factors.x;
	m_current.m_shoulder.m_factor = s_free_factors.y;
	m_current.m_spine.m_factor = s_free_factors.z;

	m_current.m_spine.m_rotation = Fidentity;
	m_current.m_shoulder.m_rotation = Fidentity;
	m_current.m_head.m_rotation = Fidentity;
	m_target.m_spine.m_rotation = Fidentity;
	m_target.m_shoulder.m_rotation = Fidentity;
	m_target.m_head.m_rotation = Fidentity;
	reset_smooth_state();
}

void CSightManager::reload(LPCSTR section)
{
	m_max_left_angle = deg2rad(READ_IF_EXISTS(pSettings, r_float, section, "max_left_torso_angle", 90.f));
	m_max_right_angle = deg2rad(READ_IF_EXISTS(pSettings, r_float, section, "max_right_torso_angle", 60.f));
}

void CSightManager::vfValidateAngleDependency(float x1, float& x2, float x3)
{
	float const _x2 = angle_normalize_signed(x2 - x1);
	float const _x3 = angle_normalize_signed(x3 - x1);
	if (_x2 * _x3 >= 0.f)
		return;

	if (_abs(_x2) + _abs(_x3) <= PI)
		return;

	x2 = x3;
}

#ifdef DEBUG
BOOL g_ai_dbg_sight = 0;
#endif // #ifdef DEBUG

float g_ai_aim_min_speed = 0.24f; //PI_DIV_8/2.f; //Alundaio
float g_ai_aim_min_angle = PI_DIV_8 / 2.f;
float g_ai_aim_max_angle = PI_DIV_4;
BOOL g_ai_aim_use_smooth_aim = 1;

static inline float select_speed(float const distance, float const speed, float const min_speed,
                                 float const min_distance, float const max_distance)
{
	VERIFY(max_distance > min_distance);

#ifdef DEBUG
	if ( !g_ai_aim_use_smooth_aim )
		return speed;
#endif// #ifdef DEBUG

	if (speed <= min_speed)
		return speed;

	if (distance < min_distance)
		return min_speed;

	if (distance >= max_distance)
		return speed;

	float const factor = (distance - min_distance) / (max_distance - min_distance);
	return min_speed + factor * (speed - min_speed);
}

static void smooth_damp_angle(
	float& current,
	float const target,
	float& velocity,
	float max_speed,
	float smooth_time,
	float const dt)
{
	if (dt <= EPS_S)
		return;

	smooth_time = _max(0.02f, smooth_time);
	max_speed = _max(0.1f, max_speed);

	const float orig_current = angle_normalize_signed(current);
	const float orig_target = angle_normalize_signed(target);
	const float orig_change = angle_normalize_signed(orig_current - orig_target);
	const float orig_unwrapped_target = orig_current - orig_change;

	const float max_change = max_speed * smooth_time;
	const float change = clampr(orig_change, -max_change, max_change);

	const float eff_target = orig_current - change;
	const float omega = 2.f / smooth_time;
	const float x = omega * dt;
	const float exp_factor = 1.f / (1.f + x + 0.48f * x * x + 0.235f * x * x * x);

	const float temp = (velocity + omega * change) * dt;
	velocity = (velocity - omega * temp) * exp_factor;
	float output = eff_target + (change + temp) * exp_factor;

	// Check overshoot in the unwrapped angle frame around orig_current so reversing near +-PI never snaps 180 deg
	const float orig_delta = -orig_change;
	const float out_delta = output - orig_unwrapped_target;
	if ((orig_delta > 0.f && out_delta > 0.f) || (orig_delta < 0.f && out_delta < 0.f))
	{
		output = orig_unwrapped_target;
		velocity = 0.f;
	}

	current = angle_normalize_signed(output);
}

static void slerp_matrix_exp(Fmatrix& current, Fmatrix const& target, float const rate, float const dt)
{
	if (dt <= EPS_S)
		return;

	const float alpha = 1.f - expf(-dt * rate);
	if (alpha >= 0.999f)
	{
		current = target;
		return;
	}

	Fquaternion q_cur, q_tgt, q_res;
	q_cur.set(current);
	q_tgt.set(target);
	q_res.slerp(q_cur, q_tgt, clampr(alpha, 0.f, 1.f));
	current.rotation(q_res);
}

void CSightManager::Exec_Look(float time_delta)
{
	START_PROFILE("Sight Manager", PROF_CAT(AI))
		SBoneRotation& body = object().movement().m_body;
		SBoneRotation& head = object().movement().m_head;

		if (object().animation_movement_controlled())
		{
			body.target = body.current;
			reset_smooth_state();
		}

		// normalizing torso angles
		body.current.yaw = angle_normalize_signed(body.current.yaw);
		body.current.pitch = angle_normalize_signed(body.current.pitch);
		body.target.yaw = angle_normalize_signed(body.target.yaw);
		body.target.pitch = angle_normalize_signed(body.target.pitch);

		// normalizing head angles
		head.current.yaw = angle_normalize_signed(head.current.yaw);
		head.current.pitch = angle_normalize_signed(head.current.pitch);
		head.target.yaw = angle_normalize_signed(head.target.yaw);
		head.target.pitch = angle_normalize_signed(head.target.pitch);

		float body_speed = body.speed;
		if (current_action().change_body_speed())
			body_speed = current_action().body_speed();

		float head_speed = head.speed;
		if (current_action().change_head_speed())
			head_speed = current_action().head_speed();

#ifdef SIGHT_DEBUG
	if ( object().cName() == "level_prefix_stalker" ) {
		Msg				("[%6d][%s] BEFORE BODY [%f] -> [%f]",Device.dwTimeGlobal, object().cName().c_str(), object().movement().m_body.current.yaw,object().movement().m_body.target.yaw);
		Msg				("[%6d][%s] BEFORE HEAD [%f] -> [%f]",Device.dwTimeGlobal, object().cName().c_str(), object().movement().m_head.current.yaw,object().movement().m_head.target.yaw);
	}
#endif // #ifdef SIGHT_DEBUG

		//static CStatGraph* s_stats_graph	= 0;
		//if ( !s_stats_graph ) {
		//	s_stats_graph					= xr_new<CStatGraph>();
		//	s_stats_graph->SetRect			(0, 1024-68, 1280, 68, 0xff000000, 0xff000000);
		//	s_stats_graph->SetMinMax		(-PI, PI, 1000);
		//	s_stats_graph->SetStyle			(CStatGraph::stBarLine);
		//	s_stats_graph->AppendSubGraph	(CStatGraph::stCurve);
		//	s_stats_graph->AppendSubGraph	(CStatGraph::stCurve);
		//}

		//s_stats_graph->AppendItem			( angle_normalize_signed(head.current.yaw),   0xff00ff00, 0 );
		//s_stats_graph->AppendItem			( angle_normalize_signed(head.current.pitch), 0xffff0000, 1 );

#ifdef DEBUG
	if ( g_ai_dbg_sight )
		Msg							( "%6d [%s] before body[%f]->[%f], head[%f]->[%f]", Device.dwTimeGlobal, object().cName().c_str(), body.current.yaw, body.target.yaw, head.current.yaw, head.target.yaw );
#endif // #ifdef DEBUG
		vfValidateAngleDependency(body.current.yaw, body.target.yaw, head.current.yaw);
#ifdef DEBUG
	if ( g_ai_dbg_sight )
		Msg							( "%6d [%s] after  body[%f]->[%f], head[%f]->[%f]", Device.dwTimeGlobal, object().cName().c_str(), body.current.yaw, body.target.yaw, head.current.yaw, head.target.yaw );
#endif // #ifdef DEBUG

		if (g_ai_smooth_anims && time_delta > EPS_S && time_delta < 0.25f)
		{
			const bool is_free = (object().movement().mental_state() == MonsterSpace::eMentalStateFree);
			const float body_smooth = is_free ? 0.24f : 0.13f;
			const float head_smooth = is_free ? 0.14f : 0.075f;

			const float eff_body_yaw_speed = select_speed(
				angle_difference(body.current.yaw, body.target.yaw), body_speed,
				m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle());
			const float eff_body_pitch_speed = select_speed(
				angle_difference(body.current.pitch, body.target.pitch), body_speed,
				m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle());
			const float eff_head_yaw_speed = select_speed(
				angle_difference(head.current.yaw, head.target.yaw), head_speed,
				m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle());
			const float eff_head_pitch_speed = select_speed(
				angle_difference(head.current.pitch, head.target.pitch), head_speed,
				m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle());

			smooth_damp_angle(body.current.yaw, body.target.yaw, m_body_yaw_vel, _max(eff_body_yaw_speed, 0.5f), body_smooth, time_delta);
			smooth_damp_angle(body.current.pitch, body.target.pitch, m_body_pitch_vel, _max(eff_body_pitch_speed, 0.5f), body_smooth, time_delta);
			smooth_damp_angle(head.current.yaw, head.target.yaw, m_head_yaw_vel, _max(eff_head_yaw_speed, 0.5f), head_smooth, time_delta);
			smooth_damp_angle(head.current.pitch, head.target.pitch, m_head_pitch_vel, _max(eff_head_pitch_speed, 0.5f), head_smooth, time_delta);

			// Update procedural turn banking and acceleration/braking pitch lean
			float cur_speed = 0.f;
			if (CCharacterPhysicsSupport* cps = object().character_physics_support())
			{
				if (CPHMovementControl* mc = cps->movement())
					cur_speed = clampr(object().movement().speed(mc), 0.f, 7.f);
			}

			if (!m_smooth_state_init)
			{
				m_prev_move_speed = cur_speed;
				m_smooth_accel = 0.f;
				m_smooth_bank = 0.f;
				m_smooth_pitch_lean = 0.f;
				m_smooth_state_init = true;
			}
			else
			{
				const float raw_accel = clampr((cur_speed - m_prev_move_speed) / _max(time_delta, 0.005f), -6.f, 6.f);
				m_prev_move_speed = cur_speed;
				const float accel_alpha = 1.f - expf(-time_delta * 7.f);
				m_smooth_accel += (raw_accel - m_smooth_accel) * accel_alpha;

				const bool allow_lean =
					(g_ai_anim_lean_strength > EPS_S) &&
					(m_aiming_type == aiming_none) &&
					!object().animation_movement_controlled() &&
					(object().movement().body_state() == MonsterSpace::eBodyStateStand);

				float target_bank = 0.f;
				float target_pitch = 0.f;
				if (allow_lean)
				{
					const float speed_factor = clampr(cur_speed / 3.5f, 0.f, 1.f);
					target_bank = clampr(m_body_yaw_vel * 0.045f * speed_factor, -0.12f, 0.12f) * g_ai_anim_lean_strength;
					target_pitch = clampr(-m_smooth_accel * 0.018f, -0.09f, 0.09f) * g_ai_anim_lean_strength;
				}

				const float lean_alpha = 1.f - expf(-time_delta * 9.f);
				m_smooth_bank += (target_bank - m_smooth_bank) * lean_alpha;
				m_smooth_pitch_lean += (target_pitch - m_smooth_pitch_lean) * lean_alpha;
			}
		}
		else
		{
			if (!g_ai_smooth_anims || time_delta >= 0.25f)
				reset_smooth_state();

			m_object->angle_lerp_bounds(body.current.yaw, body.target.yaw,
			                            select_speed(angle_difference(body.current.yaw, body.target.yaw), body_speed,
			                                         m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle()),
			                            time_delta);
			m_object->angle_lerp_bounds(body.current.pitch, body.target.pitch,
			                            select_speed(angle_difference(body.current.pitch, body.target.pitch), body_speed,
			                                         m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle()),
			                            time_delta);

			m_object->angle_lerp_bounds(head.current.yaw, head.target.yaw,
			                            select_speed(angle_difference(head.current.yaw, head.target.yaw), head_speed,
			                                         m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle()),
			                            time_delta);
			m_object->angle_lerp_bounds(head.current.pitch, head.target.pitch,
			                            select_speed(angle_difference(head.current.pitch, head.target.pitch), head_speed,
			                                         m_object->aim_min_speed(), m_object->aim_min_angle(), m_object->aim_max_angle()),
			                            time_delta);
		}

#ifdef DEBUG
	if ( g_ai_dbg_sight )
		Msg							( "%6d [%s] after2 body[%f]->[%f], head[%f]->[%f]", Device.dwTimeGlobal, object().cName().c_str(), body.current.yaw, body.target.yaw, head.current.yaw, head.target.yaw );
#endif // #ifdef DEBUG

#ifdef SIGHT_DEBUG
	// normalizing torso angles
	body.current.yaw	= angle_normalize_signed	(body.current.yaw);
	body.current.pitch	= angle_normalize_signed	(body.current.pitch);

	// normalizing head angles
	head.current.yaw	= angle_normalize_signed	(head.current.yaw);
	head.current.pitch	= angle_normalize_signed	(head.current.pitch);

	if ( object().cName() == "level_prefix_stalker" ) {
		Msg				("[%6d][%s] AFTER  BODY [%f] -> [%f]",			Device.dwTimeGlobal, object().cName().c_str(),object().movement().m_body.current.yaw,object().movement().m_body.target.yaw);
		Msg				("[%6d][%s] AFTER  HEAD [%f][%f] -> [%f][%f]",	Device.dwTimeGlobal, object().cName().c_str(), object().movement().m_head.current.yaw,object().movement().m_head.current.pitch,object().movement().m_head.target.yaw,object().movement().m_head.target.pitch);
	}
#endif // #ifdef SIGHT_DEBUG

		if (enabled())
		{
			compute_aiming(time_delta, head_speed);
			current_action().on_frame();
		}

#ifdef DEBUG
	if ( g_ai_dbg_sight )
		Msg							( "%6d [%s] after3 body[%f]->[%f], head[%f]->[%f]", Device.dwTimeGlobal, object().cName().c_str(), body.current.yaw, body.target.yaw, head.current.yaw, head.target.yaw );
#endif // #ifdef DEBUG

		if (object().animation_movement_controlled())
			return;

#ifdef HOLDERCUSTOM_NEW
		/* Don't update m_object->XFORM() here. Holder will update. */
		if (m_object->cast_stalker() && m_object->cast_stalker()->Holder())
			return;
#endif

		Fmatrix& m = m_object->XFORM();
		float h = -body.current.yaw;
		float _sh = _sin(h), _ch = _cos(h);
		m.i.set(_ch, 0.f, _sh);
		m._14_ = 0.f;
		m.j.set(0.f, 1.f, 0.f);
		m._24_ = 0.f;
		m.k.set(-_sh, 0.f, _ch);
		m._34_ = 0.f;

	STOP_PROFILE
}

void CSightManager::setup(const CSightAction& sight_action)
{
	if (m_actions.size() > 1)
		clear();

	if (!m_actions.empty() && (*(*m_actions.begin()).second == sight_action))
		return;

	clear();
	add_action(0, xr_new<CSightControlAction>(1.f, u32(-1), sight_action));
}

void CSightManager::update()
{
	START_PROFILE("Sight Manager", PROF_CAT(AI))
		if (!enabled())
			return;

		if (!fis_zero(object().movement().speed()))
		{
			m_turning_in_place = false;
			inherited::update();
			return;
		}

		if (!m_turning_in_place)
		{
			if (angle_difference(object().movement().m_body.current.yaw, object().movement().m_head.current.yaw) > (
				left_angle(-object().movement().m_head.current.yaw, -object().movement().m_body.current.yaw)
					? m_max_left_angle
					: m_max_right_angle))
			{
				m_turning_in_place = true;
				//			Msg				("%6d started turning in place",Device.dwTimeGlobal);
				object().movement().m_body.target.yaw = object().movement().m_head.current.yaw;
			}
			else
				object().movement().m_body.target.yaw = object().movement().m_body.current.yaw;

			inherited::update();
			return;
		}

		if (angle_difference(object().movement().m_body.current.yaw, object().movement().m_head.target.yaw) > EPS_L)
		{
			//		object().movement().m_body.target.yaw	= object().movement().m_head.current.yaw;
			object().movement().m_body.target.yaw = object().movement().m_head.target.yaw;
		}
		else
		{
			m_turning_in_place = false;
			//		Msg					("%6d stopped turning in place",Device.dwTimeGlobal);
			object().movement().m_body.target.yaw = object().movement().m_body.current.yaw;
		}

		inherited::update();

	STOP_PROFILE
}

void CSightManager::remove_links(CObject* object)
{
	setup_actions::iterator I = actions().begin();
	setup_actions::iterator E = actions().end();
	for (; I != E; ++I)
		(*I).second->remove_links(object);
}

Fvector CSightManager::object_position() const
{
	CGameObject const* object = &current_action().object();
	Fvector look_pos;

	if (const_cast<CGameObject*>(object)->cast_actor())
		object->Visual()->dcast_PKinematics()->CalculateBBox(FALSE);

	object->Center(look_pos);

	const CEntityAlive* entity_alive = smart_cast<const CEntityAlive*>(object);
	if (!entity_alive || entity_alive->g_Alive())
	{
		look_pos.x = object->Position().x;
		look_pos.z = object->Position().z;
	}

	Fvector my_position = m_object->eye_matrix.c;
	Fvector target = look_pos;
	if (!aim_target(my_position, target, object))
		target = look_pos;

	return (target);
}

//#include "actor.h"
//CActor*			Actor()	;

Fvector CSightManager::aiming_position() const
{
	Fvector result;

#if 0
	Fmatrix								player_head;
	IKinematics* actor_kinematics		= smart_cast<IKinematics*>(Actor()->Visual());
	actor_kinematics->Bone_GetAnimPos	(player_head, actor_kinematics->LL_BoneID("bip01_head"), 1, false);
	player_head.mulA_43					(Actor()->XFORM());
	return								( player_head.c );
#endif // #if 0

#ifdef DEBUG
	result.set					(flt_max, flt_max, flt_max);
#endif // #ifdef DEBUG

	float const fake_distance = 10000.f;

	using namespace SightManager;

	switch (current_action().sight_type())
	{
	case eSightTypeCurrentDirection:
		{
			VERIFY2(_valid(object().Position()), make_string("[%f][%f][%f]", VPUSH(object().Position())));
			VERIFY2(_valid(-object().movement().m_head.current.yaw),
			        make_string("%f", -object().movement().m_head.current.yaw));
			VERIFY2(_valid(-object().movement().m_head.current.yaw),
			        make_string("%f", -object().movement().m_head.current.pitch));
			VERIFY(
				_valid(
					Fvector().setHP(
						-object().movement().m_head.current.yaw,
						-object().movement().m_head.current.pitch
					)
				)
			);
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch
				),
				fake_distance
			);

			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypePathDirection:
		{
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_head.target.yaw,
					-object().movement().m_head.target.pitch
				),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.target.yaw,
					-object().movement().m_head.target.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypeDirection:
		{
			VERIFY(_valid(current_action().vector3d()));
			result.mad(
				object().Position(),
				current_action().vector3d(),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f][%f] [%f]",
					VPUSH(object().Position()),
					VPUSH(current_action().vector3d()),
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypePosition:
	case eSightTypeFirePosition:
		{
			result = current_action().vector3d();
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f]",
					VPUSH(current_action().vector3d())
				)
			);
			VERIFY(_valid(current_action().vector3d()));
			break;
		}
	case eSightTypeObject:
		{
			result = object_position();
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f]",
					VPUSH(result)
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypeFireObject:
		{
			switch (current_action().state_fire_object())
			{
			case 0:
				{
					result = current_action().vector3d(); //object_position();
					VERIFY2(
						result.magnitude() < 100000.f,
						make_string(
							"[%f][%f][%f]",
							VPUSH(result)
						)
					);
					VERIFY(_valid(result));
					break;
				}
			case 1:
				{
					result = current_action().vector3d();
					VERIFY2(
						result.magnitude() < 100000.f,
						make_string(
							"[%f][%f][%f]",
							VPUSH(result)
						)
					);
					VERIFY(_valid(result));
					break;
				}
			default: NODEFAULT;
			}
			break;
		}
	case eSightTypeCover:
		{
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch
				),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypeSearch:
		{
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch
				),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypeLookOver:
		{
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch
				),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypeCoverLookOver:
		{
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch
				),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	case eSightTypeAnimationDirection:
		{
			result.mad(
				object().Position(),
				Fvector().setHP(
					-object().movement().m_body.current.yaw,
					-object().movement().m_body.current.pitch
				),
				fake_distance
			);
			VERIFY2(
				result.magnitude() < 100000.f,
				make_string(
					"[%f][%f][%f] [%f][%f] [%f]",
					VPUSH(object().Position()),
					-object().movement().m_head.current.yaw,
					-object().movement().m_head.current.pitch,
					fake_distance
				)
			);
			VERIFY(_valid(result));
			break;
		}
	default: NODEFAULT;
	}

	VERIFY2(
		result.magnitude() < 100000.f,
		make_string(
			"[%f][%f][%f] [%f][%f] [%f]",
			VPUSH(result)
		)
	);
	VERIFY(_valid(result));
	return (result);
}

static inline float lerp(float low, float high, float value)
{
	float result;
	if (low > high)
	{
		result = low - value;
		std::swap(low, high);
	}
	else
		result = low + value;;

	if (result >= high)
		return (high);

	if (result <= low)
		return (low);

	return (result);
}

void CSightManager::process_action(float const time_delta)
{
	VERIFY(_valid(time_delta));
	VERIFY(_valid(s_factor_lerp_speed));

	//	if ( current_action().sight_type() == SightManager::eSightTypeAnimationDirection ) {
	//		m_current.m_spine.m_rotation			= Fidentity;
	//		m_current.m_shoulder.m_rotation			= Fidentity;
	//		m_current.m_head.m_rotation				= Fidentity;
	//		return;
	//	}

	SBoneRotation const& head = object().movement().m_head;
	SBoneRotation const& body = object().movement().m_body;

	Fvector const& factors = current_action().use_torso_look() ? s_danger_factors : s_free_factors;
	VERIFY(_valid(factors));
	//	if ( object().cName() == "level_prefix_stalker" ) {
	//		Msg							("[%6d][%6d] [%f] + [%f] = [%f] ([%f])",  Device.dwFrame, Device.dwTimeGlobal, m_current.m_head.m_factor,		s_factor_lerp_speed*time_delta,		lerp ( m_current.m_head.m_factor,		factors.x, s_factor_lerp_speed*time_delta ), factors.x );
	//		Msg							("[%6d][%6d] [%f] + [%f] = [%f] ([%f])",  Device.dwFrame, Device.dwTimeGlobal, m_current.m_shoulder.m_factor,	s_factor_lerp_speed*time_delta,		lerp ( m_current.m_shoulder.m_factor,	factors.y, s_factor_lerp_speed*time_delta ), factors.y );
	//		Msg							("[%6d][%6d] [%f] + [%f] = [%f] ([%f])",  Device.dwFrame, Device.dwTimeGlobal, m_current.m_spine.m_factor,	s_factor_lerp_speed*time_delta,		lerp ( m_current.m_spine.m_factor,		factors.z, s_factor_lerp_speed*time_delta ), factors.z );
	//	}

	VERIFY(_valid(m_current.m_head.m_factor));
	m_current.m_head.m_factor = lerp(m_current.m_head.m_factor, factors.x, s_factor_lerp_speed * time_delta);
	VERIFY(_valid(m_current.m_head.m_factor));

	VERIFY(_valid(m_current.m_shoulder.m_factor));
	m_current.m_shoulder.m_factor = lerp(m_current.m_shoulder.m_factor, factors.y, s_factor_lerp_speed * time_delta);
	VERIFY(_valid(m_current.m_shoulder.m_factor));

	VERIFY(_valid(m_current.m_spine.m_factor));
	m_current.m_spine.m_factor = lerp(m_current.m_spine.m_factor, factors.z, s_factor_lerp_speed * time_delta);
	VERIFY(_valid(m_current.m_spine.m_factor));

	Fvector const angles =
		Fvector().set(
			angle_normalize_signed(-(head.current.pitch - body.current.pitch)),
			angle_normalize_signed(-(head.current.yaw - body.current.yaw)),
			angle_normalize_signed(head.current.roll - body.current.roll)
		);

	if (g_ai_smooth_anims && time_delta <= EPS_S)
		return;

	if (g_ai_smooth_anims && time_delta < 0.25f)
	{
		Fvector head_angles = Fvector(angles).mul(m_current.m_head.m_factor);
		Fvector shoulder_angles = Fvector(angles).mul(m_current.m_shoulder.m_factor);
		Fvector spine_angles = Fvector(angles).mul(m_current.m_spine.m_factor);

		// Apply procedural turn banking and acceleration/braking lean to spine with subtle upper-body counter-stabilization
		spine_angles.x += m_smooth_pitch_lean;
		spine_angles.z += m_smooth_bank;
		shoulder_angles.z -= m_smooth_bank * 0.35f;

		Fmatrix target_head, target_shoulder, target_spine;
		target_head.setXYZ(head_angles);
		target_shoulder.setXYZ(shoulder_angles);
		target_spine.setXYZ(spine_angles);

		// Staggered stiffness: head leads gaze, shoulders follow, spine carries torso weight
		slerp_matrix_exp(m_current.m_head.m_rotation, target_head, 18.f, time_delta);
		slerp_matrix_exp(m_current.m_shoulder.m_rotation, target_shoulder, 11.f, time_delta);
		slerp_matrix_exp(m_current.m_spine.m_rotation, target_spine, 8.f, time_delta);
	}
	else
	{
		m_current.m_head.m_rotation.setXYZ(Fvector(angles).mul(m_current.m_head.m_factor));
		m_current.m_shoulder.m_rotation.setXYZ(Fvector(angles).mul(m_current.m_shoulder.m_factor));
		m_current.m_spine.m_rotation.setXYZ(Fvector(angles).mul(m_current.m_spine.m_factor));
	}
}

void CSightManager::compute_aiming(float const time_delta, float const angular_speed)
{
	switch (m_aiming_type)
	{
	case aiming_none:
		{
			process_action(time_delta);
			return;
		}
	case aiming_weapon:
		{
			if (!enabled())
				return;

			if (current_action().sight_type() == SightManager::eSightTypeAnimationDirection)
			{
				m_target.m_spine.m_rotation = Fidentity;
				m_target.m_shoulder.m_rotation = Fidentity;
				m_target.m_head.m_rotation = Fidentity;
				break;
			}

			if (!object().best_weapon())
			{
				m_target.m_spine.m_rotation = Fidentity;
				m_target.m_shoulder.m_rotation = Fidentity;
				m_target.m_head.m_rotation = Fidentity;
				break;
			}

			VERIFY(m_animation_id.size());
			VERIFY(m_animation_frame != animation_frame_none);

			bool forward_blend_callbacks = object().animation().forward_blend_callbacks();
			bool backward_blend_callbacks = object().animation().backward_blend_callbacks();
			object().animation().remove_bone_callbacks();
			VERIFY(object().best_weapon());
			VERIFY(smart_cast<CWeapon const*>(object().best_weapon()));
			VERIFY(_valid(aiming_position()));
			aimers::weapon aimer(
				&object(),
				m_animation_id.c_str(),
				m_animation_frame == animation_frame_start,
				aiming_position(),
				pSettings->r_string(object().cNameSect().c_str(), "bone_spin"),
				pSettings->r_string(object().cNameSect().c_str(), "bone_shoulder"),
				pSettings->r_string(object().cNameSect().c_str(), "weapon_bone0"),
				pSettings->r_string(object().cNameSect().c_str(), "weapon_bone2"),
				*smart_cast<CWeapon const*>(object().best_weapon())
			);
			if (forward_blend_callbacks)
				object().animation().assign_bone_blend_callbacks(true);
			else
			{
				if (backward_blend_callbacks)
					object().animation().assign_bone_blend_callbacks(false);
				else
					object().animation().assign_bone_callbacks();
			}

			m_target.m_spine.m_rotation = aimer.get_bone(0);
			m_target.m_shoulder.m_rotation = aimer.get_bone(1);
			m_target.m_head.m_rotation = Fidentity;

			if (!forward_blend_callbacks && !backward_blend_callbacks)
			{
				if (!fis_zero(time_delta))
					slerp_rotations(time_delta, angular_speed);

				break;
			}

			m_current.m_head.m_rotation = m_target.m_head.m_rotation;
			m_current.m_shoulder.m_rotation = m_target.m_shoulder.m_rotation;
			m_current.m_spine.m_rotation = m_target.m_spine.m_rotation;

			break;
		}
	case aiming_head:
		{
			if (!enabled())
				return;

			if (current_action().sight_type() == SightManager::eSightTypeAnimationDirection)
			{
				m_target.m_spine.m_rotation = Fidentity;
				m_target.m_shoulder.m_rotation = Fidentity;
				m_target.m_head.m_rotation = Fidentity;
				break;
			}

			VERIFY(m_animation_id.size());
			VERIFY(m_animation_frame != animation_frame_none);
			LPCSTR bones[] =
			{
				pSettings->r_string(object().cNameSect().c_str(), "bone_spin"),
				pSettings->r_string(object().cNameSect().c_str(), "bone_shoulder"),
				pSettings->r_string(object().cNameSect().c_str(), "bone_head"),
			};

			bool forward_blend_callbacks = object().animation().forward_blend_callbacks();
			bool backward_blend_callbacks = object().animation().backward_blend_callbacks();
			object().animation().remove_bone_callbacks();
			VERIFY(_valid(aiming_position()));
			aimers::bone<3> aimer(
				&object(),
				m_animation_id.c_str(),
				m_animation_frame == animation_frame_start,
				aiming_position(),
				bones
			);
			if (forward_blend_callbacks)
				object().animation().assign_bone_blend_callbacks(true);
			else
			{
				if (backward_blend_callbacks)
					object().animation().assign_bone_blend_callbacks(false);
				else
					object().animation().assign_bone_callbacks();
			}

			m_target.m_spine.m_rotation = aimer.get_bone(0);
			m_target.m_shoulder.m_rotation = aimer.get_bone(1);
			m_target.m_head.m_rotation = aimer.get_bone(2);

			if (!forward_blend_callbacks && !backward_blend_callbacks)
			{
				if (!fis_zero(time_delta))
				{
#ifdef DEBUG
					Msg						( "!animation movement controller wasn't created" );
#endif // #ifdef DEBUG
					if (m_object->animation_movement())
						slerp_rotations(time_delta, m_object->animation_movement()->IsBlending() ? .1f : angular_speed);
				}

				break;
			}

			m_current.m_head.m_rotation = m_target.m_head.m_rotation;
			m_current.m_shoulder.m_rotation = m_target.m_shoulder.m_rotation;
			m_current.m_spine.m_rotation = m_target.m_spine.m_rotation;

			break;
		}
	default: NODEFAULT;
	}
}

static void slerp_rotations(float const time_delta, float const angular_speed, Fmatrix& current, Fmatrix const& target)
{
	VERIFY(!fis_zero(time_delta));
	VERIFY(!fis_zero(angular_speed));

	Fquaternion left;
	left.set(current);

	Fquaternion right;
	right.set(target);

	Fquaternion left_inversed;
	left_inversed.inverse(left);

	Fquaternion difference;
	difference.mul(right, left_inversed);

	Fvector axe;
	float angle;
	difference.get_axis_angle(axe, angle);

	if (fis_zero(angle))
	{
		current = target;
		return;
	}

	float factor = 0.f;
	if (g_ai_smooth_anims && time_delta < 0.25f)
	{
		// Exponential ease-out capped by angular_speed so weapon/head aiming settles smoothly without hard stops
		const float max_factor = clampr((angular_speed * time_delta) / _max(_abs(angle), EPS_L), 0.f, 1.f);
		const float exp_rate = clampr(angular_speed * 2.5f, 4.f, 18.f);
		const float exp_factor = 1.f - expf(-time_delta * exp_rate);
		factor = _min(max_factor, exp_factor);
	}
	else
	{
		float const test_angle = clampr(_abs(angle), EPS_L, PI);
		float speed = angular_speed;
		float const test_speed = PI / 36.f;
		float const min_speed = PI / 180.f;
		if (angular_speed > test_speed)
		{
			if (test_angle < test_speed)
			{
				speed = test_angle;
				if ((speed < angular_speed) && (speed < min_speed))
					speed = min_speed;
			}
		}

		factor = clampr(time_delta / (angle / speed), 0.f, 1.f);
	}

	if (fsimilar(1.f, factor))
	{
		current = target;
		return;
	}

	Fquaternion result;
	result.slerp(left, right, factor);

	current.rotation(result);
}

void CSightManager::slerp_rotations(float const time_delta, float const angular_speed)
{
	::slerp_rotations(time_delta, angular_speed, m_current.m_spine.m_rotation, m_target.m_spine.m_rotation);
	::slerp_rotations(time_delta, angular_speed, m_current.m_shoulder.m_rotation, m_target.m_shoulder.m_rotation);
	::slerp_rotations(time_delta, angular_speed, m_current.m_head.m_rotation, m_target.m_head.m_rotation);
}

void CSightManager::adjust_orientation()
{
	m_current.m_spine.m_rotation = Fidentity;
	m_current.m_shoulder.m_rotation = Fidentity;
	m_current.m_head.m_rotation = Fidentity;

	m_target.m_spine.m_rotation = Fidentity;
	m_target.m_shoulder.m_rotation = Fidentity;
	m_target.m_head.m_rotation = Fidentity;

	reset_smooth_state();

	SBoneRotation& body = object().movement().m_body;
	object().XFORM().getXYZ(body.current.pitch, body.current.yaw, body.current.roll);
	body.current.pitch *= -1.f;
	body.current.yaw *= -1.f;
	body.current.roll = 0.f;
	body.target = body.current;

	SBoneRotation& head = object().movement().m_head;
	head.current = body.current;
	head.target = head.current;
}

void CSightManager::enable(bool const value)
{
	if (value == m_enabled)
		return;

	m_enabled = value;
	//	Msg					("[%d][%s] sight_enabled[%c]", Device.dwTimeGlobal, object().cName().c_str(), value ? '+' : '-');

	if (!m_enabled)
		return;

	if (!object().animation_movement())
		return;

	adjust_orientation();
}
