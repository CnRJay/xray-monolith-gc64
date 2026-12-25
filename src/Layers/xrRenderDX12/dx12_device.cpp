#include "stdafx.h"
#include "dx12_device.h"
#include "dx12_backend.h"
#include "dx12_directstorage.h"
#include "../xrRenderPC_R5/r5_streamline.h"
#include "../xrRenderPC_R5/r5_fsr3.h"
#include "../xrRenderPC_R5/r5_console.h"
#include "../../xrCore/profiler.h"

extern int ps_r4_hdr10_on;

#include <dxgidebug.h>
#include <algorithm>
#include <set>

using Microsoft::WRL::ComPtr;

extern ENGINE_API HMONITOR GetStartupMonitor();
extern ENGINE_API void SetStartupMonitor(HMONITOR h);

namespace xrDX12
{
	CDx12Device& CDx12Device::Instance()
	{
		static CDx12Device s_instance;
		return s_instance;
	}

	bool CDx12Device::ProbeSupport()
	{
		ComPtr<IDXGIFactory6> factory;
		if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
			return false;

		for (UINT i = 0;; ++i)
		{
			ComPtr<IDXGIAdapter1> adapter;
			if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) == DXGI_ERROR_NOT_FOUND)
				break;

			DXGI_ADAPTER_DESC1 desc{};
			adapter->GetDesc1(&desc);
			if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
				continue;

