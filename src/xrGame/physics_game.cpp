#include "stdafx.h"
#include "../xrEngine/gamemtllib.h"
#include "level.h"
#include "gamepersistent.h"
#include "../xrphysics/Extendedgeom.h"
#include "PhysicsGamePars.h"
//#include "PhysicsCommon.h"
#include "../xrphysics/PhysicsExternalCommon.h"
#include "PhSoundPlayer.h"
#include "PhysicsShellHolder.h"
#include "PHCommander.h"
#include "../xrphysics/MathUtils.h"
#include "../xrphysics/iPHWorld.h"
//#include "../xrphysics/physicsshell.h"

#include "phreqcomparer.h"

#include "../Include/xrRender/FactoryPtr.h"
#include "../Include/xrRender/WallMarkArray.h"
//#ifdef	DEBUG
//#include "phdebug.h"
//#endif
///////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////////
static const float PARTICLE_EFFECT_DIST = 70.f;
static const float SOUND_EFFECT_DIST = 70.f;
const float mass_limit = 10000.f;
//some conventional value used as evaluative param (there is no code restriction on mass)
//////////////////////////////////////////////////////////////////////////////////
static const float SQUARE_PARTICLE_EFFECT_DIST = PARTICLE_EFFECT_DIST * PARTICLE_EFFECT_DIST;
static const float SQUARE_SOUND_EFFECT_DIST = SOUND_EFFECT_DIST * SOUND_EFFECT_DIST;

class CPHParticlesPlayCall :
	public CPHAction
{
	LPCSTR ps_name;
protected:
	dContactGeom c;
public:
	CPHParticlesPlayCall(const dContactGeom& contact, bool invert_n, LPCSTR psn)
	{
		ps_name = psn;
		c = contact;
		if (invert_n)
		{
			c.normal[0] = -c.normal[0];
			c.normal[1] = -c.normal[1];
			c.normal[2] = -c.normal[2];
		}
	}

	virtual void run()
	{
		intrusive_ptr<CParticlesObject> ps = Particles::Details::Create(ps_name,TRUE);

		Fmatrix pos;
		Fvector zero_vel = {0.f, 0.f, 0.f};
		pos.k.set(*((Fvector*)c.normal));
		Fvector::generate_orthonormal_basis(pos.k, pos.j, pos.i);
		pos.c.set(*((Fvector*)c.pos));

		ps->UpdateParent(pos, zero_vel);
		GamePersistent().ps_needtoplay.push_back(ps);
	};
	virtual bool obsolete() const { return false; }
};

static const float minimal_plane_distance_between_liquid_particles = 0.2f;

class CPHLiquidParticlesPlayCall :
	public CPHParticlesPlayCall,
	public CPHReqComparerV
{
	u32 remove_time;
	bool b_called;
public:
	CPHLiquidParticlesPlayCall(const dContactGeom& contact, bool invert_n, LPCSTR psn):
		CPHParticlesPlayCall(contact, invert_n, psn), b_called(false)
	{
		static const u32 time_to_call_remove = 3000;
		remove_time = Device.dwTimeGlobal + time_to_call_remove;
	}

	const Fvector& position() const
	{
		return cast_fv(c.pos);
	}

private:
	virtual bool compare(const CPHReqComparerV* v) const { return v->compare(this); }

	virtual void run()
	{
		if (b_called)
			return;
		b_called = true;
		CPHParticlesPlayCall::run();
	}

	virtual bool obsolete() const { return Device.dwTimeGlobal > remove_time; }
};


class CPHLiquidParticlesCondition :
	public CPHCondition,
	public CPHReqComparerV
{
private:
	virtual bool compare(const CPHReqComparerV* v) const { return v->compare(this); }
	virtual bool is_true() { return true; }
	virtual bool obsolete() const { return false; }
};

class CPHFindLiquidParticlesComparer :
	public CPHReqComparerV
{
	Fvector m_position;
public:
	CPHFindLiquidParticlesComparer(const Fvector& position): m_position(position)
	{
	}

private:
	virtual bool compare(const CPHReqComparerV* v) const { return v->compare(this); }
	virtual bool compare(const CPHLiquidParticlesCondition* v) const { return true; }

	virtual bool compare(const CPHLiquidParticlesPlayCall* v) const
	{
		VERIFY(v);

		Fvector disp = Fvector().sub(m_position, v->position());
		return disp.x * disp.x + disp.z * disp.z < (minimal_plane_distance_between_liquid_particles *
			minimal_plane_distance_between_liquid_particles);
	}
};

//class CPHLiquidParticlesComparer :
//	public CPHReqComparerV
//{
//	virtual bool			compare							(const	CPHReqComparerV* v)					const	{return v->compare(this);}
//	virtual bool			compare							(const	CPHOnesConditionSelfCmpTrue* v)		const	{return true;}
//	
//};

