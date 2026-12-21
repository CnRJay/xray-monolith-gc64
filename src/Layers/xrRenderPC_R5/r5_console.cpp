#include "stdafx.h"
#include "r5_console.h"
#include "r5_fsr3.h"
#include "r5_streamline.h"
#include "r5_texture_streamer.h"
#include "r5_meshlet_culler.h"
#include "r5_sampler_feedback.h"
#include "r5_dxr.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderDX12/dx12_directstorage.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"

#include <atomic>

// Globals owned by non-console TUs not yet linked into R5
float            OLES_SUN_LIMIT_27_01_07 = 180.0f;
u32              svp_stats_pkt_hit = 0;
u32              svp_stats_pkt_miss = 0;
bool             g_svp_defer_detail_clear = false;

// DX12-specific cvars (Master r5_dxr defaults OFF for public release; core RT sub-toggles are pre-armed so enabling r5_dxr works in 1 click)
int ps_r5_debug_layer = 0;
int ps_r5_async_compute = 1;
int ps_r5_async_ao_gi = 1;
int ps_r5_mesh_shaders = 1;
int ps_r5_mesh_zprepass = 0;
int ps_r5_enhanced_barriers = 1;
int ps_r5_directstorage = 1;
int ps_r5_sampler_feedback = 1;
int ps_r5_mt_cmdlist = 1;
int ps_r5_dxr = 0;
int ps_r5_dxr_shadows = 1;
int ps_r5_dxr_ao = 0;
int ps_r5_dxr_reflections = 1;
int ps_r5_dxr_gi = 1;
int ps_r5_dxr_dyn_lights = 0;
int ps_r5_dxr_dynamic_tlas = 0;
int ps_r5_dxr_quality = 1;
int ps_r5_gpu_driven_gbuf = 1;
int ps_r5_dlss_rr = 0;
int ps_r5_dlss_fg = 0;
int ps_r5_fsr_fg = 0;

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
			uint64_t maLive = 0, maReserved = 0;
			xrDX12::CDx12Allocator::Instance().GetOwnUsage(maLive, maReserved);

			uint64_t trPhys = 0, trLogi = 0, trSaved = 0;
			xrDX12::CDx12TransientHeap::GetGlobalStats(trPhys, trLogi, trSaved);
			const auto& bStats = dev.GetDirectBarrierBatcher().GetLastFrameStats();
			u32 tsTracked = 0, tsPromoted = 0, tsCopyUploads = 0;
			u64 tsResBytes = 0, tsSavedBytes = 0;
			CTextureStreamerDX12::Instance().GetTelemetry(tsTracked, tsPromoted, tsCopyUploads, tsResBytes, tsSavedBytes);

			bool dsAvail = false;
			uint32_t dsFileReqs = 0, dsMemReqs = 0;
			uint64_t dsFileBytes = 0, dsMemBytes = 0;
			xrDX12::CDx12DirectStorage::Instance().GetTelemetry(dsAvail, dsFileReqs, dsMemReqs, dsFileBytes, dsMemBytes);

			bool sfReady = false;
			u32 sfPairs = 0, sfResolves = 0, sfUpdates = 0;
			CSamplerFeedbackManagerDX12::Instance().GetTelemetry(sfReady, sfPairs, sfResolves, sfUpdates);

			bool dxrReady = false;
			u32 dxrTris = 0, dxrShDisp = 0, dxrAoDisp = 0, dxrReflDisp = 0, dxrGiDisp = 0;
			u32 dxrSharcDisp = 0, dxrDynLDisp = 0, dxrDynInsts = 0, dxrMatCount = 0;
			uint64_t dxrBytes = 0;
			CDxrManagerDX12::Instance().GetTelemetry(
				dxrReady, dxrTris, dxrBytes, dxrShDisp, dxrAoDisp, &dxrReflDisp, &dxrGiDisp,
				&dxrSharcDisp, &dxrDynLDisp, &dxrDynInsts, &dxrMatCount);

			u32 mCs = 0, mHw = 0, mVis = 0, mHwDisp = 0, mZPreDisp = 0;
			u32 mIndBatches = 0, mIndMerged = 0;
			bool mHwReady = false;
			CMeshletManagerDX12::Instance().GetTelemetry(mCs, mHw, mVis, mHwReady, mHwDisp, &mZPreDisp, &mIndBatches, &mIndMerged);

			Msg("* [DX12 R5] GPU: %s", caps.adapterName);
			Msg("* [DX12 R5] Resolution: %ux%u | BackBuffers: %u | Tearing: %d | HDR10: %s (Capable=%d)",
				dev.GetWidth(), dev.GetHeight(), xrDX12::kMaxFramesInFlight, int(caps.supportsTearing),
				dev.IsHdr10Active() ? "ACTIVE" : "SDR", int(dev.IsHdr10Supported()));
			Msg("* [DX12 R5] Caps: SM6.6=%d EnhancedBarriers=%d MeshShaders=%d SamplerFeedback=%d DXR1.1=%d DirectStorage=%d",
				int(caps.supportsShaderModel66), int(caps.supportsEnhancedBarrier),
				int(caps.supportsMeshShaders), int(caps.supportsSamplerFeedback),
				int(caps.supportsRaytracing11), int(dsAvail));
			Msg("* [DX12 R5] VRAM: %.1f / %.1f MB | D3D12MA: %.1f MB live, %.1f MB reserved | Outside: %.1f MB | TransientHeap: %.1f MB phys (saved %.1f MB) | Textures: %u",
				double(used) / (1024.0 * 1024.0), double(budget) / (1024.0 * 1024.0),
				double(maLive) / (1024.0 * 1024.0), double(maReserved) / (1024.0 * 1024.0),
				double(used > maReserved ? used - maReserved : 0) / (1024.0 * 1024.0),
				double(trPhys) / (1024.0 * 1024.0), double(trSaved) / (1024.0 * 1024.0),
				xrDX12::CDx12TextureManager::Instance().GetLoadedCount());
			Msg("* [DX12 R5] Descriptors: %u/%u | PSOs: %uG/%uC/%uM | Barriers/frame: %u queued (%u coalesced, %u flushes, Enhanced=%s)",
				dev.GetSrvUavHeap().GetAllocatedCount(), dev.GetSrvUavHeap().GetPersistentCapacity(),
				xrDX12::CDx12PsoCache::Instance().GetCachedGraphicsCount(),
				xrDX12::CDx12PsoCache::Instance().GetCachedComputeCount(),
				xrDX12::CDx12PsoCache::Instance().GetCachedMeshShaderCount(),
				bStats.barriersQueued, bStats.barriersCoalesced, bStats.flushCalls,
				dev.IsEnhancedBarriersActive() ? "ON" : "LEGACY");
			Msg("* [DX12 R5] AsyncCompute: %s (%u dispatches/frame) | MT CmdLists: %s (%u worker lists/frame)",
				dev.IsAsyncComputeAvailable() ? "ACTIVE" : "OFF", dev.GetLastFrameAsyncDispatches(),
				(ps_r5_mt_cmdlist != 0) ? "ON" : "OFF", dev.GetLastFrameMtWorkerLists());
			Msg("* [DX12 R5] TexStream: %u tracked (%u full, %u uploads, saved %.1f MB) | DirectStorage: %s (%u file %.1fMB, %u mem %.1fMB)",
				tsTracked, tsPromoted, tsCopyUploads, double(tsSavedBytes) / (1024.0 * 1024.0),
				(dsAvail && ps_r5_directstorage) ? "ACTIVE" : "OFF",
				dsFileReqs, double(dsFileBytes) / (1024.0 * 1024.0),
				dsMemReqs, double(dsMemBytes) / (1024.0 * 1024.0));
			Msg("* [DX12 R5] SamplerFeedback: %s (%u pairs, %u resolves, %u mip updates) | DXR 1.1: %s (%u tris, %u mats, %.1f MB, sh=%u ao=%u refl=%u gi=%u sharc=%u dynL=%u dynInst=%u)",
				(sfReady && ps_r5_sampler_feedback) ? "ACTIVE" : "OFF", sfPairs, sfResolves, sfUpdates,
				(dxrReady && ps_r5_dxr) ? "ACTIVE" : "OFF", dxrTris, dxrMatCount, double(dxrBytes) / (1024.0 * 1024.0),
				dxrShDisp, dxrAoDisp, dxrReflDisp, dxrGiDisp, dxrSharcDisp, dxrDynLDisp, dxrDynInsts);
			Msg("* [DX12 R5] Meshlets: %u CS / %u HW AS+MS (%u visuals, HW_MS=%s, shDisp=%u, zPreDisp=%u, GPU_MultiDraw=%s batches=%u merged=%u)",
				mCs, mHw, mVis, mHwReady ? "READY" : "CS_FALLBACK", mHwDisp, mZPreDisp,
				ps_r5_gpu_driven_gbuf ? "ON" : "OFF", mIndBatches, mIndMerged);
			Msg("* [DX12 R5] Upscalers: NVIDIA DLSS-RR=%s DLSS-G=%s | AMD FSR: %s (FG=%s) | DXC SM 6.6: %s (%s)",
				CStreamlineManager::Instance().IsDlssRRActive() ? "ACTIVE" : (CStreamlineManager::Instance().IsDlssRRSupported() ? "READY" : "OFF"),
				CStreamlineManager::Instance().IsDlssGActive() ? "ACTIVE" : (CStreamlineManager::Instance().IsDlssGSupported() ? "READY" : "OFF"),
				CFsr3Manager::Instance().GetActiveUpscalerVersion(),
				CFsr3Manager::Instance().IsFrameGenActive() ? "ACTIVE" : (CFsr3Manager::Instance().IsFrameGenSupported() ? "READY" : "OFF"),
				xrShaderCompiler::IsDxcAvailable() ? "READY" : "UNAVAILABLE",
				xrShaderCompiler::GetLoadedDxcPath() ? xrShaderCompiler::GetLoadedDxcPath() : "none");
		}
	};

	class CCC_R5MemDump final : public IConsole_Command
	{
	public:
		CCC_R5MemDump(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
		void Execute(LPCSTR /*args*/) override
		{
			string_path path;
			FS.update_path(path, "$logs$", "dx12_memory.json");
			if (xrDX12::CDx12Allocator::Instance().DumpAllocations(path))
				Msg("* [DX12 R5] Wrote video memory report to %s", path);
			else
				Msg("! [DX12 R5] Could not write video memory report to %s", path);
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
	CMD1(CCC_R5MemDump, "r5_mem_dump");
	CMD1(CCC_R5DxcTest, "r5_dxc_test");
	CMD4(CCC_Integer, "r5_async_compute", &ps_r5_async_compute, 0, 1);
	CMD4(CCC_Integer, "r5_async_ao_gi", &ps_r5_async_ao_gi, 0, 1);
	CMD4(CCC_Integer, "r5_mesh_shaders", &ps_r5_mesh_shaders, 0, 1);
	CMD4(CCC_Integer, "r5_mesh_zprepass", &ps_r5_mesh_zprepass, 0, 1);
	CMD4(CCC_Integer, "r5_enhanced_barriers", &ps_r5_enhanced_barriers, 0, 1);
	CMD4(CCC_Integer, "r5_directstorage", &ps_r5_directstorage, 0, 1);
	CMD4(CCC_Integer, "r5_sampler_feedback", &ps_r5_sampler_feedback, 0, 1);
	CMD4(CCC_Integer, "r5_mt_cmdlist", &ps_r5_mt_cmdlist, 0, 1);
	CMD4(CCC_Integer, "r5_dxr", &ps_r5_dxr, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_shadows", &ps_r5_dxr_shadows, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_ao", &ps_r5_dxr_ao, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_reflections", &ps_r5_dxr_reflections, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_gi", &ps_r5_dxr_gi, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_dyn_lights", &ps_r5_dxr_dyn_lights, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_dynamic_tlas", &ps_r5_dxr_dynamic_tlas, 0, 1);
	CMD4(CCC_Integer, "r5_dxr_quality", &ps_r5_dxr_quality, 0, 2);
	CMD4(CCC_Integer, "r5_gpu_driven_gbuf", &ps_r5_gpu_driven_gbuf, 0, 1);
	CMD4(CCC_Integer, "r5_dlss_rr", &ps_r5_dlss_rr, 0, 2);
	CMD4(CCC_Integer, "r5_dlss_fg", &ps_r5_dlss_fg, 0, 4);
	CMD4(CCC_Integer, "r5_fsr_fg", &ps_r5_fsr_fg, 0, 1);
}