			if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), nullptr)))
				return true;
		}
		return false;
	}

	bool CDx12Device::SelectAdapterAndOutput(void* hTargetMonitor)
	{
		m_adapter.Reset();
		m_output.Reset();

		HMONITOR targetMon = static_cast<HMONITOR>(hTargetMonitor);

		// First pass: prefer high-performance hardware adapter that owns the target monitor
		for (UINT ai = 0;; ++ai)
		{
			ComPtr<IDXGIAdapter1> cand;
			if (m_factory->EnumAdapterByGpuPreference(ai, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&cand)) == DXGI_ERROR_NOT_FOUND)
				break;

			DXGI_ADAPTER_DESC1 desc{};
			cand->GetDesc1(&desc);
			if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
				continue;

			if (FAILED(D3D12CreateDevice(cand.Get(), D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), nullptr)))
				continue;

			if (targetMon)
			{
				for (UINT oi = 0;; ++oi)
				{
					ComPtr<IDXGIOutput> out;
					if (cand->EnumOutputs(oi, &out) == DXGI_ERROR_NOT_FOUND)
						break;
					DXGI_OUTPUT_DESC od{};
					if (SUCCEEDED(out->GetDesc(&od)) && od.Monitor == targetMon)
					{
						cand.As(&m_adapter);
						m_output = out;
						break;
					}
				}
			}

			if (m_adapter)
				break;

			if (!m_adapter)
			{
				// Remember first valid high-perf DX12 hardware adapter as fallback
				cand.As(&m_adapter);
				ComPtr<IDXGIOutput> out0;
				if (SUCCEEDED(cand->EnumOutputs(0, &out0)))
					m_output = out0;
				if (!targetMon)
					break;
			}
		}

		if (!m_adapter)
		{
			Msg("! [DX12] No DirectX 12 Feature Level 12_0 hardware adapter found.");
			return false;
		}

		DXGI_ADAPTER_DESC3 desc3{};
		if (SUCCEEDED(m_adapter->GetDesc3(&desc3)))
		{
			m_adapterDesc = desc3;
			m_caps.dedicatedVramBytes = desc3.DedicatedVideoMemory;
			m_caps.vendorId = desc3.VendorId;
			m_caps.deviceId = desc3.DeviceId;
			WideCharToMultiByte(CP_UTF8, 0, desc3.Description, -1, m_caps.adapterName, sizeof(m_caps.adapterName), nullptr, nullptr);
			Msg("* [DX12] Selected GPU: %s (VRAM: %.1f MB)",
				m_caps.adapterName, double(m_caps.dedicatedVramBytes) / (1024.0 * 1024.0));
		}
		return true;
	}

	void CDx12Device::DetectCapabilities()
	{
		// Tearing support (DXGI 1.5)
		BOOL allowTearing = FALSE;
		if (SUCCEEDED(m_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing))))
			m_caps.supportsTearing = (allowTearing == TRUE);

		// Shader Model 6.6
		D3D12_FEATURE_DATA_SHADER_MODEL sm{ D3D_SHADER_MODEL_6_6 };
		if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))))
			m_caps.supportsShaderModel66 = (sm.HighestShaderModel >= D3D_SHADER_MODEL_6_6);

		// Enhanced Barriers (Options12)
		D3D12_FEATURE_DATA_D3D12_OPTIONS12 opt12{};
		if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &opt12, sizeof(opt12))))
			m_caps.supportsEnhancedBarrier = (opt12.EnhancedBarriersSupported == TRUE);

		// Mesh Shaders (Options7)
		D3D12_FEATURE_DATA_D3D12_OPTIONS7 opt7{};
		if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &opt7, sizeof(opt7))))
		{
			m_caps.supportsMeshShaders = (opt7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1);
			m_caps.supportsSamplerFeedback = (opt7.SamplerFeedbackTier >= D3D12_SAMPLER_FEEDBACK_TIER_0_9);
		}

		// DXR 1.1 Inline RayQuery (Options5)
		D3D12_FEATURE_DATA_D3D12_OPTIONS5 opt5{};
		if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opt5, sizeof(opt5))))
			m_caps.supportsRaytracing11 = (opt5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1);

		Msg("* [DX12] Caps: SM6.6=%d EnhancedBarriers=%d MeshShaders=%d SamplerFeedback=%d DXR1.1=%d Tearing=%d",
			int(m_caps.supportsShaderModel66),
			int(m_caps.supportsEnhancedBarrier),
			int(m_caps.supportsMeshShaders),
			int(m_caps.supportsSamplerFeedback),
			int(m_caps.supportsRaytracing11),
			int(m_caps.supportsTearing));
	}

	void CDx12Device::DetectHdr10OutputSupport()
	{
		m_hdr10Supported = false;
		if (!m_output)
			return;
		ComPtr<IDXGIOutput6> out6;
		if (SUCCEEDED(m_output.As(&out6)) && out6)
		{
			DXGI_OUTPUT_DESC1 d1{};
			if (SUCCEEDED(out6->GetDesc1(&d1)))
			{
				m_hdr10Supported = (d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
				Msg("* [DX12] Output HDR10 capable: %s (MaxLuminance=%.0f nits)",
					m_hdr10Supported ? "YES" : "NO", d1.MaxLuminance);
			}
		}
	}

	void CDx12Device::ApplySwapChainColorSpace()
	{
		m_hdr10Active = false;
		if (!m_swapChain)
			return;

		const bool wantHdr10 = (ps_r4_hdr10_on != 0) && m_hdr10Supported &&
			(m_backBufferFormat == DXGI_FORMAT_R10G10B10A2_UNORM);
		const DXGI_COLOR_SPACE_TYPE targetCs = wantHdr10
			? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
			: DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

		UINT csSupport = 0;
		if (SUCCEEDED(m_swapChain->CheckColorSpaceSupport(targetCs, &csSupport)) &&
			(csSupport & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0)
		{
			if (SUCCEEDED(m_swapChain->SetColorSpace1(targetCs)))
			{
				m_hdr10Active = wantHdr10;
				Msg("* [DX12] Swapchain ColorSpace set to %s (fmt=%u)",
					m_hdr10Active ? "HDR10 (BT.2020 ST.2084)" : "SDR (sRGB BT.709)",
					unsigned(m_backBufferFormat));
			}
		}
	}

	void CDx12Device::SyncHdr10State()
	{
		if (!m_device || !m_swapChain || m_frameActive.load(std::memory_order_acquire))
			return;
		const bool wantHdr10 = (ps_r4_hdr10_on != 0) && m_hdr10Supported;
		const DXGI_FORMAT desiredFmt = wantHdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
		if (desiredFmt != m_backBufferFormat || wantHdr10 != m_hdr10Active)
		{
			m_backBufferFormat = desiredFmt;
			Resize(m_width, m_height, m_windowed);
		}
	}

	bool CDx12Device::CreateQueues()
	{
		const D3D12_COMMAND_LIST_TYPE types[3] = {
			D3D12_COMMAND_LIST_TYPE_DIRECT,
			D3D12_COMMAND_LIST_TYPE_COMPUTE,
			D3D12_COMMAND_LIST_TYPE_COPY
		};
		const wchar_t* names[3] = {
			L"xrDX12_DirectQueue",
			L"xrDX12_AsyncComputeQueue",
			L"xrDX12_CopyQueue"
		};

		for (int i = 0; i < 3; ++i)
		{
			D3D12_COMMAND_QUEUE_DESC qd{};
			qd.Type = types[i];
			qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
			qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
			qd.NodeMask = 0;

			HRESULT hr = m_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_queues[i].queue));
			if (FAILED(hr))
			{
				Msg("! [DX12] CreateCommandQueue(%d) failed: hr=0x%08X", i, hr);
				return false;
			}
			m_queues[i].queue->SetName(names[i]);

			hr = m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_queues[i].fence));
			if (FAILED(hr))
			{
				Msg("! [DX12] CreateFence(%d) failed: hr=0x%08X", i, hr);
				return false;
			}

			m_queues[i].fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			if (!m_queues[i].fenceEvent)
			{
				Msg("! [DX12] CreateEventW(%d) failed: err=%u", i, GetLastError());
				return false;
			}
			m_queues[i].nextFenceValue.store(1, std::memory_order_relaxed);
		}
		return true;
	}

	bool CDx12Device::CreateDescriptorHeaps()
	{
		if (!m_srvUavHeap.Init(m_device.Get(), kBindlessSrvUavCapacity, kPersistentSrvUavCapacity, false))
			return false;
		if (!m_samplerHeap.Init(m_device.Get(), kBindlessSamplerCapacity, kPersistentSamplerCapacity, true))
			return false;
		if (!m_rtvHeap.Init(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2048))
			return false;
		if (!m_dsvHeap.Init(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 256))
			return false;

		PopulateDefaultSamplers();
		return true;
	}

	void CDx12Device::PopulateDefaultSamplers()
	{
		extern int ps_r__tf_Anisotropic;
		extern float ps_r__tf_Mipbias;
		const UINT maxAniso = std::clamp<UINT>(static_cast<UINT>(ps_r__tf_Anisotropic), 1u, 16u);

		struct SDefaultSamplerSpec
		{
			D3D12_FILTER               filter;
			D3D12_TEXTURE_ADDRESS_MODE address;
			UINT                       aniso;
			D3D12_COMPARISON_FUNC      cmp;
			float                      mipBias;
		};

		const SDefaultSamplerSpec specs[7] = {
			{ D3D12_FILTER_MIN_MAG_MIP_LINEAR,                 D3D12_TEXTURE_ADDRESS_MODE_WRAP,  1,        D3D12_COMPARISON_FUNC_NEVER,      ps_r__tf_Mipbias }, // kSamplerLinearWrap (0)
			{ D3D12_FILTER_MIN_MAG_MIP_LINEAR,                 D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1,        D3D12_COMPARISON_FUNC_NEVER,      0.0f             }, // kSamplerLinearClamp (1)
			{ D3D12_FILTER_MIN_MAG_MIP_POINT,                  D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1,        D3D12_COMPARISON_FUNC_NEVER,      0.0f             }, // kSamplerPointClamp (2)
			{ D3D12_FILTER_MIN_MAG_MIP_POINT,                  D3D12_TEXTURE_ADDRESS_MODE_WRAP,  1,        D3D12_COMPARISON_FUNC_NEVER,      0.0f             }, // kSamplerPointWrap (3)
			{ D3D12_FILTER_ANISOTROPIC,                        D3D12_TEXTURE_ADDRESS_MODE_WRAP,  maxAniso, D3D12_COMPARISON_FUNC_NEVER,      ps_r__tf_Mipbias }, // kSamplerAnisoWrap (4)
			{ D3D12_FILTER_ANISOTROPIC,                        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, maxAniso, D3D12_COMPARISON_FUNC_NEVER,      0.0f             }, // kSamplerAnisoClamp (5)
			{ D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1,        D3D12_COMPARISON_FUNC_LESS_EQUAL, 0.0f             }, // kSamplerShadowCmp (6)
		};

		for (int i = 0; i < 7; ++i)
		{
			const SDescriptorIndex idx = m_samplerHeap.Allocate();
			D3D12_SAMPLER_DESC sd{};
			sd.Filter = specs[i].filter;
			sd.AddressU = specs[i].address;
			sd.AddressV = specs[i].address;
			sd.AddressW = specs[i].address;
			sd.MipLODBias = specs[i].mipBias;
			sd.MaxAnisotropy = specs[i].aniso;
			sd.ComparisonFunc = specs[i].cmp;
			sd.MinLOD = 0.0f;
			sd.MaxLOD = D3D12_FLOAT32_MAX;
			m_samplerHeap.WriteSampler(m_device.Get(), idx.index, &sd);
		}
	}

	bool CDx12Device::CreateCommandContexts()
	{
		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			HRESULT hr = m_device->CreateCommandAllocator(
				D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_directAllocators[i]));
			if (FAILED(hr))
				return false;

			hr = m_device->CreateCommandAllocator(
				D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&m_computeAllocators[i]));
			if (FAILED(hr))
				return false;

			for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
			{
				m_device->CreateCommandAllocator(
					D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_workerAllocators[i][w]));
			}
		}

		for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
		{
			m_workerCmdOpen[w] = false;
			if (m_workerAllocators[0][w] &&
				SUCCEEDED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
					m_workerAllocators[0][w].Get(), nullptr, IID_PPV_ARGS(&m_workerCmdLists[w]))))
			{
				wchar_t nm[48];
				swprintf_s(nm, L"xrDX12_WorkerDirectCmdList_%u", w);
				m_workerCmdLists[w]->SetName(nm);
				m_workerCmdLists[w].As(&m_workerCmdLists7[w]);
				m_workerCmdLists[w]->Close();
			}
		}

		HRESULT hr = m_device->CreateCommandList(
			0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_directAllocators[0].Get(), nullptr, IID_PPV_ARGS(&m_directCmdList));
		if (FAILED(hr))
			return false;
		m_directCmdList->SetName(L"xrDX12_MainDirectCmdList");
		m_directCmdList.As(&m_directCmdList7);
		m_directCmdList->Close();

		hr = m_device->CreateCommandList(
			0, D3D12_COMMAND_LIST_TYPE_COMPUTE, m_computeAllocators[0].Get(), nullptr, IID_PPV_ARGS(&m_computeCmdList));
		if (SUCCEEDED(hr) && m_computeCmdList)
		{
			m_computeCmdList->SetName(L"xrDX12_AsyncComputeCmdList");
			m_computeCmdList.As(&m_computeCmdList7);
			m_computeCmdList->Close();
		}

		for (uint32_t i = 0; i < kCopyBatchSlots; ++i)
		{
			m_copyBatchFences[i] = 0;
			if (SUCCEEDED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&m_copyBatchAllocators[i]))))
			{
				if (SUCCEEDED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, m_copyBatchAllocators[i].Get(), nullptr, IID_PPV_ARGS(&m_copyBatchCmdLists[i]))))
					m_copyBatchCmdLists[i]->Close();
			}
		}
		m_copyBatchCursor = 0;

		const D3D12_COMMAND_LIST_TYPE types[3] = {
			D3D12_COMMAND_LIST_TYPE_DIRECT,
			D3D12_COMMAND_LIST_TYPE_COMPUTE,
			D3D12_COMMAND_LIST_TYPE_COPY
		};
		for (int i = 0; i < 3; ++i)
		{
			m_immFenceValues[i] = 0;
			if (FAILED(m_device->CreateCommandAllocator(types[i], IID_PPV_ARGS(&m_immAllocators[i]))))
				return false;
			if (FAILED(m_device->CreateCommandList(0, types[i], m_immAllocators[i].Get(), nullptr, IID_PPV_ARGS(&m_immCmdLists[i]))))
				return false;
			m_immCmdLists[i]->Close();
		}

		for (uint32_t i = 0; i < kUploadBatchSlots; ++i)
		{
			m_uploadBatchFences[i] = 0;
			if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_uploadBatchAllocators[i]))))
				return false;
			if (FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_uploadBatchAllocators[i].Get(), nullptr, IID_PPV_ARGS(&m_uploadBatchCmdLists[i]))))
				return false;
			m_uploadBatchCmdLists[i]->Close();
		}
		m_uploadBatchCursor = 0;
		m_uploadBatchSlot = 0;
		m_uploadBatchOpen = false;
		m_uploadBatchOps = 0;
		m_uploadBatchBytes = 0;
		m_uploadBatchStaging.clear();
		return true;
	}

	bool CDx12Device::CreateSwapChainResources()
	{
		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			HRESULT hr = m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i]));
			if (FAILED(hr))
				return false;

			if (m_backBufferRtvSlots[i] == kInvalidDescriptor)
				m_backBufferRtvSlots[i] = m_rtvHeap.Allocate();

			D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.Format = m_backBufferFormat;
			rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
			m_device->CreateRenderTargetView(m_backBuffers[i].Get(), &rtvDesc, m_rtvHeap.GetCpuHandle(m_backBufferRtvSlots[i]));
		}

		// Main depth-stencil buffer
		D3D12_HEAP_PROPERTIES heapProps{};
		heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

		D3D12_RESOURCE_DESC depthDesc{};
		depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		depthDesc.Width = m_width;
		depthDesc.Height = m_height;
		depthDesc.DepthOrArraySize = 1;
		depthDesc.MipLevels = 1;
		// Typeless R24G8 allows D24_UNORM_S8_UINT DSV and R24_UNORM_X8_TYPELESS SRV for native-res DLAA/FSR/FG
		depthDesc.Format = DXGI_FORMAT_R24G8_TYPELESS;
		depthDesc.SampleDesc.Count = 1;
		depthDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
		depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

		D3D12_CLEAR_VALUE clearVal{};
		clearVal.Format = m_depthFormat;
		clearVal.DepthStencil.Depth = 1.0f;
		clearVal.DepthStencil.Stencil = 0;

		// Create in COMMON so first Enhanced Barrier transition has zero legacy/enhanced interop conflicts (ID=1350)
		HRESULT hr = m_device->CreateCommittedResource(
			&heapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
			D3D12_RESOURCE_STATE_COMMON, &clearVal,
			IID_PPV_ARGS(&m_depthBuffer));
		if (FAILED(hr))
			return false;

		m_depthBuffer->SetName(L"xrDX12_MainDepthStencil");
		m_depthNeedsInitialTransition = true;

		if (m_depthDsvSlot == kInvalidDescriptor)
			m_depthDsvSlot = m_dsvHeap.Allocate();

		D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
		dsvDesc.Format = m_depthFormat;
		dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
		m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsvDesc, m_dsvHeap.GetCpuHandle(m_depthDsvSlot));

		m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
		if (m_backBufferIndex >= kMaxFramesInFlight || !m_backBuffers[m_backBufferIndex])
			return false;
		return true;
	}

	void CDx12Device::ReleaseSwapChainResources()
	{
		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
			m_backBuffers[i].Reset();
		m_depthBuffer.Reset();
	}

	bool CDx12Device::Create(void* hwnd, uint32_t width, uint32_t height, bool windowed, bool enableDebugLayer)
	{
		if (m_device)
			Destroy();

		m_hwnd = hwnd;
		m_width = std::max(width, 1u);
		m_height = std::max(height, 1u);
		m_windowed = windowed;
		m_debugLayerEnabled = enableDebugLayer;
		m_deviceRemoved = false;
		m_frameActive = false;

		UINT factoryFlags = 0;
		if (enableDebugLayer)
		{
			ComPtr<ID3D12Debug> debugCtrl;
			if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugCtrl))))
			{
				debugCtrl->EnableDebugLayer();
				factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
				Msg("* [DX12] D3D12 Debug Layer ENABLED (-dx12debug)");
			}
			else
			{
				Msg("! [DX12] -dx12debug requested, but Graphics Tools optional feature is not installed.");
			}
		}

		HRESULT hr = CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory));
		if (FAILED(hr))
		{
			Msg("! [DX12] CreateDXGIFactory2 failed: hr=0x%08X", hr);
			return false;
		}

		if (!SelectAdapterAndOutput(GetStartupMonitor()))
			return false;

		// Pre-initialize NVIDIA Streamline interposer on NVIDIA GPUs before creating D3D12 device/swapchain
		if (m_caps.vendorId == 0x10DEu)
			CStreamlineManager::Instance().InitInterposer(m_adapterDesc);

		hr = D3D12CreateDevice(m_adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device));
		if (FAILED(hr))
		{
			Msg("! [DX12] D3D12CreateDevice failed: hr=0x%08X", hr);
			return false;
		}
		m_device->SetName(L"xrDX12_Device");
		m_device.As(&m_device5);
		m_device.As(&m_device8);
		m_device.As(&m_device10);

		if (enableDebugLayer)
		{
			ComPtr<ID3D12InfoQueue> infoQueue;
			if (SUCCEEDED(m_device.As(&infoQueue)))
			{
				infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, FALSE);
				infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE);

				D3D12_MESSAGE_ID denyIds[] = {
					D3D12_MESSAGE_ID_LOADPIPELINE_NAMENOTFOUND,
					D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET,
					D3D12_MESSAGE_ID_CREATERESOURCE_STATE_IGNORED,
				};
				D3D12_INFO_QUEUE_FILTER filter{};
				filter.DenyList.NumIDs = _countof(denyIds);
				filter.DenyList.pIDList = denyIds;
				infoQueue->AddStorageFilterEntries(&filter);
			}
		}

		DetectCapabilities();
		DetectHdr10OutputSupport();

		// Initialize Microsoft DirectStorage (NVMe BypassIO File Queue + Memory Queue)
		if (ps_r5_directstorage != 0)
			m_caps.supportsDirectStorage = CDx12DirectStorage::Instance().Init(m_device.Get());

		m_backBufferFormat = (ps_r4_hdr10_on != 0 && m_hdr10Supported)
			? DXGI_FORMAT_R10G10B10A2_UNORM
			: DXGI_FORMAT_R8G8B8A8_UNORM;

		if (!CreateQueues())
			return false;
		if (!CreateDescriptorHeaps())
			return false;
		if (!CreateCommandContexts())
			return false;
		CreateTimestampProfiler();

		DXGI_SWAP_CHAIN_DESC1 scDesc{};
		scDesc.Width = m_width;
		scDesc.Height = m_height;
		scDesc.Format = m_backBufferFormat;
		scDesc.SampleDesc.Count = 1;
		scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		scDesc.BufferCount = kMaxFramesInFlight;
		scDesc.Scaling = DXGI_SCALING_STRETCH;
		scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		scDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
		scDesc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
		if (m_caps.supportsTearing)
			scDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

		ComPtr<IDXGISwapChain1> sc1;
		hr = m_factory->CreateSwapChainForHwnd(
			m_queues[int(EQueueType::Direct)].queue.Get(),
			static_cast<HWND>(hwnd),
			&scDesc,
			nullptr,
			nullptr,
			&sc1);
		if (FAILED(hr))
		{
			Msg("! [DX12] CreateSwapChainForHwnd failed: hr=0x%08X", hr);
			return false;
		}

		m_factory->MakeWindowAssociation(static_cast<HWND>(hwnd), DXGI_MWA_NO_ALT_ENTER);

		if (FAILED(sc1.As(&m_swapChain)))
		{
			Msg("! [DX12] Failed to query IDXGISwapChain4");
			return false;
		}
		sc1.Reset();

