#include "stdafx.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/ResourceManager.h"
#include "r5.h"
#include "r5_rendertarget.h"
#include "r5_console.h"
#include "r5_ui_render.h"
#include "../xrRender/D3DUtils.h"
#include "r5_streamline.h"
#include "r5_reflex.h"
#include "r5_fsr3.h"

#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_gpu_timeline.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"
#include "../../xrEngine/shader_bus.h"

// the $user$ name of a bus lane's texture or target, or of its float or uint buffer view
void bus_alias(LPSTR out, u32 size, LPCSTR id, bool buffer, bool uint_rows)
{
	xr_sprintf(out, size, !buffer ? "$user$bus_%s" : uint_rows ? "$user$busbufu_%s" : "$user$busbuf_%s", id);
}

// a shader bus texture lane's $user$bus_ alias and the texture it shows
struct bus_texture_slot
{
	ref_texture alias;
	ref_texture target;
	ID3DBaseTexture* applied;
};

static xr_vector<bus_texture_slot> bus_texture_slots;
static u32 bus_texture_serial = 0;

static void bus_textures_release()
{
	for (u32 i = 0; i < bus_texture_slots.size(); ++i)
	{
		if (bus_texture_slots[i].alias)
			bus_texture_slots[i].alias->surface_set(nullptr);
		bus_texture_slots[i].applied = nullptr;
	}
}

static void bus_textures_update()
{
	const u32 serial = ShaderBus::texture_serial();
	if (serial != bus_texture_serial)
	{
		bus_texture_serial = serial;

		xr_vector<bus_texture_slot> old_slots;
		old_slots.swap(bus_texture_slots);

		shared_str id, name;
		for (u32 i = 0; ShaderBus::texture_get(i, id, name); ++i)
		{
			if (!name.size())
				continue;

			const bool known = DEV && DEV->_FindTexture(name.c_str()) != nullptr;
			bus_texture_slot slot;
			slot.target.create(name.c_str());
			if (!slot.target)
				continue;

			if (known && !slot.target->IsLoaded() && !slot.target->IsLoading())
				slot.target->Load();

			string_path alias;
			bus_alias(alias, sizeof(alias), id.c_str(), false, false);
			slot.alias.create(alias);
			slot.applied = nullptr;
			bus_texture_slots.push_back(slot);
		}

		for (u32 i = 0; i < old_slots.size(); ++i)
			if (old_slots[i].alias)
				old_slots[i].alias->surface_set(nullptr);
	}

	for (u32 i = 0; i < bus_texture_slots.size(); ++i)
	{
		bus_texture_slot& slot = bus_texture_slots[i];
		slot.target->dwLastUsedFrame = Device.dwFrame;
		ID3DBaseTexture* surface = slot.target->surface_get();
		if (surface != slot.applied)
		{
			slot.alias->surface_set(surface);
			slot.applied = surface;
		}
		_RELEASE(surface);
	}
}

void bus_device_destroy();
void bus_device_reset();
void bus_frame_begin();
void bus_readback_poll();

extern ENGINE_API u32 g_screenmode;
extern ENGINE_API HMONITOR GetStartupMonitor();

