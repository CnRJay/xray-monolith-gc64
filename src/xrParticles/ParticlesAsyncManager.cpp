#include "stdafx.h"
#include "ParticlesAsyncManager.h"

#include "../Include/xrRender/ParticleCustom.h"
#include "../Include/xrRender/RenderVisual.h"
#include "../xrEngine/IGame_Persistent.h"
#include "../xrEngine/RenderThread.h"
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>

static CParticlesAsync Instance;

void CParticlesAsync::Play()
{
	if (!g_pGamePersistent)
		return;

	if (DevicePtr && !Device.ParticleWorkerCallback)
		Device.ParticleWorkerCallback.bind(&CParticlesAsync::Start);

	if (psDeviceFlags.test(mtParticles))
	{
		// Mark async work pending on the Main Thread BEFORE PreRenderThread is launched so
		// Wait() cannot return early if it arrives before PreRenderThread enters Start().
		std::lock_guard<std::mutex> lock(Instance.m_wait_mutex);
		Instance.m_pending_frame = DevicePtr ? Device.dwFrame : 0;
		Instance.m_async_pending.store(true, std::memory_order_release);
	}
	else
	{
		{
			std::lock_guard<std::mutex> lock(Instance.m_wait_mutex);
			Instance.m_async_pending.store(false, std::memory_order_release);
		}
		Instance.m_wait_cv.notify_all();
		Instance.ExecuteUpdate();
	}
}

void CParticlesAsync::ExecuteUpdate()
{
	auto& active = g_pGamePersistent->ps_active;
	const size_t count = active.size();

	{
		PROF_EVENT("Particle Update", PROF_CAT(VFX));
		if (count >= 16)
		{
			tbb::parallel_for(tbb::blocked_range<size_t>(0, count, 8),
				[&](const tbb::blocked_range<size_t>& r)
				{
					for (size_t i = r.begin(); i < r.end(); ++i)
					{
						if (!active[i]->m_bDead)
							UpdateParticle(active[i]);
					}
				});
		}
		else
		{
			for (size_t i = 0; i < count; ++i)
			{
				if (!active[i]->m_bDead)
					UpdateParticle(active[i]);
			}
		}
	}

	{
		PROF_EVENT("Particle Shedule", PROF_CAT(VFX));
		for (intrusive_ptr<CPS_Instance>& particle : active)
			particle->Update(Device.dwTimeDelta);
	}
}

void CParticlesAsync::Start()
{
	// Skip when Play() already ran particles synchronously (mt_particles 0) or nothing is pending.
	if (!Instance.m_async_pending.load(std::memory_order_acquire))
		return;

	Instance.IsStarted.store(true, std::memory_order_release);
	Instance.ExecuteUpdate();

	{
		std::lock_guard<std::mutex> lock(Instance.m_wait_mutex);
		Instance.IsStarted.store(false, std::memory_order_release);
		Instance.m_async_pending.store(false, std::memory_order_release);
	}
	Instance.m_wait_cv.notify_all();
}

void CParticlesAsync::Wait()
{
	// In decoupled mode (r__mt_decouple 1), Frame N-1 particles already completed during
	// ExtractFrame() on the Main Thread; m_async_pending may already be armed by Frame N's
	// FrameMove() before its PreRenderThread() is launched (waiting here would AB-BA deadlock
	// against the Main Thread blocked in FlushRenderThread()).
	if (CRenderThread::IsOnRenderThread())
		return;

	if (!Instance.m_async_pending.load(std::memory_order_acquire) &&
		!Instance.IsStarted.load(std::memory_order_acquire))
		return;

	PROF_EVENT("Particles Wait", PROF_CAT(Wait));
	std::unique_lock<std::mutex> lock(Instance.m_wait_mutex);
	if (Instance.m_async_pending.load(std::memory_order_acquire) &&
		!Instance.IsStarted.load(std::memory_order_acquire) &&
		DevicePtr && Instance.m_pending_frame != Device.dwFrame)
	{
		Instance.m_async_pending.store(false, std::memory_order_release);
		return;
	}
	Instance.m_wait_cv.wait(lock, []()
	{
		return !Instance.m_async_pending.load(std::memory_order_acquire) &&
			   !Instance.IsStarted.load(std::memory_order_acquire);
	});
}

void CParticlesAsync::ForceUpdate(intrusive_ptr<CPS_Instance> Obj)
{
	if (!Instance.IsStarted.load(std::memory_order_acquire))
		return;

	Instance.UpdateParticle(Obj);
}

bool CParticlesAsync::NeedForceUpdate()
{
	return Instance.IsStarted.load(std::memory_order_acquire);
}

CParticlesAsync::CParticlesAsync()
{
	if (!DevicePtr)
		return;

	if (g_dedicated_server)
		return;

    Device.ParticleWorkerCallback.bind(&CParticlesAsync::Start);
}

void CParticlesAsync::UpdateParticle(intrusive_ptr<CPS_Instance> particle) const
{
	u32 dt = Device.dwTimeGlobal - particle->dwLastTime;
	IParticleCustom* V = smart_cast<IParticleCustom*>(particle->renderable.visual);

	if (V == nullptr)
		return;

	PROF_EVENT("Particle OnFrame", PROF_CAT(VFX));
	V->OnFrame(dt);

	particle->dwLastTime = Device.dwTimeGlobal;
}
