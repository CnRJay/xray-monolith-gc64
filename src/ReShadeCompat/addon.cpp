#include "stdafx.h"
#include <atomic>
#include <mutex>

EXTERN_C IMAGE_DOS_HEADER __ImageBase;
#pragma warning(disable: 4047)
HINSTANCE hInstance = (HINSTANCE)&__ImageBase;
#pragma warning(default: 4047)

//Credits for idea SSE ReShade Helper https://www.nexusmods.com/skyrimspecialedition/mods/78961

struct ReShadeFrameState
{
	reshade::api::effect_runtime* runtime = nullptr;
	reshade::api::command_list* cmdlist = nullptr;
	reshade::api::resource_view rtv{ 0 };
	reshade::api::resource_view rtv_srgb{ 0 };
};

static std::mutex s_lifecycle_mutex;
static std::mutex s_state_mutex;
static std::atomic<bool> s_registered{ false };
static ReShadeFrameState s_state;

static void clear_cached_state()
{
	std::lock_guard<std::mutex> lock(s_state_mutex);
	s_state = {};
}

static void on_reshade_begin_effects(reshade::api::effect_runtime* runtime, reshade::api::command_list* cmd_list, reshade::api::resource_view rtv, reshade::api::resource_view rtv_srgb)
{
	std::lock_guard<std::mutex> lock(s_state_mutex);
	s_state.runtime = runtime;
	s_state.cmdlist = cmd_list;
	s_state.rtv = rtv;
	s_state.rtv_srgb = rtv_srgb;
}

static void on_destroy_effect_runtime(reshade::api::effect_runtime* runtime)
{
	std::lock_guard<std::mutex> lock(s_state_mutex);
	if (s_state.runtime == runtime)
		s_state = {};
}

static void on_destroy_swapchain(reshade::api::swapchain* /*swapchain*/, bool /*resize*/)
{
	clear_cached_state();
}

static void on_destroy_command_list(reshade::api::command_list* cmd_list)
{
	std::lock_guard<std::mutex> lock(s_state_mutex);
	if (s_state.cmdlist == cmd_list)
		s_state = {};
}

static void on_destroy_device(reshade::api::device* /*device*/)
{
	clear_cached_state();
}

void render_reshade_effects()
{
	if (!s_registered.load(std::memory_order_acquire))
		return;

	// Snapshot handles under the leaf lock before calling back into ReShade
	// (render_effects synchronously invokes on_reshade_begin_effects on this thread).
	ReShadeFrameState snap;
	{
		std::lock_guard<std::mutex> lock(s_state_mutex);
		snap = s_state;
	}

	if (snap.runtime && snap.cmdlist && snap.rtv.handle != 0)
		snap.runtime->render_effects(snap.cmdlist, snap.rtv, snap.rtv_srgb);
}

bool init_reshade()
{
	std::lock_guard<std::mutex> lifecycle_lock(s_lifecycle_mutex);
	if (s_registered.load(std::memory_order_acquire))
		return true;

	if (!reshade::register_addon(hInstance))
		return false;

	reshade::register_event<reshade::addon_event::reshade_begin_effects>(on_reshade_begin_effects);
	reshade::register_event<reshade::addon_event::destroy_effect_runtime>(on_destroy_effect_runtime);
	reshade::register_event<reshade::addon_event::destroy_swapchain>(on_destroy_swapchain);
	reshade::register_event<reshade::addon_event::destroy_command_list>(on_destroy_command_list);
	reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
	s_registered.store(true, std::memory_order_release);

	return true;
}

void unregister_reshade()
{
	std::lock_guard<std::mutex> lifecycle_lock(s_lifecycle_mutex);
	if (!s_registered.exchange(false, std::memory_order_acq_rel))
	{
		clear_cached_state();
		return;
	}

	reshade::unregister_event<reshade::addon_event::destroy_device>(on_destroy_device);
	reshade::unregister_event<reshade::addon_event::destroy_command_list>(on_destroy_command_list);
	reshade::unregister_event<reshade::addon_event::destroy_swapchain>(on_destroy_swapchain);
	reshade::unregister_event<reshade::addon_event::destroy_effect_runtime>(on_destroy_effect_runtime);
	reshade::unregister_event<reshade::addon_event::reshade_begin_effects>(on_reshade_begin_effects);
	reshade::unregister_addon(hInstance);
	clear_cached_state();
}