#pragma once

#if defined(USE_DX11)

#include <atomic>
#include <mutex>
#include <d3d11.h>
#include "r4_streamline.h"

// Self-contained Native DX11 NVIDIA Reflex Low Latency integration.
// Uses NVIDIA Streamline Reflex/PCL when sl.interposer.dll is active, otherwise falls back
// to direct dynamic nvapi64.dll QueryInterface. Gracefully disables on non-NVIDIA GPUs.
class CNvReflex
{
public:
	static CNvReflex& Instance()
	{
		static CNvReflex s_instance;
		return s_instance;
	}

	void OnDeviceReset()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_appliedMode.store(-1, std::memory_order_release);
		m_appliedLimitUs.store(0, std::memory_order_release);
	}

	// Main Thread — immediately BEFORE input polling / FrameMove()
	bool OnSimulationBegin(ID3D11Device* device, u32 frameIndex, int requestedMode, u32 frameLimitUs, u32 vendorId)
	{
		if (!device || vendorId != 0x10DEu)
			return false;

		const u64 prevSim = m_simFrameId.load(std::memory_order_relaxed);
		const u64 prevRen = m_renderFrameId.load(std::memory_order_acquire);
		u64 nextSim = frameIndex ? u64(frameIndex) : (prevSim + 1u);
		if (nextSim <= prevSim) nextSim = prevSim + 1u;
		if (nextSim <= prevRen) nextSim = prevRen + 1u;
		m_simFrameId.store(nextSim, std::memory_order_release);

		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().BeginSimulationFrame(u32(nextSim), requestedMode, frameLimitUs);
			return CStreamlineManager::Instance().IsReflexActive();
		}

		if (!EnsureLoaded())
			return false;

		const int mode = clampr(requestedMode, 0, 2);
		const u32 targetLimitUs = (mode > 0) ? frameLimitUs : 0u;
		if (mode != m_appliedMode.load(std::memory_order_acquire) || targetLimitUs != m_appliedLimitUs.load(std::memory_order_acquire))
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			ApplySleepMode(device, mode, targetLimitUs);
			m_appliedMode.store(mode, std::memory_order_release);
			m_appliedLimitUs.store(targetLimitUs, std::memory_order_release);
		}

		const int curMode = m_appliedMode.load(std::memory_order_acquire);
		if (curMode > 0 && m_fnSleep)
		{
			PROF_EVENT("NVAPI Reflex Sleep", PROF_CAT(Wait));
			m_fnSleep(device);
		}

		if (curMode > 0 && m_fnSetLatencyMarker)
		{
			SetMarker(device, nextSim, MARKER_SIMULATION_START);
			SetMarker(device, nextSim, MARKER_INPUT_SAMPLE);
		}
		return curMode > 0;
	}

	// Main Thread — at quiescent sync point right after ExtractFrame() / before Render Thread Submit
	void OnSimulationEnd(ID3D11Device* device)
	{
		if (!device)
			return;

		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnSimulationEnd();
			return;
		}

		const u64 simId = m_simFrameId.load(std::memory_order_acquire);
		if (m_available && m_appliedMode.load(std::memory_order_acquire) > 0 && m_fnSetLatencyMarker)
			SetMarker(device, simId, MARKER_SIMULATION_END);

		m_renderFrameId.store(simId, std::memory_order_release);
	}

	// Render Thread (or coupled Main Thread) — at dxRenderDeviceRender::Begin()
	void OnRenderSubmitBegin(ID3D11Device* device)
	{
		if (!device)
			return;

		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnRenderSubmitBegin();
			return;
		}

		if (!m_available || m_appliedMode.load(std::memory_order_acquire) <= 0 || !m_fnSetLatencyMarker)
			return;

		u64 renderId = m_renderFrameId.load(std::memory_order_acquire);
		if (renderId == 0)
		{
			renderId = m_simFrameId.fetch_add(1u, std::memory_order_acq_rel) + 1u;
			m_renderFrameId.store(renderId, std::memory_order_release);
		}
		SetMarker(device, renderId, MARKER_RENDERSUBMIT_START);
	}

	void OnPrePresent(ID3D11Device* device)
	{
		if (!device)
			return;

		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnPrePresent();
			return;
		}

		if (!m_available || m_appliedMode.load(std::memory_order_acquire) <= 0 || !m_fnSetLatencyMarker)
			return;

		const u64 renderId = m_renderFrameId.load(std::memory_order_acquire);
		SetMarker(device, renderId, MARKER_RENDERSUBMIT_END);
		SetMarker(device, renderId, MARKER_PRESENT_START);
	}

	void OnPostPresent(ID3D11Device* device)
	{
		if (!device)
			return;

		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnPostPresent();
			return;
		}

		if (!m_available || m_appliedMode.load(std::memory_order_acquire) <= 0 || !m_fnSetLatencyMarker)
			return;

		SetMarker(device, m_renderFrameId.load(std::memory_order_acquire), MARKER_PRESENT_END);
	}

	bool IsAvailable() const { return m_available || CStreamlineManager::Instance().IsReflexSupported(); }
	bool IsReflexActive() const
	{
		if (CStreamlineManager::Instance().IsInitialized())
			return CStreamlineManager::Instance().IsReflexActive();
		return m_available && m_appliedMode.load(std::memory_order_acquire) > 0;
	}
	bool IsReflexFrameLimitActive() const
	{
		if (CStreamlineManager::Instance().IsInitialized())
			return CStreamlineManager::Instance().IsReflexFrameLimitActive();
		return m_available && m_appliedMode.load(std::memory_order_acquire) > 0 && m_appliedLimitUs.load(std::memory_order_acquire) > 0;
	}

