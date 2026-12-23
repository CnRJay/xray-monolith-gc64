#pragma once

// ============================================================================
// xrRenderDX12 — Live GPU/CPU Performance Timeline & Console Command
// ============================================================================

#include <cstdint>

namespace gpu_timeline
{
	struct SFrameTimingSample
	{
		uint32_t frame = 0;
		bool     hasGpuTiming = false;

		// Main DX12 GPU pass timings (ms)
		double totalMs = 0.0;
		double gbuf0Ms = 0.0;
		double gbuf1Ms = 0.0;
		double sunMs   = 0.0;
		double dynLMs  = 0.0;
		double comb1Ms = 0.0;
		double fwdMs   = 0.0;
		double bloomMs = 0.0;
		double comb2Ms = 0.0;

		// DXR 1.1 pass timings (ms)
		double rtSceneMs   = 0.0;
		double rtSunMs     = 0.0;
		double rtLightsMs  = 0.0;
		double rtReflMs    = 0.0;
		double rtAoMs      = 0.0;
		double rtGiMs      = 0.0;
		double rtCacheMs   = 0.0;
		double rtDenoiseMs = 0.0;

		// Render thread & draw telemetry
		double   rtThreadMs     = 0.0;
		double   rtWaitMs       = 0.0;
		uint32_t drawCalls      = 0;
		uint32_t primitives     = 0;
		uint32_t pointLights    = 0;
		uint32_t spotLights     = 0;
		uint32_t shadowLights   = 0;
		uint64_t vramUsedBytes  = 0;
		uint64_t vramBudgetBytes = 0;
		double   uploadMB       = 0.0;
		uint32_t uploadOverflow = 0;
	};

	void record_frame(const SFrameTimingSample& sample);

	// Console command hooks matching DX11 gpu_timeline interface
	void open(LPCSTR tab);
	void toggle_freeze();
	void request_log();
	void destroy();
}
