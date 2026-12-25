#include "stdafx.h"
#include "r4_native_wind.h"
#include "r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"
#include <d3dcompiler.h>

extern int ps_r4_native_graphics;
extern int ps_r4_native_wind;
extern float ps_r4_native_wind_strength;

namespace
{
	template <typename T>
	void SafeReleaseWind(T*& ptr)
	{
		if (ptr)
		{
			ptr->Release();
			ptr = nullptr;
		}
	}
}

CNativeWindField::CNativeWindField()
{
}

CNativeWindField::~CNativeWindField()
{
	Destroy();
}

void CNativeWindField::Destroy()
{
	for (int i = 0; i < 2; ++i)
	{
		SafeReleaseWind(m_fieldUav[i]);
		SafeReleaseWind(m_fieldSrv[i]);
		SafeReleaseWind(m_fieldTex[i]);
	}
	SafeReleaseWind(m_csWind);
	SafeReleaseWind(m_cb);
	m_attempted = false;
	m_ready = false;
	m_enabled = false;
	m_hasPrevSnap = false;
	m_curIdx = 0;
	for (auto& s : m_shocks)
		s.active = false;
}

void CNativeWindField::ResetHistory()
{
	m_hasPrevSnap = false;
	if (HW.pContext)
	{
		const FLOAT zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		for (int i = 0; i < 2; ++i)
			if (m_fieldUav[i])
				HW.pContext->ClearUnorderedAccessViewFloat(m_fieldUav[i], zero);
	}
	std::lock_guard<std::mutex> lock(m_shockMtx);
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
	// Replace oldest/weakest shockwave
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
	if (m_attempted || !HW.pDevice)
		return false;
	m_attempted = true;

	ID3DBlob* blob = nullptr;
	if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
		"r3\\native_wind_field.cs", "main", "cs_5_0", nullptr, CDX11ShaderCache::kNativeFastFlags, &blob, "NativeWind"))
	{
		return false;
	}
	HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &m_csWind);
	SafeReleaseWind(blob);
	if (!m_csWind)
		return false;

	D3D11_BUFFER_DESC cbd = {};
	cbd.ByteWidth = (sizeof(SWindCB) + 15) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)))
		return false;

	for (int i = 0; i < 2; ++i)
	{
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = FIELD_RES;
		td.Height = FIELD_RES;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_fieldTex[i])))
			return false;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_fieldTex[i], nullptr, &m_fieldSrv[i])))
			return false;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_fieldTex[i], nullptr, &m_fieldUav[i])))
			return false;
		if (HW.pContext)
		{
			const FLOAT zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			HW.pContext->ClearUnorderedAccessViewFloat(m_fieldUav[i], zero);
		}
	}

	m_ready = true;
	m_hasPrevSnap = false;
	Msg("* [NativeWind] DX11 Compute 256x256 GPU Wind-Field initialized.");
	return true;
}

