#include "stdafx.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/ResourceManager.h"
#include "r5.h"
#include "r5_rendertarget.h"
#include "r5_console.h"
#include "r5_ui_render.h"

#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"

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
				LONG style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
				SetWindowLongPtrA(hWnd, GWL_STYLE, style);
				RECT rc{ 0, 0, static_cast<LONG>(dwWidth), static_cast<LONG>(dwHeight) };
				AdjustWindowRect(&rc, style, FALSE);
				const int winW = rc.right - rc.left;
				const int winH = rc.bottom - rc.top;
				const int posX = monX + std::max(0, (monW - winW) / 2);
				const int posY = monY + std::max(0, (monH - winH) / 2);
				SetWindowPos(hWnd, HWND_NOTOPMOST, posX, posY, winW, winH, SWP_SHOWWINDOW | SWP_FRAMECHANGED);
			}
		}
		else
		{
			dwWidth = (g_screenmode == 1) ? static_cast<u32>(monW) : psCurrentVidMode[0];
			dwHeight = (g_screenmode == 1) ? static_cast<u32>(monH) : psCurrentVidMode[1];
			if (hWnd && moveWindow)
			{
				SetWindowLongPtrA(hWnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
				SetWindowPos(hWnd, HWND_TOP, monX, monY, monW, monH, SWP_SHOWWINDOW | SWP_FRAMECHANGED);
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
void dxRenderDeviceRender::OnAssetsChanged() {}
void dxRenderDeviceRender::LowLatencySimulationEnd() {}
bool dxRenderDeviceRender::IsLowLatencyFrameLimitActive() const { return false; }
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
		FS.update_path(psoLibPath, "$app_data_root$", "shaders_cache_dx12\\pso_lib_v5.bin");

	const bool psoOk = xrDX12::CDx12PsoCache::Instance().Init(
		dev.GetDevice(), dev.GetCaps().supportsShaderModel66, psoLibPath[0] ? psoLibPath : nullptr);
	R_ASSERT2(psoOk, "Failed to initialize DX12 PSO Cache!");

	xrDX12::CDx12TextureManager::Instance().Init();
	const bool backendOk = xrDX12::CDx12Backend::Instance().Init();
	R_ASSERT2(backendOk, "Failed to initialize DX12 Backend!");
	xrShaderCompiler::InitDXC();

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

	if (::Render)
		::Render->create();
	if (Device.Statistic)
		Device.Statistic->OnDeviceCreate();
}

void dxRenderDeviceRender::OnDeviceDestroy(BOOL bKeepTextures)
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
	m_WireShader.destroy();
	m_SelectionShader.destroy();
	UIRenderImplR5.DestroyUIGeom();

	if (::Render)
		::Render->destroy();

	if (Resources)
		Resources->OnDeviceDestroy(bKeepTextures);

	RCache.OnDeviceDestroy();
}

void dxRenderDeviceRender::DestroyHW()
{
	xrDX12::CDx12Device::Instance().FlushAllQueues();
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

void dxRenderDeviceRender::LowLatencyFrameBegin(u32 /*frameIndex*/, u32 /*frameLimitFps*/)
{
	if (ps_r4_low_latency > 0)
		xrDX12::CDx12Device::Instance().WaitForFrameLatencyObject();
}

void dxRenderDeviceRender::Begin()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.BeginFrame())
		return;

	HW.pContext = dev.GetCommandList();
	auto& alloc = xrDX12::CDx12Allocator::Instance();
	alloc.ReclaimCompleted(dev.GetCompletedFence(xrDX12::EQueueType::Direct));
	alloc.ResetFrameUploadRing(dev.GetFrameIndex());
	xrDX12::CDx12Backend::Instance().BeginFrame();
	RCache.OnFrameBegin();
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

bool g_dx12AutoShotArmed = false;
bool g_dx12AutoShotCaptureCombine2 = false;
extern void DX12_DiagDumpRT(xrDX12::CDx12RenderTarget* rt, LPCSTR fileName);
extern void DX12_DiagDumpPosition(xrDX12::CDx12RenderTarget* rt);
extern void DX12_DiagDumpAlpha(xrDX12::CDx12RenderTarget* rt, LPCSTR fileName);
extern void DX12_DiagLogExposureAndSmap(xrDX12::CDx12RenderTarget* lumRt, xrDX12::CDx12RenderTarget* smapRt);

void dxRenderDeviceRender::End()
{
	RCache.OnFrameEnd();
	const uint32_t syncInterval = psDeviceFlags.test(rsVSync) ? 1u : 0u;
	xrDX12::CDx12Device::Instance().EndFrameAndPresent(syncInterval, 0);

	if (g_dx12AutoShotArmed)
	{
		if (!g_dx12AutoShotCaptureCombine2)
		{
			// Arm one extra frame where combine_2 writes to rt_Generic so LoadDraw can't overwrite it
			g_dx12AutoShotCaptureCombine2 = true;
			return;
		}
		g_dx12AutoShotArmed = false;
		g_dx12AutoShotCaptureCombine2 = false;
		if (CRenderTarget* T = RImplementation.TargetMain)
		{
			if (T->rt_Position && T->rt_Position->pSurface)
				DX12_DiagDumpPosition(T->rt_Position->pSurface->renderTarget);
			if (T->rt_Color && T->rt_Color->pSurface)
			{
				DX12_DiagDumpRT(T->rt_Color->pSurface->renderTarget, "dx12_diag_albedo.png");
				DX12_DiagDumpAlpha(T->rt_Color->pSurface->renderTarget, "dx12_diag_gloss.png");
			}
			if (T->rt_Accumulator && T->rt_Accumulator->pSurface)
				DX12_DiagDumpRT(T->rt_Accumulator->pSurface->renderTarget, "dx12_diag_accum.png");
			if (T->rt_Generic_0 && T->rt_Generic_0->pSurface)
				DX12_DiagDumpRT(T->rt_Generic_0->pSurface->renderTarget, "dx12_diag_gen0.png");
			if (T->rt_Generic && T->rt_Generic->pSurface)
				DX12_DiagDumpRT(T->rt_Generic->pSurface->renderTarget, "dx12_diag_combine2.png");
			DX12_DiagLogExposureAndSmap(
				(T->rt_LUM_pool[1] && T->rt_LUM_pool[1]->pSurface) ? T->rt_LUM_pool[1]->pSurface->renderTarget : nullptr,
				(T->rt_smap_depth && T->rt_smap_depth->pSurface) ? T->rt_smap_depth->pSurface->renderTarget : nullptr);
		}
		RImplementation.Screenshot(IRender_interface::SM_NORMAL, "dx12_diag_backbuffer.png");
	}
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
	if (Resources) Resources->DeferredUpload();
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
