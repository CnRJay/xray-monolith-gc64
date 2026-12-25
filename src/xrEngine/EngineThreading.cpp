#include "stdafx.h"
#include "EngineThreading.h"
#include "CustomHUD.h"
#include "IGame_Persistent.h"
#include "IGame_Level.h"
#include "Rain.h"
#include "../../xrCDB/ISpatial.h"
#include "../../xrCDB/Frustum.h"
#include "Render.h"
#include "Irenderable.h"
#include "../../Include/xrRender/Kinematics.h"
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <tbb/task_arena.h>

BOOL mt_Scheduler = TRUE;
BOOL mt_SchedulerRT = FALSE;
BOOL mt_ParallelBones = TRUE;

namespace
{
// Stamps a task body into the perf hub's frame record while the hub reads it
struct task_stamp
{
	u64* span;

	task_stamp(u32 task) : span(Device.frame_record_on ? Device.frame_record.task[task] : nullptr)
	{
		if (span)
			span[0] = CPU::QPC();
	}

	~task_stamp()
	{
		if (span)
			span[1] = CPU::QPC();
	}
};
}

void XRay::Engine::PreRenderThread()
{
	PROF_THREAD("Secondary Task 1");
	task_stamp stamp(CRenderDevice::FrameRecord::task_pre_render);

	if (g_pGamePersistent && g_pGamePersistent->pEnvironment && g_pGamePersistent->pEnvironment->eff_Rain)
	{
		PROF_EVENT("CEffect_Rain::UpdateItems", PROF_CAT(VFX));
		g_pGamePersistent->pEnvironment->eff_Rain->UpdateItems();
	}

	if (g_pGamePersistent && psDeviceFlags.test(mtParticles) && Device.ParticleWorkerCallback)
	{
		PROF_EVENT("Process Particles", PROF_CAT(VFX));
		Device.ParticleWorkerCallback();
	}
}

void XRay::Engine::PreRenderPostTransformsThread()
{
    PROF_THREAD("Secondary Task 1.1");
    task_stamp stamp(CRenderDevice::FrameRecord::task_parallel_render);
    {
        PROF_EVENT("seqParallelRender", PROF_CAT(Rendering));
        for (auto& it : Device.seqParallelRender)
            it();
    }
}

struct SpatialSnapshot
{
	ISpatialShared ptr;
    IKinematics* pKin;
    float distSq;