#if XRCORE_PROFILER == PROFILER_OPTICK
		{
			// Optick takes a second queue for a second GPU and crashes. Async passes are timed through this one.
			// Initialize before Streamline wraps/attaches so DXGI adapter LUID lookup sees the raw D3D12 device.
			ID3D12CommandQueue* optickQueue = m_queues[int(EQueueType::Direct)].queue.Get();
			OPTICK_GPU_INIT_D3D12(m_device.Get(), &optickQueue, 1);
		}
#endif

		// Attach D3D12 device and upgrade swapchain for Streamline DLSS 4.5 / DLSS-FG / Reflex
		if (m_caps.vendorId == 0x10DEu)
		{
			CStreamlineManager::Instance().AttachDeviceAndSwapChain(
				m_device.Get(), m_adapterDesc,
				reinterpret_cast<void**>(m_swapChain.GetAddressOf()),
				reinterpret_cast<void**>(m_queues[int(EQueueType::Direct)].queue.GetAddressOf()));
		}

		// Wrap swapchain with AMD FSR SDK v2.4.0 Frame Generation when Streamline DLSS-G did not claim the swapchain
		if (!CStreamlineManager::Instance().IsDlssGSupported())
		{
			CFsr3Manager::Instance().AttachSwapChain(
				m_device.Get(), m_swapChain.GetAddressOf(), m_queues[int(EQueueType::Direct)].queue.Get());
		}

		m_swapChain->SetMaximumFrameLatency(2);
		m_frameLatencyWaitable = m_swapChain->GetFrameLatencyWaitableObject();
		m_waitableTokenHeld.store(false, std::memory_order_release);
		ApplySwapChainColorSpace();

		if (!CreateSwapChainResources())
			return false;

		FillVidModeList();

		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			m_frameFenceValues[i].store(0, std::memory_order_relaxed);
			m_frameFenceTargets[i].store(0, std::memory_order_relaxed);
			m_computeFrameFenceValues[i].store(0, std::memory_order_relaxed);
		}
		m_pendingAsyncFence = 0;
		m_directWaitedAsyncFence = 0;
		m_asyncComputeOpen = false;
		m_asyncDispatchesThisFrame.store(0, std::memory_order_relaxed);
		m_lastFrameAsyncDispatches = 0;
		m_directBarriers.ResetFrameStats();
		m_computeBarriers.ResetFrameStats();
		m_currentFrameFenceTarget.store(0, std::memory_order_relaxed);
		m_lastDirectFenceSignaled.store(0, std::memory_order_relaxed);
		m_frameIndex = 0;

		Msg("* [DX12] Device & Waitable Swapchain initialized (%ux%u, buffers=%u, tearing=%d)",
			m_width, m_height, kMaxFramesInFlight, int(m_caps.supportsTearing));
		return true;
	}

	void CDx12Device::Destroy()
	{
		if (m_device)
		{
			FlushAllQueues();
			CDx12DirectStorage::Instance().Shutdown();
			// Release FSR device contexts while device & allocator are alive;
			// defer destroying m_fgSwapChainContext + FreeLibrary until after m_backBuffers & m_swapChain are released.
			CFsr3Manager::Instance().ReleaseDeviceResources();
			// Release Streamline GPU feature contexts while D3D12 device is alive;
			// defer slShutdown() / FreeLibrary until after upgraded swapchain/queues/device are released.
			CStreamlineManager::Instance().ReleaseDeviceResources();
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
		}

		FreeVidModeList();
		ReleaseSwapChainResources();

		if (m_frameLatencyWaitable)
		{
			CloseHandle(m_frameLatencyWaitable);
			m_frameLatencyWaitable = nullptr;
		}
		m_waitableTokenHeld.store(false, std::memory_order_release);

		if (m_swapChain)
		{
			BOOL isFs = FALSE;
			if (SUCCEEDED(m_swapChain->GetFullscreenState(&isFs, nullptr)) && isFs)
				m_swapChain->SetFullscreenState(FALSE, nullptr);
			m_swapChain.Reset();
		}

		// Now that m_backBuffers and m_swapChain are released, safely destroy FSR FG swapchain context & unload FFX DLL
		CFsr3Manager::Instance().Shutdown();

		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			if (m_backBufferRtvSlots[i] != kInvalidDescriptor)
			{
				m_rtvHeap.Free(m_backBufferRtvSlots[i]);
				m_backBufferRtvSlots[i] = kInvalidDescriptor;
			}
			m_directAllocators[i].Reset();
			m_computeAllocators[i].Reset();
			for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
				m_workerAllocators[i][w].Reset();
		}
		for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
		{
			m_workerCmdLists7[w].Reset();
			m_workerCmdLists[w].Reset();
			m_workerBarriers[w].DiscardPending();
			m_workerCmdOpen[w] = false;
		}
		if (m_depthDsvSlot != kInvalidDescriptor)
		{
			m_dsvHeap.Free(m_depthDsvSlot);
			m_depthDsvSlot = kInvalidDescriptor;
		}

		m_directCmdList7.Reset();
		m_directCmdList.Reset();
		m_computeCmdList7.Reset();
		m_computeCmdList.Reset();
		for (uint32_t i = 0; i < kCopyBatchSlots; ++i)
		{
			m_copyBatchCmdLists[i].Reset();
			m_copyBatchAllocators[i].Reset();
			m_copyBatchFences[i] = 0;
		}
		m_pendingAsyncFence = 0;
		m_directWaitedAsyncFence = 0;
		m_asyncComputeOpen = false;
		m_directBarriers.DiscardPending();
		m_computeBarriers.DiscardPending();

		if (m_tsReadback)
		{
			if (m_tsMapped)
			{
				D3D12_RANGE written{ 0, 0 };
				m_tsReadback->Unmap(0, &written);
				m_tsMapped = nullptr;
			}
			m_tsReadback.Reset();
		}
		m_tsQueryHeap.Reset();
		m_gpuTimestampFreq = 0;
		m_lastCompletedTimestampMask = 0;
		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
			m_frameTimestampMask[i] = 0;

		for (uint32_t i = 0; i < kUploadBatchSlots; ++i)
		{
			m_uploadBatchCmdLists[i].Reset();
			m_uploadBatchAllocators[i].Reset();
			m_uploadBatchFences[i] = 0;
		}
		for (auto& s : m_uploadBatchStaging)
			s.Reset();
		m_uploadBatchStaging.clear();
		m_uploadBatchOpen = false;
		m_uploadBatchOps = 0;
		m_uploadBatchBytes = 0;

		for (int i = 0; i < 3; ++i)
		{
			m_immFenceValues[i] = 0;
			m_immCmdLists[i].Reset();
			m_immAllocators[i].Reset();
			m_queues[i].queue.Reset();
			m_queues[i].fence.Reset();
			if (m_queues[i].fenceEvent)
			{
				CloseHandle(m_queues[i].fenceEvent);
				m_queues[i].fenceEvent = nullptr;
			}
		}

		m_dsvHeap.Shutdown();
		m_rtvHeap.Shutdown();
		m_samplerHeap.Shutdown();
		m_srvUavHeap.Shutdown();

		m_device10.Reset();
		m_device8.Reset();
		m_device5.Reset();
		m_device.Reset();
		m_output.Reset();
		m_adapter.Reset();
		m_factory.Reset();

		// Now that upgraded DXGI/D3D12 proxies are released, safely call slShutdown() + FreeLibrary
		CStreamlineManager::Instance().Shutdown();

		m_frameActive = false;

		if (m_debugLayerEnabled)
		{
			HMODULE hDxgiDebug = GetModuleHandleA("dxgidebug.dll");
			if (!hDxgiDebug)
				hDxgiDebug = LoadLibraryA("dxgidebug.dll");
			if (hDxgiDebug)
			{
				using PFN_DXGIGetDebugInterface1 = HRESULT(WINAPI*)(UINT, REFIID, void**);
				auto pGetDebug = reinterpret_cast<PFN_DXGIGetDebugInterface1>(GetProcAddress(hDxgiDebug, "DXGIGetDebugInterface1"));
				if (pGetDebug)
				{
					ComPtr<IDXGIDebug1> dxgiDebug;
					if (SUCCEEDED(pGetDebug(0, IID_PPV_ARGS(&dxgiDebug))))
					{
						Msg("* [DX12] Reporting live DXGI/D3D12 objects on shutdown...");
						dxgiDebug->ReportLiveObjects(DXGI_DEBUG_ALL,
							DXGI_DEBUG_RLO_FLAGS(DXGI_DEBUG_RLO_SUMMARY | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
					}
				}
			}
		}
	}

	bool CDx12Device::Resize(uint32_t width, uint32_t height, bool windowed)
	{
		if (!m_device || !m_swapChain)
			return false;

		width = std::max(width, 1u);
		height = std::max(height, 1u);

		FlushAllQueues();
		CFsr3Manager::Instance().PreResize();
		CStreamlineManager::Instance().DisableFrameGeneration(true);
		CStreamlineManager::Instance().FreeViewportResources(0);
		CStreamlineManager::Instance().FreeViewportResources(1);
		ReleaseSwapChainResources();

		UINT flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
		if (m_caps.supportsTearing)
			flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

		DetectHdr10OutputSupport();
		m_backBufferFormat = (ps_r4_hdr10_on != 0 && m_hdr10Supported)
			? DXGI_FORMAT_R10G10B10A2_UNORM
			: DXGI_FORMAT_R8G8B8A8_UNORM;

		HRESULT hr = m_swapChain->ResizeBuffers(kMaxFramesInFlight, width, height, m_backBufferFormat, flags);
		if (FAILED(hr))
		{
			Msg("! [DX12] ResizeBuffers(%ux%u) failed: hr=0x%08X", width, height, hr);
			if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
				MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : hr);
			return false;
		}
		ApplySwapChainColorSpace();

		m_width = width;
		m_height = height;
		m_windowed = windowed;

		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			m_frameFenceValues[i].store(0, std::memory_order_relaxed);
			m_frameFenceTargets[i].store(0, std::memory_order_relaxed);
			m_computeFrameFenceValues[i].store(0, std::memory_order_relaxed);
		}
		m_pendingAsyncFence = 0;
		m_directWaitedAsyncFence = 0;
		m_asyncComputeOpen = false;
		m_asyncDispatchesThisFrame.store(0, std::memory_order_relaxed);
		m_lastFrameAsyncDispatches = 0;
		m_directBarriers.ResetFrameStats();
		m_computeBarriers.ResetFrameStats();

		return CreateSwapChainResources();
	}

	bool CDx12Device::SwitchMonitor(void* hTargetMonitor, void* hwnd, uint32_t /*screenMode*/, uint32_t& outW, uint32_t& outH)
	{
		if (!m_adapter || !hTargetMonitor)
			return false;

		HMONITOR targetMon = static_cast<HMONITOR>(hTargetMonitor);
		MONITORINFO mi{};
		mi.cbSize = sizeof(mi);
		if (!GetMonitorInfoA(targetMon, &mi))
			return false;

		SetStartupMonitor(targetMon);

		// Rebind m_output to the matching output on current adapter
		for (UINT oi = 0;; ++oi)
		{
			ComPtr<IDXGIOutput> out;
			if (m_adapter->EnumOutputs(oi, &out) == DXGI_ERROR_NOT_FOUND)
				break;
			DXGI_OUTPUT_DESC od{};
			if (SUCCEEDED(out->GetDesc(&od)) && od.Monitor == targetMon)
			{
				m_output = out;
				break;
			}
		}

		FreeVidModeList();
		FillVidModeList();

		const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
		const int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
		outW = static_cast<uint32_t>(std::max(monW, 640));
		outH = static_cast<uint32_t>(std::max(monH, 480));

		if (hwnd)
		{
			SetWindowPos(static_cast<HWND>(hwnd), HWND_TOP,
				mi.rcMonitor.left, mi.rcMonitor.top, monW, monH,
				SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		}
		return true;
	}

	void CDx12Device::WaitForFrameLatencyObject()
	{
		if (!m_frameLatencyWaitable)
			return;

		// Pair every wait strictly 1:1 with an actual Present() so skipped frames
		// (loading screen, console/menu pauses, minimized) never leak waitable semaphore credits.
		if (m_waitableTokenHeld.load(std::memory_order_acquire))
			return;

		const DWORD res = WaitForSingleObjectEx(m_frameLatencyWaitable, 100, FALSE);
		if (res == WAIT_OBJECT_0)
			m_waitableTokenHeld.store(true, std::memory_order_release);
	}

	bool CDx12Device::BeginFrame()
	{
		if (!m_device || !m_swapChain || m_deviceRemoved || !m_backBuffers[0] || !m_depthBuffer)
			return false;

		if (m_frameActive.load(std::memory_order_acquire))
			return true;

		SyncHdr10State();
		if (m_deviceRemoved || !m_backBuffers[0] || !m_depthBuffer)
			return false;

		// Submit any pending startup/load/background texture & buffer upload batch before recording the frame
		FlushUploadBatch(false);

		// Wait for the previous submission that used this frame slot (Direct + AsyncCompute)
		const uint64_t waitVal = m_frameFenceValues[m_frameIndex].load(std::memory_order_acquire);
		if (waitVal > 0)
			WaitForCpu(EQueueType::Direct, waitVal);
		const uint64_t waitComputeVal = m_computeFrameFenceValues[m_frameIndex].load(std::memory_order_acquire);
		if (waitComputeVal > 0)
			WaitForCpu(EQueueType::AsyncCompute, waitComputeVal);
		m_pendingAsyncFence = 0;
		m_asyncComputeOpen = false;
		m_lastFrameAsyncDispatches = m_asyncDispatchesThisFrame.exchange(0, std::memory_order_relaxed);
		m_lastFrameMtWorkerLists = m_mtWorkerListsThisFrame;
		m_mtWorkerListsThisFrame = 0;
		m_directBarriers.ResetFrameStats();
		m_computeBarriers.ResetFrameStats();
		for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
		{
			m_workerBarriers[w].ResetFrameStats();
			m_workerCmdOpen[w] = false;
		}

		// Harvest GPU timestamps resolved by this now-completed frame slot (zero GPU stall)
		if (const uint64_t written = m_frameTimestampMask[m_frameIndex].exchange(0); m_tsMapped && written)
		{
			memcpy(m_lastCompletedTimestamps, m_tsMapped + size_t(m_frameIndex) * kMaxGpuTimestamps, sizeof(m_lastCompletedTimestamps));
			m_lastCompletedTimestampMask = written;
		}

		++m_globalFrameNumber;

		// Reclaim descriptors deferred from completed frames & reset per-frame dynamic descriptor ring
		const uint64_t completed = GetSafeReclaimFence();
		m_srvUavHeap.ReclaimCompleted(completed);
		m_samplerHeap.ReclaimCompleted(completed);
		m_rtvHeap.ReclaimCompleted(completed);
		m_dsvHeap.ReclaimCompleted(completed);
		m_srvUavHeap.ResetFrameRing(m_frameIndex);
		m_samplerHeap.ResetFrameRing(m_frameIndex);

		m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
		if (m_backBufferIndex >= kMaxFramesInFlight || !m_backBuffers[m_backBufferIndex])
			return false;
		const uint64_t targetFence = m_queues[int(EQueueType::Direct)].nextFenceValue.load(std::memory_order_acquire);
		m_currentFrameFenceTarget.store(targetFence, std::memory_order_release);
		m_frameFenceTargets[m_frameIndex].store(targetFence, std::memory_order_release);

		HRESULT hrAlloc = m_directAllocators[m_frameIndex]->Reset();
		HRESULT hrList = m_directCmdList->Reset(m_directAllocators[m_frameIndex].Get(), nullptr);
		if (FAILED(hrAlloc) || FAILED(hrList))
			Msg("! [DX12-FRAME] BeginFrame Reset FAILED (alloc=0x%08X list=0x%08X slot=%u)", hrAlloc, hrList, m_frameIndex);
		if (m_computeAllocators[m_frameIndex])
			m_computeAllocators[m_frameIndex]->Reset();
		for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
		{
			if (m_workerAllocators[m_frameIndex][w])
				m_workerAllocators[m_frameIndex][w]->Reset();
		}

		// Bind global shader-visible descriptor heaps once for the entire frame
		ID3D12DescriptorHeap* heaps[2] = { m_srvUavHeap.GetHeap(), m_samplerHeap.GetHeap() };
		m_directCmdList->SetDescriptorHeaps(2, heaps);

		// Queue current swapchain backbuffer PRESENT -> RENDER_TARGET transition lazily.
		// Flushed before the first Clear/Draw/SetRenderTargets; coalesces to a no-op if the frame has no GPU work
		// (prevents D3D12 Enhanced Barrier warning ID=1356 on empty startup/splash frames).
		TransitionTexture(m_directCmdList.Get(), m_backBuffers[m_backBufferIndex].Get(),
			EResourceState::Present, EResourceState::RenderTarget);

		BindBackBuffer();
		m_frameThreadId = GetCurrentThreadId();
		m_frameActive.store(true, std::memory_order_release);
		return true;
	}

	void CDx12Device::BindBackBuffer()
	{
		if (!m_directCmdList)
			return;

		const D3D12_CPU_DESCRIPTOR_HANDLE rtv = GetCurrentBackBufferRtv();
		const D3D12_CPU_DESCRIPTOR_HANDLE dsv = GetMainDepthDsv();
		m_directCmdList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);

		D3D12_VIEWPORT vp{};
		vp.TopLeftX = 0.0f;
		vp.TopLeftY = 0.0f;
		vp.Width = static_cast<float>(m_width);
		vp.Height = static_cast<float>(m_height);
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;
		m_directCmdList->RSSetViewports(1, &vp);

		D3D12_RECT scissor{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
		m_directCmdList->RSSetScissorRects(1, &scissor);
	}

	void CDx12Device::EnsureMainDepthWrite()
	{
		if (m_depthNeedsInitialTransition && m_depthBuffer && m_directCmdList && m_frameActive.load(std::memory_order_acquire))
		{
			TransitionTexture(m_directCmdList.Get(), m_depthBuffer.Get(),
				EResourceState::Undefined, EResourceState::DepthWrite, true);
			m_depthNeedsInitialTransition = false;
		}
	}

	void CDx12Device::ClearBackBuffer(const float rgba[4], float depth, uint8_t stencil)
	{
		if (!m_frameActive || !m_directCmdList)
			return;

		EnsureMainDepthWrite();
		FlushBarriers(m_directCmdList.Get());
		const D3D12_CPU_DESCRIPTOR_HANDLE rtv = GetCurrentBackBufferRtv();
		const D3D12_CPU_DESCRIPTOR_HANDLE dsv = GetMainDepthDsv();
		m_directCmdList->ClearRenderTargetView(rtv, rgba, 0, nullptr);
		m_directCmdList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, depth, stencil, 0, nullptr);
	}

	void CDx12Device::EndFrameAndPresent(uint32_t syncInterval, uint32_t presentFlags)
	{
		if (!m_frameActive || !m_directCmdList || !m_swapChain)
			return;

		// Safety net: ensure any in-flight Async Compute work is synchronized before Present
		if (m_pendingAsyncFence != 0)
			SyncDirectAfterAsyncCompute();

		// Resolve any GPU timestamps recorded this frame before closing the command list
		// (only the slots written: resolving a query that was never written is not allowed)
		if (m_tsQueryHeap && m_tsReadback)
		{
			const uint64_t written = m_frameTimestampMask[m_frameIndex];
			for (uint32_t slot = 0; slot < kMaxGpuTimestamps; ++slot)
			{
				if (!(written & (1ull << slot)))
					continue;
				const uint32_t idx = m_frameIndex * kMaxGpuTimestamps + slot;
				m_directCmdList->ResolveQueryData(m_tsQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
					idx, 1, m_tsReadback.Get(), uint64_t(idx) * sizeof(uint64_t));
			}
		}

		// Transition current swapchain backbuffer RENDER_TARGET -> PRESENT and flush all queued barriers
		TransitionTexture(m_directCmdList.Get(), m_backBuffers[m_backBufferIndex].Get(),
			EResourceState::RenderTarget, EResourceState::Present);
		FlushBarriers(m_directCmdList.Get());

		HRESULT hr = m_directCmdList->Close();
		if (SUCCEEDED(hr))
		{
			ID3D12CommandList* lists[1] = { m_directCmdList.Get() };
			std::lock_guard<std::mutex> lock(m_queues[int(EQueueType::Direct)].submitMutex);
			m_queues[int(EQueueType::Direct)].queue->ExecuteCommandLists(1, lists);
		}
		else
		{
			Msg("! [DX12-FRAME] EndFrameAndPresent m_directCmdList->Close() FAILED hr=0x%08X (slot=%u)", hr, m_frameIndex);
		}

		if (syncInterval == 0 && m_caps.supportsTearing && m_windowed)
			presentFlags |= DXGI_PRESENT_ALLOW_TEARING;

		m_lastPresentedBackBufferIndex = m_backBufferIndex;
		hr = m_swapChain->Present(syncInterval, presentFlags);
#if XRCORE_PROFILER == PROFILER_OPTICK
		OPTICK_GPU_FLIP(m_swapChain.Get());
#endif
		m_waitableTokenHeld.store(false, std::memory_order_release);
		if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
		{
			m_deviceRemoved = true;
			HRESULT reason = m_device ? m_device->GetDeviceRemovedReason() : E_FAIL;
			Msg("! [DX12] SwapChain::Present returned 0x%08X (DeviceRemovedReason=0x%08X)", hr, reason);
		}

		const uint64_t signaled = SignalQueue(EQueueType::Direct);
		m_frameFenceValues[m_frameIndex].store(signaled, std::memory_order_release);
		m_frameIndex = (m_frameIndex + 1) % kMaxFramesInFlight;
		m_frameActive.store(false, std::memory_order_release);
		m_frameThreadId = 0;

		if (m_debugLayerEnabled)
			DrainDebugInfoQueue();
	}

	void CDx12Device::CreateTimestampProfiler()
	{
		if (!m_device || !m_queues[int(EQueueType::Direct)].queue)
			return;
		m_queues[int(EQueueType::Direct)].queue->GetTimestampFrequency(&m_gpuTimestampFreq);
		if (m_gpuTimestampFreq == 0)
			return;

		const uint32_t totalQueries = kMaxGpuTimestamps * kMaxFramesInFlight;
		D3D12_QUERY_HEAP_DESC qhDesc{};
		qhDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
		qhDesc.Count = totalQueries;
		if (FAILED(m_device->CreateQueryHeap(&qhDesc, IID_PPV_ARGS(&m_tsQueryHeap))))
			return;

		D3D12_HEAP_PROPERTIES hp{};
		hp.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC rd{};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = uint64_t(totalQueries) * sizeof(uint64_t);
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.Format = DXGI_FORMAT_UNKNOWN;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (FAILED(m_device->CreateCommittedResource(
			&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_tsReadback))))
		{
			m_tsQueryHeap.Reset();
			return;
		}

		void* mapped = nullptr;
		D3D12_RANGE readRange{ 0, SIZE_T(rd.Width) };
		if (SUCCEEDED(m_tsReadback->Map(0, &readRange, &mapped)))
			m_tsMapped = static_cast<const uint64_t*>(mapped);
	}

	void CDx12Device::WriteGpuTimestamp(uint32_t slot, ID3D12GraphicsCommandList* cmdList)
	{
		if (!cmdList)
			cmdList = m_directCmdList.Get();
		if (!m_frameActive || !cmdList || !m_tsQueryHeap || slot >= kMaxGpuTimestamps)
			return;
		cmdList->EndQuery(m_tsQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
			m_frameIndex * kMaxGpuTimestamps + slot);
		m_frameTimestampMask[m_frameIndex].fetch_or(1ull << slot);
	}

	bool CDx12Device::GetLastGpuTimestampMs(uint32_t startSlot, uint32_t endSlot, double& outMs) const
	{
		if (m_gpuTimestampFreq == 0 || startSlot >= kMaxGpuTimestamps || endSlot >= kMaxGpuTimestamps ||
			!((m_lastCompletedTimestampMask >> startSlot) & (m_lastCompletedTimestampMask >> endSlot) & 1ull))
			return false;
		const uint64_t t0 = m_lastCompletedTimestamps[startSlot];
		const uint64_t t1 = m_lastCompletedTimestamps[endSlot];
		if (t1 < t0)
			return false;
		outMs = double(t1 - t0) * 1000.0 / double(m_gpuTimestampFreq);
		return true;
	}

	void CDx12Device::DrainDebugInfoQueue()
	{
		if (!m_device)
			return;
		ComPtr<ID3D12InfoQueue> iq;
		if (FAILED(m_device.As(&iq)))
			return;
		const UINT64 count = iq->GetNumStoredMessages();
		if (count == 0)
			return;
		constexpr UINT64 kMaxLoggedPerFrame = 32;
		UINT64 logged = 0;
		UINT64 suppressed = 0;
		for (UINT64 i = 0; i < count; ++i)
		{
			SIZE_T len = 0;
			iq->GetMessage(i, nullptr, &len);
			if (len == 0)
				continue;
			std::vector<uint8_t> buf(len);
			auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
			if (SUCCEEDED(iq->GetMessage(i, msg, &len)))
			{
				const bool isErr = (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
					msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR);
				const bool isWarn = (msg->Severity == D3D12_MESSAGE_SEVERITY_WARNING);
				if (!isErr && !isWarn)
					continue;
				if (logged < kMaxLoggedPerFrame)
				{
					if (isErr)
						Msg("! [DX12-DEBUG-ERROR] (ID=%d): %s", int(msg->ID), msg->pDescription);
					else
						Msg("~ [DX12-DEBUG-WARN] (ID=%d): %s", int(msg->ID), msg->pDescription);
					++logged;
				}
				else
				{
					++suppressed;
				}
			}
		}
		if (suppressed > 0)
			Msg("~ [DX12-DEBUG] suppressed %llu additional messages this frame", static_cast<unsigned long long>(suppressed));
		iq->ClearStoredMessages();
	}

	uint64_t CDx12Device::ExecuteAndSignalQueue(EQueueType queue, ID3D12CommandList* const* lists, uint32_t count)
	{
		auto& q = m_queues[int(queue)];
		if (!q.queue || !q.fence)
			return 0;
		std::lock_guard<std::mutex> lock(q.submitMutex);
		if (lists && count > 0)
			q.queue->ExecuteCommandLists(count, lists);
		const uint64_t val = q.nextFenceValue.fetch_add(1, std::memory_order_acq_rel);
		q.queue->Signal(q.fence.Get(), val);
		if (queue == EQueueType::Direct)
			m_lastDirectFenceSignaled.store(val, std::memory_order_release);
		return val;
	}

	uint64_t CDx12Device::SignalQueue(EQueueType queue)
	{
		return ExecuteAndSignalQueue(queue, nullptr, 0);
	}

	uint64_t CDx12Device::GetCurrentFrameFenceTarget() const
	{
		if (m_frameActive.load(std::memory_order_acquire))
		{
			// Always return the CURRENT nextFenceValue for Direct (not the stale BeginFrame snapshot),
			// because mid-frame AsyncCompute splits or background immediate uploads advance nextFenceValue
			// and EndFrameAndPresent() will signal a value >= any nextFenceValue observed during the frame.
			return m_queues[int(EQueueType::Direct)].nextFenceValue.load(std::memory_order_acquire);
		}
		return m_lastDirectFenceSignaled.load(std::memory_order_acquire);
	}

	uint64_t CDx12Device::GetSafeReclaimFence() const
	{
		uint64_t safe = GetCompletedFence(EQueueType::Direct);
		const bool active = m_frameActive.load(std::memory_order_acquire);
		const uint32_t activeSlot = m_frameIndex;
		for (uint32_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			const uint64_t target = m_frameFenceTargets[i].load(std::memory_order_acquire);
			const uint64_t actual = m_frameFenceValues[i].load(std::memory_order_acquire);
			const bool inFlight = (active && i == activeSlot) || (actual > 0 && safe < actual);
			if (inFlight && target > 0 && safe >= target)
				safe = target - 1;
		}
		return safe;
	}

	uint64_t CDx12Device::GetCompletedFence(EQueueType queue) const
	{
		const auto& q = m_queues[int(queue)];
		if (!q.fence)
			return 0;
		const uint64_t val = q.fence->GetCompletedValue();
		if (val == UINT64_MAX)
		{
			if (!m_deviceRemoved)
			{
				const HRESULT reason = m_device ? m_device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED;
				const_cast<CDx12Device*>(this)->MarkDeviceRemoved(reason);
			}
			return 0;
		}
		return val;
	}

	void CDx12Device::WaitQueueOnFence(EQueueType waitingQueue, EQueueType signaledQueue, uint64_t fenceValue)
	{
		auto& wq = m_queues[int(waitingQueue)];
		auto& sq = m_queues[int(signaledQueue)];
		if (wq.queue && sq.fence && fenceValue > 0)
		{
			std::lock_guard<std::mutex> lock(wq.submitMutex);
			wq.queue->Wait(sq.fence.Get(), fenceValue);
		}
	}

	void CDx12Device::WaitForCpu(EQueueType queue, uint64_t fenceValue)
	{
		auto& q = m_queues[int(queue)];
		if (!q.fence || fenceValue == 0 || m_deviceRemoved)
			return;
		const uint64_t done = q.fence->GetCompletedValue();
		if (done == UINT64_MAX)
		{
			MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
			return;
		}
		if (done >= fenceValue)
			return;

		std::lock_guard<std::mutex> lock(q.waitMutex);
		if (m_deviceRemoved)
			return;
		uint64_t cur = q.fence->GetCompletedValue();
		if (cur == UINT64_MAX)
		{
			MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
			return;
		}
		if (cur >= fenceValue)
			return;
		if (!q.fenceEvent)
		{
			MarkDeviceRemoved(E_HANDLE);
			return;
		}

		// Clear any stale signal left by an earlier timed-out wait before arming SetEventOnCompletion once.
		ResetEvent(q.fenceEvent);
		HRESULT hr = q.fence->SetEventOnCompletion(fenceValue, q.fenceEvent);
		if (FAILED(hr))
		{
			MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : hr);
			return;
		}

		for (;;)
		{
			const DWORD waitRes = WaitForSingleObject(q.fenceEvent, 2000);
			if (waitRes != WAIT_OBJECT_0 && waitRes != WAIT_TIMEOUT)
			{
				MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : E_FAIL);
				return;
			}

			cur = q.fence->GetCompletedValue();
			if (cur == UINT64_MAX)
			{
				MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
				return;
			}
			if (cur >= fenceValue)
				return;

			if (m_device)
			{
				const HRESULT removedReason = m_device->GetDeviceRemovedReason();
				if (removedReason != S_OK)
				{
					MarkDeviceRemoved(removedReason);
					return;
				}
			}

			// Re-arm only if the auto-reset event was consumed by a stale earlier signal while cur < fenceValue;
			// on WAIT_TIMEOUT the existing SetEventOnCompletion(fenceValue, q.fenceEvent) remains armed.
			if (waitRes == WAIT_OBJECT_0)
			{
				ResetEvent(q.fenceEvent);
				hr = q.fence->SetEventOnCompletion(fenceValue, q.fenceEvent);
				if (FAILED(hr))
				{
					MarkDeviceRemoved(m_device ? m_device->GetDeviceRemovedReason() : hr);
					return;
				}
			}
		}
	}

	void CDx12Device::FlushAllQueues()
	{
		FlushUploadBatch(false);
		for (int i = 0; i < 3; ++i)
		{
			if (m_queues[i].queue && m_queues[i].fence)
			{
				const uint64_t val = SignalQueue(static_cast<EQueueType>(i));
				WaitForCpu(static_cast<EQueueType>(i), val);
			}
		}
	}

	ID3D12GraphicsCommandList* CDx12Device::BeginImmediateCommands(EQueueType queue)
	{
		m_immMutex.lock();
		const int qi = int(queue);
		if (m_immFenceValues[qi] > 0)
			WaitForCpu(queue, m_immFenceValues[qi]);
		m_immAllocators[qi]->Reset();
		m_immCmdLists[qi]->Reset(m_immAllocators[qi].Get(), nullptr);
		return m_immCmdLists[qi].Get();
	}

	uint64_t CDx12Device::EndImmediateCommands(EQueueType queue, bool waitForCpu)
	{
		const int qi = int(queue);
		m_immCmdLists[qi]->Close();
		ID3D12CommandList* lists[1] = { m_immCmdLists[qi].Get() };
		const uint64_t fenceVal = ExecuteAndSignalQueue(queue, lists, 1);
		m_immFenceValues[qi] = fenceVal;
		if (waitForCpu)
			WaitForCpu(queue, fenceVal);
		m_immMutex.unlock();
		return fenceVal;
	}

	void CDx12Device::FlushUploadBatchLocked(bool waitForCpu)
	{
		if (!m_uploadBatchOpen)
			return;

		const uint32_t slot = m_uploadBatchSlot;
		ID3D12GraphicsCommandList* cmd = m_uploadBatchCmdLists[slot].Get();
		m_uploadBatchOpen = false;
		m_uploadBatchOps = 0;
		m_uploadBatchBytes = 0;

		uint64_t signaled = 0;
		if (cmd && SUCCEEDED(cmd->Close()))
		{
			ID3D12CommandList* lists[1] = { cmd };
			signaled = ExecuteAndSignalQueue(EQueueType::Direct, lists, 1);
			m_uploadBatchFences[slot] = signaled;
			if (waitForCpu && signaled > 0)
				WaitForCpu(EQueueType::Direct, signaled);
		}
		else
		{
			Msg("! [DX12] FlushUploadBatchLocked: Close() failed (slot=%u)", slot);
		}

		auto& alloc = CDx12Allocator::Instance();
		for (auto& s : m_uploadBatchStaging)
			alloc.DeferRelease(s, signaled);
		m_uploadBatchStaging.clear();
		alloc.ReclaimCompleted(GetSafeReclaimFence());

		m_uploadBatchCursor = (slot + 1) % kUploadBatchSlots;
	}

	void CDx12Device::FlushUploadBatch(bool waitForCpu)
	{
		std::lock_guard<std::mutex> lock(m_uploadBatchMutex);
		FlushUploadBatchLocked(waitForCpu);
	}

	ID3D12GraphicsCommandList* CDx12Device::BeginUploadCommands(bool& outInlineOnFrame)
	{
		if (m_frameActive.load(std::memory_order_acquire) && m_directCmdList && m_frameThreadId == GetCurrentThreadId())
		{
			outInlineOnFrame = true;
			return m_directCmdList.Get();
		}

		outInlineOnFrame = false;
		m_uploadBatchMutex.lock();
		if (!m_uploadBatchOpen)
		{
			const uint32_t slot = m_uploadBatchCursor;
			if (!m_uploadBatchAllocators[slot] || !m_uploadBatchCmdLists[slot])
			{
				m_uploadBatchMutex.unlock();
				return nullptr;
			}
			const uint64_t slotFence = m_uploadBatchFences[slot];
			if (slotFence > 0 && GetCompletedFence(EQueueType::Direct) < slotFence)
				WaitForCpu(EQueueType::Direct, slotFence);

			if (FAILED(m_uploadBatchAllocators[slot]->Reset()) ||
				FAILED(m_uploadBatchCmdLists[slot]->Reset(m_uploadBatchAllocators[slot].Get(), nullptr)))
			{
				m_uploadBatchMutex.unlock();
				return nullptr;
			}
			m_uploadBatchSlot = slot;
			m_uploadBatchOpen = true;
			m_uploadBatchOps = 0;
			m_uploadBatchBytes = 0;
		}
		return m_uploadBatchCmdLists[m_uploadBatchSlot].Get();
	}

	void CDx12Device::EndUploadCommands(bool inlineOnFrame, SGpuAllocation& stagingAlloc, uint64_t stagingBytes)
	{
		if (inlineOnFrame)
		{
			CDx12Allocator::Instance().DeferRelease(stagingAlloc, GetCurrentFrameFenceTarget());
			return;
		}

		if (stagingAlloc.IsValid())
		{
			m_uploadBatchStaging.push_back(stagingAlloc);
			stagingAlloc.allocation = nullptr;
			stagingAlloc.resource = nullptr;
			stagingAlloc.sizeBytes = 0;
		}

		++m_uploadBatchOps;
		m_uploadBatchBytes += stagingBytes;

		constexpr uint32_t kMaxBatchOps = 64u;
		constexpr uint64_t kMaxBatchBytes = 32ull * 1024ull * 1024ull;
		// When a decoupled Render Thread frame is actively recording, flush Main Thread uploads
		// immediately so newly created textures are copied & transitioned before live shaders sample them.
		if (m_frameActive.load(std::memory_order_acquire) ||
			m_uploadBatchOps >= kMaxBatchOps || m_uploadBatchBytes >= kMaxBatchBytes)
			FlushUploadBatchLocked(false);

		m_uploadBatchMutex.unlock();
	}

	ID3D12CommandQueue* CDx12Device::GetQueue(EQueueType q) const
	{
		return m_queues[int(q)].queue.Get();
	}

	ID3D12Resource* CDx12Device::GetCurrentBackBuffer() const
	{
		return m_backBuffers[m_backBufferIndex].Get();
	}

	ID3D12Resource* CDx12Device::GetLastPresentedBackBuffer() const
	{
		const uint32_t idx = (m_lastPresentedBackBufferIndex < kMaxFramesInFlight) ? m_lastPresentedBackBufferIndex : m_backBufferIndex;
		return m_backBuffers[idx].Get();
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CDx12Device::GetCurrentBackBufferRtv() const
	{
		return m_rtvHeap.GetCpuHandle(m_backBufferRtvSlots[m_backBufferIndex]);
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CDx12Device::GetMainDepthDsv() const
	{
		return m_dsvHeap.GetCpuHandle(m_depthDsvSlot);
	}

	bool CDx12Device::IsEnhancedBarriersActive() const
	{
		return (ps_r5_enhanced_barriers != 0) && m_caps.supportsEnhancedBarrier && (m_directCmdList7 != nullptr);
	}

	bool CDx12Device::IsAsyncComputeAvailable() const
	{
		return (ps_r5_async_compute != 0) && m_frameActive.load(std::memory_order_acquire) &&
			(m_computeCmdList != nullptr) && (m_queues[int(EQueueType::AsyncCompute)].queue != nullptr) &&
			!m_asyncComputeOpen;
	}

	ID3D12GraphicsCommandList* CDx12Device::BeginAsyncComputeFromDirect()
	{
		if (!IsAsyncComputeAvailable() || !m_directCmdList || !m_computeAllocators[m_frameIndex])
			return nullptr;

		if (m_debugLayerEnabled)
			DrainDebugInfoQueue();

		// 1. Flush Direct batch #1 so GPU can begin AsyncCompute work immediately after producer passes
		FlushBarriers(m_directCmdList.Get());
		HRESULT hr = m_directCmdList->Close();
		if (FAILED(hr))
		{
			Msg("! [DX12-ASYNC] BeginAsyncComputeFromDirect: m_directCmdList->Close() FAILED hr=0x%08X", hr);
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
			return nullptr;
		}
		ID3D12CommandList* directLists[1] = { m_directCmdList.Get() };
		const uint64_t directFence = ExecuteAndSignalQueue(EQueueType::Direct, directLists, 1);

		// 2. Immediately reopen Direct cmdList on the SAME per-frame allocator so Direct keeps recording in parallel
		hr = m_directCmdList->Reset(m_directAllocators[m_frameIndex].Get(), nullptr);
		if (FAILED(hr))
		{
			Msg("! [DX12-ASYNC] BeginAsyncComputeFromDirect: m_directCmdList->Reset() FAILED hr=0x%08X", hr);
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
			return nullptr;
		}
		ID3D12DescriptorHeap* heaps[2] = { m_srvUavHeap.GetHeap(), m_samplerHeap.GetHeap() };
		m_directCmdList->SetDescriptorHeaps(2, heaps);
		CDx12Backend::Instance().InvalidateBoundPipeline();

		// Direct is split here anyway, so let what follows wait for the async work already in flight.
		// Otherwise its consumers would have to wait for the batch opened below as well.
		if (m_pendingAsyncFence > m_directWaitedAsyncFence)
		{
			WaitQueueOnFence(EQueueType::Direct, EQueueType::AsyncCompute, m_pendingAsyncFence);
			m_directWaitedAsyncFence = m_pendingAsyncFence;
		}

		// 3. Make AsyncCompute queue wait on Direct's producer fence, then open AsyncCompute cmdList
		WaitQueueOnFence(EQueueType::AsyncCompute, EQueueType::Direct, directFence);
		hr = m_computeCmdList->Reset(m_computeAllocators[m_frameIndex].Get(), nullptr);
		if (FAILED(hr))
		{
			Msg("! [DX12-ASYNC] BeginAsyncComputeFromDirect: m_computeCmdList->Reset() FAILED hr=0x%08X", hr);
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
			return nullptr;
		}
		m_computeCmdList->SetDescriptorHeaps(2, heaps);
		m_asyncComputeOpen = true;
		return m_computeCmdList.Get();
	}

	uint64_t CDx12Device::EndAsyncCompute()
	{
		if (!m_asyncComputeOpen || !m_computeCmdList)
			return 0;

		FlushBarriers(m_computeCmdList.Get());
		m_asyncComputeOpen = false;
		HRESULT hr = m_computeCmdList->Close();
		if (FAILED(hr))
		{
			Msg("! [DX12-ASYNC] EndAsyncCompute: m_computeCmdList->Close() FAILED hr=0x%08X", hr);
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
			return 0;
		}

		ID3D12CommandList* computeLists[1] = { m_computeCmdList.Get() };
		const uint64_t asyncFence = ExecuteAndSignalQueue(EQueueType::AsyncCompute, computeLists, 1);
		m_pendingAsyncFence = asyncFence;
		m_computeFrameFenceValues[m_frameIndex].store(asyncFence, std::memory_order_release);
		return asyncFence;
	}

	void CDx12Device::SyncDirectAfterAsyncFence(uint64_t targetFence)
	{
		if (targetFence == 0 || targetFence <= m_directWaitedAsyncFence ||
			!m_frameActive.load(std::memory_order_acquire) || !m_directCmdList)
			return;

		PIX_EVENT(ASYNC_COMPUTE_WAIT);

		// Flush overlapped Direct batch so it runs concurrently with AsyncCompute before Direct waits
		FlushBarriers(m_directCmdList.Get());
		HRESULT hr = m_directCmdList->Close();
		if (SUCCEEDED(hr))
		{
			ID3D12CommandList* directLists[1] = { m_directCmdList.Get() };
			std::lock_guard<std::mutex> lock(m_queues[int(EQueueType::Direct)].submitMutex);
			m_queues[int(EQueueType::Direct)].queue->ExecuteCommandLists(1, directLists);
		}
		else
		{
			Msg("! [DX12-ASYNC] SyncDirectAfterAsyncFence: m_directCmdList->Close() FAILED hr=0x%08X", hr);
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
		}

		// Hardware GPU-side fence wait: Direct waits only for targetFence so later async passes (e.g. Froxels) stay overlapped
		WaitQueueOnFence(EQueueType::Direct, EQueueType::AsyncCompute, targetFence);
		if (targetFence > m_directWaitedAsyncFence)
			m_directWaitedAsyncFence = targetFence;
		if (m_pendingAsyncFence <= m_directWaitedAsyncFence)
			m_pendingAsyncFence = 0;

		// Reopen Direct cmdList on same per-frame allocator for consumer passes
		hr = m_directCmdList->Reset(m_directAllocators[m_frameIndex].Get(), nullptr);
		if (SUCCEEDED(hr))
		{
			ID3D12DescriptorHeap* heaps[2] = { m_srvUavHeap.GetHeap(), m_samplerHeap.GetHeap() };
			m_directCmdList->SetDescriptorHeaps(2, heaps);
		}
		else
		{
			Msg("! [DX12-ASYNC] SyncDirectAfterAsyncFence: m_directCmdList->Reset() FAILED hr=0x%08X", hr);
			if (m_debugLayerEnabled)
				DrainDebugInfoQueue();
		}
		CDx12Backend::Instance().InvalidateBoundPipeline();
	}

	void CDx12Device::SyncDirectAfterAsyncCompute()
	{
		if (m_pendingAsyncFence != 0)
			SyncDirectAfterAsyncFence(m_pendingAsyncFence);
	}

	ID3D12GraphicsCommandList* CDx12Device::BeginAsyncCopyBatch(uint32_t& outSlot)
	{
		outSlot = 0;
		if (!m_queues[int(EQueueType::Copy)].queue)
			return nullptr;
		const uint64_t completed = GetCompletedFence(EQueueType::Copy);
		for (uint32_t attempt = 0; attempt < kCopyBatchSlots; ++attempt)
		{
			const uint32_t slot = (m_copyBatchCursor + attempt) % kCopyBatchSlots;
			if (!m_copyBatchAllocators[slot] || !m_copyBatchCmdLists[slot])
				continue;
			if (m_copyBatchFences[slot] <= completed)
			{
				if (FAILED(m_copyBatchAllocators[slot]->Reset()))
					continue;
				if (FAILED(m_copyBatchCmdLists[slot]->Reset(m_copyBatchAllocators[slot].Get(), nullptr)))
					continue;
				m_copyBatchCursor = (slot + 1) % kCopyBatchSlots;
				outSlot = slot;
				return m_copyBatchCmdLists[slot].Get();
			}
		}
		return nullptr; // All copy DMA slots busy — caller retries next frame with zero CPU stall
	}

	uint64_t CDx12Device::EndAsyncCopyBatch(uint32_t slot)
	{
		if (slot >= kCopyBatchSlots || !m_copyBatchCmdLists[slot])
			return 0;
		if (FAILED(m_copyBatchCmdLists[slot]->Close()))
			return 0;
		ID3D12CommandList* lists[1] = { m_copyBatchCmdLists[slot].Get() };
		const uint64_t fenceVal = ExecuteAndSignalQueue(EQueueType::Copy, lists, 1);
		m_copyBatchFences[slot] = fenceVal;
		return fenceVal;
	}

	bool CDx12Device::IsMtCmdListAvailable() const
	{
		return (ps_r5_mt_cmdlist != 0) && m_frameActive.load(std::memory_order_acquire) &&
			(m_workerCmdLists[0] != nullptr) && (m_workerAllocators[m_frameIndex][0] != nullptr);
	}

	ID3D12GraphicsCommandList* CDx12Device::BeginWorkerCommandList(uint32_t slot)
	{
		if (slot >= kMaxWorkerCmdLists || !m_frameActive.load(std::memory_order_acquire) ||
			!m_workerCmdLists[slot] || !m_workerAllocators[m_frameIndex][slot] || m_workerCmdOpen[slot])
			return nullptr;

		HRESULT hr = m_workerCmdLists[slot]->Reset(m_workerAllocators[m_frameIndex][slot].Get(), nullptr);
		if (FAILED(hr))
			return nullptr;

		ID3D12DescriptorHeap* heaps[2] = { m_srvUavHeap.GetHeap(), m_samplerHeap.GetHeap() };
		m_workerCmdLists[slot]->SetDescriptorHeaps(2, heaps);
		m_workerCmdOpen[slot] = true;
		return m_workerCmdLists[slot].Get();
	}

	void CDx12Device::EndWorkerCommandList(uint32_t slot)
	{
		if (slot >= kMaxWorkerCmdLists || !m_workerCmdOpen[slot] || !m_workerCmdLists[slot])
			return;
		FlushBarriers(m_workerCmdLists[slot].Get());
		m_workerCmdLists[slot]->Close();
		m_workerCmdOpen[slot] = false;
	}

	void CDx12Device::SubmitWorkerCommandLists(const uint32_t* slots, uint32_t count)
	{
		if (!slots || count == 0 || !m_frameActive.load(std::memory_order_acquire) || !m_directCmdList)
			return;

		FlushBarriers(m_directCmdList.Get());
		if (FAILED(m_directCmdList->Close()))
			return;

		ID3D12CommandList* batch[1 + kMaxWorkerCmdLists]{};
		uint32_t batchCount = 0;
		batch[batchCount++] = m_directCmdList.Get();

		for (uint32_t i = 0; i < count && batchCount < (1u + kMaxWorkerCmdLists); ++i)
		{
			const uint32_t s = slots[i];
			if (s < kMaxWorkerCmdLists && m_workerCmdLists[s] && !m_workerCmdOpen[s])
			{
				batch[batchCount++] = m_workerCmdLists[s].Get();
				++m_mtWorkerListsThisFrame;
			}
		}

		{
			std::lock_guard<std::mutex> lock(m_queues[int(EQueueType::Direct)].submitMutex);
			m_queues[int(EQueueType::Direct)].queue->ExecuteCommandLists(batchCount, batch);
		}

		// Immediately reopen main Direct cmdList on same per-frame allocator
		if (SUCCEEDED(m_directCmdList->Reset(m_directAllocators[m_frameIndex].Get(), nullptr)))
		{
			ID3D12DescriptorHeap* heaps[2] = { m_srvUavHeap.GetHeap(), m_samplerHeap.GetHeap() };
			m_directCmdList->SetDescriptorHeaps(2, heaps);
		}
		CDx12Backend::Instance().InvalidateBoundPipeline();
	}

	void CDx12Device::QueueTransition(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res,
		D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
		bool isBuffer, bool isDepth, uint32_t subresource)
	{
		if (!cmdList || !res || before == after)
			return;
		if (cmdList == m_directCmdList.Get())
		{
			m_directBarriers.QueueTransition(res, before, after, isBuffer, isDepth, subresource);
		}
		else if (cmdList == m_computeCmdList.Get())
		{
			m_computeBarriers.QueueTransition(res, before, after, isBuffer, isDepth, subresource);
		}
		else
		{
			for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
			{
				if (cmdList == m_workerCmdLists[w].Get())
				{
					m_workerBarriers[w].QueueTransition(res, before, after, isBuffer, isDepth, subresource);
					return;
				}
			}
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
			barrier.Transition.pResource = res;
			barrier.Transition.Subresource = subresource;
			barrier.Transition.StateBefore = before;
			barrier.Transition.StateAfter = after;
			cmdList->ResourceBarrier(1, &barrier);
		}
	}

	void CDx12Device::QueueTransition(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res,
		EResourceState beforeState, EResourceState afterState, bool isDepth, uint32_t subresource)
	{
		if (!cmdList || !res || beforeState == afterState)
			return;
		QueueTransition(cmdList, res, ToLegacyResourceState(beforeState), ToLegacyResourceState(afterState),
			false, isDepth, subresource);
	}

	void CDx12Device::QueueUavBarrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res)
	{
		if (!cmdList)
			return;
		if (cmdList == m_directCmdList.Get())
		{
			m_directBarriers.QueueUav(res);
		}
		else if (cmdList == m_computeCmdList.Get())
		{
			m_computeBarriers.QueueUav(res);
		}
		else
		{
			for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
			{
				if (cmdList == m_workerCmdLists[w].Get())
				{
					m_workerBarriers[w].QueueUav(res);
					return;
				}
			}
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
			barrier.UAV.pResource = res;
			cmdList->ResourceBarrier(1, &barrier);
		}
	}

	void CDx12Device::QueueAliasingBarrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* beforeRes, ID3D12Resource* afterRes)
	{
		if (!cmdList)
			return;
		if (cmdList == m_directCmdList.Get())
		{
			m_directBarriers.QueueAliasing(beforeRes, afterRes);
		}
		else if (cmdList == m_computeCmdList.Get())
		{
			m_computeBarriers.QueueAliasing(beforeRes, afterRes);
		}
		else
		{
			for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
			{
				if (cmdList == m_workerCmdLists[w].Get())
				{
					m_workerBarriers[w].QueueAliasing(beforeRes, afterRes);
					return;
				}
			}
			D3D12_RESOURCE_BARRIER barrier{};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
			barrier.Aliasing.pResourceBefore = beforeRes;
			barrier.Aliasing.pResourceAfter = afterRes;
			cmdList->ResourceBarrier(1, &barrier);
		}
	}

	void CDx12Device::FlushBarriers(ID3D12GraphicsCommandList* cmdList)
	{
		if (!cmdList)
			return;
		const bool enhanced = IsEnhancedBarriersActive();
		const bool allowRtSync = m_caps.supportsRaytracing11;
		if (cmdList == m_directCmdList.Get())
		{
			m_directBarriers.Flush(cmdList, m_directCmdList7.Get(), enhanced, false, allowRtSync);
		}
		else if (cmdList == m_computeCmdList.Get())
		{
			m_computeBarriers.Flush(cmdList, m_computeCmdList7.Get(), enhanced, true, allowRtSync);
		}
		else
		{
			for (uint32_t w = 0; w < kMaxWorkerCmdLists; ++w)
			{
				if (cmdList == m_workerCmdLists[w].Get())
				{
					m_workerBarriers[w].Flush(cmdList, m_workerCmdLists7[w].Get(), enhanced, false, allowRtSync);
					return;
				}
			}
		}
	}

	void CDx12Device::TransitionTexture(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res,
		EResourceState beforeState, EResourceState afterState, bool isDepth)
	{
		QueueTransition(cmdList, res, beforeState, afterState, isDepth);
	}

	void CDx12Device::QueryVramBudget(uint64_t& outUsageBytes, uint64_t& outBudgetBytes) const
	{
		outUsageBytes = 0;
		outBudgetBytes = m_caps.dedicatedVramBytes;
		if (!m_adapter)
			return;
		DXGI_QUERY_VIDEO_MEMORY_INFO info{};
		if (SUCCEEDED(m_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
		{
			outUsageBytes = info.CurrentUsage;
			outBudgetBytes = info.Budget;
		}
	}

	void CDx12Device::QueryVramPressure(uint64_t& outUsageBytes, uint64_t& outBudgetBytes) const
	{
		QueryVramBudget(outUsageBytes, outBudgetBytes);
		// Close to the limit only what Windows reports counts
		if (outUsageBytes > (outBudgetBytes * 97ull) / 100ull)
			return;
		uint64_t live = 0, reserved = 0;
		CDx12Allocator::Instance().GetOwnUsage(live, reserved);
		const uint64_t reusable = (reserved > live) ? (reserved - live) : 0;
		outUsageBytes = (outUsageBytes > reusable) ? (outUsageBytes - reusable) : 0;
	}

	void CDx12Device::FreeVidModeList()
	{
		if (!vid_mode_token)
			return;
		for (int i = 0; vid_mode_token[i].name; ++i)
			xr_free(vid_mode_token[i].name);
		xr_free(vid_mode_token);
		vid_mode_token = nullptr;
	}

	void CDx12Device::FillVidModeList()
	{
		if (vid_mode_token != nullptr)
			return;

		std::set<std::pair<uint32_t, uint32_t>> uniqueModes;
		if (m_output)
		{
			UINT numModes = 0;
			if (SUCCEEDED(m_output->GetDisplayModeList(m_backBufferFormat, 0, &numModes, nullptr)) && numModes > 0)
			{
				std::vector<DXGI_MODE_DESC> modes(numModes);
				if (SUCCEEDED(m_output->GetDisplayModeList(m_backBufferFormat, 0, &numModes, modes.data())))
				{
					for (const auto& m : modes)
					{
						if (m.Width >= 800 && m.Height >= 600)
							uniqueModes.insert({ m.Width, m.Height });
					}
				}
			}
		}

		if (uniqueModes.empty())
		{
			uniqueModes.insert({ m_width, m_height });
			uniqueModes.insert({ 1920, 1080 });
			uniqueModes.insert({ 2560, 1440 });
		}

		const size_t cnt = uniqueModes.size() + 1;
		vid_mode_token = xr_alloc<xr_token>(cnt);
		size_t idx = 0;
		for (const auto& [w, h] : uniqueModes)
		{
			char buf[32];
			xr_sprintf(buf, "%ux%u", w, h);
			vid_mode_token[idx].id = static_cast<int>(idx);
			vid_mode_token[idx].name = xr_strdup(buf);
			++idx;
		}
		vid_mode_token[cnt - 1].id = -1;
		vid_mode_token[cnt - 1].name = nullptr;
	}
}