namespace
{
	void UpdateWindowGeometryR5(HWND hWnd, u32& dwWidth, u32& dwHeight, bool moveWindow)
	{
		HMONITOR mon = GetStartupMonitor();
		MONITORINFO mi{};
		mi.cbSize = sizeof(mi);
		int monX = 0, monY = 0, monW = 1920, monH = 1080;
		if (mon && GetMonitorInfoA(mon, &mi))
		{
			monX = mi.rcMonitor.left;
			monY = mi.rcMonitor.top;
			monW = mi.rcMonitor.right - mi.rcMonitor.left;
			monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
		}

		if (psCurrentVidMode[0] == 0 || psCurrentVidMode[1] == 0)
		{
			psCurrentVidMode[0] = static_cast<u32>(monW);
			psCurrentVidMode[1] = static_cast<u32>(monH);
		}

		if (g_screenmode == 0)
		{
			dwWidth = psCurrentVidMode[0];
			dwHeight = psCurrentVidMode[1];
			if (hWnd && moveWindow)
			{
				LONG_PTR exStyle = GetWindowLongPtrA(hWnd, GWL_EXSTYLE);
				SetWindowLongPtrA(hWnd, GWL_EXSTYLE, (exStyle | WS_EX_APPWINDOW) & ~WS_EX_TOOLWINDOW);
				LONG style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
				SetWindowLongPtrA(hWnd, GWL_STYLE, style);
				RECT rc{ 0, 0, static_cast<LONG>(dwWidth), static_cast<LONG>(dwHeight) };
				AdjustWindowRect(&rc, style, FALSE);
				const int winW = rc.right - rc.left;
				const int winH = rc.bottom - rc.top;
				const int posX = monX + std::max(0, (monW - winW) / 2);
				const int posY = monY + std::max(0, (monH - winH) / 2);
				SetWindowPos(hWnd, HWND_NOTOPMOST, posX, posY, winW, winH, SWP_SHOWWINDOW | SWP_NOCOPYBITS | SWP_FRAMECHANGED);
				ShowWindow(hWnd, SW_SHOWNORMAL);
				SetForegroundWindow(hWnd);
				UpdateWindow(hWnd);
			}
		}
		else
		{
			dwWidth = (g_screenmode == 1) ? static_cast<u32>(monW) : psCurrentVidMode[0];
			dwHeight = (g_screenmode == 1) ? static_cast<u32>(monH) : psCurrentVidMode[1];
			if (hWnd && moveWindow)
			{
				LONG_PTR exStyle = GetWindowLongPtrA(hWnd, GWL_EXSTYLE);
				SetWindowLongPtrA(hWnd, GWL_EXSTYLE, (exStyle | WS_EX_APPWINDOW) & ~WS_EX_TOOLWINDOW);
				// Omit WS_VISIBLE here so SWP_SHOWWINDOW + ShowWindow(SW_SHOWNORMAL) transitions
				// hidden -> visible and immediately registers the app button on the Windows taskbar.
				SetWindowLongPtrA(hWnd, GWL_STYLE, WS_POPUP);
				SetWindowPos(hWnd, HWND_NOTOPMOST, monX, monY, monW, monH, SWP_SHOWWINDOW | SWP_NOCOPYBITS | SWP_FRAMECHANGED);
				ShowWindow(hWnd, SW_SHOWNORMAL);
				SetForegroundWindow(hWnd);
				UpdateWindow(hWnd);
			}
		}
	}
}

dxRenderDeviceRender::dxRenderDeviceRender()
	: Resources(nullptr)
	, m_device_state_poll_countdown(0)
	, m_device_state_cached(dsOK)
{
}

void dxRenderDeviceRender::Copy(IRenderDeviceRender& _in)
{
	*this = static_cast<const dxRenderDeviceRender&>(_in);
}

void dxRenderDeviceRender::setGamma(float fGamma) { m_Gamma.Gamma(fGamma); }
void dxRenderDeviceRender::setBrightness(float fGamma) { m_Gamma.Brightness(fGamma); }
void dxRenderDeviceRender::setContrast(float fGamma) { m_Gamma.Contrast(fGamma); }
void dxRenderDeviceRender::updateGamma() { m_Gamma.Update(); }

void dxRenderDeviceRender::SetupGPU(BOOL /*bForceGPU_SW*/, BOOL /*bForceGPU_NonPure*/, BOOL /*bForceGPU_REF*/) {}
void dxRenderDeviceRender::ValidateHW() {}
void dxRenderDeviceRender::SetupStates() {}
void dxRenderDeviceRender::overdrawBegin() {}
void dxRenderDeviceRender::overdrawEnd() {}
void dxRenderDeviceRender::OnAssetsChanged()
{
	if (Resources)
	{
		Resources->m_textures_description.UnLoad();
		Resources->m_textures_description.Load();
	}
}
void dxRenderDeviceRender::LowLatencySimulationEnd()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (dev.IsCreated())
		CNvReflex::Instance().OnSimulationEnd(dev.GetDevice());
}
bool dxRenderDeviceRender::IsLowLatencyFrameLimitActive() const
{
	return CNvReflex::Instance().IsReflexFrameLimitActive();
}
bool dxRenderDeviceRender::HWSupportsShaderYUV2RGB() { return false; }
BOOL dxRenderDeviceRender::GetForceGPU_REF() { return FALSE; }
u32 dxRenderDeviceRender::GetCacheStatPolys() { return RCache.stat.polys; }

