#include "stdafx.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrEngine/Environment.h"
#include "FVF.h"
#include "../../xrEngine/xr_object.h"
#include "../../xrEngine/PS_instance.h"
#include "LightTrack.h"
#include "xrRender_console.h"
#include "../xrServerEntities/smart_cast.h"

static PortalTraverseDebugStats g_portal_traverse_dbg_stats;
static u32 g_portal_traverse_dbg_last_frame = u32(-1);

bool PortalTraverseDbg_Enabled()
{
	return !!ps_r__portal_traverse_stats;
}

bool PortalTraverseDbg_IsOptions(u32 options)
{
	return !!(options & (CDSGraphManager::VQ_HOM | CDSGraphManager::VQ_SSA | CDSGraphManager::VQ_FADE));
}

PortalTraverseDebugStats& PortalTraverseDbg_Get()
{
	const u32 frame = Device.dwFrame;
	if (g_portal_traverse_dbg_last_frame != frame)
	{
		g_portal_traverse_dbg_last_frame = frame;
		g_portal_traverse_dbg_stats.reset(frame);
	}

	return g_portal_traverse_dbg_stats;
}

const PortalTraverseDebugStats& PortalTraverseDbg_Peek()
{
	return g_portal_traverse_dbg_stats;
}

void CDSGraphManager::traverse(CSector* start, CFrustum& F, Fvector& vBase, Fmatrix& mXFORM)
{
	if (!start) return;
	PROF_EVENT("CDSGraphManager::traverse", PROF_CAT(Visibility))

	if (i_options & VQ_FADE)
	{
		xrCriticalSectionGuard guard(&P_CS);
		f_portals.clear();
	}

	i_vBase				= vBase;
	i_frustum			= F;
	i_mXFORM			= mXFORM;
	i_start				= start;

    RGraph.mapLOD.clear();

	xrSRWLockGuard guard(&S_LC,false);
	if(m_sector_frustums.size())
	{
		for (auto& pair : m_sector_frustums)
		{
			pair.val.first.clear();
			pair.val.second.clear();
		}
	}
	// Keep sector-frustum map frame-local: stale sector keys from previous
	// frames create empty-frustum entries and skew static capture decisions.
	m_sector_frustums.clear();
	m_static_seen.clear();
	i_start->traverse(std::move(F),*this);
}

u32 CDSGraphManager::bus_live_bits = 0;
u32 CDSGraphManager::bus_layer_bits = 0;
u32 CDSGraphManager::bus_hidden_bits = 0;
u32 CDSGraphManager::bus_forward_bits = 0;

SFrameObjectArena g_rt_object_arena;

void SFrameObjectArena::capture(IRenderable* O)
{
	if (!O)
		return;

	xrCriticalSectionGuard guard(&lock);
	if (!active)
		return;
	if (map.find(O) != map.end())
		return;

	const u32 idx = static_cast<u32>(snapshots.size());
	snapshots.emplace_back();
	SObjectRenderSnapshot& snap = snapshots.back();
	snap.bus_obj_id = O->renderable_ObjectID();
	if (O->renderable.bus_values && !O->renderable.bus_values->values.empty())
	{
		snap.bus_values.values = O->renderable.bus_values->values;
		snap.has_bus_values = true;
	}
	if (IRender_ObjectSpecific* ros = O->renderable_ROS())
	{
		CROS_impl& LT = *static_cast<CROS_impl*>(ros);
		LT.update_smooth(O);
		snap.has_ros = true;
		snap.hemi = 0.75f * LT.get_hemi();
		snap.sun = 0.75f * LT.get_sun();
		snap.hotness = O->GetHotness();
		snap.hotness_own = ShaderBus::object_hotness(O->renderable.bus_values, snap.hotness);
		snap.transparency = O->GetTransparency();
		snap.glowing = O->GetGlowing();
		CopyMemory(snap.hemi_cube, LT.get_hemi_cube(), CROS_impl::NUM_FACES * sizeof(float));
	}
	map.emplace(O, idx);
}

