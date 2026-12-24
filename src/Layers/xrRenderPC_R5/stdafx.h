#pragma once

#pragma warning(disable:4995)
#include "../../xrEngine/stdafx.h"
#pragma warning(disable:4714)
#pragma warning(4 : 4018)
#pragma warning(4 : 4244)
#pragma warning(disable:4237)

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#define R_R1 1
#define R_R2 2
#define R_R3 3
#define R_R4 4
#define R_R5 5
#define RENDER R_R5

#ifndef USE_DX12
#define USE_DX12
#endif

#include "../xrRender/xrD3DDefs.h"

#include "../../xrParticles/psystem.h"

#include "../xrRender/HW.h"
#include "../xrRender/Shader.h"
#include "../xrRender/R_Backend.h"
#include "../xrRender/R_Backend_Runtime.h"
#include "../xrRender/ResourceManager.h"

#include "../../xrEngine/vis_common.h"
#include "../../xrEngine/Render.h"
#include "../../xrEngine/_d3d_extensions.h"
#include "../../xrEngine/igame_level.h"
#include "../../xrEngine/device.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrEngine/XR_IOConsole.h"
#include "../../xrEngine/xr_ioc_cmd.h"
#include "../../Include/xrAPI/xrAPI.h"
#include "../xrRender/blenders/Blender.h"
#include "../xrRender/blenders/Blender_CLSID.h"
#include "../xrRender/xrRender_console.h"
#include "r5.h"

#include "../../xrCore/profiler.h"

#if XRCORE_PROFILER == PROFILER_OPTICK
#include <optional>
// Names the command list the passes in this scope are recorded on, passes outside of one get no GPU time
inline thread_local bool g_pix_context = false;
struct SPixContext : ::Optick::GPUContextScope
{
	bool prev = std::exchange(g_pix_context, true);
	using GPUContextScope::GPUContextScope;
	~SPixContext() { g_pix_context = prev; }
};
#define PIX_CONTEXT(...) SPixContext pixContext(__VA_ARGS__)
// Each scope is a CPU and a GPU profiler zone, named like the DX11 ones so captures compare
#define PIX_EVENT(Name) PROF_EVENT(#Name, PROF_CAT(Rendering)); \
	static const ::Optick::EventDescription* pixDesc##Name = ::Optick::EventDescription::Create(#Name, __FILE__, __LINE__); \
	std::optional<::Optick::GPUEvent> pixEvent##Name; \
	if (g_pix_context) pixEvent##Name.emplace(*pixDesc##Name)
#else
#define PIX_CONTEXT(...) ((void)0)
#define PIX_EVENT(Name) ((void)0)
#endif
#ifndef PIX_EVENT_F
#define PIX_EVENT_F(...) ((void)0)
#endif

IC void jitter(CBlender_Compile& C)
{
	C.r_dx10Texture("jitter0", JITTER(0));
	C.r_dx10Texture("jitter1", JITTER(1));
	C.r_dx10Texture("jitter2", JITTER(2));
	C.r_dx10Texture("jitter3", JITTER(3));
	C.r_dx10Texture("jitter4", JITTER(4));
	C.r_dx10Texture("jitterMipped", r2_jitter_mipped);
	C.r_dx10Sampler("smp_jitter");
}
