////////////////////////////////////////////////////////////////////////////
//	Module 		: stalker_animation_callbacks.cpp
//	Created 	: 25.02.2003
//  Modified 	: 19.11.2004
//	Author		: Dmitriy Iassenev
//	Description : Stalker animation manager : bone callbacks
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "stalker_animation_manager.h"
#include "ai/stalker/ai_stalker.h"
#include "sight_manager.h"
#include "stalker_movement_manager_smart_cover.h"
#include "game_object_space.h"
#include "effectorshot.h"

typedef CStalkerAnimationManager::callback_params callback_params;

extern BOOL g_ai_hit_flinch;

static IC void apply_bone_hit_flinch(CBoneInstance* bone, const callback_params* parameter)
{
	if (!g_ai_hit_flinch || !parameter || parameter->m_flinch_weight <= 0.f || !parameter->m_object)
		return;
	const CAI_Stalker* st = parameter->m_object;
	if (!st->g_Alive() || st->wounded())
		return;
	const Fvector flinch = st->hit_flinch_angles();
	if (!_valid(flinch) || flinch.square_magnitude() <= 1e-6f)
		return;

	Fvector a;
	a.mul(flinch, parameter->m_flinch_weight);
	Fmatrix flinch_m;
	flinch_m.setXYZ(a.x, a.y, a.z);
	if (_valid(flinch_m))
		bone->mTransform.mulA_43(flinch_m);
}

static void _BCL callback_rotation(CBoneInstance* bone)
{
	if (!_valid( bone->mTransform )) return;
	R_ASSERT(_valid( bone->mTransform ));
	callback_params* parameter = static_cast<callback_params*>(bone->callback_param());
	VERIFY(parameter);
	VERIFY(parameter->m_rotation);
	VERIFY(parameter->m_object);

	if (!parameter || !_valid(*parameter->m_rotation))
	{
		return;
	}

	CAI_Stalker const* object = parameter->m_object;
	if (!object->sight().enabled())
		return;

	Fvector position = bone->mTransform.c;
	R_ASSERT(_valid( *parameter->m_rotation ));
	bone->mTransform.mulA_43(*parameter->m_rotation);
	apply_bone_hit_flinch(bone, parameter);
	CWeaponShotEffector& effector = object->weapon_shot_effector();
	if (!effector.IsActive())
	{
		bone->mTransform.c = position;
		R_ASSERT(_valid( bone->mTransform ));
		return;
	}

	Fvector angles;
	effector.GetDeltaAngle(angles);
	angles.x = angle_normalize_signed(angles.x);
	angles.y = angle_normalize_signed(angles.y);
	angles.z = angle_normalize_signed(angles.z);

	if (object->movement().current_params().cover())
		angles.mul(0.f);
	else
		angles.mul(.1f);

	Fmatrix effector_transform;
	effector_transform.setXYZ(angles);
	R_ASSERT(_valid( effector_transform ));
	bone->mTransform.mulA_43(effector_transform);
	bone->mTransform.c = position;
	R_ASSERT(_valid( bone->mTransform ));
}

static void _BCL callback_rotation_blend(CBoneInstance* const bone)
{
	R_ASSERT(_valid( bone->mTransform ));

	callback_params* parameter = static_cast<callback_params*>(bone->callback_param());
	VERIFY(parameter);
	VERIFY(parameter->m_rotation);
	VERIFY(parameter->m_object);
	VERIFY(parameter->m_blend);
	//	VERIFY2							( *parameter->m_blend, make_string( "%d %s[%s]", Device.dwTimeGlobal, parameter->m_object->cName().c_str(), parameter->m_object->g_Alive() ? "+" : "-") );

	float multiplier = 1.f;
	if (*parameter->m_blend)
	{
		CBlend const& blend = **parameter->m_blend;
		multiplier = blend.timeCurrent / blend.timeTotal;
	}

	VERIFY(multiplier >= 0.f);
	VERIFY(multiplier <= 1.f);
	multiplier = parameter->m_forward ? multiplier : (1.f - multiplier);

#if 0
	Fmatrix rotation				= *parameter->m_rotation;
	Fvector							angles;
	rotation.getXYZ					(angles);
	angles.mul						(multiplier);
	rotation.setXYZ					(angles);
#else // #if 0
	Fquaternion left;
	left.set(Fidentity);

	Fquaternion right;
	right.set(*parameter->m_rotation);

	Fquaternion result;
	result.slerp(left, right, multiplier);

	Fmatrix rotation;
	rotation.rotation(result);
#endif // #if 0

	Fvector position = bone->mTransform.c;
	R_ASSERT(_valid( rotation ));
	bone->mTransform.mulA_43(rotation);
	apply_bone_hit_flinch(bone, parameter);
	bone->mTransform.c = position;
	R_ASSERT(_valid( bone->mTransform ));
}

