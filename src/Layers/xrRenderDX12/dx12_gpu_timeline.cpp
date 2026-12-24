#include "stdafx.h"
#include "dx12_gpu_timeline.h"
#include "../xrRender/xrRender_console.h"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

namespace gpu_timeline
{
namespace
{
	constexpr uint32_t kHistoryCap = 256;
	constexpr uint32_t kTaskCount  = CRenderDevice::FrameRecord::task_count;

	struct SPerfCpuFrame
	{
		uint32_t frame     = 0;
		float    interval  = 0.0f;
		float    cap       = 0.0f;
		float    present   = 0.0f;
		float    join      = 0.0f;
		float    wait      = 0.0f;
		float    task[kTaskCount]{};
		bool     presented = false;
	};

	struct SStats
	{
		double avg = 0.0;
		double p50 = 0.0;
		double p95 = 0.0;
		double max = 0.0;
	};

	std::mutex         g_mutex;
	SFrameTimingSample g_gpuRing[kHistoryCap]{};
	uint32_t           g_gpuWrite = 0;
	uint32_t           g_gpuCount = 0;

	SPerfCpuFrame      g_cpuRing[kHistoryCap]{};
	uint32_t           g_cpuWrite = 0;
	uint32_t           g_cpuCount = 0;
	uint32_t           g_tasksStamped = 0;
	bool               g_recordValid = false;
	u64                g_recordStart = 0;
	u32                g_recordRead = 0;

	bool               g_windowOpen = false;
	bool               g_recordingByWindow = false;
	bool               g_editorByWindow = false;
	bool               g_inputByWindow = false;
	bool               g_editorWanted = false;
	bool               g_frozen = false;
	bool               g_logRequested = false;
	int                g_selectTab = -1;

	SFrameTimingSample g_frozenGpuSnapshot[kHistoryCap]{};
	uint32_t           g_frozenGpuCount = 0;
	SPerfCpuFrame      g_frozenCpuSnapshot[kHistoryCap]{};
	uint32_t           g_frozenCpuCount = 0;
	bool               g_hasFrozenSnapshot = false;

	SStats ComputeStats(std::vector<double>& vals)
	{
		SStats s{};
		if (vals.empty())
			return s;
		double sum = 0.0;
		for (double v : vals) sum += v;
		s.avg = sum / double(vals.size());
		std::sort(vals.begin(), vals.end());
		s.p50 = vals[vals.size() / 2];
		s.p95 = vals[std::min<size_t>(vals.size() - 1, (vals.size() * 95) / 100)];
		s.max = vals.back();
		return s;
	}