void CDSGraphManager::set_Object(IRenderable* O)
{
	val_pObject = O;		// nullptr is OK, trust me :)
	val_busTag = O ? O->renderable.bus_mask & bus_live_bits : 0;
#if RENDER == R_R4 || RENDER == R_R5
	if (O && g_rt_object_arena.active)
		g_rt_object_arena.capture(O);
#endif
#if RENDER==R_R1
	if (val_pObject)
	{
		VERIFY(smart_cast<CObject*>(O) || smart_cast<CPS_Instance*>(O));
		if (O->renderable.pROS) { VERIFY(smart_cast<CROS_impl*>(O->renderable.pROS)); }
	}
	if (CRender::PHASE_NORMAL == RImplementation.phase)
	{
		if (RImplementation.L_Shadows)
			RImplementation.L_Shadows->set_object(O, *this);

		if (RImplementation.L_Projector)
			RImplementation.L_Projector->set_object(O, *this);
	}
	else
	{
		if (RImplementation.L_Shadows)
			RImplementation.L_Shadows->set_object(0, *this);

		if (RImplementation.L_Projector)
			RImplementation.L_Projector->set_object(0, *this);
	}
#endif // RENDER==R_R1
}

void CDSGraphManager::fade_portal	(CPortal* _p, float ssa)
{
	if(RImplementation.HOM.visible(_p->S))
	{
		xrCriticalSectionGuard guard(&P_CS);
		f_portals.insert(_p, ssa);
	}
}
void CDSGraphManager::initialize	()
{
	f_shader.create					("portal");
	f_geom.create					(FVF::F_L, RCache.Vertex.Buffer(), 0);
}
void CDSGraphManager::destroy		()
{
	f_geom.destroy					();
	f_shader.destroy				();
}
extern float r_ssaDISCARD			;
extern float r_ssaLOD_A, r_ssaLOD_B ;
void CDSGraphManager::fade_render	(bool _clear)
{
	xrCriticalSectionGuard guard(&P_CS);
	if (!f_portals.size()) return;

	// re-sort, back to front
	if(!psDeviceFlags.test(rsDrawPortals))
	{
		std::sort(f_portals.begin(), f_portals.end(),
		[&](const auto& _1, const auto& _2)
		{
			float		d1 = i_vBase.distance_to_sqr(_1.key->S.P);
			float		d2 = i_vBase.distance_to_sqr(_2.key->S.P);
			return		d2 > d1;	// descending, back to front
		});
	}
	
	// calc poly-count
	u32		_pcount					= 0;
	for		(auto& fp : f_portals)	_pcount	+= fp.key->getPoly().size()-2;

	// fill buffers
	u32			_offset				= 0;
	FVF::L*		_v					= (FVF::L*)RCache.Vertex.Lock(_pcount*3,f_geom.stride(),_offset);
	float		ssaRange			= r_ssaLOD_A - r_ssaLOD_B;
	Fvector		_ambient_f			= (Device.m_rt_env.valid && CRenderThread::IsOnRenderThread())
		? Device.m_rt_env.ambient
		: ((g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
			? g_pGamePersistent->Environment().CurrentEnv->ambient
			: Fvector().set(0.f, 0.f, 0.f));
	u32			_ambient			= psDeviceFlags.test(rsDrawPortals) ? u32(-1) : color_rgba_f(_ambient_f.x,_ambient_f.y,_ambient_f.z,0.f);
	for (auto& fp : f_portals)
	{
		CPortal*					_P		= fp.key;
		u32							_clr=u32(-1);
		if(psDeviceFlags.test(rsDrawPortals))
			_clr	= color_rgba(0,255,100,255);
		else
		{
			float						_ssa	= fp.val;
			float		ssaDiff					= _ssa-r_ssaLOD_B	;
			float		ssaScale				= ssaDiff/ssaRange	;
			int			iA						= iFloor((1-ssaScale)*255.5f);	clamp(iA,0,255);
			_clr	= subst_alpha(_ambient,u32(iA));	
		}

		// fill polys
		u32			_polys					= _P->getPoly().size()-2;
		for			(u32 _pit=0; _pit<_polys; _pit++)	{
			_v->set	(_P->getPoly()[0],		_clr);	_v++;
			_v->set (_P->getPoly()[_pit+1],_clr);	_v++;
			_v->set (_P->getPoly()[_pit+2],_clr);	_v++;
		}
	}
	RCache.Vertex.Unlock			(_pcount*3,f_geom.stride());

	// render
	RCache.set_xform_world			(Fidentity);
	RCache.set_Shader				(f_shader);
	RCache.set_Geometry				(f_geom);
	RCache.set_CullMode				(CULL_NONE);
	RCache.Render					(D3DPT_TRIANGLELIST,_offset,_pcount);
	RCache.set_CullMode				(CULL_CCW);

	// cleanup (keep shared list on SVP forward pass so main pass renders faded portals too)
	if (_clear)
		f_portals.clear				();
}
