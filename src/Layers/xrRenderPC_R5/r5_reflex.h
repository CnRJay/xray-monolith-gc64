#pragma once

#if defined(USE_DX12)

#include <d3d12.h>
#include "r5_streamline.h"

// Native DX12 NVIDIA Reflex Low Latency integration.
// Routes through Streamline Reflex/PCL when sl.interposer.dll is active, otherwise falls back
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
		m_appliedMode = -1;
		m_appliedLimitUs = 0;
	}

	bool OnSimulationBegin(ID3D12Device* device, u32 frameIndex, int requestedMode, u32 frameLimitUs, u32 vendorId)
	{
		if (!device || vendorId != 0x10DEu)
			return false;

		m_simFrameId = frameIndex ? u64(frameIndex) : (m_simFrameId + 1u);
		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().BeginSimulationFrame(u32(m_simFrameId), requestedMode, frameLimitUs);
			return CStreamlineManager::Instance().IsReflexActive();
		}

		if (!EnsureLoaded())
			return false;

		const int mode = clampr(requestedMode, 0, 2);
		const u32 targetLimitUs = (mode > 0) ? frameLimitUs : 0u;
		if (mode != m_appliedMode || targetLimitUs != m_appliedLimitUs)
		{
			ApplySleepMode(device, mode, targetLimitUs);
			m_appliedMode = mode;
			m_appliedLimitUs = targetLimitUs;
		}

		if (m_appliedMode > 0 && m_fnSleep)
			m_fnSleep(device);

		if (m_appliedMode > 0 && m_fnSetLatencyMarker)
		{
			SetMarker(device, m_simFrameId, MARKER_SIMULATION_START);
			SetMarker(device, m_simFrameId, MARKER_INPUT_SAMPLE);
		}
		return m_appliedMode > 0;
	}

	void OnSimulationEnd(ID3D12Device* device)
	{
		if (!device)
			return;
		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnSimulationEnd();
			return;
		}
		if (m_available && m_appliedMode > 0 && m_fnSetLatencyMarker)
			SetMarker(device, m_simFrameId, MARKER_SIMULATION_END);
		m_renderFrameId = m_simFrameId;
	}

	void OnRenderSubmitBegin(ID3D12Device* device)
	{
		if (!device)
			return;
		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnRenderSubmitBegin();
			return;
		}
		if (!m_available || m_appliedMode <= 0 || !m_fnSetLatencyMarker)
			return;
		if (m_renderFrameId == 0)
			m_renderFrameId = ++m_simFrameId;
		SetMarker(device, m_renderFrameId, MARKER_RENDERSUBMIT_START);
	}

	void OnPrePresent(ID3D12Device* device)
	{
		if (!device)
			return;
		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnPrePresent();
			return;
		}
		if (!m_available || m_appliedMode <= 0 || !m_fnSetLatencyMarker)
			return;
		SetMarker(device, m_renderFrameId, MARKER_RENDERSUBMIT_END);
		SetMarker(device, m_renderFrameId, MARKER_PRESENT_START);
	}

	void OnPostPresent(ID3D12Device* device)
	{
		if (!device)
			return;
		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().OnPostPresent();
			return;
		}
		if (!m_available || m_appliedMode <= 0 || !m_fnSetLatencyMarker)
			return;
		SetMarker(device, m_renderFrameId, MARKER_PRESENT_END);
	}

	bool IsAvailable() const { return m_available || CStreamlineManager::Instance().IsReflexSupported(); }
	bool IsReflexActive() const
	{
		if (CStreamlineManager::Instance().IsInitialized())
			return CStreamlineManager::Instance().IsReflexActive();
		return m_available && m_appliedMode > 0;
	}
	bool IsReflexFrameLimitActive() const
	{
		if (CStreamlineManager::Instance().IsInitialized())
			return CStreamlineManager::Instance().IsReflexFrameLimitActive();
		return m_available && m_appliedMode > 0 && m_appliedLimitUs > 0;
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
		Msg("* [REFLEX DX12] NVIDIA Reflex Low Latency DX12 interface loaded.");
		return true;
	}

	void ApplySleepMode(ID3D12Device* device, int mode, u32 minimumIntervalUs)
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
		if (mode != m_appliedMode)
		{
			if (status == 0)
				Msg("* [REFLEX DX12] NVIDIA Reflex set to %s.", kNames[clampr(mode, 0, 2)]);
			else
				Msg("! [REFLEX DX12] NvAPI_D3D_SetSleepMode(%s) returned status %d.", kNames[clampr(mode, 0, 2)], status);
		}
	}

	void SetMarker(ID3D12Device* device, u64 frameId, NvLatencyMarkerType type)
	{
		NV_LATENCY_MARKER_PARAMS_V1 params{};
		params.version = u32(sizeof(NV_LATENCY_MARKER_PARAMS_V1)) | (1u << 16u);
		params.frameID = frameId;
		params.markerType = u32(type);
		m_fnSetLatencyMarker(device, &params);
	}

	bool m_initAttempted = false;
	bool m_available = false;
	int  m_appliedMode = -1;
	u32  m_appliedLimitUs = 0;
	u64  m_simFrameId = 0;
	u64  m_renderFrameId = 0;

	PFN_NvAPI_D3D_SetSleepMode m_fnSetSleepMode = nullptr;
	PFN_NvAPI_D3D_Sleep m_fnSleep = nullptr;
	PFN_NvAPI_D3D_SetLatencyMarker m_fnSetLatencyMarker = nullptr;
};

#endif
