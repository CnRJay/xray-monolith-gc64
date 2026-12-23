#include "stdafx.h"
#include "r5_native_wind.h"
#include "r5.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrEngine/Environment.h"

extern int   ps_r4_native_graphics;
extern int   ps_r4_native_wind;
extern float ps_r4_native_wind_strength;

void SR5ViewContext::Capture(u32 w, u32 h, bool svp, bool sunEnabled)
{
	width = w;
	height = h;
	isSVP = svp;
	const bool onRT = CRenderThread::IsOnRenderThread();
	frameIndex = onRT ? Device.m_rt_view.dwFrame : Device.dwFrame;
	fDeltaTime = onRT ? Device.m_rt_view.fTimeDelta : Device.fTimeDelta;
	fTimeSec   = onRT ? Device.m_rt_view.fTimeGlobal : Device.fTimeGlobal;

	mView        = onRT ? Device.m_rt_view.mView : Device.mView;
	mInvView     = onRT ? Device.m_rt_view.mInvView : Device.mInvView;
	mProj        = onRT ? Device.m_rt_view.mProject : Device.mProject;
	mViewProj.mul(mProj, mView);
	D3DXMatrixInverse(reinterpret_cast<D3DXMATRIX*>(&mInvViewProj), nullptr, reinterpret_cast<const D3DXMATRIX*>(&mViewProj));

	vCameraPos = onRT ? Device.m_rt_view.vCameraPosition : Device.vCameraPosition;
	vCameraDir = onRT ? Device.m_rt_view.vCameraDirection : Device.vCameraDirection;

	sunActive = false;
	fSunIntensity = 0.0f;
	zNear = _max(VIEWPORT_NEAR, 0.2f);
	vSunDir.set(0.f, -1.f, 0.f);
	vSunDirView.set(0.f, -1.f, 0.f);
	vSunColor.set(0.f, 0.f, 0.f);
	if (sunEnabled)
	{
		if (light* sun = static_cast<light*>(RImplementation.Lights.sun_adapted._get()))
		{
			vSunDir = sun->direction;
			vSunDir.normalize_safe();
			mView.transform_dir(vSunDirView, vSunDir);
			vSunDirView.normalize_safe();
			vSunColor.set(sun->color.r, sun->color.g, sun->color.b);
			fSunIntensity = vSunColor.x * 0.2126f + vSunColor.y * 0.7152f + vSunColor.z * 0.0722f;
			sunActive = fSunIntensity > 1e-3f;
		}
	}

	isUnderground = false;
	if (g_pGamePersistent)
	{
		const CEnvDescriptorMixer& env = *g_pGamePersistent->Environment().CurrentEnv;
		fWindDirection = env.wind_direction;
		fWindStrength  = env.wind_velocity * 0.001f;
		fRainDensity   = env.rain_density;
		fWetness       = clampr(g_pGamePersistent->Environment().wetness_factor, 0.0f, 1.0f);
		vHemiColor.set(env.hemi_color.x, env.hemi_color.y, env.hemi_color.z);
		vAmbientColor.set(env.ambient.x, env.ambient.y, env.ambient.z);
		vFogColor.set(env.fog_color.x, env.fog_color.y, env.fog_color.z);
		fFogNear = env.fog_near;
		fFogFar  = _max(env.fog_far, 20.0f);
		isUnderground = (vHemiColor.x + vHemiColor.y + vHemiColor.z < 0.02f) && (fRainDensity < 0.001f);
	}
}

void CNativeWindField::Destroy()
{
	m_fieldTex[0].Destroy();
	m_fieldTex[1].Destroy();
	m_csWind.reset();
	m_attempted = false;
	m_ready = false;
	m_curIdx = 0;
	for (auto& s : m_shocks)
		s.active = false;
}

void CNativeWindField::PushShockwave(const Fvector& worldPos, float maxRadius, float strength)
{
	std::lock_guard<std::mutex> lock(m_shockMtx);
	for (auto& s : m_shocks)
	{
		if (!s.active)
		{
			s.posXZ.set(worldPos.x, worldPos.z);
			s.radius = 0.5f;
			s.maxRadius = std::max(maxRadius, 3.0f);
			s.strength = clampr(strength, 0.1f, 3.0f);
			s.active = true;
			return;
		}
	}
	m_shocks[0].posXZ.set(worldPos.x, worldPos.z);
	m_shocks[0].radius = 0.5f;
	m_shocks[0].maxRadius = std::max(maxRadius, 3.0f);
	m_shocks[0].strength = clampr(strength, 0.1f, 3.0f);
	m_shocks[0].active = true;
}

