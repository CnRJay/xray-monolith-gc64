#pragma once

#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max
#include <tbb/task_group.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_for_each.h>
#include <tbb/parallel_sort.h>
#include <tbb/concurrent_unordered_map.h>
#include <tbb/concurrent_vector.h>
#pragma pop_macro("max")
#pragma pop_macro("min")

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <algorithm>
#include <iterator>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

// Atomic types
using xr_atomic_u32 = std::atomic_uint32_t;
using xr_atomic_s32 = std::atomic_int;
using xr_atomic_bool = std::atomic_bool;

// Unified Intel TBB task pool (eliminates legacy Microsoft PPL / ConcRT oversubscription).
// Wraps tbb::task_group with a noexcept destructor (tbb::task_group::~task_group is noexcept(false))
// so classes embedding xr_task_group (e.g. CDB::MODEL, CRender) preserve virtual destructor noexceptness.
#if defined(XRCORE_PROFILER) && defined(PROFILER_OPTICK) && XRCORE_PROFILER == PROFILER_OPTICK
#include "profiler.h"
#define XR_PROFILER_WORKERS
#endif

class xr_task_group
{
	tbb::task_group m_group;
public:
	xr_task_group() = default;
	xr_task_group(const xr_task_group&) = delete;
	xr_task_group& operator=(const xr_task_group&) = delete;
	~xr_task_group() noexcept
	{
		try
		{
			m_group.wait();
		}
		catch (...)
		{
		}
	}

	template <typename Function>
	void run(Function&& Func)
	{
#ifdef XR_PROFILER_WORKERS
		m_group.run([f = std::forward<Function>(Func)]() mutable { ::xrProfiler::RegisterWorker(); f(); });
#else
		m_group.run(std::forward<Function>(Func));
#endif
	}

	template <typename Function>
	tbb::task_group_status run_and_wait(Function&& Func)
	{
#ifdef XR_PROFILER_WORKERS
		return m_group.run_and_wait([f = std::forward<Function>(Func)]() mutable { ::xrProfiler::RegisterWorker(); f(); });
#else
		return m_group.run_and_wait(std::forward<Function>(Func));
#endif
	}

	tbb::task_group_status wait() { return m_group.wait(); }
	void cancel() { m_group.cancel(); }
	bool is_canceling() { return m_group.is_canceling(); }
};

// Dedicated background worker pool isolated from Intel TBB's shared compute pool.
// Prevents thread-pool starvation deadlocks when Main/Render threads wait on async I/O tasks
// (e.g. CTexture::WaitForLoad) while all TBB compute workers are blocked on engine locks
// (such as CResourceManager::creationGuard during parallel particle/bone updates).
class xr_dedicated_task_group
{
	std::mutex m_mutex;
	std::condition_variable m_cv_work;
	std::condition_variable m_cv_done;
	std::deque<std::function<void()>> m_queue;
	std::vector<std::thread> m_workers;
	std::atomic<size_t> m_in_flight{ 0 };
	bool m_stop{ false };
	size_t m_num_threads{ 4 };

	void ensure_started_locked()
	{
		if (!m_workers.empty())
			return;
		m_stop = false;
		m_workers.reserve(m_num_threads);
		for (size_t i = 0; i < m_num_threads; ++i)
		{
			m_workers.emplace_back([this]()
			{
				for (;;)
				{
					std::function<void()> task;
					{
						std::unique_lock<std::mutex> lock(m_mutex);
						m_cv_work.wait(lock, [this]()
						{
							return m_stop || !m_queue.empty();
						});
						if (m_stop && m_queue.empty())
							return;
						task = std::move(m_queue.front());
						m_queue.pop_front();
					}
					if (task)
					{
#ifdef XR_PROFILER_WORKERS
						::xrProfiler::RegisterWorker();
#endif
						task();
					}
					if (m_in_flight.fetch_sub(1, std::memory_order_acq_rel) == 1)
					{
						std::lock_guard<std::mutex> lock(m_mutex);
						m_cv_done.notify_all();
					}
				}
			});
		}
	}

public:
	explicit xr_dedicated_task_group(size_t num_threads = 4)
		: m_num_threads(num_threads > 0 ? num_threads : 1) {}
	xr_dedicated_task_group(const xr_dedicated_task_group&) = delete;
	xr_dedicated_task_group& operator=(const xr_dedicated_task_group&) = delete;
	~xr_dedicated_task_group() noexcept
	{
		try
		{
			shutdown();
		}
		catch (...)
		{
		}
	}

	template <typename Function>
	void run(Function&& Func)
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			ensure_started_locked();
			m_in_flight.fetch_add(1, std::memory_order_acq_rel);
			m_queue.emplace_back(std::forward<Function>(Func));
		}
		m_cv_work.notify_one();
	}

	void wait()
	{
		if (m_in_flight.load(std::memory_order_acquire) == 0)
			return;
		std::unique_lock<std::mutex> lock(m_mutex);
		m_cv_done.wait(lock, [this]()
		{
			return m_in_flight.load(std::memory_order_acquire) == 0;
		});
	}

	void shutdown()
	{
		wait();
		std::vector<std::thread> to_join;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_workers.empty())
				return;
			m_stop = true;
			to_join.swap(m_workers);
		}
		m_cv_work.notify_all();
		for (auto& t : to_join)
		{
			if (t.joinable())
				t.join();
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = false;
	}
};

template <typename T, typename U>
using xr_concurrent_unordered_map = tbb::concurrent_unordered_map<T, U>;

template <typename T, typename allocator = xalloc<T>>
using xr_concurrent_vector = tbb::concurrent_vector<T, allocator>;

template<typename BlockRangeType, typename Body>
inline void xr_parallel_for(BlockRangeType Begin, BlockRangeType End, Body Functor)
{
#ifdef XR_PROFILER_WORKERS
	tbb::parallel_for(Begin, End, [&Functor](BlockRangeType i) { ::xrProfiler::RegisterWorker(); Functor(i); });
#else
	tbb::parallel_for(Begin, End, Functor);
#endif
}

template<typename Index, typename Body>
inline void xr_parallel_foreach(Index Begin, Index End, Body Functor)
{
#ifdef XR_PROFILER_WORKERS
	tbb::parallel_for_each(Begin, End, [&Functor](auto&& v) { ::xrProfiler::RegisterWorker(); Functor(v); });
#else
	tbb::parallel_for_each(Begin, End, Functor);
#endif
}
// Helper to deduce the value type for the default predicate
template <typename RandomIt>
using IterValueT = typename std::iterator_traits<RandomIt>::value_type;

// Helper to check if an iterator is Random Access
template <typename It>
using IsRandomAccess = std::is_base_of<
    std::random_access_iterator_tag,
    typename std::iterator_traits<It>::iterator_category
>;

template<typename RandomIt, typename P = std::less<IterValueT<RandomIt>>>
IC void xr_parallel_sort(RandomIt first, RandomIt last, P pred = {})
{
#ifdef XR_PROFILER_WORKERS
    tbb::parallel_sort(first, last, [pred](const IterValueT<RandomIt>& a, const IterValueT<RandomIt>& b) { ::xrProfiler::RegisterWorker(); return pred(a, b); });
#else
    tbb::parallel_sort(first, last, pred);
#endif
}
