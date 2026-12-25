#pragma once

#include "../xrEngine/CameraBase.h"
#include "alife_space.h"

class CCameraLook : public CCameraBase
{
	typedef CCameraBase inherited;

	Fvector2 lim_zoom;
	float dist, prev_d;
public:
	CCameraLook(CObject* p, u32 flags = 0);
	virtual ~CCameraLook();
	virtual void Load(LPCSTR section);
	virtual void Move(int cmd, float val = 0, float factor = 1.0f);

	virtual void OnActivate(CCameraBase* old_cam);
	virtual void Update(Fvector& point, Fvector& noise_dangle);

	virtual float GetWorldYaw() { return -yaw; };
	virtual float GetWorldPitch() { return pitch; };
protected:
	void UpdateDistance(Fvector& point);
};

class CCameraLook2 : public CCameraLook
{
public:
	static Fvector m_cam_offset;
protected:
	ALife::_OBJECT_ID m_locked_enemy_id;
	Fvector2 m_autoaim_inertion_yaw;
	Fvector2 m_autoaim_inertion_pitch;
	void UpdateAutoAim(CObject* locked_enemy);
public:
	CCameraLook2(CObject* p, u32 flags = 0): CCameraLook(p, flags) { m_locked_enemy_id = ALife::INVALID_OBJECT_ID; };

	virtual ~CCameraLook2()
	{
	}

	virtual void OnActivate(CCameraBase* old_cam);
	virtual void Update(Fvector& point, Fvector& noise_dangle);
	virtual void Load(LPCSTR section);
};

class CCameraFixedLook : public CCameraLook
{
	typedef CCameraLook inherited;
public:
	CCameraFixedLook(CObject* p, u32 flags = 0) : CCameraLook(p, flags)
	{
	};

	virtual ~CCameraFixedLook()
	{
	};
	virtual void Load(LPCSTR section);
	virtual void Move(int cmd, float val = 0, float factor = 1.0f);
	virtual void OnActivate(CCameraBase* old_cam);
	virtual void Update(Fvector& point, Fvector& noise_dangle);
	virtual void Set(float Y, float P, float R);
private:
	Fquaternion m_final_dir;
	Fquaternion m_current_dir;
};