void dxRenderDeviceRender::Create(HWND hWnd, u32& dwWidth, u32& dwHeight, float& fWidth_2, float& fHeight_2, bool move_window)
{
	UpdateWindowGeometryR5(hWnd, dwWidth, dwHeight, move_window);

	const bool enableDebug = (strstr(Core.Params, "-dx12debug") != nullptr) || (ps_r5_debug_layer != 0);
	const bool windowed = true;

	auto& dev = xrDX12::CDx12Device::Instance();
	const bool ok = dev.Create(hWnd, dwWidth, dwHeight, windowed, enableDebug);
	R_ASSERT2(ok, "Failed to initialize DirectX 12 device and waitable swapchain!");

	const bool allocOk = xrDX12::CDx12Allocator::Instance().Init(dev.GetDevice(), dev.GetAdapter());
	R_ASSERT2(allocOk, "Failed to initialize D3D12MA allocator!");

	string_path psoLibPath{};
	if (FS.path_exist("$app_data_root$"))
		FS.update_path(psoLibPath, "$app_data_root$", "shaders_cache_dx12\\pso_lib_v6.bin");

	const bool psoOk = xrDX12::CDx12PsoCache::Instance().Init(
		dev.GetDevice(), dev.GetCaps().supportsShaderModel66, psoLibPath[0] ? psoLibPath : nullptr);
	R_ASSERT2(psoOk, "Failed to initialize DX12 PSO Cache!");

	xrDX12::CDx12TextureManager::Instance().Init();
	const bool backendOk = xrDX12::CDx12Backend::Instance().Init();
	R_ASSERT2(backendOk, "Failed to initialize DX12 Backend!");
	xrShaderCompiler::InitDXC();
	CFsr3Manager::Instance().Init(dev.GetDevice());

	HW.CreateDevice(hWnd, move_window);

	dwWidth = dev.GetWidth();
	dwHeight = dev.GetHeight();
	fWidth_2 = float(dwWidth / 2);
	fHeight_2 = float(dwHeight / 2);

	Resources = xr_new<CResourceManager>();
}

void dxRenderDeviceRender::OnDeviceCreate(LPCSTR shName)
{
	if (!Resources)
		Resources = xr_new<CResourceManager>();

	RCache.OnDeviceCreate();
	Resources->OnDeviceCreate(shName);
	UIRenderImplR5.CreateUIGeom();

	if (!g_dedicated_server)
	{
		m_WireShader.create("editor\\wire");
		m_SelectionShader.create("editor\\selection");
		DUImpl.OnDeviceCreate();
	}

	if (::Render)
		::Render->create();
	if (Device.Statistic)
		Device.Statistic->OnDeviceCreate();
}

void dxRenderDeviceRender::OnDeviceDestroy(BOOL bKeepTextures)
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	gpu_timeline::destroy();
	DUImpl.OnDeviceDestroy();
	m_WireShader.destroy();
	m_SelectionShader.destroy();
	UIRenderImplR5.DestroyUIGeom();

	bus_textures_release();
	bus_device_destroy();
	bus_texture_slots.clear();
	bus_texture_serial = 0;

	if (::Render)
		::Render->destroy();

	if (Resources)
		Resources->OnDeviceDestroy(bKeepTextures);

	RCache.OnDeviceDestroy();
}

void dxRenderDeviceRender::DestroyHW()
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	// Release FSR GPU contexts while D3D12 device & allocator are alive;
	// CDx12Device::Destroy() destroys m_fgSwapChainContext and unloads FFX DLL after m_swapChain.Reset().
	CFsr3Manager::Instance().ReleaseDeviceResources();
	xr_delete(Resources);
	HW.DestroyDevice();
	xrShaderCompiler::ShutdownDXC();
	xrDX12::CDx12Backend::Instance().Shutdown();
	xrDX12::CDx12TextureManager::Instance().Shutdown();
	xrDX12::CDx12PsoCache::Instance().Shutdown();
	xrDX12::CDx12Allocator::Instance().Shutdown();
	xrDX12::CDx12Device::Instance().Destroy();
}

void dxRenderDeviceRender::Reset(HWND hWnd, u32& dwWidth, u32& dwHeight, float& fWidth_2, float& fHeight_2)
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	bus_textures_release();
	bus_device_reset();
	CNvReflex::Instance().OnDeviceReset();
	CFsr3Manager::Instance().PreResize();
	CStreamlineManager::Instance().DisableFrameGeneration(true);
	CStreamlineManager::Instance().FreeViewportResources(0);
	CStreamlineManager::Instance().FreeViewportResources(1);

	if (Resources)
		Resources->reset_begin();
	else if (::Render)
		::Render->reset_begin();

	UpdateWindowGeometryR5(hWnd, dwWidth, dwHeight, true);

	auto& dev = xrDX12::CDx12Device::Instance();
	dev.Resize(dwWidth, dwHeight, true);
	HW.Reset(hWnd);

	dwWidth = dev.GetWidth();
	dwHeight = dev.GetHeight();
	fWidth_2 = float(dwWidth / 2);
	fHeight_2 = float(dwHeight / 2);

	if (Resources)
		Resources->reset_end();
	else if (::Render)
		::Render->reset_end();
}

IRenderDeviceRender::DeviceState dxRenderDeviceRender::PollDeviceState()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated())
		return dsLost;
	if (dev.IsDeviceRemoved())
		return dsNeedReset;
	return dsOK;
}

IRenderDeviceRender::DeviceState dxRenderDeviceRender::GetDeviceState()
{
	m_device_state_cached = PollDeviceState();
	return m_device_state_cached;
}

