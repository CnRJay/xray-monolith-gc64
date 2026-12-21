#pragma once

#include "r5_native_common.h"
#include <atomic>
#include <mutex>

// ============================================================================
// GPU World-Anchored Wind-Field & Interactive Grass Simulation (CNativeWindField)
// ============================================================================
class CNativeWindField
{
public:
	static constexpr u32 FIELD_RES = 256;
	static constexpr float FIELD_WORLD_SIZE = 128.0f;
	static constexpr u32 MAX_SHOCKWAVES = 4;

	CNativeWindField() = default;
	~CNativeWindField() { Destroy(); }

	void Destroy();
	void PushShockwave(const Fvector& worldPos, float maxRadius, float strength);
	void Update(const SR5ViewContext& vc, bool allowAsyncCompute = false, ID3D12GraphicsCommandList* overrideCmdList = nullptr);

	// Hands both field textures over between queues
	void TransitionToCommon(ID3D12GraphicsCommandList* cmd)
	{
		m_fieldTex[0].TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
		m_fieldTex[1].TransitionTo(cmd, D3D12_RESOURCE_STATE_COMMON);
	}

	xrDX12::NativePass::SSrvBind GetWindFieldSrvBind()
	{
		return IsReady() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_fieldTex[m_curIdx]) : xrDX12::NativePass::SSrvBind::Null();
	}
	Fvector4 GetFieldOriginParams() const { return m_originParams; }
	float GetLiveGustFactor() const { return m_liveGustFactor.load(std::memory_order_relaxed); }
	bool IsReady() const { return m_ready && m_fieldTex[m_curIdx].IsValid(); }

private:
	struct SShockwave
	{
		Fvector2 posXZ{ 0.f, 0.f };
		float radius = 0.0f;
		float maxRadius = 12.0f;
		float strength = 0.0f;
		bool active = false;
	};

	struct SWindCB
	{
		Fvector4 vFieldOrigin;
		Fvector4 vWindGlobal;
		Fvector4 vActorPos;
		Fvector4 vParams;
		Fvector4 vShockwaves[MAX_SHOCKWAVES];
	};

	bool EnsureResources();

	bool m_attempted = false;
	bool m_ready = false;
	u32  m_curIdx = 0;
	Fvector  m_prevActorPos{ 0.f, 0.f, 0.f };
	Fvector4 m_originParams{ 0.f, 0.f, FIELD_WORLD_SIZE, 1.0f / float(FIELD_RES) };
	std::atomic<float> m_liveGustFactor{ 1.0f };
	std::mutex m_shockMtx;
	SShockwave m_shocks[MAX_SHOCKWAVES];

	std::unique_ptr<xrDX12::CDx12ShaderModule> m_csWind;
	xrDX12::CDx12NativeTexture2D m_fieldTex[2];
};
