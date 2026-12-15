#include "stdafx.h"
#include "dx12_device.h"
#include "dx12_r_backend_runtime.h"
#include "../xrRender/HW.h"

CHW HW;
dx12ShaderResourceStateCache SRVSManager;

CHW::CHW()
{
	maxRefreshRate = 60;
	pDevice = nullptr;
	pContext = nullptr;
	pBaseRT = nullptr;
	pBaseZB = nullptr;
	secret_pBaseRT = nullptr;
	secret_pBaseZB = nullptr;
	m_hWnd = nullptr;
	m_bUsePerfhud = false;
	FeatureLevel = D3D_FEATURE_LEVEL_12_0;
	m_SupportsVRR = false;
	ZeroMemory(&Caps, sizeof(Caps));
}

CHW::~CHW()
{
	DestroyDevice();
}

void CHW::CreateD3D() {}
void CHW::DestroyD3D() {}

void CHW::CreateDevice(HWND hw, bool /*move_window*/)
{
	m_hWnd = hw;
	SyncFromDx12Device();
}

void CHW::DestroyDevice()
{
	_RELEASE(secret_pBaseRT);
	_RELEASE(secret_pBaseZB);
	pBaseRT = nullptr;
	pBaseZB = nullptr;
	pDevice = nullptr;
	pContext = nullptr;
}

void CHW::Reset(HWND hw)
{
	m_hWnd = hw;
	SyncFromDx12Device();
}

void CHW::SyncFromDx12Device()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	pDevice = dev.GetDevice();
	pContext = dev.GetCommandList();
	FeatureLevel = D3D_FEATURE_LEVEL_12_0;
	m_SupportsVRR = dev.GetCaps().supportsTearing;

	if (!secret_pBaseRT)
		secret_pBaseRT = xrDX12::SDx12RtvView::CreateSwapchainProxy();
	if (!secret_pBaseZB)
		secret_pBaseZB = xrDX12::SDx12DsvView::CreateSwapchainProxy();

	pBaseRT = secret_pBaseRT;
	pBaseZB = secret_pBaseZB;

	// Populate CHWCaps for full modern SM 5.0+ / DX12 shader & skinning paths
	Caps.geometry_major = 5;
	Caps.geometry_minor = 0;
	Caps.raster_major = 5;
	Caps.raster_minor = 0;
	Caps.geometry.bSoftware = FALSE;
	Caps.geometry.bPointSprites = TRUE;
	Caps.geometry.bNPatches = FALSE;
	Caps.geometry.dwRegisters = 4096;
	Caps.geometry.dwInstructions = 65535;
	Caps.geometry.dwClipPlanes = 6;
	Caps.geometry.dwVertexCache = 24;
	Caps.geometry.bVTF = TRUE;
	Caps.raster.dwRegisters = 4096;
	Caps.raster.dwStages = 15;
	Caps.raster.dwInstructions = 65535;
	Caps.raster.bNonPow2 = TRUE;
	Caps.raster.bCubemap = TRUE;
	Caps.raster.dwMRT_count = 4;
	Caps.raster.b_MRT_mixdepth = TRUE;
	Caps.bStencil = TRUE;
	Caps.bScissor = TRUE;
	Caps.bTableFog = FALSE;
	Caps.soDec = D3DSTENCILOP_DECR;
	Caps.soInc = D3DSTENCILOP_INCR;
	Caps.dwMaxStencilValue = 255;
	Caps.iGPUNum = 1;
	Caps.dwRefreshRate = 60;
	Caps.id_vendor = dev.GetCaps().vendorId ? dev.GetCaps().vendorId : 0x10DE;
	Caps.id_device = dev.GetCaps().deviceId;
}

void CHW::UpdateViews()
{
	SyncFromDx12Device();
}

void CHW::OnAppActivate() {}
void CHW::OnAppDeactivate() {}
BOOL CHW::support(D3DFORMAT /*fmt*/, DWORD /*type*/, DWORD /*usage*/) { return TRUE; }
u32 CHW::selectGPU() { return 0; }
u32 CHW::selectPresentInterval() { return 0; }
void CHW::selectResolution(u32& dwWidth, u32& dwHeight, BOOL /*bWindowed*/)
{
	dwWidth = xrDX12::CDx12Device::Instance().GetWidth();
	dwHeight = xrDX12::CDx12Device::Instance().GetHeight();
}
D3DFORMAT CHW::selectDepthStencil(D3DFORMAT) { return D3DFMT_D24S8; }
u32 CHW::selectRefresh(u32, u32, D3DFORMAT) { return 60; }
void CHW::updateWindowProps(HWND) {}