    SpatialSnapshot(ISpatialShared _ptr, IKinematics* _pKin, float _distSq) : ptr(_ptr), pKin(_pKin), distSq(_distSq) {};
};
void XRay::Engine::CalculateBonesThread()
{
	PROF_THREAD("Secondary Task 3");
	task_stamp stamp(CRenderDevice::FrameRecord::task_bones);

	PROF_EVENT("CalculateBones", PROF_CAT(Animation));

	if (!g_SpatialSpace) return;
	if (Device.Paused()) return;
	if (!psDeviceFlags.test(rsDrawDynamic)) return;
	if (!g_pGameLevel || !g_pGameLevel->bReady) return;
	if (!g_pGameLevel->CurrentEntity()) return;

	// Serialize against CObjectList::ProcessDestroyQueueImpl / Destroy so visuals are never freed mid-bone-calc.
	xrCriticalSectionGuard bonesDestroyGuard(&Device.m_bones_destroy_cs);

	static CFrustum ViewBase;
	ViewBase.CreateFromMatrix(Device.mFullTransform_bones, FRUSTUM_P_LRTB | FRUSTUM_P_FAR);

	static xr_vector<ISpatialShared> spatials = {};
    spatials.clear();
	g_SpatialSpace->q_sphere(
		spatials,
		ISpatial_DB::O_ORDERED,
		STYPE_RENDERABLE + STYPE_RENDERABLESHADOW + STYPE_PARTICLE + STYPE_LIGHTSOURCE,
		Device.vCameraPosition_bones,
		g_pGamePersistent->Environment().CurrentEnv->fog_distance
	);

	static xr_vector<SpatialSnapshot> spatialsSnapshot;
	spatialsSnapshot.clear();
	{
		for (ISpatialShared spatial : spatials)
		{
			if (!spatial)
				continue;

            float distSq = Device.vCameraPosition_bones.distance_to_sqr(spatial->spatial.sphere.P);
			if (!ViewBase.testSphere_dirty(spatial->spatial.sphere.P, spatial->spatial.sphere.R))
			{
				if (distSq > 62500.f)//250 m
					continue;
			}
				
			spatial->spatial_updatesector();

            if
            (
                (spatial->spatial.type & (STYPE_PARTICLE | STYPE_LIGHTSOURCE)) ||
                !(spatial->spatial.type & (STYPE_RENDERABLE | STYPE_RENDERABLESHADOW))
            )
                continue;

            auto renderable = spatial->dcast_Renderable();
            if (!(renderable && renderable->renderable.visual))
                continue;

            IKinematics* pKin = renderable->renderable.visual->dcast_PKinematics();
            if (!pKin)
                continue;

			spatialsSnapshot.emplace_back(spatial, pKin, distSq);
		}
	}

	static auto sortFunc = [](const SpatialSnapshot& _1, const SpatialSnapshot& _2) noexcept
	{
		return _1.distSq < _2.distSq;
	};
	std::sort(spatialsSnapshot.begin(), spatialsSnapshot.end(), sortFunc);

	if (mt_ParallelBones && spatialsSnapshot.size() >= 8)
	{
		// Isolate arena so this thread cannot steal GameThread tasks while holding m_bones_destroy_cs.
		tbb::this_task_arena::isolate([&]()
		{
			tbb::parallel_for(tbb::blocked_range<size_t>(0, spatialsSnapshot.size(), 4),
				[&](const tbb::blocked_range<size_t>& r)
				{
					for (size_t i = r.begin(); i < r.end(); ++i)
						spatialsSnapshot[i].pKin->CalculateBones(TRUE);
				});
		});
	}
	else
	{
		for (const auto& snapshot : spatialsSnapshot)
			snapshot.pKin->CalculateBones(TRUE);
	}
}

extern BOOL psLua_ParallelGC;
int psLua_ParallelGC_CallAmount = 25;
void XRay::Engine::GameThread()
{
	PROF_THREAD("Secondary Task 2")
	task_stamp stamp(CRenderDevice::FrameRecord::task_game);
		
	// we has granted permission to execute
	if (g_hud)
	{
		PROF_EVENT("g_hud OnFrameMT", PROF_CAT(UI));
		g_hud->OnFrameMT();
	}

	if (g_pGameLevel && g_pGameLevel->bReady)
	{
		PROF_EVENT("SoundEvent_Dispatch", PROF_CAT(Audio));
		g_pGameLevel->SoundEvent_Dispatch();
	}

	if (!Device.Paused())
	{
		if (mt_Scheduler)
		{
			PROF_EVENT("Sheduler Deferred", PROF_CAT(GameLogic));
            if (mt_SchedulerRT)
            {
                ::Engine.Sheduler.Update();
            }
            else
            {
                ::Engine.Sheduler.UpdateDeferred();
                ::Engine.Sheduler.UpdateFinalize();
            }
		}
	}

	{
		PROF_EVENT("seqParallel", PROF_CAT(GameLogic));
		for (u32 pit = 0; pit < Device.seqParallel.size(); pit++)
			Device.seqParallel[pit]();
		Device.seqParallel.clear();
	}

	// Physics contact callbacks in seqFrameMT can enter Lua.
	{
		PROF_EVENT("seqFrameMT", PROF_CAT(GameLogic));
		Device.seqFrameMT.Process(rp_Frame);
	}
	// Note: Device.LuaGC() is executed on the Main Thread at the quiescent sync point in
	// CRenderDevice::on_idle() so GCSfinalize (__gc / ~CUIWindow) never races seqRender,
	// decoupled Render Thread replay, or CalculateBonesThread.
}
