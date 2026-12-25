#pragma once

#include "r4_render_graph.h"
#include <atomic>
#include <mutex>

// ============================================================================
// GPU World-Anchored Wind-Field & Interactive Grass Simulation (CNativeWindField)
// ============================================================================
// Simulates a 256x256 world-anchored 2D wind velocity & shockwave bend field
// (128m x 128m around the camera) in a single compute pass (< 0.04 ms).
// Drives rolling gust waves across grass & trees + grenade/anomaly blast rings.

class CNativeWindField
{
public:
	static constexpr u32 FIELD_RES = 256;
	static constexpr float FIELD_WORLD_SIZE = 128.0f;
	static constexpr u32 MAX_SHOCKWAVES = 4;

	CNativeWindField();
	~CNativeWindField();

	void Destroy();
	void ResetHistory();

	// Push an expanding shockwave ring (explosions / anomalies) in world space
	void PushShockwave(const Fvector& worldPos, float maxRadius, float strength);

	// Step the 256x256 GPU wind-field simulation once per main frame
	void Update(CRenderGraph& rg);

	ID3D11ShaderResourceView* GetWindFieldSrv() const { return m_fieldSrv[m_curIdx]; }
	Fvector4 GetFieldOriginParams() const { return m_originParams; }
	float GetLiveGustFactor() const { return m_liveGustFactor.load(std::memory_order_relaxed); }
	bool IsReady() const { return m_ready && m_enabled && m_fieldSrv[m_curIdx] != nullptr; }

private:
	struct SShockwave
	{
		Fvector2 posXZ;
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
	bool m_enabled = false;
	bool m_hasPrevSnap = false;
	u32 m_curIdx = 0;
	float m_prevSnapX = 0.0f;
	float m_prevSnapZ = 0.0f;
	Fvector m_prevActorPos = { 0, 0, 0 };
	Fvector4 m_originParams = { 0, 0, FIELD_WORLD_SIZE, 1.0f / float(FIELD_RES) };
	std::atomic<float> m_liveGustFactor{ 1.0f };
	std::mutex m_shockMtx;
	SShockwave m_shocks[MAX_SHOCKWAVES];

	ID3D11Buffer* m_cb = nullptr;
	ID3D11ComputeShader* m_csWind = nullptr;
	ID3D11Texture2D* m_fieldTex[2]{};
	ID3D11ShaderResourceView* m_fieldSrv[2]{};
	ID3D11UnorderedAccessView* m_fieldUav[2]{};
};
