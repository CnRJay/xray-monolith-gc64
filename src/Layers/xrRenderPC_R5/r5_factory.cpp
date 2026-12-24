#include "stdafx.h"

#include "../xrRender/dxRenderFactory.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../xrRender/dxEnvironmentRender.h"
#include "../xrRender/dxRainRender.h"
#include "../xrRender/dxLensFlareRender.h"
#include "../xrRender/dxThunderboltRender.h"
#include "../xrRender/dxThunderboltDescRender.h"
#include "../xrRender/dxWallMarkArray.h"
#include "../xrRender/dxStatGraphRender.h"
#include "r5_imgui_render.h"
#include "r5_ui_render.h"

#ifdef DEBUG
#include "../../Include/xrRender/ObjectSpaceRender.h"
#endif

dxRenderFactory RenderFactoryImpl;

#define R5_FACTORY_IMPL(InterfaceClass, ConcreteClass) \
	I##InterfaceClass* dxRenderFactory::Create##InterfaceClass() { return xr_new<ConcreteClass>(); } \
	void dxRenderFactory::Destroy##InterfaceClass(I##InterfaceClass* pObject) { auto* p = static_cast<ConcreteClass*>(pObject); xr_delete(p); }

R5_FACTORY_IMPL(UISequenceVideoItem, dxUISequenceVideoItemR5)
R5_FACTORY_IMPL(UIShader, dxUIShaderR5)
R5_FACTORY_IMPL(StatGraphRender, dxStatGraphRender)
R5_FACTORY_IMPL(ConsoleRender, dxConsoleRenderR5)
R5_FACTORY_IMPL(RenderDeviceRender, dxRenderDeviceRender)
R5_FACTORY_IMPL(ApplicationRender, dxApplicationRender)
R5_FACTORY_IMPL(WallMarkArray, dxWallMarkArray)
R5_FACTORY_IMPL(StatsRender, dxStatsRenderR5)
R5_FACTORY_IMPL(FlareRender, dxFlareRender)
R5_FACTORY_IMPL(ThunderboltRender, dxThunderboltRender)
R5_FACTORY_IMPL(ThunderboltDescRender, dxThunderboltDescRender)
R5_FACTORY_IMPL(RainRender, dxRainRender)
R5_FACTORY_IMPL(LensFlareRender, dxLensFlareRender)
R5_FACTORY_IMPL(ImGuiRender, dxImGuiRenderR5)
R5_FACTORY_IMPL(EnvironmentRender, dxEnvironmentRender)
R5_FACTORY_IMPL(EnvDescriptorMixerRender, dxEnvDescriptorMixerRender)
R5_FACTORY_IMPL(EnvDescriptorRender, dxEnvDescriptorRender)
R5_FACTORY_IMPL(FontRender, dxFontRender)
