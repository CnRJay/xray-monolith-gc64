#pragma once

// ============================================================================
// Lightweight Toggleable Soak Telemetry Logger (`r__soak_log 0/1`)
// ============================================================================
// Zero overhead when off; <0.02 ms/frame when enabled.
// Writes 1 CSV row per ~1.0 second to $logs$\soak_{dx12|dx11}_YYYYMMDD_HHMMSS.csv
// and flushes every 5 seconds (and on hitches >33.3ms) so data survives crashes.

#include "xrRender_console.h"
#include "../../xrEngine/IGame_Level.h"

#include <psapi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct SSoakFrameSample
{
	const char* apiTag       = "dx12";
	u32         frame        = 0;
	bool        svpActive    = false;
	Fvector     camPos       = { 0.f, 0.f, 0.f };
	float       rtMs         = 0.f;
	float       rtWaitMs     = 0.f;
	bool        hasGpuTiming = false;
	double      gpuTotMs     = 0.0;
	double      gbuf0Ms      = 0.0;
	double      gbuf1Ms      = 0.0;
	double      sunMs        = 0.0;
	double      dynlMs       = 0.0;
	double      comb1Ms      = 0.0;
	double      fwdMs        = 0.0;
	double      bloomMs      = 0.0;
	double      comb2Ms      = 0.0;
	u32         draws        = 0;
	u32         prims        = 0;
	u32         lightsSh     = 0;
	u64         vramUsedMB   = 0;
	u64         vramBudgetMB = 0;
	u32         srvDescCount = 0;
	u32         smpTblCount  = 0;
	double      uploadMB     = 0.0;
	u32         uploadOv     = 0;
	u32         texTracked   = 0;
	u32         texFull      = 0;
	double      texResMB     = 0.0;
};

class CSoakLogger
{
public:
	static CSoakLogger& Instance()
	{
		static CSoakLogger s_inst;
		return s_inst;
	}

	~CSoakLogger()
	{
		Stop();
	}