bool CNativeWindField::EnsureResources()
{
	if (m_ready)
		return true;
	if (m_attempted)
		return false;
	m_attempted = true;

	m_csWind = xrDX12::NativePass::CompileShader("native_wind_field.cs", xrDX12::EShaderStage::Compute);
	if (!m_csWind)
		return false;

	if (!m_fieldTex[0].Create("r5_wind_0", FIELD_RES, FIELD_RES, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_fieldTex[1].Create("r5_wind_1", FIELD_RES, FIELD_RES, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
		return false;

	auto* cmd = xrDX12::CDx12Device::Instance().GetCommandList();
	if (cmd)
	{
		m_fieldTex[0].ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
		m_fieldTex[1].ClearUavFloat(cmd, 0.f, 0.f, 0.f, 0.f);
	}

	m_ready = true;
	Msg("* [DX12 NativeWind] 256x256 GPU Wind-Field initialized.");
	return true;
}

void CNativeWindField::Update(const SR5ViewContext& vc, bool allowAsyncCompute, ID3D12GraphicsCommandList* overrideCmdList)
{
	if (!ps_r4_native_graphics || !ps_r4_native_wind || ps_r4_native_wind_strength <= 0.001f || vc.isSVP)
		return;
	if (!EnsureResources())
		return;

	const float dt = clampr(vc.fDeltaTime, 0.001f, 0.1f);
	const float actorSpeed = vc.vCameraPos.distance_to(m_prevActorPos) / dt;
	m_prevActorPos = vc.vCameraPos;

	const float snapX = floorf(vc.vCameraPos.x * 0.25f) * 4.0f;
	const float snapZ = floorf(vc.vCameraPos.z * 0.25f) * 4.0f;
	m_originParams.set(snapX, snapZ, FIELD_WORLD_SIZE, 1.0f / float(FIELD_RES));

	SWindCB cb{};
	cb.vFieldOrigin = m_originParams;
	const float wDir = vc.fWindDirection;
	const float wSpd = clampr(vc.fWindStrength * 0.85f + vc.fRainDensity * 0.65f, 0.15f, 2.0f);
	cb.vWindGlobal.set(_sin(wDir), _cos(wDir), wSpd, vc.fTimeSec);
	cb.vActorPos.set(vc.vCameraPos.x, vc.vCameraPos.y, vc.vCameraPos.z, clampr(actorSpeed, 0.0f, 15.0f));

	u32 activeShocks = 0;
	float nearbyShockBoost = 0.0f;
	{
		std::lock_guard<std::mutex> lock(m_shockMtx);
		for (auto& s : m_shocks)
		{
			if (!s.active) continue;
			s.radius += dt * 18.0f;
			s.strength *= expf(-dt * 2.2f);
			if (s.radius > s.maxRadius || s.strength < 0.02f)
			{
				s.active = false;
				continue;
			}
			const float dx = s.posXZ.x - vc.vCameraPos.x;
			const float dz = s.posXZ.y - vc.vCameraPos.z;
			const float dist = sqrtf(dx * dx + dz * dz);
			if (dist < 48.0f)
				nearbyShockBoost += s.strength * (1.0f - dist / 48.0f);
			cb.vShockwaves[activeShocks++].set(s.posXZ.x, s.posXZ.y, s.radius, s.strength);
		}
	}
	cb.vParams.set(dt, ps_r4_native_wind_strength, vc.fRainDensity, float(activeShocks));

	// Smooth time-only atmospheric gust wave (never couple to camera position so foliage MVs stay exact)
	const float gustWave = 0.92f
		+ 0.12f * sinf(vc.fTimeSec * 0.35f)
		+ 0.06f * sinf(vc.fTimeSec * 0.77f);
	const float liveGust = clampr(gustWave * ps_r4_native_wind_strength + nearbyShockBoost * 0.45f, 0.65f, 2.25f);
	m_liveGustFactor.store(liveGust, std::memory_order_relaxed);

	const u32 prevIdx = m_curIdx;
	const u32 nextIdx = 1u - m_curIdx;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* execCmd = overrideCmdList;
	bool openedAsync = false;
	if (!execCmd && allowAsyncCompute && dev.IsAsyncComputeAvailable() && !dev.HasPendingAsyncCompute())
	{
		ID3D12GraphicsCommandList* directCmd = dev.GetCommandList();
		if (directCmd)
		{
			m_fieldTex[prevIdx].TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
			m_fieldTex[nextIdx].TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
			execCmd = dev.BeginAsyncComputeFromDirect();
			openedAsync = (execCmd != nullptr);
		}
	}

	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));
	const xrDX12::NativePass::SSrvBind srvs[1] = { xrDX12::NativePass::SSrvBind::FromTex2D(m_fieldTex[prevIdx]) };
	const xrDX12::NativePass::SUavBind uavs[1] = { xrDX12::NativePass::SUavBind::FromTex2D(m_fieldTex[nextIdx]) };
	{
		PIX_CONTEXT(execCmd ? execCmd : dev.GetCommandList(), execCmd ? ::Optick::GPU_QUEUE_COMPUTE : ::Optick::GPU_QUEUE_GRAPHICS);
		PIX_EVENT(NATIVE_WIND_FIELD);
		xrDX12::NativePass::DispatchCS(m_csWind.get(), cbSlice, {}, srvs, 1, uavs, 1, nullptr, 0, FIELD_RES / 8, FIELD_RES / 8, 1, execCmd);
	}

	if (openedAsync)
	{
		m_fieldTex[prevIdx].TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		m_fieldTex[nextIdx].TransitionTo(execCmd, D3D12_RESOURCE_STATE_COMMON);
		dev.EndAsyncCompute();
	}

	m_curIdx = nextIdx;
}
