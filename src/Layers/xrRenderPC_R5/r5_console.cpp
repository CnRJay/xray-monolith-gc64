#include "stdafx.h"
#include "r5_console.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"

#include <atomic>

// Globals owned by non-console TUs not yet linked into R5
float            OLES_SUN_LIMIT_27_01_07 = 180.0f;
u32              svp_stats_pkt_hit = 0;
u32              svp_stats_pkt_miss = 0;
bool             g_svp_defer_detail_clear = false;

// DX12-specific cvars
int ps_r5_debug_layer = 0;
int ps_r5_async_compute = 1;
int ps_r5_mesh_shaders = 1;
int ps_r5_enhanced_barriers = 1;
int ps_r5_dlss_fg = 0;

namespace
{
	class CCC_R5Info final : public IConsole_Command
	{
	public:
		CCC_R5Info(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
		void Execute(LPCSTR /*args*/) override
		{
			auto& dev = xrDX12::CDx12Device::Instance();
			const auto& caps = dev.GetCaps();
			uint64_t used = 0, budget = 0;
			dev.QueryVramBudget(used, budget);
			uint64_t maUsed = 0, maBudget = 0;
			xrDX12::CDx12Allocator::Instance().GetStats(maUsed, maBudget);

			Msg("* [DX12 R5] GPU: %s", caps.adapterName);
			Msg("* [DX12 R5] Resolution: %ux%u | BackBuffers: %u | Tearing: %d",
				dev.GetWidth(), dev.GetHeight(), xrDX12::kMaxFramesInFlight, int(caps.supportsTearing));
			Msg("* [DX12 R5] Caps: SM6.6=%d EnhancedBarriers=%d MeshShaders=%d SamplerFeedback=%d DXR1.1=%d",
				int(caps.supportsShaderModel66), int(caps.supportsEnhancedBarrier),
				int(caps.supportsMeshShaders), int(caps.supportsSamplerFeedback), int(caps.supportsRaytracing11));
			Msg("* [DX12 R5] VRAM: %.1f / %.1f MB | D3D12MA: %.1f MB | Textures: %u | Descriptors: %u/%u | PSOs: %uG/%uC",
				double(used) / (1024.0 * 1024.0), double(budget) / (1024.0 * 1024.0),
				double(maUsed) / (1024.0 * 1024.0),
				xrDX12::CDx12TextureManager::Instance().GetLoadedCount(),
				dev.GetSrvUavHeap().GetAllocatedCount(), dev.GetSrvUavHeap().GetPersistentCapacity(),
				xrDX12::CDx12PsoCache::Instance().GetCachedGraphicsCount(),
				xrDX12::CDx12PsoCache::Instance().GetCachedComputeCount());
			Msg("* [DX12 R5] DXC SM 6.6 Compiler: %s (%s)",
				xrShaderCompiler::IsDxcAvailable() ? "READY" : "UNAVAILABLE",
				xrShaderCompiler::GetLoadedDxcPath() ? xrShaderCompiler::GetLoadedDxcPath() : "none");
		}
	};

	class CCC_R5DxcTest final : public IConsole_Command
	{
	public:
		CCC_R5DxcTest(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
		void Execute(LPCSTR /*args*/) override
		{
			xrShaderCompiler::RunValidationSuite();
		}
	};
}

void xrRenderR5_initconsole()
{
	static bool s_inited = false;
	if (s_inited)
		return;
	s_inited = true;

	// Register the complete canonical X-Ray / Anomaly / Native / ShaderBus cvar set
	xrRender_initconsole();

	// Register DX12-specific diagnostics & toggles
	CMD1(CCC_R5Info, "r5_info");
	CMD1(CCC_R5DxcTest, "r5_dxc_test");
	CMD4(CCC_Integer, "r5_async_compute", &ps_r5_async_compute, 0, 1);
	CMD4(CCC_Integer, "r5_mesh_shaders", &ps_r5_mesh_shaders, 0, 1);
	CMD4(CCC_Integer, "r5_enhanced_barriers", &ps_r5_enhanced_barriers, 0, 1);
	CMD4(CCC_Integer, "r5_dlss_fg", &ps_r5_dlss_fg, 0, 4);
}
