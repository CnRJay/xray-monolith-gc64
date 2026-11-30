#pragma once

#if defined(USE_DX11)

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
		m_appliedMode = -1;
	}

	void OnFrameBegin(ID3D11Device* device, int requestedMode, u32 vendorId)
	{
		if (!device || vendorId != 0x10DEu)
			return;

		++m_frameId;
		if (CStreamlineManager::Instance().IsInitialized())
		{
			CStreamlineManager::Instance().BeginFrame(u32(m_frameId), requestedMode);
			return;
		}

		if (!EnsureLoaded())
			return;

		const int mode = clampr(requestedMode, 0, 2);
		if (mode != m_appliedMode)
		{
			ApplySleepMode(device, mode);
			m_appliedMode = mode;
		}

		if (m_appliedMode > 0 && m_fnSleep)
		{
			m_fnSleep(device);
		}

		if (m_appliedMode > 0 && m_fnSetLatencyMarker)
		{
			SetMarker(device, MARKER_SIMULATION_START);
			SetMarker(device, MARKER_RENDERSUBMIT_START);
		}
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

		if (!m_available || m_appliedMode <= 0 || !m_fnSetLatencyMarker)
			return;

		SetMarker(device, MARKER_RENDERSUBMIT_END);
		SetMarker(device, MARKER_PRESENT_START);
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

		if (!m_available || m_appliedMode <= 0 || !m_fnSetLatencyMarker)
			return;

		SetMarker(device, MARKER_PRESENT_END);
		SetMarker(device, MARKER_SIMULATION_END);
	}

	bool IsAvailable() const { return m_available; }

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

	void ApplySleepMode(ID3D11Device* device, int mode)
	{
		if (!m_fnSetSleepMode)
			return;

		NV_SET_SLEEP_MODE_PARAMS_V1 params{};
		params.version = u32(sizeof(NV_SET_SLEEP_MODE_PARAMS_V1)) | (1u << 16u);
		params.bLowLatencyMode = (mode > 0) ? 1u : 0u;
		params.bLowLatencyBoost = (mode >= 2) ? 1u : 0u;
		params.minimumIntervalUs = 0;
		params.bUseMarkersToOptimize = (mode > 0 && m_fnSetLatencyMarker != nullptr) ? 1u : 0u;

		const int status = m_fnSetSleepMode(device, &params);
		static const char* kNames[3] = { "Off", "On", "On + Boost" };
		if (status == 0)
			Msg("* [REFLEX] NVIDIA Reflex set to %s.", kNames[clampr(mode, 0, 2)]);
		else
			Msg("! [REFLEX] NvAPI_D3D_SetSleepMode(%s) returned status %d.", kNames[clampr(mode, 0, 2)], status);
	}

	void SetMarker(ID3D11Device* device, NvLatencyMarkerType type)
	{
		NV_LATENCY_MARKER_PARAMS_V1 params{};
		params.version = u32(sizeof(NV_LATENCY_MARKER_PARAMS_V1)) | (1u << 16u);
		params.frameID = m_frameId;
		params.markerType = u32(type);
		m_fnSetLatencyMarker(device, &params);
	}

	bool m_initAttempted = false;
	bool m_available = false;
	int m_appliedMode = -1;
	u64 m_frameId = 0;

	PFN_NvAPI_D3D_SetSleepMode m_fnSetSleepMode = nullptr;
	PFN_NvAPI_D3D_Sleep m_fnSleep = nullptr;
	PFN_NvAPI_D3D_SetLatencyMarker m_fnSetLatencyMarker = nullptr;
};

#endif // USE_DX11