private:
	enum NvLatencyMarkerType : u32
	{
		MARKER_SIMULATION_START = 0,
		MARKER_SIMULATION_END = 1,
		MARKER_RENDERSUBMIT_START = 2,
		MARKER_RENDERSUBMIT_END = 3,
		MARKER_PRESENT_START = 4,
		MARKER_PRESENT_END = 5,
		MARKER_INPUT_SAMPLE = 6
	};

	struct NV_SET_SLEEP_MODE_PARAMS_V1
	{
		u32 version;
		u8  bLowLatencyMode;
		u8  bLowLatencyBoost;
		u32 minimumIntervalUs;
		u8  bUseMarkersToOptimize;
		u8  rsvd[31];
	};

	struct NV_LATENCY_MARKER_PARAMS_V1
	{
		u32 version;
		u64 frameID;
		u32 markerType;
		u8  rsvd[56];
	};

	using PFN_NvAPI_QueryInterface = void* (__cdecl*)(u32);
	using PFN_NvAPI_Initialize = int (__cdecl*)();
	using PFN_NvAPI_D3D_SetSleepMode = int (__cdecl*)(IUnknown*, NV_SET_SLEEP_MODE_PARAMS_V1*);
	using PFN_NvAPI_D3D_Sleep = int (__cdecl*)(IUnknown*);
	using PFN_NvAPI_D3D_SetLatencyMarker = int (__cdecl*)(IUnknown*, NV_LATENCY_MARKER_PARAMS_V1*);

	static constexpr u32 NVAPI_ID_Initialize = 0x0150E828u;
	static constexpr u32 NVAPI_ID_D3D_SetSleepMode = 0xAC1CA9E0u;
	static constexpr u32 NVAPI_ID_D3D_Sleep = 0x852CD1D2u;
	static constexpr u32 NVAPI_ID_D3D_SetLatencyMarker = 0xD9984C05u;

	bool EnsureLoaded()
	{
		if (m_initAttempted)
			return m_available;
		m_initAttempted = true;

		HMODULE hNvApi = GetModuleHandleA("nvapi64.dll");
		if (!hNvApi)
			hNvApi = LoadLibraryA("nvapi64.dll");
		if (!hNvApi)
			return false;

		auto query = reinterpret_cast<PFN_NvAPI_QueryInterface>(GetProcAddress(hNvApi, "nvapi_QueryInterface"));
		if (!query)
			return false;

		auto fnInit = reinterpret_cast<PFN_NvAPI_Initialize>(query(NVAPI_ID_Initialize));
		if (!fnInit || fnInit() != 0)
			return false;

		m_fnSetSleepMode = reinterpret_cast<PFN_NvAPI_D3D_SetSleepMode>(query(NVAPI_ID_D3D_SetSleepMode));
		m_fnSleep = reinterpret_cast<PFN_NvAPI_D3D_Sleep>(query(NVAPI_ID_D3D_Sleep));
		m_fnSetLatencyMarker = reinterpret_cast<PFN_NvAPI_D3D_SetLatencyMarker>(query(NVAPI_ID_D3D_SetLatencyMarker));

		if (!m_fnSetSleepMode || !m_fnSleep)
			return false;

		m_available = true;
		Msg("* [REFLEX] NVIDIA Reflex Low Latency DX11 interface loaded.");
		return true;
	}

	void ApplySleepMode(ID3D11Device* device, int mode, u32 minimumIntervalUs)
	{
		if (!m_fnSetSleepMode)
			return;

		NV_SET_SLEEP_MODE_PARAMS_V1 params{};
		params.version = u32(sizeof(NV_SET_SLEEP_MODE_PARAMS_V1)) | (1u << 16u);
		params.bLowLatencyMode = (mode > 0) ? 1u : 0u;
		params.bLowLatencyBoost = (mode >= 2) ? 1u : 0u;
		params.minimumIntervalUs = minimumIntervalUs;
		params.bUseMarkersToOptimize = (mode > 0 && m_fnSetLatencyMarker != nullptr) ? 1u : 0u;

		const int status = m_fnSetSleepMode(device, &params);
		static const char* kNames[3] = { "Off", "On", "On + Boost" };
		if (mode != m_appliedMode.load(std::memory_order_acquire))
		{
			if (status == 0)
				Msg("* [REFLEX] NVIDIA Reflex set to %s.", kNames[clampr(mode, 0, 2)]);
			else
				Msg("! [REFLEX] NvAPI_D3D_SetSleepMode(%s) returned status %d.", kNames[clampr(mode, 0, 2)], status);
		}
	}

	void SetMarker(ID3D11Device* device, u64 frameId, NvLatencyMarkerType type)
	{
		NV_LATENCY_MARKER_PARAMS_V1 params{};
		params.version = u32(sizeof(NV_LATENCY_MARKER_PARAMS_V1)) | (1u << 16u);
		params.frameID = frameId;
		params.markerType = u32(type);
		m_fnSetLatencyMarker(device, &params);
	}

	std::mutex m_mutex;
	bool m_initAttempted = false;
	bool m_available = false;
	std::atomic<int> m_appliedMode{ -1 };
	std::atomic<u32> m_appliedLimitUs{ 0 };
	std::atomic<u64> m_simFrameId{ 0 };
	std::atomic<u64> m_renderFrameId{ 0 };

	PFN_NvAPI_D3D_SetSleepMode m_fnSetSleepMode = nullptr;
	PFN_NvAPI_D3D_Sleep m_fnSleep = nullptr;
	PFN_NvAPI_D3D_SetLatencyMarker m_fnSetLatencyMarker = nullptr;
};

#endif // USE_DX11