	void LogSummaryLocked()
	{
		if (g_gpuCount == 0)
		{
			Msg("* [gpu_timeline] DX12: no GPU timestamp samples collected yet");
			return;
		}

		const uint32_t n = std::min(g_gpuCount, kHistoryCap);
		std::vector<double> tot, g0, g1, sun, dyn, c1, fwd, blm, c2;
		std::vector<double> rtTot, rtScene, rtSun, rtLights, rtRefl, rtAo, rtGi, rtCache, rtDenoise;
		tot.reserve(n); g0.reserve(n); g1.reserve(n); sun.reserve(n); dyn.reserve(n);
		c1.reserve(n); fwd.reserve(n); blm.reserve(n); c2.reserve(n);
		rtTot.reserve(n); rtScene.reserve(n); rtSun.reserve(n); rtLights.reserve(n);
		rtRefl.reserve(n); rtAo.reserve(n); rtGi.reserve(n); rtCache.reserve(n); rtDenoise.reserve(n);

		const SFrameTimingSample& last = g_gpuRing[(g_gpuWrite + kHistoryCap - 1) % kHistoryCap];
		for (uint32_t i = 0; i < n; ++i)
		{
			const SFrameTimingSample& s = g_gpuRing[(g_gpuWrite + kHistoryCap - n + i) % kHistoryCap];
			if (!s.hasGpuTiming)
				continue;
			tot.push_back(s.totalMs);
			g0.push_back(s.gbuf0Ms);
			g1.push_back(s.gbuf1Ms);
			sun.push_back(s.sunMs);
			dyn.push_back(s.dynLMs);
			c1.push_back(s.comb1Ms);
			fwd.push_back(s.fwdMs);
			blm.push_back(s.bloomMs);
			c2.push_back(s.comb2Ms);
			rtScene.push_back(s.rtSceneMs);
			rtSun.push_back(s.rtSunMs);
			rtLights.push_back(s.rtLightsMs);
			rtRefl.push_back(s.rtReflMs);
			rtAo.push_back(s.rtAoMs);
			rtGi.push_back(s.rtGiMs);
			rtCache.push_back(s.rtCacheMs);
			rtDenoise.push_back(s.rtDenoiseMs);
			rtTot.push_back(s.rtSceneMs + s.rtSunMs + s.rtLightsMs + s.rtReflMs + s.rtAoMs + s.rtGiMs + s.rtCacheMs + s.rtDenoiseMs);
		}

		if (tot.empty())
		{
			Msg("* [gpu_timeline] DX12: waiting for completed GPU timestamps (%u frames seen)", n);
			return;
		}

		const SStats sTot = ComputeStats(tot);
		const SStats sG0  = ComputeStats(g0);
		const SStats sG1  = ComputeStats(g1);
		const SStats sSun = ComputeStats(sun);
		const SStats sDyn = ComputeStats(dyn);
		const SStats sC1  = ComputeStats(c1);
		const SStats sFwd = ComputeStats(fwd);
		const SStats sBlm = ComputeStats(blm);
		const SStats sC2  = ComputeStats(c2);
		const SStats sRt  = ComputeStats(rtTot);

		Msg("* [gpu_timeline] DX12 over %zu frames: GPU total avg %.3f p50 %.3f p95 %.3f max %.3f ms",
			tot.size(), sTot.avg, sTot.p50, sTot.p95, sTot.max);
		Msg("* [gpu_timeline]   GBuf0 %.3f | GBuf1 %.3f | Sun %.3f | DynL %.3f | Comb1 %.3f | Fwd %.3f | Bloom %.3f | Comb2 %.3f ms",
			sG0.avg, sG1.avg, sSun.avg, sDyn.avg, sC1.avg, sFwd.avg, sBlm.avg, sC2.avg);
		if (sRt.max > 0.001)
		{
			Msg("* [gpu_timeline]   DXR total %.3f ms (scene %.3f sun %.3f lights %.3f refl %.3f ao %.3f gi %.3f cache %.3f denoise %.3f)",
				sRt.avg,
				ComputeStats(rtScene).avg, ComputeStats(rtSun).avg, ComputeStats(rtLights).avg,
				ComputeStats(rtRefl).avg, ComputeStats(rtAo).avg, ComputeStats(rtGi).avg,
				ComputeStats(rtCache).avg, ComputeStats(rtDenoise).avg);
		}
		Msg("* [gpu_timeline]   draws=%u prims=%u lights=(p=%u s=%u sh=%u) vram=%.0f/%.0f MB upload=%.2f MB (ov=%u)",
			last.drawCalls, last.primitives, last.pointLights, last.spotLights, last.shadowLights,
			double(last.vramUsedBytes) / 1048576.0, double(last.vramBudgetBytes) / 1048576.0,
			last.uploadMB, last.uploadOverflow);
	}

	void ReadCpuFrameRecord()
	{
		const bool on = Device.frame_record_on;
		Device.frame_record_on = (ps_r__gpu_timeline != 0) || g_windowOpen;
		const CRenderDevice::FrameRecord& r = Device.frame_record;
		const u32 frame = Device.dwFrame - 1;
		if (on && g_recordValid && g_recordRead == frame && r.frame == frame)
		{
			const double ms = 1000.0 / double(CPU::qpc_freq);
			auto span = [ms](const u64* s) { return s[1] > s[0] ? float(double(s[1] - s[0]) * ms) : 0.0f; };

			SPerfCpuFrame p{};
			p.frame    = frame;
			p.interval = float(double(r.start - g_recordStart) * ms);
			const bool rendered = r.present[0] > g_recordStart;
			p.cap      = span(r.cap);
			p.present  = rendered ? span(r.present) : 0.0f;
			p.join     = span(r.join);
			p.wait     = float(double(r.wait) * ms);
			for (u32 t = 0; t < kTaskCount; ++t)
			{
				p.task[t] = span(r.task[t]);
				if (r.task[t][1] > r.task[t][0])
					g_tasksStamped |= 1u << t;
			}
			p.presented = rendered && r.presented;

			std::lock_guard<std::mutex> lock(g_mutex);
			g_cpuRing[g_cpuWrite % kHistoryCap] = p;
			++g_cpuWrite;
			if (g_cpuCount < kHistoryCap)
				++g_cpuCount;
		}
		g_recordValid = on && Device.frame_record_on;
		g_recordStart = r.start;
		g_recordRead  = Device.dwFrame;
	}

