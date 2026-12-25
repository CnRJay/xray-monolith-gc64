#include "stdafx.h"
#include "r5_imgui_render.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_backend.h"

#include <backends/imgui_impl_dx12.h>

namespace
{
	void ImGuiSrvAlloc(ImGui_ImplDX12_InitInfo* /*info*/,
		D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
		D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
	{
		auto& heap = xrDX12::CDx12Device::Instance().GetSrvUavHeap();
		const xrDX12::SDescriptorIndex idx = heap.Allocate();
		if (idx.IsValid())
		{
			*outCpu = heap.GetCpuHandle(idx.index);
			*outGpu = heap.GetGpuHandle(idx.index);
		}
		else
		{
			outCpu->ptr = 0;
			outGpu->ptr = 0;
		}
	}

	void ImGuiSrvFree(ImGui_ImplDX12_InitInfo* /*info*/,
		D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle,
		D3D12_GPU_DESCRIPTOR_HANDLE /*gpuHandle*/)
	{
		auto& dev = xrDX12::CDx12Device::Instance();
		auto& heap = dev.GetSrvUavHeap();
		const uint32_t idx = heap.IndexFromCpuHandle(cpuHandle);
		if (idx != xrDX12::kInvalidDescriptor)
			heap.FreeDeferred({ idx }, dev.GetCurrentFrameFenceTarget());
	}
}

dxImGuiRenderR5::~dxImGuiRenderR5()
{
	ClearCaptured();
}

void dxImGuiRenderR5::Copy(IImGuiRender& _in)
{
	ClearCaptured();
	(void)_in;
}

void dxImGuiRenderR5::Frame()
{
	if (!m_initialized)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	const bool formatMismatch = dev.IsCreated() && (dev.GetBackBufferFormat() != m_rtvFormat.load(std::memory_order_acquire));
	if (m_pendingRebuildFormat.exchange(false, std::memory_order_acq_rel) || formatMismatch)
	{
		if (!CRenderThread::IsOnRenderThread())
		{
			Device.FlushRenderThread();
			dev.FlushAllQueues();
			ImGui_ImplDX12_Shutdown();
			m_initialized = InitBackend();
			if (!m_initialized || !ImGui_ImplDX12_CreateDeviceObjects())
				return;
		}
		else
		{
			m_pendingRebuildFormat.store(true, std::memory_order_release);
			return;
		}
	}

	ImGui_ImplDX12_NewFrame();
}

void dxImGuiRenderR5::Render(ImDrawData* data)
{
	if (!m_initialized || !data)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return;

	// Rebuild ImGui DX12 PSO & font atlas if live HDR10 toggle changed backbuffer format.
	// Never shut down / re-init the ImGui backend from the decoupled Render Thread:
	// skip this single transition frame and rebuild safely on the Main Thread in Frame().
	if (dev.GetBackBufferFormat() != m_rtvFormat.load(std::memory_order_acquire))
	{
		if (CRenderThread::IsOnRenderThread())
		{
			m_pendingRebuildFormat.store(true, std::memory_order_release);
			return;
		}
		m_pendingRebuildFormat.store(false, std::memory_order_release);
		const ImTextureID oldTexId = ImGui::GetIO().Fonts ? ImGui::GetIO().Fonts->TexID : 0;
		dev.FlushAllQueues();
		ImGui_ImplDX12_Shutdown();
		m_initialized = InitBackend();
		if (!m_initialized || !ImGui_ImplDX12_CreateDeviceObjects())
			return;
		const ImTextureID newTexId = ImGui::GetIO().Fonts ? ImGui::GetIO().Fonts->TexID : 0;
		if (oldTexId != 0 && newTexId != 0 && oldTexId != newTexId)
		{
			for (int i = 0; i < data->CmdListsCount; ++i)
			{
				if (ImDrawList* dl = data->CmdLists[i])
				{
					for (int c = 0; c < dl->CmdBuffer.Size; ++c)
					{
						if (dl->CmdBuffer[c].TextureId == oldTexId)
							dl->CmdBuffer[c].TextureId = newTexId;
					}
				}
			}
		}
	}

	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd)
		return;

	// Ensure backbuffer RTV, barriers, and shader-visible descriptor heaps are bound
	xrDX12::CDx12Backend::Instance().SetBackBufferAsTarget();
	dev.FlushBarriers(cmd);
	ID3D12DescriptorHeap* heaps[2] = { dev.GetSrvUavHeap().GetHeap(), dev.GetSamplerHeap().GetHeap() };
	cmd->SetDescriptorHeaps(2, heaps);