void CNativeWindField::Update(CRenderGraph& rg)
{
	if (!ps_r4_native_graphics || !ps_r4_native_wind || ps_r4_native_wind_strength <= 0.001f)
	{
		if (m_enabled)
		{
			ResetHistory();
			m_liveGustFactor.store(1.0f, std::memory_order_relaxed);
			m_enabled = false;
		}
		return;
	}
	if (!EnsureResources())
		return;
	m_enabled = true;

	const SRenderViewContext& vc = rg.GetViewContext();
	if (vc.isSVP)
		return;

	const float dt = clampr(vc.fDeltaTime, 0.001f, 0.1f);
	const float actorSpeed = vc.vCameraPos.distance_to(m_prevActorPos) / dt;
	m_prevActorPos = vc.vCameraPos;

	// Snap field origin to 4-meter grid cells to avoid shimmering as player walks
	const float snapX = floorf(vc.vCameraPos.x * 0.25f) * 4.0f;
	const float snapZ = floorf(vc.vCameraPos.z * 0.25f) * 4.0f;
	if (m_hasPrevSnap && (snapX != m_prevSnapX || snapZ != m_prevSnapZ) && HW.pContext)
	{
		// Reproject previous wind/shockwave history by the exact integer texel shift across 4m snaps
		// worldXZ = origin + (uv - 0.5) * FIELD_WORLD_SIZE, so cellSize = FIELD_WORLD_SIZE / FIELD_RES (0.5m)
		constexpr float invCellSize = float(FIELD_RES) / FIELD_WORLD_SIZE;
		const int shiftX = iFloor((snapX - m_prevSnapX) * invCellSize + (snapX >= m_prevSnapX ? 0.5f : -0.5f));
		const int shiftZ = iFloor((snapZ - m_prevSnapZ) * invCellSize + (snapZ >= m_prevSnapZ ? 0.5f : -0.5f));
		const u32 shiftedIdx = 1u - m_curIdx;
		const FLOAT zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		HW.pContext->ClearUnorderedAccessViewFloat(m_fieldUav[shiftedIdx], zero);
		const int res = int(FIELD_RES);
		if (abs(shiftX) < res && abs(shiftZ) < res)
		{
			D3D11_BOX srcBox{};
			srcBox.left   = u32(shiftX > 0 ? shiftX : 0);
			srcBox.top    = u32(shiftZ > 0 ? shiftZ : 0);
			srcBox.front  = 0;
			srcBox.right  = u32(shiftX > 0 ? res : (res + shiftX));
			srcBox.bottom = u32(shiftZ > 0 ? res : (res + shiftZ));
			srcBox.back   = 1;
			const UINT dstX = UINT(shiftX < 0 ? -shiftX : 0);
			const UINT dstY = UINT(shiftZ < 0 ? -shiftZ : 0);
			HW.pContext->CopySubresourceRegion(m_fieldTex[shiftedIdx], 0, dstX, dstY, 0, m_fieldTex[m_curIdx], 0, &srcBox);
		}
		m_curIdx = shiftedIdx;
	}
	m_prevSnapX = snapX;
	m_prevSnapZ = snapZ;
	m_hasPrevSnap = true;
	m_originParams.set(snapX, snapZ, FIELD_WORLD_SIZE, 1.0f / float(FIELD_RES));

	SWindCB cb = {};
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
			if (!s.active)
				continue;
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

	// Smooth time-only atmospheric gust wave for foliage shaders (cl_wind_params).
	// Never couple to camera position: foliage shaders use the single live wind_params.y for both
	// current and previous frame positions, so camera-coupled gusts break tree motion vectors.
	const float gustWave = 0.92f
		+ 0.12f * sinf(vc.fTimeSec * 0.35f)
		+ 0.06f * sinf(vc.fTimeSec * 0.77f);
	const float liveGust = clampr(gustWave * ps_r4_native_wind_strength + nearbyShockBoost * 0.45f, 0.65f, 2.25f);
	m_liveGustFactor.store(liveGust, std::memory_order_relaxed);

	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (SUCCEEDED(HW.pContext->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		CopyMemory(mapped.pData, &cb, sizeof(cb));
		HW.pContext->Unmap(m_cb, 0);
	}

	const u32 prevIdx = m_curIdx;
	const u32 nextIdx = 1u - m_curIdx;

	PIX_EVENT(NATIVE_WIND_FIELD);
	rg.Pass("NativeWindField")
		.ReadSRV(m_fieldSrv[prevIdx])
		.WriteUAV(m_fieldUav[nextIdx])
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			ctx->CSSetShader(m_csWind, nullptr, 0);
			ctx->CSSetConstantBuffers(0, 1, &m_cb);
			ctx->CSSetShaderResources(0, 1, &m_fieldSrv[prevIdx]);
			ctx->CSSetUnorderedAccessViews(0, 1, &m_fieldUav[nextIdx], nullptr);
			ctx->Dispatch(FIELD_RES / 8, FIELD_RES / 8, 1);
		});

	m_curIdx = nextIdx;
}