	template <typename SlowStatsFn>
	void RecordFrame(SSoakFrameSample& s, SlowStatsFn&& fillSlowStats)
	{
		if (!ps_r__soak_log)
		{
			if (m_file)
				Stop();
			return;
		}

		LARGE_INTEGER nowQpc{};
		QueryPerformanceCounter(&nowQpc);

		if (!m_file)
		{
			if (!Start(s.apiTag, nowQpc))
				return;
		}

		const double nowSec = double(nowQpc.QuadPart - m_startQpc.QuadPart) * m_invFreq;
		const double dtMs = (m_prevFrameQpc.QuadPart > 0)
			? (double(nowQpc.QuadPart - m_prevFrameQpc.QuadPart) * m_invFreq * 1000.0)
			: 0.0;
		m_prevFrameQpc = nowQpc;

		const char* lvlName = (g_pGameLevel && g_pGameLevel->name().size()) ? g_pGameLevel->name().c_str() : "menu";
		if (m_lastLevel != lvlName)
		{
			m_lastLevel = lvlName;
			m_levelChangeSec = nowSec;
		}

		bool slowFilled = false;
		if (dtMs > 0.0 && dtMs < 10000.0)
		{
			m_winFrameTimesMs.push_back(float(dtMs));
			if (dtMs > 33.3 && m_lastLevel != "menu" && (nowSec - m_levelChangeSec) > 3.0)
			{
				++m_totalHitches;
				if ((nowSec - m_lastHitchLogSec) >= 2.0)
				{
					m_lastHitchLogSec = nowSec;
					fillSlowStats(s);
					slowFilled = true;
					Msg("* [SOAK HITCH] t=%.1fs lvl=%s dt=%.1fms (rt=%.1f wait=%.1f gpu=%.1f) vram=%llu/%lluMB draws=%u pos=(%.0f,%.0f,%.0f)",
						nowSec, lvlName, dtMs, s.rtMs, s.rtWaitMs, s.gpuTotMs,
						static_cast<unsigned long long>(s.vramUsedMB),
						static_cast<unsigned long long>(s.vramBudgetMB),
						s.draws, s.camPos.x, s.camPos.y, s.camPos.z);
					fflush(m_file);
				}
			}
		}

		m_winRtMs += s.rtMs;
		m_winRtWaitMs += s.rtWaitMs;
		m_winDraws += s.draws;
		m_winPrims += s.prims;
		m_winLightsSh += s.lightsSh;
		m_winUploadMB += s.uploadMB;
		m_winUploadOv += s.uploadOv;
		if (s.svpActive)
			m_winSvp = true;
		++m_winFrames;

		if (s.hasGpuTiming)
		{
			m_winGpu[0] += s.gpuTotMs;
			m_winGpu[1] += s.gbuf0Ms;
			m_winGpu[2] += s.gbuf1Ms;
			m_winGpu[3] += s.sunMs;
			m_winGpu[4] += s.dynlMs;
			m_winGpu[5] += s.comb1Ms;
			m_winGpu[6] += s.fwdMs;
			m_winGpu[7] += s.bloomMs;
			m_winGpu[8] += s.comb2Ms;
			++m_winGpuSamples;
		}

		const double winElapsed = nowSec - m_winStartSec;
		if (winElapsed < 1.0 || m_winFrames == 0)
			return;

		if (!slowFilled)
			fillSlowStats(s);

		// Compute window percentiles
		float ftAvg = 0.f, ftP95 = 0.f, ftP99 = 0.f, ftMax = 0.f;
		if (!m_winFrameTimesMs.empty())
		{
			double sum = 0.0;
			for (float v : m_winFrameTimesMs)
				sum += v;
			ftAvg = float(sum / double(m_winFrameTimesMs.size()));
			std::sort(m_winFrameTimesMs.begin(), m_winFrameTimesMs.end());
			const size_t n = m_winFrameTimesMs.size();
			ftP95 = m_winFrameTimesMs[std::min(n - 1, size_t(double(n - 1) * 0.95))];
			ftP99 = m_winFrameTimesMs[std::min(n - 1, size_t(double(n - 1) * 0.99))];
			ftMax = m_winFrameTimesMs.back();
		}

		const double fpsAvg = double(m_winFrames) / winElapsed;
		const double invF = 1.0 / double(m_winFrames);
		const double invG = (m_winGpuSamples > 0) ? (1.0 / double(m_winGpuSamples)) : 0.0;

		PROCESS_MEMORY_COUNTERS pmc{};
		u64 ramMB = 0;
		if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
			ramMB = static_cast<u64>(pmc.WorkingSetSize >> 20);

		fprintf(m_file,
			"%.2f,%u,%s,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%u,%u,%llu,%llu,%llu,%u,%u,%.2f,%u,%u,%u,%.1f,%d,%.1f,%.1f,%.1f\n",
			nowSec,
			s.frame,
			lvlName,
			fpsAvg,
			ftAvg, ftP95, ftP99, ftMax,
			m_winRtMs * invF,
			m_winRtWaitMs * invF,
			m_winGpu[0] * invG,
			m_winGpu[1] * invG,
			m_winGpu[2] * invG,
			m_winGpu[3] * invG,
			m_winGpu[4] * invG,
			m_winGpu[5] * invG,
			m_winGpu[6] * invG,
			m_winGpu[7] * invG,
			m_winGpu[8] * invG,
			u32(m_winDraws / m_winFrames),
			u32(m_winPrims / m_winFrames),
			u32(m_winLightsSh / m_winFrames),
			static_cast<unsigned long long>(s.vramUsedMB),
			static_cast<unsigned long long>(s.vramBudgetMB),
			static_cast<unsigned long long>(ramMB),
			s.srvDescCount,
			s.smpTblCount,
			m_winUploadMB * invF,
			m_winUploadOv,
			s.texTracked,
			s.texFull,
			s.texResMB,
			m_winSvp ? 1 : 0,
			s.camPos.x, s.camPos.y, s.camPos.z);

		++m_totalRows;
		if ((nowSec - m_lastFlushSec) >= 5.0)
		{
			fflush(m_file);
			m_lastFlushSec = nowSec;
		}

		ResetWindow(nowSec);
	}

