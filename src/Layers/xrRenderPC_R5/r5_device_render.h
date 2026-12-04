#pragma once

#include "../../Include/xrRender/RenderDeviceRender.h"

class dxRenderDeviceRenderR5 : public IRenderDeviceRender
{
public:
	dxRenderDeviceRenderR5() = default;
	~dxRenderDeviceRenderR5() override = default;

	void Copy(IRenderDeviceRender& _in) override;

	void setGamma(float fGamma) override { m_gamma = fGamma; }
	void setBrightness(float fGamma) override { m_brightness = fGamma; }
	void setContrast(float fGamma) override { m_contrast = fGamma; }
	void updateGamma() override {}

	void OnDeviceDestroy(BOOL bKeepTextures) override;
	void ValidateHW() override {}
	void DestroyHW() override;
	void Reset(HWND hWnd, u32& dwWidth, u32& dwHeight, float& fWidth_2, float& fHeight_2) override;

	void SetupStates() override {}
	void OnDeviceCreate(LPCSTR shName) override;
	void Create(HWND hWnd, u32& dwWidth, u32& dwHeight, float& fWidth_2, float& fHeight_2, bool move_window) override;
	void SetupGPU(BOOL bForceGPU_SW, BOOL bForceGPU_NonPure, BOOL bForceGPU_REF) override;

	void overdrawBegin() override {}
	void overdrawEnd() override {}

	void DeferredLoad(BOOL E) override { (void)E; }
	void ResourcesDeferredUpload() override {}
	void ResourcesDeferredUnload() override {}
	void ResourcesGetMemoryUsage(u32& m_base, u32& c_base, u32& m_lmaps, u32& c_lmaps) override;
	void ResourcesDestroyNecessaryTextures() override {}
	void ResourcesStoreNecessaryTextures() override {}
	void ResourcesDumpMemoryUsage() override {}
	void ResourcesPrefetchCreateTexture(LPCSTR name) override;

	bool HWSupportsShaderYUV2RGB() override { return false; }

	DeviceState GetDeviceState() override;
	BOOL GetForceGPU_REF() override { return m_forceGpuRef; }
	u32 GetCacheStatPolys() override { return 0; }

	void Begin() override;
	void Clear() override;
	void End() override;
	void ClearTarget() override;

	void SetCacheXform(Fmatrix& mView, Fmatrix& mProject) override;
	void SetCacheXform_prev(Fmatrix& mView, Fmatrix& mProject) override;
	void OnAssetsChanged() override {}

	void LowLatencyFrameBegin(u32 frameIndex, u32 frameLimitFps) override;
	void LowLatencySimulationEnd() override {}
	bool IsLowLatencyFrameLimitActive() const override { return false; }

	bool SwitchOutputMonitor(HMONITOR hTargetMon, HWND hWnd, u32 g_screenmode, u32& vidModeW, u32& vidModeH) override;

private:
	void UpdateWindowGeometry(HWND hWnd, u32& dwWidth, u32& dwHeight, bool moveWindow);

	float m_gamma = 1.0f;
	float m_brightness = 1.0f;
	float m_contrast = 1.0f;
	BOOL  m_forceGpuRef = FALSE;
};