class CPHWallMarksCall :
	public CPHAction
{
	//ref_shader pWallmarkShader;
	wm_shader pWallmarkShader;
	Fvector pos;
	CDB::TRI* T;
public:
	//CPHWallMarksCall(const Fvector &p,CDB::TRI* Tri,ref_shader s)
	CPHWallMarksCall(const Fvector& p, CDB::TRI* Tri, const wm_shader& s)
	{
		pWallmarkShader = s;
		pos.set(p);
		T = Tri;
	}

	virtual void run()
	{
		//добавить отметку на материале
		::Render->add_StaticWallmark(pWallmarkShader, pos,
		                             0.09f, T,
		                             Level().ObjectSpace.GetStaticVerts());
	};
	virtual bool obsolete() const { return false; }
};

static void play_object(dxGeomUserData* data, SGameMtlPair* mtl_pair, const dContactGeom* c)
{
	VERIFY(data);
	VERIFY(mtl_pair);
	VERIFY(c);

	CPHSoundPlayer* sp = nullptr;

	try
	{
        if (data->ph_ref_object)
		    sp = data->ph_ref_object->ObjectPhSoundPlayer();
	}
	catch (...)
	{
		Msg("! Physics callbacks sound player play_object error");
		sp = nullptr;
	}

	if (sp)
	{
		sp->Play(mtl_pair, *(Fvector*)c->pos);
	}
}

template <class Pars>
IC bool play_liquid_particle_criteria(dxGeomUserData& data, float vel_cret)
{
	if (vel_cret > Pars::vel_cret_particles)
		return true;

	bool controller = !!data.ph_object && data.ph_object->CastType() == CPHObject::tpCharacter;

	return !controller && vel_cret > Pars::vel_cret_particles / 4.f;


	//return false;
	//if( !data.ph_ref_object || !data.ph_ref_object->ObjectPPhysicsShell() )
	//	return false;
	//if( data.ph_ref_object->ObjectPPhysicsShell()->HasTracedGeoms() )
	//	return false;
}


#include <atomic>

namespace
{
	// Lock-free per-object cooldown for non-liquid contact effects (dust particles, wallmarks, sounds)
	// prevents wedged/jittering ragdolls or physics props from flooding the particle system at 100 Hz.
	constexpr u32 kContactThrottleSlots = 256;
	constexpr u32 kContactParticleCooldownMs = 150;
	constexpr u32 kContactSoundCooldownMs = 120;
	constexpr u32 kContactWallmarkCooldownMs = 150;
	constexpr u32 kMaxContactParticlesPerFrame = 16;

	static std::atomic<u64> s_contact_particle_ts[kContactThrottleSlots]{};
	static std::atomic<u64> s_contact_sound_ts[kContactThrottleSlots]{};
	static std::atomic<u64> s_contact_wallmark_ts[kContactThrottleSlots]{};
	static std::atomic<u32> s_contact_particle_frame{ 0 };
	static std::atomic<u32> s_contact_particle_budget{ 0 };

	inline bool allow_contact_fx(std::atomic<u64>(&table)[kContactThrottleSlots], const void* key, u32 cooldown_ms)
	{
		if (!key)
			return true;
		const uintptr_t h = (reinterpret_cast<uintptr_t>(key) >> 4) * 2654435761u;
		const u32 slot = static_cast<u32>(h & (kContactThrottleSlots - 1));
		const u32 tag = static_cast<u32>((reinterpret_cast<uintptr_t>(key) >> 4) & 0xFFFFFFFFu);
		const u32 now = Device.dwTimeGlobal;
		const u64 prev = table[slot].load(std::memory_order_relaxed);
		const u32 prev_tag = static_cast<u32>(prev >> 32);
		const u32 prev_ms = static_cast<u32>(prev & 0xFFFFFFFFu);
		if (prev_tag == tag && (now - prev_ms) < cooldown_ms)
			return false;
		const u64 next = (static_cast<u64>(tag) << 32) | static_cast<u64>(now);
		table[slot].store(next, std::memory_order_relaxed);
		return true;
	}

	inline bool allow_contact_particle_frame_budget()
	{
		const u32 frame = Device.dwFrame;
		u32 prev_frame = s_contact_particle_frame.load(std::memory_order_relaxed);
		if (prev_frame != frame)
		{
			if (s_contact_particle_frame.compare_exchange_strong(prev_frame, frame, std::memory_order_relaxed))
				s_contact_particle_budget.store(0, std::memory_order_relaxed);
		}
		return s_contact_particle_budget.fetch_add(1, std::memory_order_relaxed) < kMaxContactParticlesPerFrame;
	}
}

