#include "StdAfx.h"
#include "physicsshell.h"
#include "phinterpolation.h"
#include "phelement.h"
#include "phobject.h"
#include "phworld.h"
#include "phshell.h"

void CPHElement::get_State(SPHNetState& state)
{
	GetGlobalPositionDynamic(&state.position);
	getQuaternion(state.quaternion);
	m_body_interpolation.GetPosition(state.previous_position, 0);
	m_body_interpolation.GetRotation(state.previous_quaternion, 0);
	get_LinearVel(state.linear_vel);
	get_AngularVel(state.angular_vel);
	getForce(state.force);
	getTorque(state.torque);
	if (!isActive())
	{
		state.enabled = false;
		return;
	}
	state.enabled = !!dBodyIsEnabled(m_body);
}

void CPHElement::set_State(const SPHNetState& state)
{
	auto quat_valid = [](const Fquaternion& q) -> bool
	{
		return _valid(q) && !fis_zero(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
	};
	if (!_valid(state.position) || !quat_valid(state.quaternion))
		return;

	const Fvector prev_pos = _valid(state.previous_position) ? state.previous_position : state.position;
	const Fquaternion prev_rot = quat_valid(state.previous_quaternion) ? state.previous_quaternion : state.quaternion;
	const Fvector zero_vec = Fvector().set(0.f, 0.f, 0.f);
	const Fvector lin_vel = _valid(state.linear_vel) ? state.linear_vel : zero_vec;
	const Fvector ang_vel = _valid(state.angular_vel) ? state.angular_vel : zero_vec;
	const Fvector force = _valid(state.force) ? state.force : zero_vec;
	const Fvector torque = _valid(state.torque) ? state.torque : zero_vec;

	//bUpdate=true;
	m_flags.set(flUpdate,TRUE);
	SetGlobalPositionDynamic(state.position);
	setQuaternion(state.quaternion);
	m_body_interpolation.SetPosition(prev_pos, 0);
	m_body_interpolation.SetRotation(prev_rot, 0);
	m_body_interpolation.SetPosition(state.position, 1);
	m_body_interpolation.SetRotation(state.quaternion, 1);
	set_LinearVel(lin_vel);
	set_AngularVel(ang_vel);
	setForce(force);
	setTorque(torque);
	if (!isActive()) return;
#if 1
	if (state.enabled && !dBodyIsEnabled(m_body))
	{
		dBodyEnable(m_body);
		if (m_shell)
			m_shell->EnableObject(0);
	}
	if (!state.enabled && dBodyIsEnabled(m_body))
	{
		Disable();
		if (m_shell)
		{
			bool any_enabled = false;
			for (CPHElement* elem : m_shell->Elements())
			{
				if (elem && elem->isEnabled())
				{
					any_enabled = true;
					break;
				}
			}
			if (!any_enabled)
				m_shell->DisableObject();
		}
	}
#endif
	CPHDisablingFull::Reinit();
	m_flags.set(flUpdate,TRUE);
}

void CPHElement::net_Export(NET_Packet& P)
{
	SPHNetState state;
	get_State(state);
	state.net_Export(P);
}

void CPHElement::net_Import(NET_Packet& P)
{
	SPHNetState state;
	state.net_Import(P);
	set_State(state);
}
