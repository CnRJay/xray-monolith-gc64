#pragma once

#include "../../Include/xrRender/ImGuiRender.h"

#include <imgui.h>
#include <atomic>
#include <vector>

class dxImGuiRenderR5 : public IImGuiRender
{
public:
	dxImGuiRenderR5() = default;
	~dxImGuiRenderR5() override;

	void Copy(IImGuiRender& _in) override;
	void Frame() override;
	void Render(ImDrawData* data) override;
	void CaptureDrawData(ImDrawData* data) override;
	void RenderCaptured() override;
	void ClearCaptured() override;

	void OnDeviceCreate(ImGuiContext* context) override;
	void OnDeviceDestroy() override;
	void OnDeviceResetBegin() override;
	void OnDeviceResetEnd() override;

private:
	bool                     InitBackend();
	bool                     m_initialized = false;
	std::atomic<DXGI_FORMAT> m_rtvFormat{ DXGI_FORMAT_UNKNOWN };
	std::atomic<bool>        m_pendingRebuildFormat{ false };
	ImDrawData               m_capturedData;
	std::vector<ImDrawList*> m_capturedLists;
};
