#pragma once

// ============================================================================
// DX12-Ready Per-Viewport Render Context (SRenderViewContext)
// ============================================================================
// Decouples native compute/graphics render passes from global Device.* and
// RImplementation.Target state. Every pass consumes an explicit view snapshot
// and explicit resource view bundle so TargetMain and TargetSVP remain 100%
// isolated and the same pass signatures transfer cleanly to a DX12 backend.

struct SRenderViewContext
{
	Fmatrix mView;
	Fmatrix mInvView;
	Fmatrix mProj;
	Fmatrix mInvProj;
	Fmatrix mViewProj;
	Fmatrix mInvViewProj;
	Fmatrix mPrevViewProj;

	Fvector vCameraPos;
	Fvector vCameraDir;
	Fvector vCameraTop;
	Fvector vCameraRight;

	u32 width = 0;
	u32 height = 0;
	u32 displayWidth = 0;
	u32 displayHeight = 0;

	float fov = 67.5f;
	float aspect = 16.0f / 9.0f;
	float zNear = 0.2f;
	float zFar = 1000.0f;
	Fvector2 jitter = { 0.0f, 0.0f };

	u32 frameIndex = 0;
	u32 viewportId = 0;
	bool isSVP = false;
	bool isMSAA = false;

	// Sun & environment lighting snapshot for the active viewport
	Fvector vSunDirWorld = { 0.0f, -1.0f, 0.0f };
	Fvector vSunDirView = { 0.0f, -1.0f, 0.0f };
	Fvector vSunColor = { 1.0f, 1.0f, 1.0f };
	Fvector vHemiColor = { 0.5f, 0.5f, 0.5f };
	Fvector vAmbientColor = { 0.1f, 0.1f, 0.1f };
	Fvector vFogColor = { 0.5f, 0.5f, 0.5f };
	float fSunIntensity = 0.0f;
	float fRainDensity = 0.0f;
	float fWetness = 0.0f;
	float fWindStrength = 0.0f;
	float fWindDirection = 0.0f;
	float fTimeSec = 0.0f;
	float fDeltaTime = 0.016f;
	bool bSunActive = false;

	static SRenderViewContext CaptureCurrent(
		u32 renderW, u32 renderH,
		u32 dispW, u32 dispH,
		bool svp, bool msaa,
		const Fmatrix& prevViewProj,
		u32 frameIdx)
	{
		SRenderViewContext ctx;
		ctx.width = renderW;
		ctx.height = renderH;
		ctx.displayWidth = dispW > 0 ? dispW : renderW;
		ctx.displayHeight = dispH > 0 ? dispH : renderH;
		ctx.isSVP = svp;
		ctx.isMSAA = msaa;
		ctx.frameIndex = frameIdx;
		ctx.viewportId = Device.m_rt_view.dwViewport;

		ctx.mView = Device.m_rt_view.mView;
		ctx.mProj = Device.m_rt_view.mProject;
		ctx.mViewProj = Device.m_rt_view.mFullTransform;
		ctx.mInvView.invert(ctx.mView);
		if (!D3DXMatrixInverse((D3DXMATRIX*)&ctx.mInvProj, nullptr, (const D3DXMATRIX*)&ctx.mProj))
			ctx.mInvProj = Fidentity;
		if (!D3DXMatrixInverse((D3DXMATRIX*)&ctx.mInvViewProj, nullptr, (const D3DXMATRIX*)&ctx.mViewProj))
			ctx.mInvViewProj = Fidentity;
		ctx.mPrevViewProj = prevViewProj;

		ctx.vCameraPos = Device.m_rt_view.vCameraPosition;
		ctx.vCameraDir = Device.m_rt_view.vCameraDirection;
		ctx.vCameraTop = Device.m_rt_view.vCameraTop;
		ctx.vCameraRight = Device.m_rt_view.vCameraRight;

		ctx.fov = Device.m_rt_view.fFOV;
		ctx.aspect = Device.m_rt_view.fASPECT;
		ctx.zNear = VIEWPORT_NEAR;
		ctx.zFar = Device.m_rt_env.far_plane;
		ctx.fTimeSec = Device.m_rt_view.fTimeGlobal;
		ctx.fDeltaTime = Device.m_rt_view.fTimeDelta;

		ctx.vSunColor = Device.m_rt_env.sun_color;
		ctx.vHemiColor.set(Device.m_rt_env.hemi_color.x, Device.m_rt_env.hemi_color.y, Device.m_rt_env.hemi_color.z);
		ctx.vAmbientColor = Device.m_rt_env.ambient;
		ctx.vFogColor = Device.m_rt_env.fog_color;
		ctx.fRainDensity = Device.m_rt_env.rain_density;
		ctx.fWetness = Device.m_rt_env.wetness_factor;
		ctx.fWindStrength = Device.m_rt_env.wind_strength_factor;
		ctx.fWindDirection = Device.m_rt_env.wind_direction;

		Fvector sunDir = Device.m_rt_env.sun_dir;
		if (sunDir.square_magnitude() > 1e-6f)
			sunDir.normalize();
		else
			sunDir.set(0.0f, -1.0f, 0.0f);
		ctx.vSunDirWorld = sunDir;
		ctx.mView.transform_dir(ctx.vSunDirView, sunDir);
		if (ctx.vSunDirView.square_magnitude() > 1e-6f)
			ctx.vSunDirView.normalize();

		ctx.fSunIntensity = std::max(ctx.vSunColor.x, std::max(ctx.vSunColor.y, ctx.vSunColor.z));
		ctx.bSunActive = (ctx.fSunIntensity > 0.002f && ctx.vSunDirWorld.y < 0.05f);
		return ctx;
	}
};
