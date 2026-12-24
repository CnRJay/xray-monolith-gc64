#pragma once

// ============================================================================
// xrRenderPC_R5 — Shared View/Environment Context for Native DX12 Passes
// ============================================================================

#include "../xrRenderDX12/dx12_native_rhi.h"

struct SR5ViewContext
{
	Fmatrix mView = Fidentity;
	Fmatrix mInvView = Fidentity;
	Fmatrix mProj = Fidentity;
	Fmatrix mViewProj = Fidentity;
	Fmatrix mInvViewProj = Fidentity;

	Fvector vCameraPos{ 0.f, 0.f, 0.f };
	Fvector vCameraDir{ 0.f, 0.f, 1.f };
	Fvector vSunDir{ 0.f, -1.f, 0.f };      // World-space light travel direction (sun -> scene)
	Fvector vSunDirView{ 0.f, -1.f, 0.f };  // View-space light travel direction (sun -> scene)
	Fvector vSunColor{ 0.f, 0.f, 0.f };
	Fvector vHemiColor{ 0.3f, 0.3f, 0.3f };
	Fvector vAmbientColor{ 0.1f, 0.1f, 0.1f };
	Fvector vFogColor{ 0.5f, 0.5f, 0.5f };

	float fSunIntensity = 0.0f;
	float zNear = 0.2f;
	float fDeltaTime = 0.016f;
	float fTimeSec = 0.0f;
	float fWindDirection = 0.0f;
	float fWindStrength = 0.25f;
	float fRainDensity = 0.0f;
	float fWetness = 0.0f;
	float fFogNear = 10.0f;
	float fFogFar = 250.0f;

	u32  width = 0;
	u32  height = 0;
	u32  frameIndex = 0;
	bool isSVP = false;
	bool isUnderground = false;
	bool sunActive = false;

	void Capture(u32 w, u32 h, bool svp, bool sunEnabled);
};