void dxRenderDeviceRender::LowLatencyFrameBegin(u32 frameIndex, u32 frameLimitFps)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated())
		return;

	int reflexMode = ps_r4_low_latency;
	if (ps_r5_dlss_fg > 0 && CStreamlineManager::Instance().IsDlssGSupported() && reflexMode < 1)
		reflexMode = 1;

	const u32 limitUs = (frameLimitFps > 0 && !psDeviceFlags.test(rsVSync)) ? (1000000u / frameLimitFps) : 0u;
	const bool reflexActive = CNvReflex::Instance().OnSimulationBegin(
		dev.GetDevice(), frameIndex, reflexMode, limitUs, dev.GetCaps().vendorId);

	if (!reflexActive && ps_r4_low_latency > 0)
		dev.WaitForFrameLatencyObject();
}

void dxRenderDeviceRender::Begin()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	CNvReflex::Instance().OnRenderSubmitBegin(dev.GetDevice());
	if (!dev.BeginFrame())
		return;

	HW.pContext = dev.GetCommandList();
	auto& alloc = xrDX12::CDx12Allocator::Instance();
	alloc.ReclaimCompleted(dev.GetSafeReclaimFence());
	alloc.ResetFrameUploadRing(dev.GetFrameIndex());
	xrDX12::CDx12Backend::Instance().BeginFrame();
	RCache.OnFrameBegin();
	bus_textures_update();
	bus_frame_begin();
}

void dxRenderDeviceRender::Clear()
{
	const float clearCol[4] = { 0.02f, 0.025f, 0.03f, 1.0f };
	xrDX12::CDx12Device::Instance().ClearBackBuffer(clearCol, 1.0f, 0);
}

void dxRenderDeviceRender::ClearTarget()
{
	Clear();
}

void dxRenderDeviceRender::End()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	RCache.OnFrameEnd();
	CNvReflex::Instance().OnPrePresent(dev.GetDevice());
	const uint32_t syncInterval = psDeviceFlags.test(rsVSync) ? 1u : 0u;
	dev.EndFrameAndPresent(syncInterval, 0);
	CNvReflex::Instance().OnPostPresent(dev.GetDevice());
	bus_readback_poll();
}

void dxRenderDeviceRender::SetCacheXform(Fmatrix& mView, Fmatrix& mProject)
{
	RCache.set_xform_view(mView);
	RCache.set_xform_project(mProject);
	UIRenderImplR5.SetViewProj(mView, mProject);
}

void dxRenderDeviceRender::SetCacheXform_prev(Fmatrix& mView, Fmatrix& mProject)
{
	RCache.set_xform_view_prev(mView);
	RCache.set_xform_project_prev(mProject);
}

void dxRenderDeviceRender::DeferredLoad(BOOL E)
{
	if (Resources) Resources->DeferredLoad(E);
}

void dxRenderDeviceRender::ResourcesDeferredUpload()
{
	if (Resources)
		Resources->DeferredUpload();
	xrDX12::CDx12Device::Instance().FlushUploadBatch(false);
}

void dxRenderDeviceRender::ResourcesDeferredUnload()
{
	if (Resources) Resources->DeferredUnload();
}

void dxRenderDeviceRender::ResourcesDestroyNecessaryTextures()
{
	if (Resources) Resources->DestroyNecessaryTextures();
}

void dxRenderDeviceRender::ResourcesStoreNecessaryTextures()
{
	if (Resources) Resources->StoreNecessaryTextures();
}

void dxRenderDeviceRender::ResourcesDumpMemoryUsage()
{
	if (Resources) Resources->_DumpMemoryUsage();
}

void dxRenderDeviceRender::ResourcesGetMemoryUsage(u32& m_base, u32& c_base, u32& m_lmaps, u32& c_lmaps)
{
	uint64_t used = 0, budget = 0;
	xrDX12::CDx12Allocator::Instance().GetStats(used, budget);
	m_base = static_cast<u32>(std::min<uint64_t>(used, 0xFFFFFFFFull));
	c_base = xrDX12::CDx12TextureManager::Instance().GetLoadedCount();
	m_lmaps = 0;
	c_lmaps = 0;
}

void dxRenderDeviceRender::ResourcesPrefetchCreateTexture(LPCSTR name)
{
	if (name && name[0])
	{
		if (Resources)
			Resources->_CreateTexture(name);
		else
			xrDX12::CDx12TextureManager::Instance().Load(name);
	}
}

bool dxRenderDeviceRender::SwitchOutputMonitor(HMONITOR hTargetMon, HWND hWnd, u32 screenMode, u32& vidModeW, u32& vidModeH)
{
	uint32_t outW = vidModeW, outH = vidModeH;
	const bool ok = xrDX12::CDx12Device::Instance().SwitchMonitor(hTargetMon, hWnd, screenMode, outW, outH);
	if (ok)
	{
		vidModeW = outW;
		vidModeH = outH;
	}
	return ok;
}