template <class Pars>
void play_particles(float vel_cret, dxGeomUserData* data, const dContactGeom* c, bool b_invert_normal,
                    const SGameMtl* static_mtl, LPCSTR ps_name)
{
	VERIFY(c);
	VERIFY(static_mtl);
	bool liquid = !!static_mtl->Flags.test(SGameMtl::flLiquid);

	bool play_liquid = liquid && play_liquid_particle_criteria<Pars>(*data, vel_cret);
	bool play_not_liquid = !liquid && vel_cret > Pars::vel_cret_particles;

	if (play_not_liquid)
	{
		const void* key = data ? (data->ph_object ? static_cast<const void*>(data->ph_object) : static_cast<const void*>(data)) : nullptr;
		if (allow_contact_fx(s_contact_particle_ts, key, kContactParticleCooldownMs) && allow_contact_particle_frame_budget())
			Level().ph_commander().add_call(xr_new<CPHOnesCondition>(),
			                                xr_new<CPHParticlesPlayCall>(*c, b_invert_normal, ps_name));
	}
	else if (play_liquid)
	{
		CPHFindLiquidParticlesComparer find(cast_fv(c->pos));
		if (!Level().ph_commander().has_call(&find, &find))
			Level().ph_commander().add_call(xr_new<CPHLiquidParticlesCondition>(),
			                                xr_new<CPHLiquidParticlesPlayCall>(*c, b_invert_normal, ps_name));
	}
}

template <class Pars>
void TContactShotMark(CDB::TRI* T, dContactGeom* c)
{
	//dBodyID b=dGeomGetBody(c->g1);
	//dxGeomUserData* data =0;
	//bool b_invert_normal=false;
	//if(!b) 
	//{
	//	b=dGeomGetBody(c->g2);
	//	data=dGeomGetUserData(c->g2);
	//	b_invert_normal=true;
	//}
	//else
	//{
	//	data=dGeomGetUserData(c->g1);
	//}
	//if(!b) 
	//	return;

	//dVector3 vel;
	//dMass m;
	//dBodyGetMass(b,&m);
	//dBodyGetPointVel(b,c->pos[0],c->pos[1],c->pos[2],vel);
	//float vel_cret=_abs(dDOT(vel,c->normal))* _sqrt(m.mass);
	dxGeomUserData* data = 0;
	float vel_cret = 0;
	bool b_invert_normal = false;
	if (!ContactShotMarkGetEffectPars(c, data, vel_cret, b_invert_normal))
		return;
	//float vel_cret= GetVelCret(c);

	Fvector to_camera;
	to_camera.sub(cast_fv(c->pos), Device.vCameraPosition);
	float square_cam_dist = to_camera.square_magnitude();
	if (data)
	{
		SGameMtlPair* mtl_pair = GMLib.GetMaterialPair(T->material, data->material);
		if (mtl_pair)
		{
			//if(vel_cret>Pars::vel_cret_wallmark && !mtl_pair->CollideMarks.empty())
			if (vel_cret > Pars::vel_cret_wallmark && !mtl_pair->m_pCollideMarks->empty())
			{
				const void* key = data->ph_object ? static_cast<const void*>(data->ph_object) : static_cast<const void*>(data);
				if (allow_contact_fx(s_contact_wallmark_ts, key, kContactWallmarkCooldownMs))
				{
					wm_shader WallmarkShader = mtl_pair->m_pCollideMarks->GenerateWallmark();
					Level().ph_commander().add_call(xr_new<CPHOnesCondition>(),
					                                xr_new<CPHWallMarksCall>(*((Fvector*)c->pos), T, WallmarkShader));
				}
			}
			////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
			if (square_cam_dist < SQUARE_SOUND_EFFECT_DIST)
			{
				SGameMtl* static_mtl = GMLib.GetMaterialByIdx(T->material);
				SGameMtl* other_mtl = GMLib.GetMaterialByIdx(data->material);
				VERIFY(static_mtl);
				if (data->ph_ref_attachment || !static_mtl->Flags.test(SGameMtl::flPassable))
				{
					if (vel_cret > other_mtl->fCollisionSoundVel)
					{
						const void* key = data->ph_object ? static_cast<const void*>(data->ph_object) : static_cast<const void*>(data);
						if (!mtl_pair->CollideSounds.empty() && allow_contact_fx(s_contact_sound_ts, key, kContactSoundCooldownMs))
						{
							float volume = collide_volume_min + vel_cret * (collide_volume_max - collide_volume_min) / (
								_sqrt(mass_limit) * default_l_limit - Pars::vel_cret_sound);
							GET_RANDOM(mtl_pair->CollideSounds).play_no_feedback(0, 0, 0, ((Fvector*)c->pos), &volume);
						}
					}
				}
				else
				{
					if (data->ph_ref_object && !mtl_pair->CollideSounds.empty())
					{
						play_object(data, mtl_pair, c);
					}
				}
			}


			////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
			if (square_cam_dist < SQUARE_PARTICLE_EFFECT_DIST && !mtl_pair->CollideParticles.empty())
			{
				SGameMtl* static_mtl = GMLib.GetMaterialByIdx(T->material);
				VERIFY(static_mtl);
				LPCSTR ps_name = *mtl_pair->CollideParticles[::Random.randI(0, mtl_pair->CollideParticles.size())];
				play_particles<Pars>(vel_cret, data, c, b_invert_normal, static_mtl, ps_name);
			}
		}
	}
}

ContactCallbackFun* ContactShotMark = &TContactShotMark<EffectPars>;
ContactCallbackFun* CharacterContactShotMark = &TContactShotMark<CharacterEffectPars>;