void CStalkerAnimationManager::assign_bone_callbacks()
{
	IKinematics* kinematics = smart_cast<IKinematics*>(m_visual);
	VERIFY(kinematics);

#ifdef DEBUG
	m_head_params.invalidate		();
	m_shoulder_params.invalidate	();
	m_spine_params.invalidate		();
#endif // #ifdef DEBUG

	LPCSTR section = *object().cNameSect();

	m_head_params.m_rotation = &object().sight().current_head_rotation();
	m_head_params.m_object = &object();
	m_head_params.m_blend = 0;
	m_head_params.m_flinch_weight = 0.50f;
	m_head_params.m_forward = true;

	int head_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
	kinematics->LL_GetBoneInstance(u16(head_bone)).set_callback(bctCustom, &callback_rotation, &m_head_params);

	m_shoulder_params.m_rotation = &object().sight().current_shoulder_rotation();
	m_shoulder_params.m_object = &object();
	m_shoulder_params.m_blend = 0;
	m_shoulder_params.m_flinch_weight = 0.45f;
	m_shoulder_params.m_forward = true;

	int shoulder_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_shoulder"));
	kinematics->LL_GetBoneInstance(u16(shoulder_bone)).set_callback(bctCustom, &callback_rotation, &m_shoulder_params);

	m_spine_params.m_rotation = &object().sight().current_spine_rotation();
	m_spine_params.m_object = &object();
	m_spine_params.m_blend = 0;
	m_spine_params.m_flinch_weight = 0.30f;
	m_spine_params.m_forward = true;

	int spine_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_spin"));
	kinematics->LL_GetBoneInstance(u16(spine_bone)).set_callback(bctCustom, &callback_rotation, &m_spine_params);

	//	remove_bone_callbacks	();
}

void CStalkerAnimationManager::assign_bone_blend_callbacks(bool const& forward_direction)
{
	IKinematics* kinematics = smart_cast<IKinematics*>(m_visual);
	VERIFY(kinematics);

#ifdef DEBUG
	m_head_params.invalidate		();
	m_shoulder_params.invalidate	();
	m_spine_params.invalidate		();
#endif // #ifdef DEBUG

	LPCSTR section = *object().cNameSect();

	m_head_params.m_rotation = &object().sight().current_head_rotation();
	m_head_params.m_object = &object();
	m_head_params.m_blend = &global().blend();
	m_head_params.m_flinch_weight = 0.50f;
	m_head_params.m_forward = forward_direction;

	int head_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
	kinematics->LL_GetBoneInstance(u16(head_bone)).set_callback(bctCustom, &callback_rotation_blend, &m_head_params);

	m_shoulder_params.m_rotation = &object().sight().current_shoulder_rotation();
	m_shoulder_params.m_object = &object();
	m_shoulder_params.m_blend = &global().blend();
	m_shoulder_params.m_flinch_weight = 0.45f;
	m_shoulder_params.m_forward = forward_direction;

	int shoulder_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_shoulder"));
	kinematics->LL_GetBoneInstance(u16(shoulder_bone)).set_callback(bctCustom, &callback_rotation_blend,
	                                                                &m_shoulder_params);

	m_spine_params.m_rotation = &object().sight().current_spine_rotation();
	m_spine_params.m_object = &object();
	m_spine_params.m_blend = &global().blend();
	m_spine_params.m_flinch_weight = 0.30f;
	m_spine_params.m_forward = forward_direction;

	int spine_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_spin"));
	kinematics->LL_GetBoneInstance(u16(spine_bone)).set_callback(bctCustom, &callback_rotation_blend, &m_spine_params);

	//	remove_bone_callbacks	();
}

void CStalkerAnimationManager::remove_bone_callbacks()
{
	IKinematics* kinematics = smart_cast<IKinematics*>(m_visual);
	VERIFY(kinematics);

#ifdef DEBUG
	m_head_params.invalidate		();
	m_shoulder_params.invalidate	();
	m_spine_params.invalidate		();
#endif // #ifdef DEBUG

	LPCSTR section = *object().cNameSect();

	int head_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
	kinematics->LL_GetBoneInstance(u16(head_bone)).set_callback(bctCustom, 0, 0);

	int shoulder_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_shoulder"));
	kinematics->LL_GetBoneInstance(u16(shoulder_bone)).set_callback(bctCustom, 0, 0);

	int spin_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_spin"));
	kinematics->LL_GetBoneInstance(u16(spin_bone)).set_callback(bctCustom, 0, 0);
}

bool CStalkerAnimationManager::forward_blend_callbacks() const
{
	if (!m_head_params.m_blend)
		return (false);

	return (m_head_params.m_forward);
}

bool CStalkerAnimationManager::backward_blend_callbacks() const
{
	if (!m_head_params.m_blend)
		return (false);

	return (!m_head_params.m_forward);
}

void CStalkerAnimationManager::clear_unsafe_callbacks()
{
	if (!m_head_params.m_blend)
		return;

	assign_bone_callbacks();
}
