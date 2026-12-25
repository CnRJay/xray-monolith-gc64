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
	if (!_valid(bone->mTransform))
		return;
	callback_params* parameter = static_cast<callback_params*>(bone->callback_param());
	if (!parameter)
		return;

	Fmatrix const* const rot_ptr = parameter->m_rotation;
	CAI_Stalker const* const object = parameter->m_object;
	if (!rot_ptr || !object)
		return;

	const Fmatrix rot = *rot_ptr;
	if (!_valid(rot))
		return;

	if (!object->sight().enabled())
		return;

	Fvector position = bone->mTransform.c;
	bone->mTransform.mulA_43(rot);
	apply_bone_hit_flinch(bone, parameter);
	CWeaponShotEffector& effector = object->weapon_shot_effector();
	if (effector.IsActive())
	{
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
		if (_valid(effector_transform))
			bone->mTransform.mulA_43(effector_transform);
	}
	bone->mTransform.c = position;

	if (parameter->m_is_head)
		const_cast<CAI_Stalker*>(object)->LookAtActor(bone);
}

static void _BCL callback_rotation_blend(CBoneInstance* const bone)
{
	if (!_valid(bone->mTransform))
		return;

	callback_params* parameter = static_cast<callback_params*>(bone->callback_param());
	if (!parameter)
		return;

	Fmatrix const* const rot_ptr = parameter->m_rotation;
	CAI_Stalker const* const object = parameter->m_object;
	CBlend const* const* const blend_pp = parameter->m_blend;
	const bool forward = parameter->m_forward;
	if (!rot_ptr || !object)
		return;

	const Fmatrix rot_src = *rot_ptr;
	if (!_valid(rot_src))
		return;

	float multiplier = 1.f;
	if (blend_pp)
	{
		// Single load of the blend pointer to avoid TOCTOU null dereference if GameThread clears it
		CBlend const* const blend_ptr = *reinterpret_cast<CBlend const* volatile const*>(blend_pp);
		if (blend_ptr)
		{
			const float time_total = blend_ptr->timeTotal;
			const float time_current = blend_ptr->timeCurrent;
			if (_valid(time_total) && _valid(time_current) && time_total > EPS_S)
				multiplier = clampr(time_current / time_total, 0.f, 1.f);
		}
	}

	multiplier = forward ? multiplier : (1.f - multiplier);
	clamp(multiplier, 0.f, 1.f);

#if 0
	Fmatrix rotation				= rot_src;
	Fvector							angles;
	rotation.getXYZ					(angles);
	angles.mul						(multiplier);
	rotation.setXYZ					(angles);
#else // #if 0
	Fquaternion left;
	left.set(Fidentity);

	Fquaternion right;
	right.set(rot_src);

	Fquaternion result;
	result.slerp(left, right, multiplier);

	Fmatrix rotation;
	rotation.rotation(result);
#endif // #if 0

	if (!_valid(rotation))
		return;

	Fvector position = bone->mTransform.c;
	bone->mTransform.mulA_43(rotation);
	apply_bone_hit_flinch(bone, parameter);
	bone->mTransform.c = position;
}

void CStalkerAnimationManager::assign_bone_callbacks()
{
	IKinematics* kinematics = smart_cast<IKinematics*>(m_visual);
	VERIFY(kinematics);
	if (!kinematics)
		return;

	LPCSTR section = *object().cNameSect();

	m_head_params.m_rotation = &object().sight().current_head_rotation();
	m_head_params.m_object = &object();
	m_head_params.m_blend = 0;
	m_head_params.m_flinch_weight = 0.50f;
	m_head_params.m_forward = true;
	m_head_params.m_is_head = true;

	int head_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
	if (head_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(head_bone)).set_callback(bctCustom, &callback_rotation, &m_head_params);

	m_shoulder_params.m_rotation = &object().sight().current_shoulder_rotation();
	m_shoulder_params.m_object = &object();
	m_shoulder_params.m_blend = 0;
	m_shoulder_params.m_flinch_weight = 0.45f;
	m_shoulder_params.m_forward = true;
	m_shoulder_params.m_is_head = false;

	int shoulder_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_shoulder"));
	if (shoulder_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(shoulder_bone)).set_callback(bctCustom, &callback_rotation, &m_shoulder_params);

	m_spine_params.m_rotation = &object().sight().current_spine_rotation();
	m_spine_params.m_object = &object();
	m_spine_params.m_blend = 0;
	m_spine_params.m_flinch_weight = 0.30f;
	m_spine_params.m_forward = true;
	m_spine_params.m_is_head = false;

	int spine_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_spin"));
	if (spine_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(spine_bone)).set_callback(bctCustom, &callback_rotation, &m_spine_params);

	//	remove_bone_callbacks	();
}

void CStalkerAnimationManager::assign_bone_blend_callbacks(bool const& forward_direction)
{
	IKinematics* kinematics = smart_cast<IKinematics*>(m_visual);
	VERIFY(kinematics);
	if (!kinematics)
		return;

	LPCSTR section = *object().cNameSect();

	m_head_params.m_rotation = &object().sight().current_head_rotation();
	m_head_params.m_object = &object();
	m_head_params.m_blend = &global().blend();
	m_head_params.m_flinch_weight = 0.50f;
	m_head_params.m_forward = forward_direction;
	m_head_params.m_is_head = true;

	int head_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
	if (head_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(head_bone)).set_callback(bctCustom, &callback_rotation_blend, &m_head_params);

	m_shoulder_params.m_rotation = &object().sight().current_shoulder_rotation();
	m_shoulder_params.m_object = &object();
	m_shoulder_params.m_blend = &global().blend();
	m_shoulder_params.m_flinch_weight = 0.45f;
	m_shoulder_params.m_forward = forward_direction;
	m_shoulder_params.m_is_head = false;

	int shoulder_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_shoulder"));
	if (shoulder_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(shoulder_bone)).set_callback(bctCustom, &callback_rotation_blend,
		                                                                &m_shoulder_params);

	m_spine_params.m_rotation = &object().sight().current_spine_rotation();
	m_spine_params.m_object = &object();
	m_spine_params.m_blend = &global().blend();
	m_spine_params.m_flinch_weight = 0.30f;
	m_spine_params.m_forward = forward_direction;
	m_spine_params.m_is_head = false;

	int spine_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_spin"));
	if (spine_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(spine_bone)).set_callback(bctCustom, &callback_rotation_blend, &m_spine_params);

	//	remove_bone_callbacks	();
}

void CStalkerAnimationManager::remove_bone_callbacks()
{
	IKinematics* kinematics = smart_cast<IKinematics*>(m_visual);
	VERIFY(kinematics);
	if (!kinematics)
		return;

	LPCSTR section = *object().cNameSect();

	int head_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_head"));
	if (head_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(head_bone)).set_callback(bctCustom, 0, 0);

	int shoulder_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_shoulder"));
	if (shoulder_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(shoulder_bone)).set_callback(bctCustom, 0, 0);

	int spin_bone = kinematics->LL_BoneID(pSettings->r_string(section, "bone_spin"));
	if (spin_bone != BI_NONE)
		kinematics->LL_GetBoneInstance(u16(spin_bone)).set_callback(bctCustom, 0, 0);

#ifdef DEBUG
	m_head_params.invalidate		();
	m_shoulder_params.invalidate	();
	m_spine_params.invalidate		();
#endif // #ifdef DEBUG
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
