#include "stdafx.h"
#include "r5_architecture.h"
#include "r5_console.h"
#include "r5.h"
#include "r5_ui_render.h"
#include "../xrRender/dxRenderFactory.h"
#include "../xrRender/dxDebugRender.h"
#include "../xrRender/D3DUtils.h"

BOOL DllMainXrRenderR5(HANDLE /*hModule*/, DWORD ul_reason_for_call, LPVOID /*lpReserved*/)
{
	switch (ul_reason_for_call)
	{
	case DLL_PROCESS_ATTACH:
		::Render = &RImplementation;
		::RenderFactory = &RenderFactoryImpl;
		::DU = &DUImpl;
		::UIRender = &UIRenderImplR5;
		::DRender = &DebugRenderImpl;
		xrRenderR5_initconsole();
		break;
	case DLL_THREAD_ATTACH:
	case DLL_THREAD_DETACH:
	case DLL_PROCESS_DETACH:
		break;
	}
	return TRUE;
}

extern "C" bool SupportsDX12Rendering()
{
	return xrDX12::CDx12Device::ProbeSupport();
}