	void TakeEditor()
	{
		g_editorWanted = false;
		if (!Device.imgui_shown())
		{
			g_editorByWindow = true;
			Device.imgui().Show(true);
		}
		else if (!Device.imgui().is_input())
		{
			g_inputByWindow = true;
			Device.imgui().EnableInput(true);
		}
	}

	void DrawWindow();

	struct WindowFrame final : public pureFrame
	{
		void _BCL OnFrame() override { DrawWindow(); }
	} g_drawer;

	void CloseWindow()
	{
		g_windowOpen = false;
		g_editorWanted = false;
		Device.frame_record_on = false;
		g_recordValid = false;
		Device.seqFrame.Remove(&g_drawer);
		if (g_recordingByWindow)
			ps_r__gpu_timeline = 0;
		g_recordingByWindow = false;
		if (Device.imgui_shown())
		{
			if (g_editorByWindow)
				Device.imgui().Show(false);
			else if (g_inputByWindow)
				Device.imgui().EnableInput(false);
		}
		g_editorByWindow = false;
		g_inputByWindow = false;
		g_frozen = false;
		g_hasFrozenSnapshot = false;
	}

	void DrawPassRow(const char* name, std::vector<double>& vals, double refTotalMs, ImU32 color)
	{
		const SStats st = ComputeStats(vals);
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		ImGui::TextUnformatted(name);
		ImGui::TableSetColumnIndex(1);
		ImGui::Text("%.3f", st.avg);
		ImGui::TableSetColumnIndex(2);
		ImGui::Text("%.3f", st.p95);
		ImGui::TableSetColumnIndex(3);
		ImGui::Text("%.3f", st.max);
		ImGui::TableSetColumnIndex(4);
		const float frac = (refTotalMs > 1e-4) ? float(std::clamp(st.avg / refTotalMs, 0.0, 1.0)) : 0.0f;
		ImGui::PushStyleColor(ImGuiCol_PlotHistogram, color);
		char buf[32];
		xr_sprintf(buf, "%.1f%%", frac * 100.0f);
		ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), buf);
		ImGui::PopStyleColor();
	}

	void DrawWindow()
	{
		ReadCpuFrameRecord();

		if (g_editorWanted && Device.b_is_Ready)
			TakeEditor();

		if (!Device.imgui_shown())
		{
			CloseWindow();
			return;
		}

		// Snapshot data under lock (or reuse frozen snapshot)
		std::vector<SFrameTimingSample> gpuFrames;
		std::vector<SPerfCpuFrame> cpuFrames;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (g_frozen)
			{
				if (!g_hasFrozenSnapshot)
				{
					const uint32_t gn = std::min(g_gpuCount, kHistoryCap);
					for (uint32_t i = 0; i < gn; ++i)
						g_frozenGpuSnapshot[i] = g_gpuRing[(g_gpuWrite + kHistoryCap - gn + i) % kHistoryCap];
					g_frozenGpuCount = gn;

					const uint32_t cn = std::min(g_cpuCount, kHistoryCap);
					for (uint32_t i = 0; i < cn; ++i)
						g_frozenCpuSnapshot[i] = g_cpuRing[(g_cpuWrite + kHistoryCap - cn + i) % kHistoryCap];
					g_frozenCpuCount = cn;
					g_hasFrozenSnapshot = true;
				}
				gpuFrames.assign(g_frozenGpuSnapshot, g_frozenGpuSnapshot + g_frozenGpuCount);
				cpuFrames.assign(g_frozenCpuSnapshot, g_frozenCpuSnapshot + g_frozenCpuCount);
			}
			else
			{
				g_hasFrozenSnapshot = false;
				const uint32_t gn = std::min(g_gpuCount, kHistoryCap);
				gpuFrames.reserve(gn);
				for (uint32_t i = 0; i < gn; ++i)
					gpuFrames.push_back(g_gpuRing[(g_gpuWrite + kHistoryCap - gn + i) % kHistoryCap]);

				const uint32_t cn = std::min(g_cpuCount, kHistoryCap);
				cpuFrames.reserve(cn);
				for (uint32_t i = 0; i < cn; ++i)
					cpuFrames.push_back(g_cpuRing[(g_cpuWrite + kHistoryCap - cn + i) % kHistoryCap]);
			}
		}

		ImGui::SetNextWindowSize(ImVec2(760.0f, 520.0f), ImGuiCond_FirstUseEver);
		bool openFlag = true;
		if (!ImGui::Begin("DX12 Performance & GPU Timeline", &openFlag))
		{
			ImGui::End();
			if (!openFlag)
				CloseWindow();
			return;
		}
		if (!openFlag)
		{
			ImGui::End();
			CloseWindow();
			return;
		}

		// Toolbar
		const char* statusText = !ps_r__gpu_timeline ? "RECORDING OFF" : (g_frozen ? "FROZEN" : "LIVE");
		ImGui::Text("%s  |  GPU samples: %zu  |  CPU samples: %zu", statusText, gpuFrames.size(), cpuFrames.size());
		ImGui::SameLine();
		if (ImGui::SmallButton(g_frozen ? "Resume" : "Freeze"))
			toggle_freeze();
		ImGui::SameLine();
		if (ImGui::SmallButton("Log Summary"))
			request_log();

		ImGui::Separator();

		if (ImGui::BeginTabBar("dx12_gpu_timeline_tabs"))
		{
			const ImGuiTabItemFlags ovFlags  = (g_selectTab == 0) ? ImGuiTabItemFlags_SetSelected : 0;
			const ImGuiTabItemFlags cpuFlags = (g_selectTab == 1) ? ImGuiTabItemFlags_SetSelected : 0;
			const ImGuiTabItemFlags gpuFlags = (g_selectTab == 2) ? ImGuiTabItemFlags_SetSelected : 0;
			g_selectTab = -1;

			if (ImGui::BeginTabItem("Overview", nullptr, ovFlags))
			{
				if (!gpuFrames.empty())
				{
					const SFrameTimingSample& last = gpuFrames.back();
					std::vector<double> gpuTot;
					std::vector<float> plotVals;
					gpuTot.reserve(gpuFrames.size());
					plotVals.reserve(gpuFrames.size());
					for (const auto& s : gpuFrames)
					{
						if (s.hasGpuTiming)
						{
							gpuTot.push_back(s.totalMs);
							plotVals.push_back(float(s.totalMs));
						}
					}
					const SStats sGpu = ComputeStats(gpuTot);

					std::vector<double> cpuInt;
					cpuInt.reserve(cpuFrames.size());
					for (const auto& c : cpuFrames)
						cpuInt.push_back(c.interval);
					const SStats sCpu = ComputeStats(cpuInt);

					const double fps = (sCpu.avg > 0.01) ? (1000.0 / sCpu.avg) : ((sGpu.avg > 0.01) ? (1000.0 / sGpu.avg) : 0.0);
					ImGui::Text("FPS: %.1f  |  Frame: avg %.2f ms (p95 %.2f, max %.2f)  |  GPU: avg %.2f ms (p95 %.2f, max %.2f)",
						fps, sCpu.avg, sCpu.p95, sCpu.max, sGpu.avg, sGpu.p95, sGpu.max);
					ImGui::Text("Draws: %u  |  Prims: %u  |  Lights: P=%u S=%u Shadow=%u  |  Upload: %.2f MB (ov=%u)",
						last.drawCalls, last.primitives, last.pointLights, last.spotLights, last.shadowLights,
						last.uploadMB, last.uploadOverflow);
					ImGui::Text("VRAM: %.0f / %.0f MB  |  Render Thread: %.2f ms (wait %.2f ms)",
						double(last.vramUsedBytes) / 1048576.0, double(last.vramBudgetBytes) / 1048576.0,
						last.rtThreadMs, last.rtWaitMs);

					if (!plotVals.empty())
					{
						const float plotMax = std::max(16.67f, float(sGpu.max * 1.15));
						ImGui::PlotLines("GPU Frame Time (ms)", plotVals.data(), int(plotVals.size()),
							0, nullptr, 0.0f, plotMax, ImVec2(-1.0f, 120.0f));
					}
				}
				else
				{
					ImGui::TextUnformatted(ps_r__gpu_timeline
						? "Waiting for completed DX12 GPU timestamps..."
						: "Recording is off. Run r__gpu_timeline 1 or gpu_timeline to start.");
				}
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("CPU", nullptr, cpuFlags))
			{
				if (!cpuFrames.empty())
				{
					static const LPCSTR kTaskNames[kTaskCount] = { "Rain and particles", "Parallel render", "Bones", "Game thread" };
					std::vector<double> fInt, fCap, fPres, fJoin, fWait;
					for (const auto& c : cpuFrames)
					{
						fInt.push_back(c.interval);
						fCap.push_back(c.cap);
						fPres.push_back(c.present);
						fJoin.push_back(c.join);
						fWait.push_back(c.wait);
					}
					const SStats sInt = ComputeStats(fInt);
					if (ImGui::BeginTable("dx12_cpu_tbl", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
					{
						ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthFixed, 170.0f);
						ImGui::TableSetupColumn("Avg (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
						ImGui::TableSetupColumn("P95 (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
						ImGui::TableSetupColumn("Max (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
						ImGui::TableSetupColumn("Share");
						ImGui::TableHeadersRow();

						DrawPassRow("Frame Interval", fInt,  sInt.avg, IM_COL32(90, 170, 240, 255));
						DrawPassRow("Present",        fPres, sInt.avg, IM_COL32(180, 140, 90, 255));
						DrawPassRow("Worker Join",    fJoin, sInt.avg, IM_COL32(220, 120, 100, 255));
						DrawPassRow("Frame Cap",      fCap,  sInt.avg, IM_COL32(120, 140, 160, 255));
						DrawPassRow("Readback Wait",  fWait, sInt.avg, IM_COL32(220, 90, 90, 255));
						for (uint32_t t = 0; t < kTaskCount; ++t)
						{
							if (!(g_tasksStamped & (1u << t)))
								continue;
							std::vector<double> tv;
							for (const auto& c : cpuFrames) tv.push_back(c.task[t]);
							DrawPassRow(kTaskNames[t], tv, sInt.avg, IM_COL32(110, 200, 140, 255));
						}
						ImGui::EndTable();
					}
				}
				else
				{
					ImGui::TextUnformatted("Collecting CPU frame records...");
				}
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("GPU", nullptr, gpuFlags))
			{
				std::vector<double> tot, g0, g1, sun, dyn, c1, fwd, blm, c2;
				std::vector<double> rtScene, rtSun, rtLights, rtRefl, rtAo, rtGi, rtCache, rtDenoise;
				double maxRt = 0.0;
				for (const auto& s : gpuFrames)
				{
					if (!s.hasGpuTiming)
						continue;
					tot.push_back(s.totalMs);
					g0.push_back(s.gbuf0Ms);
					g1.push_back(s.gbuf1Ms);
					sun.push_back(s.sunMs);
					dyn.push_back(s.dynLMs);
					c1.push_back(s.comb1Ms);
					fwd.push_back(s.fwdMs);
					blm.push_back(s.bloomMs);
					c2.push_back(s.comb2Ms);
					rtScene.push_back(s.rtSceneMs);
					rtSun.push_back(s.rtSunMs);
					rtLights.push_back(s.rtLightsMs);
					rtRefl.push_back(s.rtReflMs);
					rtAo.push_back(s.rtAoMs);
					rtGi.push_back(s.rtGiMs);
					rtCache.push_back(s.rtCacheMs);
					rtDenoise.push_back(s.rtDenoiseMs);
					maxRt = std::max(maxRt, s.rtSceneMs + s.rtSunMs + s.rtLightsMs + s.rtReflMs + s.rtAoMs + s.rtGiMs + s.rtCacheMs + s.rtDenoiseMs);
				}

				if (!tot.empty())
				{
					const SStats sTot = ComputeStats(tot);
					if (ImGui::BeginTable("dx12_gpu_tbl", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
					{
						ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthFixed, 170.0f);
						ImGui::TableSetupColumn("Avg (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
						ImGui::TableSetupColumn("P95 (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
						ImGui::TableSetupColumn("Max (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
						ImGui::TableSetupColumn("Share of GPU");
						ImGui::TableHeadersRow();

						DrawPassRow("Total Frame",       tot, sTot.avg, IM_COL32(80, 180, 250, 255));
						DrawPassRow("GBuffer Part 0",    g0,  sTot.avg, IM_COL32(95, 195, 125, 255));
						DrawPassRow("GBuffer Part 1",    g1,  sTot.avg, IM_COL32(130, 210, 110, 255));
						DrawPassRow("Sun Shadows/Accum", sun, sTot.avg, IM_COL32(235, 195, 80, 255));
						DrawPassRow("Dynamic Lights",    dyn, sTot.avg, IM_COL32(235, 145, 75, 255));
						DrawPassRow("Combine 1",         c1,  sTot.avg, IM_COL32(175, 130, 235, 255));
						DrawPassRow("Forward / Water",   fwd, sTot.avg, IM_COL32(80, 200, 210, 255));
						DrawPassRow("Bloom / Post",      blm, sTot.avg, IM_COL32(230, 115, 175, 255));
						DrawPassRow("Combine 2 / Final", c2,  sTot.avg, IM_COL32(150, 150, 235, 255));

						if (maxRt > 0.001)
						{
							DrawPassRow("DXR Scene / TLAS",  rtScene,   sTot.avg, IM_COL32(235, 95, 95, 255));
							DrawPassRow("DXR Sun",           rtSun,     sTot.avg, IM_COL32(245, 175, 65, 255));
							DrawPassRow("DXR Dyn Lights",    rtLights,  sTot.avg, IM_COL32(245, 125, 65, 255));
							DrawPassRow("DXR Reflections",   rtRefl,    sTot.avg, IM_COL32(95, 185, 245, 255));
							DrawPassRow("DXR AO",            rtAo,      sTot.avg, IM_COL32(145, 215, 145, 255));
							DrawPassRow("DXR GI",            rtGi,      sTot.avg, IM_COL32(205, 135, 245, 255));
							DrawPassRow("DXR SHaRC Cache",   rtCache,   sTot.avg, IM_COL32(180, 180, 120, 255));
							DrawPassRow("DXR Denoisers",     rtDenoise, sTot.avg, IM_COL32(235, 120, 200, 255));
						}
						ImGui::EndTable();
					}
				}
				else
				{
					ImGui::TextUnformatted("Waiting for DX12 GPU timestamp query results...");
				}
				ImGui::EndTabItem();
			}

			ImGui::EndTabBar();
		}

		ImGui::End();
	}
} // anonymous namespace

	void record_frame(const SFrameTimingSample& sample)
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_gpuRing[g_gpuWrite % kHistoryCap] = sample;
		++g_gpuWrite;
		if (g_gpuCount < kHistoryCap)
			++g_gpuCount;

		if (g_logRequested)
		{
			g_logRequested = false;
			LogSummaryLocked();
		}
	}

	void open(LPCSTR tab)
	{
		static const LPCSTR tabs[] = { "overview", "cpu", "gpu" };
		for (int t = 0; t < int(std::size(tabs)); ++t)
		{
			if (tab && !xr_strcmp(tab, tabs[t]))
				g_selectTab = t;
		}
		if (!g_windowOpen)
		{
			g_recordingByWindow = (ps_r__gpu_timeline == 0);
			ps_r__gpu_timeline = 1;
			g_windowOpen = true;
			g_tasksStamped = 0;
			Device.frame_record_on = true;
			Device.seqFrame.Add(&g_drawer, REG_PRIORITY_LOW);
		}
		if (Device.b_is_Ready)
			TakeEditor();
		else
			g_editorWanted = true;
	}

	void toggle_freeze()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		g_frozen = !g_frozen;
		if (!g_frozen)
			g_hasFrozenSnapshot = false;
	}

	void request_log()
	{
		if (ps_r__gpu_timeline || g_windowOpen)
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (g_gpuCount > 0)
				LogSummaryLocked();
			else
				g_logRequested = true;
		}
		else
		{
			Msg("* [gpu_timeline] recording is off, r__gpu_timeline 1 or gpu_timeline starts it");
		}
	}

	void destroy()
	{
		if (g_windowOpen)
			CloseWindow();
		std::lock_guard<std::mutex> lock(g_mutex);
		g_gpuWrite = 0;
		g_gpuCount = 0;
		g_cpuWrite = 0;
		g_cpuCount = 0;
		g_logRequested = false;
		g_hasFrozenSnapshot = false;
	}
}