	void Stop()
	{
		if (!m_file)
			return;

		LARGE_INTEGER nowQpc{};
		QueryPerformanceCounter(&nowQpc);
		const double elapsed = double(nowQpc.QuadPart - m_startQpc.QuadPart) * m_invFreq;
		fflush(m_file);
		fclose(m_file);
		m_file = nullptr;

		Msg("* [SOAK] Stopped (%.1fs, %u rows, %u hitches >33ms) -> %s",
			elapsed, m_totalRows, m_totalHitches, m_path.c_str());
	}

private:
	CSoakLogger()
	{
		LARGE_INTEGER freq{};
		QueryPerformanceFrequency(&freq);
		m_invFreq = (freq.QuadPart > 0) ? (1.0 / double(freq.QuadPart)) : 0.0;
		m_winFrameTimesMs.reserve(512);
	}

	bool Start(const char* apiTag, const LARGE_INTEGER& nowQpc)
	{
		SYSTEMTIME st{};
		GetLocalTime(&st);

		char fname[128]{};
		xr_sprintf(fname, "soak_%s_%04u%02u%02u_%02u%02u%02u.csv",
			(apiTag && apiTag[0]) ? apiTag : "dx",
			st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

		string_path fullPath{};
		FS.update_path(fullPath, "$logs$", fname);

		FILE* f = nullptr;
		if (fopen_s(&f, fullPath, "w") != 0 || !f)
		{
			Msg("! [SOAK] Failed to open '%s' for writing; disabling r__soak_log.", fullPath);
			ps_r__soak_log = 0;
			return false;
		}

		m_file = f;
		m_path = fullPath;
		m_startQpc = nowQpc;
		m_prevFrameQpc = {};
		m_winStartSec = 0.0;
		m_lastFlushSec = 0.0;
		m_lastHitchLogSec = -10.0;
		m_levelChangeSec = 0.0;
		m_lastLevel.clear();
		m_totalRows = 0;
		m_totalHitches = 0;
		ResetWindow(0.0);

		fprintf(m_file,
			"time_s,frame,level,fps_avg,ft_avg_ms,ft_p95_ms,ft_p99_ms,ft_max_ms,"
			"rt_ms,rt_wait_ms,gpu_tot_ms,gbuf0_ms,gbuf1_ms,sun_ms,dynl_ms,comb1_ms,fwd_ms,bloom_ms,comb2_ms,"
			"draws,prims,lights_sh,vram_mb,vram_bud_mb,ram_mb,srv_desc,smp_tables,up_mb,up_ov,"
			"tex_trk,tex_full,tex_mb,svp,pos_x,pos_y,pos_z\n");
		fflush(m_file);

		Msg("* [SOAK] Recording telemetry -> %s", m_path.c_str());
		return true;
	}

	void ResetWindow(double nowSec)
	{
		m_winStartSec = nowSec;
		m_winFrames = 0;
		m_winGpuSamples = 0;
		m_winRtMs = 0.0;
		m_winRtWaitMs = 0.0;
		for (double& v : m_winGpu) v = 0.0;
		m_winDraws = 0;
		m_winPrims = 0;
		m_winLightsSh = 0;
		m_winUploadMB = 0.0;
		m_winUploadOv = 0;
		m_winSvp = false;
		m_winFrameTimesMs.clear();
	}

	FILE*              m_file = nullptr;
	std::string        m_path;
	double             m_invFreq = 0.0;
	LARGE_INTEGER      m_startQpc{};
	LARGE_INTEGER      m_prevFrameQpc{};
	double             m_winStartSec = 0.0;
	double             m_lastFlushSec = 0.0;
	double             m_lastHitchLogSec = -10.0;
	double             m_levelChangeSec = 0.0;
	std::string        m_lastLevel;
	u32                m_totalRows = 0;
	u32                m_totalHitches = 0;

	u32                m_winFrames = 0;
	u32                m_winGpuSamples = 0;
	double             m_winRtMs = 0.0;
	double             m_winRtWaitMs = 0.0;
	double             m_winGpu[9]{};
	u64                m_winDraws = 0;
	u64                m_winPrims = 0;
	u64                m_winLightsSh = 0;
	double             m_winUploadMB = 0.0;
	u32                m_winUploadOv = 0;
	bool               m_winSvp = false;
	std::vector<float> m_winFrameTimesMs;
};