	ImGui_ImplDX12_RenderDrawData(data, cmd);
	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
}

void dxImGuiRenderR5::ClearCaptured()
{
	for (ImDrawList* list : m_capturedLists)
		IM_DELETE(list);
	m_capturedLists.clear();
	m_capturedData.Clear();
}

void dxImGuiRenderR5::CaptureDrawData(ImDrawData* data)
{
	ClearCaptured();
	if (!data || !data->Valid || data->CmdListsCount <= 0)
		return;

	m_capturedData.Valid = true;
	m_capturedData.DisplayPos = data->DisplayPos;
	m_capturedData.DisplaySize = data->DisplaySize;
	m_capturedData.FramebufferScale = data->FramebufferScale;

	m_capturedLists.reserve(data->CmdListsCount);
	for (int i = 0; i < data->CmdListsCount; ++i)
	{
		if (ImDrawList* src = data->CmdLists[i])
		{
			ImDrawList* cloned = src->CloneOutput();
			m_capturedLists.push_back(cloned);
			m_capturedData.AddDrawList(cloned);
		}
	}
}

void dxImGuiRenderR5::RenderCaptured()
{
	if (!m_capturedData.Valid || m_capturedData.CmdListsCount <= 0)
		return;
	Render(&m_capturedData);
}

bool dxImGuiRenderR5::InitBackend()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated())
		return false;

	ImGui_ImplDX12_InitInfo initInfo{};
	initInfo.Device = dev.GetDevice();
	initInfo.CommandQueue = dev.GetQueue(xrDX12::EQueueType::Direct);
	initInfo.NumFramesInFlight = static_cast<int>(xrDX12::kMaxFramesInFlight);
	initInfo.RTVFormat = dev.GetBackBufferFormat();
	initInfo.DSVFormat = dev.GetDepthFormat();
	initInfo.SrvDescriptorHeap = dev.GetSrvUavHeap().GetHeap();
	initInfo.SrvDescriptorAllocFn = ImGuiSrvAlloc;
	initInfo.SrvDescriptorFreeFn = ImGuiSrvFree;

	const bool ok = ImGui_ImplDX12_Init(&initInfo);
	m_rtvFormat.store(ok ? initInfo.RTVFormat : DXGI_FORMAT_UNKNOWN, std::memory_order_release);
	return ok;
}

void dxImGuiRenderR5::OnDeviceCreate(ImGuiContext* context)
{
	ImGui::SetAllocatorFunctions(
		[](size_t size, void* /*user_data*/) { return xr_malloc(size); },
		[](void* ptr, void* /*user_data*/) { xr_free(ptr); });
	ImGui::SetCurrentContext(context);

	m_pendingRebuildFormat.store(false, std::memory_order_release);
	m_initialized = InitBackend();
}

void dxImGuiRenderR5::OnDeviceDestroy()
{
	ClearCaptured();
	m_pendingRebuildFormat.store(false, std::memory_order_release);
	if (m_initialized)
	{
		xrDX12::CDx12Device::Instance().FlushAllQueues();
		ImGui_ImplDX12_Shutdown();
		m_initialized = false;
		m_rtvFormat.store(DXGI_FORMAT_UNKNOWN, std::memory_order_release);
	}
}

void dxImGuiRenderR5::OnDeviceResetBegin()
{
	ClearCaptured();
	if (m_initialized)
	{
		xrDX12::CDx12Device::Instance().FlushAllQueues();
		ImGui_ImplDX12_InvalidateDeviceObjects();
	}
}

void dxImGuiRenderR5::OnDeviceResetEnd()
{
	if (!m_initialized)
		return;
	m_pendingRebuildFormat.store(false, std::memory_order_release);
	auto& dev = xrDX12::CDx12Device::Instance();
	if (dev.GetBackBufferFormat() != m_rtvFormat.load(std::memory_order_acquire))
	{
		ImGui_ImplDX12_Shutdown();
		m_initialized = InitBackend();
		if (m_initialized)
			ImGui_ImplDX12_CreateDeviceObjects();
	}
	else
	{
		ImGui_ImplDX12_CreateDeviceObjects();
	}
}
