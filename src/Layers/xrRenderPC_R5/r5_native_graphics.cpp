#include "stdafx.h"
#include "r5_native_graphics.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../xrRender/light.h"
#include "../xrRender/FVisual.h"
#include "../xrRender/FProgressive.h"
#include "../xrRender/xrRender_console.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using namespace xrDX12;
using namespace xrDX12::NativePass;

extern void GetUpscalerHalton16Px(u32 frameIndex, float& outJx, float& outJy);

namespace
{
	u32 s_r5WaterWavesFrame = u32(-1);

	// Deterministic 32x32 toroidal Void-and-Cluster blue-noise tile generator (~1-2 ms at init)
	void GenerateBlueNoiseTile32(std::vector<float>& outTile, u32 seed)
	{
		constexpr int N = 32;
		constexpr int NN = N * N;
		outTile.assign(NN, 0.0f);

		float gaussLut[N][N];
		constexpr float invTwoSigmaSq = 1.0f / (2.0f * 1.9f * 1.9f);
		for (int dy = 0; dy < N; ++dy)
		{
			const int wdy = (dy <= N / 2) ? dy : (N - dy);
			for (int dx = 0; dx < N; ++dx)
			{
				const int wdx = (dx <= N / 2) ? dx : (N - dx);
				gaussLut[dy][dx] = std::exp(-float(wdx * wdx + wdy * wdy) * invTwoSigmaSq);
			}
		}

		u32 rng = seed ? seed : 0x9E3779B9u;
		auto nextRand = [&rng]() -> u32
		{
			rng ^= rng << 13;
			rng ^= rng >> 17;
			rng ^= rng << 5;
			return rng;
		};

		std::vector<u8> binary(NN, 0);
		std::vector<float> energy(NN, 0.0f);
		auto addPoint = [&](int px, int py, float sign)
		{
			for (int y = 0; y < N; ++y)
			{
				const int dy = (y - py) & (N - 1);
				float* row = &energy[y * N];
				const float* grow = gaussLut[dy];
				for (int x = 0; x < N; ++x)
					row[x] += sign * grow[(x - px) & (N - 1)];
			}
		};

		constexpr int initOnes = NN / 10;
		for (int i = 0; i < initOnes; ++i)
		{
			int idx = int(nextRand() & (NN - 1));
			while (binary[idx])
				idx = (idx + 1) & (NN - 1);
			binary[idx] = 1;
			addPoint(idx & (N - 1), idx >> 5, 1.0f);
		}

		for (int iter = 0; iter < 64; ++iter)
		{
			int tightIdx = -1;
			float tightE = -1.0f;
			for (int i = 0; i < NN; ++i)
			{
				if (binary[i] && energy[i] > tightE)
				{
					tightE = energy[i];
					tightIdx = i;
				}
			}
			binary[tightIdx] = 0;
			addPoint(tightIdx & (N - 1), tightIdx >> 5, -1.0f);

			int voidIdx = -1;
			float voidE = 1e30f;
			for (int i = 0; i < NN; ++i)
			{
				if (!binary[i] && energy[i] < voidE)
				{
					voidE = energy[i];
					voidIdx = i;
				}
			}
			binary[voidIdx] = 1;
			addPoint(voidIdx & (N - 1), voidIdx >> 5, 1.0f);

			if (voidIdx == tightIdx)
				break;
		}

		std::vector<int> rank(NN, -1);

		{
			std::vector<u8> b = binary;
			std::vector<float> e = energy;
			for (int r = initOnes - 1; r >= 0; --r)
			{
				int tightIdx = -1;
				float tightE = -1.0f;
				for (int i = 0; i < NN; ++i)
				{
					if (b[i] && e[i] > tightE)
					{
						tightE = e[i];
						tightIdx = i;
					}
				}
				rank[tightIdx] = r;
				b[tightIdx] = 0;
				const int px = tightIdx & (N - 1);
				const int py = tightIdx >> 5;
				for (int y = 0; y < N; ++y)
				{
					const float* grow = gaussLut[(y - py) & (N - 1)];
					float* row = &e[y * N];
					for (int x = 0; x < N; ++x)
						row[x] -= grow[(x - px) & (N - 1)];
				}
			}
		}

		{
			std::vector<u8> b = binary;
			std::vector<float> e = energy;
			for (int r = initOnes; r < NN; ++r)
			{
				int voidIdx = -1;
				float voidE = 1e30f;
				for (int i = 0; i < NN; ++i)
				{
					if (!b[i] && e[i] < voidE)
					{
						voidE = e[i];
						voidIdx = i;
					}
				}
				rank[voidIdx] = r;
				b[voidIdx] = 1;
				const int px = voidIdx & (N - 1);
				const int py = voidIdx >> 5;
				for (int y = 0; y < N; ++y)
				{
					const float* grow = gaussLut[(y - py) & (N - 1)];
					float* row = &e[y * N];
					for (int x = 0; x < N; ++x)
						row[x] += grow[(x - px) & (N - 1)];
				}
			}
		}

		for (int i = 0; i < NN; ++i)
			outTile[i] = (float(rank[i]) + 0.5f) / float(NN);
	}
} // namespace

CNativeGraphics::CNativeGraphics() = default;

CNativeGraphics::~CNativeGraphics()
{
	Destroy();
}

SSrvBind CNativeGraphics::GetHiZSrvBind()
{
	return SSrvBind::FromTex2D(m_hizTex);
}

SSrvBind CNativeGraphics::GetSTBNBlueNoiseSrvBind()
{
	return m_shared ? SSrvBind::FromTex3D(m_shared->stbnTex) : SSrvBind::Null();
}

SSrvBind CNativeGraphics::GetGtaoSrvBind()
{
	return SSrvBind::FromTex2D(m_gtaoResolvedTex[m_gtaoCurrentIdx]);
}

SSrvBind CNativeGraphics::GetContactShadowSrvBind()
{
	return SSrvBind::FromTex2D(m_contactResolvedTex);
}

SSrvBind CNativeGraphics::GetSsgiSrvBind()
{
	return SSrvBind::FromTex2D(m_ssgiResolvedTex[m_ssgiCurrentIdx]);
}

SSrvBind CNativeGraphics::GetSsrSrvBind()
{
	return SSrvBind::FromTex2D(m_ssrResolvedTex[m_ssrCurrentIdx]);
}

SSrvBind CNativeGraphics::GetRainOccSrvBind()
{
	if (m_rainOccRT && m_rainOccRT->pSurface && m_rainOccRT->pSurface->renderTarget)
		return SSrvBind::FromRT(m_rainOccRT->pSurface->renderTarget);
	return SSrvBind::Null();
}

SSrvBind CNativeGraphics::GetCloudShadowSrvBind()
{
	return SSrvBind::FromTex2D(m_cloudShadowTex);
}

void CNativeGraphics::ReleaseSizeResources()
{
	m_hizTex.Destroy();
	m_gtaoRawTex.Destroy();
	for (int i = 0; i < 2; ++i) m_gtaoResolvedTex[i].Destroy();
	m_contactRawTex.Destroy();
	m_contactResolvedTex.Destroy();
	m_ssgiRawTex.Destroy();
	m_ssgiPingTex.Destroy();
	for (int i = 0; i < 2; ++i) m_ssgiResolvedTex[i].Destroy();
	m_ssrRawTex.Destroy();
	m_ssrMetaTex.Destroy();
	for (int i = 0; i < 2; ++i) m_ssrResolvedTex[i].Destroy();
	m_wetNormTex.Destroy();
	m_wetColorTex.Destroy();
	for (int i = 0; i < 2; ++i) m_taaHistoryTex[i].Destroy();
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		m_bloomDownTex[m].Destroy();
		m_bloomW[m] = 0;
		m_bloomH[m] = 0;
	}
	for (u32 m = 0; m < BLOOM_MIPS - 1; ++m)
		m_bloomUpTex[m].Destroy();
	m_cloudRawTex.Destroy();
	for (int i = 0; i < 2; ++i) m_cloudResolvedTex[i].Destroy();
	m_waterSceneTex.Destroy();

	m_width = 0;
	m_height = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_hizMipCount = 0;
	m_prevViewProjValid = false;
	m_historyValid = false;
	m_ssgiHistoryValid = false;
	m_ssrHistoryValid = false;
	m_taaHistoryValid = false;
	m_cloudHistoryValid = false;
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_ssgiBuiltThisFrame = false;
	m_ssrBuiltThisFrame = false;
	m_wetnessBuiltThisFrame = false;
	m_cloudsBuiltThisFrame = false;
	m_cloudShadowBuiltThisFrame = false;
}

void CNativeGraphics::Destroy()
{
	ReleaseSizeResources();

	m_cloudShadowTex.Destroy();
	m_histBuf.Destroy();
	m_exposureOutTex.Destroy();
	m_rainOccRT.destroy();
	m_rainOccValid = false;

	m_shared.reset();
	s_r5WaterWavesFrame = u32(-1);

	m_shadersReady = false;
	m_initAttempted = false;
}

bool CNativeGraphics::EnsureSTBN(SSharedState& st)
{
	if (st.stbnTex.IsValid())
		return true;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	constexpr u32 N = 32;
	constexpr u32 SLICES = 64;

	std::vector<float> baseTiles[4];
	static const u32 kSeeds[4] = { 0x13579BDFu, 0x2468ACE0u, 0xA5A55A5Au, 0xCAFEBABEu };
	for (int c = 0; c < 4; ++c)
		GenerateBlueNoiseTile32(baseTiles[c], kSeeds[c]);

	static const float kTemporalStep[4] = {
		0.61803398875f,
		0.75487766625f,
		0.56984029099f,
		0.38196601125f
	};

	std::vector<u8> volData(N * N * SLICES * 4);
	for (u32 z = 0; z < SLICES; ++z)
	{
		for (u32 y = 0; y < N; ++y)
		{
			for (u32 x = 0; x < N; ++x)
			{
				const u32 tileIdx = y * N + x;
				const u32 dstIdx = ((z * N + y) * N + x) * 4;
				for (int c = 0; c < 4; ++c)
				{
					float v = baseTiles[c][tileIdx] + float(z) * kTemporalStep[c];
					v -= std::floor(v);
					volData[dstIdx + c] = u8(clampr(int(v * 255.0f + 0.5f), 0, 255));
				}
			}
		}
	}

	if (!st.stbnTex.Create("NativeSTBN3D", N, N, SLICES, DXGI_FORMAT_R8G8B8A8_UNORM, false))
		return false;

	return st.stbnTex.UploadData(dev.GetCommandList(), dev.GetFrameIndex(), volData.data(), N * 4u, N * N * 4u);
}

bool CNativeGraphics::EnsureCloudNoise(SSharedState& st)
{
	if (st.cloudNoiseTex.IsValid())
		return true;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive() || !st.csCloudNoise)
		return false;

	if (!st.cloudNoiseTex.Create("NativeCloudNoise3D", CLOUD_NOISE_RES, CLOUD_NOISE_RES, CLOUD_NOISE_RES,
		DXGI_FORMAT_R8G8_UNORM, true))
		return false;

	SUavBind uavs[1] = { SUavBind::FromTex3D(st.cloudNoiseTex) };
	DispatchCS(st.csCloudNoise.get(), {}, {}, nullptr, 0, uavs, 1, nullptr, 0,
		CLOUD_NOISE_RES / 4u, CLOUD_NOISE_RES / 4u, CLOUD_NOISE_RES / 4u);
	return true;
}

bool CNativeGraphics::EnsureCloudShadow()
{
	if (m_cloudShadowTex.IsValid())
		return true;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	if (!m_cloudShadowTex.Create("NativeCloudShadow", CLOUD_SHADOW_RES, CLOUD_SHADOW_RES, DXGI_FORMAT_R8_UNORM, 1, true, false, false))
		return false;

	m_cloudShadowTex.ClearUavFloat(dev.GetCommandList(), 1.0f, 1.0f, 1.0f, 1.0f);
	return true;
}

bool CNativeGraphics::EnsureExposureResources()
{
	if (m_histBuf.IsValid() && m_exposureOutTex.IsValid())
		return true;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	if (!m_histBuf.IsValid())
	{
		if (!m_histBuf.CreateRaw("NativeExposureHist", 256u * sizeof(u32), true))
			return false;
		m_histBuf.ClearUavUint(dev.GetCommandList(), 0u);
	}

	if (!m_exposureOutTex.IsValid())
	{
		if (!m_exposureOutTex.Create("NativeExposureOut", 1u, 1u, DXGI_FORMAT_R32_FLOAT, 1, true, false, false))
			return false;
		m_exposureOutTex.ClearUavFloat(dev.GetCommandList(), 1.0f, 1.0f, 1.0f, 1.0f);
	}

	return true;
}

bool CNativeGraphics::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_initAttempted)
		return false;
	if (!CDx12Device::Instance().IsFrameActive())
		return false;

	m_initAttempted = true;

	// Zero-stutter fast path for TargetSVP: share all compiled shaders, STBN, 3D cloud noise, and water waves from TargetMain
	if (RImplementation.TargetMain && RImplementation.TargetMain->m_native_gfx &&
		RImplementation.TargetMain->m_native_gfx != this &&
		RImplementation.TargetMain->m_native_gfx->m_shadersReady &&
		RImplementation.TargetMain->m_native_gfx->m_shared)
	{
		m_shared = RImplementation.TargetMain->m_native_gfx->m_shared;
		if (!EnsureCloudShadow() || !EnsureExposureResources())
		{
			Destroy();
			m_initAttempted = true;
			return false;
		}
		m_shadersReady = true;
		return true;
	}

	auto st = std::make_shared<SSharedState>();

	st->csHiZBuild        = CompileShader("native_hiz_build.cs", EShaderStage::Compute);
	st->csHiZReduce       = CompileShader("native_hiz_reduce.cs", EShaderStage::Compute);
	st->csGtao            = CompileShader("native_gtao.cs", EShaderStage::Compute);
	st->csGtaoDenoise     = CompileShader("native_gtao_denoise.cs", EShaderStage::Compute);
	st->csContact         = CompileShader("native_contact_shadows.cs", EShaderStage::Compute);
	st->csContactDenoise  = CompileShader("native_contact_shadows_denoise.cs", EShaderStage::Compute);
	st->csSsgi            = CompileShader("native_ssgi.cs", EShaderStage::Compute);
	st->csSsgiTemporal    = CompileShader("native_ssgi_temporal.cs", EShaderStage::Compute);
	st->csSsgiAtrous      = CompileShader("native_ssgi_atrous.cs", EShaderStage::Compute);
	st->csSsrTrace        = CompileShader("native_ssr_trace.cs", EShaderStage::Compute);
	st->csSsrResolve      = CompileShader("native_ssr_resolve.cs", EShaderStage::Compute);
	st->csWetness         = CompileShader("native_wetness.cs", EShaderStage::Compute);
	st->csTaa             = CompileShader("native_taa.cs", EShaderStage::Compute);
	st->csBloomDown       = CompileShader("native_bloom_down.cs", EShaderStage::Compute);
	st->csBloomUp         = CompileShader("native_bloom_up.cs", EShaderStage::Compute);
	st->csCloudNoise      = CompileShader("native_cloud_noise.cs", EShaderStage::Compute);
	st->csClouds          = CompileShader("native_clouds.cs", EShaderStage::Compute);
	st->csCloudsTemporal  = CompileShader("native_clouds_temporal.cs", EShaderStage::Compute);
	st->csCloudShadow     = CompileShader("native_cloud_shadow.cs", EShaderStage::Compute);
	st->csHistBuild       = CompileShader("native_histogram_build.cs", EShaderStage::Compute);
	st->csHistAdapt       = CompileShader("native_histogram_adapt.cs", EShaderStage::Compute);
	st->csWaterWaves      = CompileShader("native_water_waves.cs", EShaderStage::Compute);

	st->vsApply           = CompileShader("native_apply.vs", EShaderStage::Vertex);
	st->vsWater           = CompileShader("native_water.vs", EShaderStage::Vertex);
	const SShaderMacroDef waterPosMacro[1] = { { "WATER_POS_ONLY", "1" } };
	st->vsWaterPosOnly    = CompileShader("native_water.vs", EShaderStage::Vertex, waterPosMacro, 1);

	st->psApply           = CompileShader("native_apply.ps", EShaderStage::Pixel);
	st->psSsgiApply       = CompileShader("native_ssgi_apply.ps", EShaderStage::Pixel);
	st->psSsrApply        = CompileShader("native_ssr_apply.ps", EShaderStage::Pixel);
	st->psWetnessApply    = CompileShader("native_wetness_apply.ps", EShaderStage::Pixel);
	st->psRcasApply       = CompileShader("native_rcas_apply.ps", EShaderStage::Pixel);
	st->psBloomExport     = CompileShader("native_bloom_export.ps", EShaderStage::Pixel);
	st->psSkyApply        = CompileShader("native_sky_apply.ps", EShaderStage::Pixel);
	st->psCloudShadowApply= CompileShader("native_cloud_shadow_apply.ps", EShaderStage::Pixel);
	st->psExposureExport  = CompileShader("native_exposure_export.ps", EShaderStage::Pixel);
	st->psAgxApply        = CompileShader("native_agx_apply.ps", EShaderStage::Pixel);
	st->psWater           = CompileShader("native_water.ps", EShaderStage::Pixel);

	static const char kHudStampPS[] = "float4 main() : SV_Target { return float4(0.0f, 0.0f, 1.0f, 0.0f); }\n";
	st->psHudStamp = CompileShaderFromSource("native_hud_stamp.ps", kHudStampPS, sizeof(kHudStampPS) - 1, EShaderStage::Pixel);

	if (!st->csHiZBuild || !st->csHiZReduce || !st->csGtao || !st->csGtaoDenoise ||
		!st->csContact || !st->csContactDenoise || !st->csSsgi || !st->csSsgiTemporal || !st->csSsgiAtrous ||
		!st->csSsrTrace || !st->csSsrResolve || !st->csWetness || !st->csTaa ||
		!st->csBloomDown || !st->csBloomUp || !st->csCloudNoise || !st->csClouds || !st->csCloudsTemporal ||
		!st->csCloudShadow || !st->csHistBuild || !st->csHistAdapt || !st->csWaterWaves ||
		!st->vsApply || !st->vsWater || !st->vsWaterPosOnly ||
		!st->psApply || !st->psSsgiApply || !st->psSsrApply || !st->psWetnessApply ||
		!st->psRcasApply || !st->psBloomExport || !st->psSkyApply || !st->psCloudShadowApply ||
		!st->psExposureExport || !st->psAgxApply || !st->psWater || !st->psHudStamp)
	{
		Msg("! [DX12 NATIVE_GFX] Failed to compile one or more core native shaders.");
		Destroy();
		m_initAttempted = true;
		return false;
	}

	if (!st->waterWavesTex.Create("NativeWaterWaves", WATER_WAVE_RES, WATER_WAVE_RES, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, false, false))
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	if (!EnsureSTBN(*st) || !EnsureCloudNoise(*st) || !EnsureCloudShadow() || !EnsureExposureResources())
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	m_shared = std::move(st);
	m_shadersReady = true;
	Msg("* [DX12 NATIVE_GFX] Native DX12 Compute Graphics (Hi-Z + STBN + XeGTAO + Contact Shadows + Hi-Z SSGI + GGX SSR + Wetness/Puddles + PBR Water + TAA/RCAS + Karis Bloom + Physical Sky & 3D Clouds + 256-Bin Exposure + AgX) initialized.");
	return true;
}

bool CNativeGraphics::EnsureSizeResources(u32 width, u32 height)
{
	if (width < 16 || height < 16)
		return false;
	if (m_width == width && m_height == height && m_hizTex.IsValid())
		return true;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	ReleaseSizeResources();

	u32 mips = 1;
	u32 maxDim = _max(width, height);
	while (maxDim > 1 && mips < MAX_HIZ_MIPS)
	{
		maxDim >>= 1;
		++mips;
	}

	const u32 halfW = (width + 1u) / 2u;
	const u32 halfH = (height + 1u) / 2u;

	if (!m_hizTex.Create("NativeHiZ", width, height, DXGI_FORMAT_R16G16_FLOAT, mips, true, false, false) ||
		!m_gtaoRawTex.Create("NativeGtaoRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_gtaoResolvedTex[0].Create("NativeGtaoRes0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_gtaoResolvedTex[1].Create("NativeGtaoRes1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_contactRawTex.Create("NativeContactRaw", width, height, DXGI_FORMAT_R8_UNORM, 1, true) ||
		!m_contactResolvedTex.Create("NativeContactRes", width, height, DXGI_FORMAT_R8_UNORM, 1, true) ||
		!m_ssgiRawTex.Create("NativeSsgiRaw", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssgiPingTex.Create("NativeSsgiPing", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssgiResolvedTex[0].Create("NativeSsgiRes0", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssgiResolvedTex[1].Create("NativeSsgiRes1", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssrRawTex.Create("NativeSsrRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssrMetaTex.Create("NativeSsrMeta", width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true) ||
		!m_ssrResolvedTex[0].Create("NativeSsrRes0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssrResolvedTex[1].Create("NativeSsrRes1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_wetNormTex.Create("NativeWetNorm", width, height, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
		!m_wetColorTex.Create("NativeWetColor", width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true) ||
		!m_taaHistoryTex[0].Create("NativeTaaHist0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_taaHistoryTex[1].Create("NativeTaaHist1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_cloudRawTex.Create("NativeCloudRaw", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_cloudResolvedTex[0].Create("NativeCloudRes0", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_cloudResolvedTex[1].Create("NativeCloudRes1", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
	{
		ReleaseSizeResources();
		return false;
	}

	{
		u32 bw = _max(1u, width / 2u);
		u32 bh = _max(1u, height / 2u);
		for (u32 m = 0; m < BLOOM_MIPS; ++m)
		{
			m_bloomW[m] = bw;
			m_bloomH[m] = bh;
			char nm[64];
			xr_sprintf(nm, "NativeBloomDown%u", m);
			if (!m_bloomDownTex[m].Create(nm, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
			{
				ReleaseSizeResources();
				return false;
			}
			if (m < BLOOM_MIPS - 1)
			{
				xr_sprintf(nm, "NativeBloomUp%u", m);
				if (!m_bloomUpTex[m].Create(nm, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
				{
					ReleaseSizeResources();
					return false;
				}
			}
			bw = _max(1u, bw / 2u);
			bh = _max(1u, bh / 2u);
		}
	}

	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	m_gtaoRawTex.ClearUavFloat(cmd, 0.5f, 0.5f, 1.0f, 1.0f);
	m_gtaoResolvedTex[0].ClearUavFloat(cmd, 0.5f, 0.5f, 1.0f, 1.0f);
	m_gtaoResolvedTex[1].ClearUavFloat(cmd, 0.5f, 0.5f, 1.0f, 1.0f);
	m_contactRawTex.ClearUavFloat(cmd, 1.0f, 1.0f, 1.0f, 1.0f);
	m_contactResolvedTex.ClearUavFloat(cmd, 1.0f, 1.0f, 1.0f, 1.0f);
	m_ssgiRawTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssgiPingTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssgiResolvedTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssgiResolvedTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssrRawTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssrMetaTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssrResolvedTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssrResolvedTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_wetNormTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_wetColorTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_taaHistoryTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_taaHistoryTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		m_bloomDownTex[m].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		if (m < BLOOM_MIPS - 1)
			m_bloomUpTex[m].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	m_cloudRawTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 1.0f);
	m_cloudResolvedTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 1.0f);
	m_cloudResolvedTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 1.0f);

	m_width = width;
	m_height = height;
	m_halfWidth = halfW;
	m_halfHeight = halfH;
	m_hizMipCount = mips;
	InvalidateHistory();
	Msg("* [DX12 NATIVE_GFX] Allocated Hi-Z (%ux%u, %u mips), XeGTAO, Contact Shadows, SSGI (%ux%u), GGX SSR, Wetness/Puddles, TAA+RCAS, 6-Mip Karis Bloom, and 3D Volumetric Clouds.",
		width, height, mips, halfW, halfH);
	return true;
}

SCbvSlice CNativeGraphics::UploadFrameCB() const
{
	return UploadCB(&m_cbData, sizeof(m_cbData));
}

void CNativeGraphics::StampHudMask(CDx12RenderTarget* mvRt, ID3DDepthStencilView* depthDsv, u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !mvRt || !depthDsv || width == 0 || height == 0)
		return;
	if (!EnsureShaders() || !m_shared || !m_shared->vsApply || !m_shared->psHudStamp)
		return;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return;

	auto& be = CDx12Backend::Instance();
	CDx12RenderTarget* rts[1] = { mvRt };
	be.SetRenderTargets(1, rts, depthDsv->isSwapchainDepth ? nullptr : depthDsv->ownerRT,
		false, depthDsv->isSwapchainDepth);

	// m_vsApply outputs z_ndc = 0.0 -> MinDepth = 0.02005 (just past rmNear MaxDepth = 0.02).
	// Combined with DepthFunc = GREATER and Stencil (bit 0x01 == 1), stamps exclusively HUD geometry pixels.
	be.SetViewport(0.0f, 0.0f, float(width), float(height), 0.02005f, 1.0f);
	be.SetScissor(0, 0, int(width), int(height));

	be.SetVS(m_shared->vsApply.get());
	be.SetPS(m_shared->psHudStamp.get());
	be.SetGS(nullptr);
	be.SetHS(nullptr);
	be.SetDS(nullptr);
	be.SetInputLayout(nullptr, 0, 0);
	be.SetCullMode(D3D12_CULL_MODE_NONE);
	be.MutableState().rasterizer.DepthClipEnable = TRUE;
	be.SetDepthState(true, false, D3D12_COMPARISON_FUNC_GREATER);
	be.SetStencilState(true, 0x01, D3D12_COMPARISON_FUNC_EQUAL, 0x01, 0x00,
		D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP);

	auto& bd = be.MutableState().blend;
	bd.AlphaToCoverageEnable = FALSE;
	bd.IndependentBlendEnable = FALSE;
	auto& rt0 = bd.RenderTarget[0];
	rt0.BlendEnable = FALSE;
	rt0.LogicOpEnable = FALSE;
	rt0.SrcBlend = D3D12_BLEND_ONE;
	rt0.DestBlend = D3D12_BLEND_ZERO;
	rt0.BlendOp = D3D12_BLEND_OP_ADD;
	rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
	rt0.DestBlendAlpha = D3D12_BLEND_ZERO;
	rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
	rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_BLUE;

	be.Draw(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, 3, 0);

	// Restore default full viewport depth range and RCache dirty state
	be.SetViewport(0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f);
	ResetRCacheAfterNativePass();
}

void CNativeGraphics::BuildHiZPyramid(CDx12RenderTarget* posRt, u32 width, u32 height, bool isSVP)
{
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_ssgiBuiltThisFrame = false;
	m_ssrBuiltThisFrame = false;
	m_wetnessBuiltThisFrame = false;
	m_cloudsBuiltThisFrame = false;
	m_cloudShadowBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !posRt || !posRt->IsValid())
		return;
	if (!EnsureShaders() || !EnsureSizeResources(width, height))
		return;

	auto& dev = CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd)
		return;

	const auto& RV = Device.m_rt_view;
	const bool sunEnabled = ps_r2_ls_flags.test(R2FLAG_SUN) && RImplementation.Lights.sun_adapted != nullptr;
	m_viewCtx.Capture(width, height, isSVP, sunEnabled);

	if (m_prevViewProjValid && m_prevCamPos.distance_to_sqr(RV.vCameraPosition) > 625.0f)
		InvalidateHistory();
	m_prevCamPos = RV.vCameraPosition;

	Fmatrix viewProj;
	viewProj.mul(RV.mProject, RV.mView);

	m_cbData.mView = RV.mView;
	m_cbData.mInvView = RV.mInvView;
	m_cbData.mProj = RV.mProject;
	m_cbData.mPrevViewProj = m_prevViewProjValid ? m_prevViewProj : viewProj;

	m_cbData.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	m_cbData.vProjParams.set(RV.mProject._11, RV.mProject._22, RV.mProject._31, RV.mProject._32);
	m_cbData.vSunDirView.set(0.f, -1.f, 0.f, 0.f);
	m_cbData.vHiZParams.set(float(width), float(height), float(width), float(height));
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);

	// Transition ALL mips of m_hizTex to UAV explicitly so Pass 1 + Pass 2 subresource transitions stay 100% D3D12-valid
	m_hizTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// Pass 1: Extract Mip 0 + LDS downsample Mips 1..4 in one dispatch
	{
		SSrvBind srvs[1] = { SSrvBind::FromRT(posRt) };
		SUavBind uavs[5]{};
		for (u32 m = 0; m < 5u; ++m)
			uavs[m].uav = m_hizTex.GetMipUav(m);
		// Pass res=m_hizTex on uavs[0] only (with statePtr=nullptr) so DispatchCS emits a single UAV barrier without whole-resource transition
		uavs[0].res = m_hizTex.GetResource();

		DispatchCS(m_shared->csHiZBuild.get(), UploadFrameCB(), {}, srvs, 1, uavs, 5, nullptr, 0,
			(width + 15u) / 16u, (height + 15u) / 16u, 1u);
	}

	// Pass 2: Finish remaining tail mips (5..N-1) down to 1x1 with per-subresource transitions
	if (m_hizMipCount > 5)
	{
		for (u32 m = 5; m < m_hizMipCount; ++m)
		{
			const u32 srcW = _max(width >> (m - 1), 1u);
			const u32 srcH = _max(height >> (m - 1), 1u);
			const u32 dstW = _max(width >> m, 1u);
			const u32 dstH = _max(height >> m, 1u);

			m_hizTex.TransitionSubresource(cmd, m - 1,
				D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

			m_cbData.vHiZParams.set(float(srcW), float(srcH), float(dstW), float(dstH));

			SSrvBind srvs[1] = { SSrvBind::FromSrvOnly(m_hizTex.GetMipSrv(m - 1)) };
			SUavBind uavs[1]{};
			uavs[0].uav = m_hizTex.GetMipUav(m);
			uavs[0].res = m_hizTex.GetResource();

			DispatchCS(m_shared->csHiZReduce.get(), UploadFrameCB(), {}, srvs, 1, uavs, 1, nullptr, 0,
				(dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);
		}

		// Bring remaining UAV subresources (0..3 and N-1) to unified SRV state so m_hizTex state is uniform
		D3D12_RESOURCE_BARRIER barriers[5]{};
		const D3D12_RESOURCE_STATES srvAll = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		for (u32 i = 0; i < 4u; ++i)
		{
			barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			barriers[i].Transition.pResource = m_hizTex.GetResource();
			barriers[i].Transition.Subresource = i;
			barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
			barriers[i].Transition.StateAfter = srvAll;
		}
		barriers[4].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barriers[4].Transition.pResource = m_hizTex.GetResource();
		barriers[4].Transition.Subresource = m_hizMipCount - 1u;
		barriers[4].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		barriers[4].Transition.StateAfter = srvAll;
		cmd->ResourceBarrier(5, barriers);
		m_hizTex.SetTrackedState(srvAll);
	}
	else
	{
		m_hizTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	}

	m_prevView = RV.mView;
	m_prevProj = RV.mProject;
	m_prevViewProj = viewProj;
	m_prevViewProjValid = true;
	m_frameCounter++;
	m_hizBuiltThisFrame = true;
	m_hasDomDynLight = false;
	m_domDynLightScore = 0.0f;
}

void CNativeGraphics::ConsiderDynamicLightList(const xr_vector<light*>& list, float weightBoost)
{
	const Fvector& camPos = Device.m_rt_view.vCameraPosition;
	for (light* L : list)
	{
		if (!L || !L->vis.visible || L->range < 1.0f)
			continue;
		const float dSq = camPos.distance_to_sqr(L->position);
		const float maxR = _min(L->range * 1.15f, 16.0f);
		if (dSq > maxR * maxR)
			continue;
		const float lum = L->color.r * 0.3f + L->color.g * 0.59f + L->color.b * 0.11f;
		if (lum < 0.05f)
			continue;
		float hyst = 1.0f;
		if (m_hasPrevDomDynLight && L->position.distance_to_sqr(m_prevDomDynLightPos) < 2.25f)
			hyst = 1.45f;
		const float score = (lum * L->range * weightBoost * hyst) / (1.5f + dSq * 0.22f);
		if (score > m_domDynLightScore)
		{
			m_domDynLightScore = score;
			m_domDynLightPos = L->position;
			m_hasDomDynLight = true;
		}
	}
}

void CNativeGraphics::DispatchContactShadows(CDx12RenderTarget* posRt, CDx12RenderTarget* mvRt,
	bool sunEnabled, bool isSVP)
{
	m_contactBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_contact_shadows || !m_hizBuiltThisFrame || !posRt)
		return;

	Fvector sunDirView = { 0.f, -1.f, 0.f };
	float sunActive = 0.0f;
	if (sunEnabled && RImplementation.Lights.sun_adapted)
	{
		light* sun = static_cast<light*>(RImplementation.Lights.sun_adapted._get());
		const float lum = sun->color.r * 0.3f + sun->color.g * 0.59f + sun->color.b * 0.11f;
		if (lum > 0.002f)
		{
			Device.m_rt_view.mView.transform_dir(sunDirView, sun->direction);
			sunDirView.normalize_safe();
			sunActive = 1.0f;
		}
	}

	if (sunActive < 0.5f && !isSVP)
	{
		if (!m_hasDomDynLight)
		{
			ConsiderDynamicLightList(RImplementation.LP_normal.v_shadowed, 2.0f);
			ConsiderDynamicLightList(RImplementation.LP_normal.v_spot, 1.4f);
			ConsiderDynamicLightList(RImplementation.LP_normal.v_point, 1.0f);
		}

		if (m_hasDomDynLight)
		{
			m_prevDomDynLightPos = m_domDynLightPos;
			m_hasPrevDomDynLight = true;
			Device.m_rt_view.mView.transform_tiny(sunDirView, m_domDynLightPos);
			sunActive = 2.0f;
		}
		else
		{
			m_hasPrevDomDynLight = false;
		}
	}

	static const float kStepsByQuality[3] = { 8.0f, 12.0f, 18.0f };
	const int q = clampr(ps_r4_native_contact_shadows_quality, 0, 2);
	const float userLen = clampr(ps_r4_native_contact_shadows_len, 0.2f, 3.0f);
	const float compatLen = (ps_ssfx_sss.x > 0.05f) ? clampr(ps_ssfx_sss.x, 0.35f, 2.5f) : 1.0f;

	m_cbData.vSunDirView.set(sunDirView.x, sunDirView.y, sunDirView.z, sunActive);
	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vContactParams.set(userLen * compatLen, kStepsByQuality[q], 0.055f, 0.18f * userLen);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 0.92f);
	const SCbvSlice cb = UploadFrameCB();

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Hi-Z Contact Shadow raymarch
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_hizTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_contactRawTex) };
		SDescriptorIndex smps[1] = { SmpPointClamp() };
		DispatchCS(m_shared->csContact.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u);
	}

	// Pass 2: 3x3 depth+normal edge-preserving bilateral denoise
	{
		SSrvBind srvs[2] = { SSrvBind::FromTex2D(m_contactRawTex), SSrvBind::FromRT(posRt) };
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_contactResolvedTex) };
		DispatchCS(m_shared->csContactDenoise.get(), cb, {}, srvs, 2, uavs, 1, nullptr, 0, gx, gy, 1u);
	}

	m_contactBuiltThisFrame = true;
}

void CNativeGraphics::DispatchGTAO(CDx12RenderTarget* posRt, CDx12RenderTarget* mvRt, bool isSVP)
{
	m_gtaoBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_gtao || !m_hizBuiltThisFrame || !posRt)
		return;

	static const float kSlices[3] = { 2.0f, 2.0f, 3.0f };
	static const float kSteps[3]  = { 2.0f, 3.0f, 3.0f };
	const int q = isSVP ? 0 : clampr(ps_r4_native_gtao_quality, 0, 2);

	const float radius = clampr(ps_r4_native_gtao_radius, 0.2f, 4.0f);
	const float intensity = clampr(ps_r4_native_gtao_intensity, 0.0f, 3.0f);
	const float maxDist = (ps_ssfx_ao_setup1.x > 10.0f) ? clampr(ps_ssfx_ao_setup1.x, 30.0f, 300.0f) : 150.0f;
	const float hudInt = clampr(ps_ssfx_ao_setup1.y, 0.0f, 1.5f);
	const float temporal = (m_historyValid && !isSVP) ? 0.68f : 0.0f;

	m_cbData.vGtaoParams.set(radius, intensity, kSlices[q], kSteps[q]);
	m_cbData.vGtaoExtra.set(maxDist, hudInt > 0.01f ? hudInt : 0.85f, temporal, float(m_frameCounter & 63u));
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	const SCbvSlice cb = UploadFrameCB();

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Intel XeGTAO horizon integration + Bent Normals
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_hizTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_gtaoRawTex) };
		SDescriptorIndex smps[1] = { SmpPointClamp() };
		DispatchCS(m_shared->csGtao.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u);
	}

	// Pass 2: 3x3 depth+normal bilateral denoise + neighborhood-clamped temporal stabilization
	const u32 prevIdx = m_gtaoCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_gtaoRawTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex2D(m_gtaoResolvedTex[prevIdx]),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_gtaoResolvedTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csGtaoDenoise.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u);
	}

	m_gtaoCurrentIdx = curIdx;
	m_historyValid = true;
	m_gtaoBuiltThisFrame = true;
}

void CNativeGraphics::DrawFullscreenApply(CDx12RenderTarget* targetRt,
	const SSrvBind& srcBind, const SSrvBind& posBind, const SSrvBind& diffuseBind, const SSrvBind& accumBind,
	u32 width, u32 height, int mode, EBlendMode blendMode)
{
	if (!targetRt || !srcBind.srv.IsValid() || !m_shadersReady || !m_shared)
		return;

	m_cbData.vMisc.z = float(mode);
	const SCbvSlice cb = UploadFrameCB();

	const CDx12ShaderModule* activePs = m_shared->psApply.get();
	if (mode == 4)
		activePs = m_shared->psSsgiApply.get();
	else if (mode == 5)
		activePs = m_shared->psSsrApply.get();

	CDx12RenderTarget* rts[1] = { targetRt };
	SSrvBind srvs[4] = {
		srcBind,
		posBind.srv.IsValid() ? posBind : srcBind,
		diffuseBind.srv.IsValid() ? diffuseBind : srcBind,
		accumBind.srv.IsValid() ? accumBind : srcBind
	};
	SDescriptorIndex smps[1] = { SmpLinearClamp() };

	DrawFullscreenPS(m_shared->vsApply.get(), activePs, cb, {}, rts, 1, nullptr, width, height,
		srvs, 4, smps, 1, blendMode);
}

void CNativeGraphics::ExportGTAO(CDx12RenderTarget* dstRt, u32 width, u32 height)
{
	if (!m_gtaoBuiltThisFrame || !dstRt)
		return;
	DrawFullscreenApply(dstRt, SSrvBind::FromTex2D(m_gtaoResolvedTex[m_gtaoCurrentIdx]),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 0, EBlendMode::Replace);
}

void CNativeGraphics::ApplyGTAOStandalone(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* diffuseRt, CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	if (!m_gtaoBuiltThisFrame || !sceneRt)
		return;
	DrawFullscreenApply(sceneRt, SSrvBind::FromTex2D(m_gtaoResolvedTex[m_gtaoCurrentIdx]),
		SSrvBind::FromRT(posRt), SSrvBind::FromRT(diffuseRt), SSrvBind::FromRT(accumRt),
		width, height, 1, EBlendMode::Multiply);
}

void CNativeGraphics::ExportContactShadows(CDx12RenderTarget* dstRt, u32 width, u32 height)
{
	if (!m_contactBuiltThisFrame || !dstRt)
		return;
	DrawFullscreenApply(dstRt, SSrvBind::FromTex2D(m_contactResolvedTex),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 2, EBlendMode::Replace);
}

void CNativeGraphics::ApplyContactShadowsToAccumulator(CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	if (!m_contactBuiltThisFrame || !accumRt)
		return;
	DrawFullscreenApply(accumRt, SSrvBind::FromTex2D(m_contactResolvedTex),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 3, EBlendMode::Multiply);
}

void CNativeGraphics::DispatchSSGI(CDx12RenderTarget* posRt, CDx12RenderTarget* accumRt,
	CDx12RenderTarget* diffuseRt, CDx12RenderTarget* mvRt, bool isSVP)
{
	m_ssgiBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_ssgi || !m_hizBuiltThisFrame || !posRt || !accumRt || !diffuseRt)
		return;

	static const float kRays[3]  = { 1.0f, 2.0f, 3.0f };
	static const float kSteps[3] = { 8.0f, 8.0f, 10.0f };
	const int q = isSVP ? 0 : clampr(ps_r4_native_ssgi_quality, 0, 2);

	const float intensity = clampr(ps_r4_native_ssgi_intensity, 0.0f, 3.0f);
	const float radius = clampr(ps_r4_native_ssgi_radius, 2.0f, 20.0f);
	const float maxDist = (ps_ssfx_il_setup1.x > 10.0f) ? clampr(ps_ssfx_il_setup1.x, 40.0f, 250.0f) : 140.0f;
	const float hudInt = clampr(ps_ssfx_il_setup1.y, 0.0f, 1.5f);
	const float temporal = (m_ssgiHistoryValid && !isSVP) ? 0.88f : 0.0f;

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsgiParams.set(float(m_halfWidth), float(m_halfHeight),
		1.0f / float(m_halfWidth), 1.0f / float(m_halfHeight));
	m_cbData.vSsgiConfig.set(intensity, radius, kRays[q], kSteps[q]);
	m_cbData.vSsgiExtra.set(maxDist, hudInt > 0.01f ? hudInt : 0.85f, 1.0f, temporal);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	const SCbvSlice cb0 = UploadFrameCB();

	const u32 gx = (m_halfWidth + 7u) / 8u;
	const u32 gy = (m_halfHeight + 7u) / 8u;
	const u32 prevIdx = m_ssgiCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Half-res cosine-weighted Hi-Z SSGI raymarch + 2nd-bounce feedback
	{
		SSrvBind srvs[7] = {
			SSrvBind::FromTex2D(m_hizTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromRT(accumRt),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromTex2D(m_ssgiResolvedTex[prevIdx]),
			SSrvBind::FromRT(diffuseRt),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_ssgiRawTex) };
		SDescriptorIndex smps[2] = { SmpPointClamp(), SmpLinearClamp() };
		DispatchCS(m_shared->csSsgi.get(), cb0, {}, srvs, 7, uavs, 1, smps, 2, gx, gy, 1u);
	}

	// Pass 2: SVGF-lite variance-clamped temporal accumulation
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_ssgiRawTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex2D(m_ssgiResolvedTex[prevIdx]),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_ssgiResolvedTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csSsgiTemporal.get(), cb0, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u);
	}

	// Pass 3: Edge-preserving A-Trous step 1 (resolved[cur] -> ping)
	{
		m_cbData.vSsgiExtra.z = 1.0f;
		SSrvBind srvs[2] = { SSrvBind::FromTex2D(m_ssgiResolvedTex[curIdx]), SSrvBind::FromRT(posRt) };
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_ssgiPingTex) };
		DispatchCS(m_shared->csSsgiAtrous.get(), UploadFrameCB(), {}, srvs, 2, uavs, 1, nullptr, 0, gx, gy, 1u);
	}

	// Pass 4: Edge-preserving A-Trous step 2 (ping -> resolved[cur])
	{
		m_cbData.vSsgiExtra.z = 2.0f;
		SSrvBind srvs[2] = { SSrvBind::FromTex2D(m_ssgiPingTex), SSrvBind::FromRT(posRt) };
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_ssgiResolvedTex[curIdx]) };
		DispatchCS(m_shared->csSsgiAtrous.get(), UploadFrameCB(), {}, srvs, 2, uavs, 1, nullptr, 0, gx, gy, 1u);
	}

	m_ssgiCurrentIdx = curIdx;
	m_ssgiHistoryValid = true;
	m_ssgiBuiltThisFrame = true;
}

void CNativeGraphics::ApplySSGIToAccumulator(CDx12RenderTarget* accumRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* diffuseRt, u32 width, u32 height)
{
	if (!m_ssgiBuiltThisFrame || !accumRt || !posRt || !diffuseRt)
		return;
	DrawFullscreenApply(accumRt, SSrvBind::FromTex2D(m_ssgiResolvedTex[m_ssgiCurrentIdx]),
		SSrvBind::FromRT(posRt), SSrvBind::FromRT(diffuseRt),
		SSrvBind::FromTex2D(m_gtaoResolvedTex[m_gtaoCurrentIdx]), width, height, 4, EBlendMode::Additive);
}

void CNativeGraphics::DispatchSSR(CDx12RenderTarget* posRt, CDx12RenderTarget* diffuseRt,
	CDx12RenderTarget* sceneRt, CDx12RenderTarget* mvRt,
	const SSrvBind& env0Bind, const SSrvBind& env1Bind,
	CDx12RenderTarget* tonemapRt, bool isSVP,
	SCbvSlice wgiSpecCb, const SSrvBind& wgiClip0Bind, const SSrvBind& wgiClip1Bind)
{
	m_ssrBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_ssr || !m_hizBuiltThisFrame || !posRt || !diffuseRt || !sceneRt)
		return;

	const auto& RE = Device.m_rt_env;
	Fvector3 hemiCol = { 0.35f, 0.38f, 0.42f };
	float fogNear = 10.f, fogFar = 250.f, rainDens = 0.f, envWeight = 0.f;
	if (RE.valid)
	{
		hemiCol.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z);
		fogNear = RE.fog_near;
		fogFar = RE.fog_far;
		rainDens = RE.rain_density;
		envWeight = RE.weight;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		hemiCol.set(desc.hemi_color.x, desc.hemi_color.y, desc.hemi_color.z);
		fogNear = desc.fog_near;
		fogFar = desc.fog_far;
		rainDens = desc.rain_density;
		envWeight = desc.weight;
	}

	static const float kSteps[3] = { 12.0f, 20.0f, 32.0f };
	const int q = isSVP ? 0 : clampr(ps_r4_native_ssr_quality, 0, 2);

	const float userInt = clampr(ps_r4_native_ssr_intensity, 0.0f, 2.0f);
	const float worldInt = (ps_ssfx_ssr_2.x > 0.05f ? clampr(ps_ssfx_ssr_2.x, 0.2f, 2.5f) : 1.0f) * userInt;
	const float skyInt = (ps_ssfx_ssr_2.y > 0.05f ? clampr(ps_ssfx_ssr_2.y, 0.2f, 2.5f) : 1.0f) * userInt;
	const float wpnInt = (ps_ssfx_ssr_2.z > 0.01f ? clampr(ps_ssfx_ssr_2.z, 0.0f, 1.5f) : 0.7f) * userInt;
	const float maxWpn = (ps_ssfx_ssr_2.w > 0.001f ? clampr(ps_ssfx_ssr_2.w * 0.22f, 0.02f, 0.22f) : 0.04f) * clampr(userInt, 0.0f, 1.25f);

	const float maxRough = clampr(ps_r4_native_ssr_max_roughness, 0.1f, 0.95f);
	const float temporal = (m_ssrHistoryValid && !isSVP) ? 0.82f : 0.0f;
	const bool underground = (ps_ssfx_is_underground != 0);

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrParams.set(worldInt, skyInt, wpnInt, maxWpn);
	m_cbData.vSsrConfig.set(kSteps[q], maxRough, temporal, envWeight);
	m_cbData.vSsrEnv.set(hemiCol.x * 1.05f, hemiCol.y * 1.05f, hemiCol.z * 1.05f, rainDens);
	m_cbData.vSsrFog.set(fogNear, 1.0f / _max(fogFar - fogNear, 1.0f), 140.0f, underground ? 1.0f : 0.0f);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	const SCbvSlice cb = UploadFrameCB();

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;
	const u32 prevIdx = m_ssrCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Stochastic GGX VNDF + Hi-Z Raymarch + World-Space Local Specular IBL Fallback
	{
		const bool hasWgiIbl = (wgiSpecCb.IsValid() && wgiClip0Bind.srv.IsValid() && wgiClip1Bind.srv.IsValid() && !isSVP);
		SSrvBind srvs[11] = {
			SSrvBind::FromTex2D(m_hizTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromRT(diffuseRt),
			SSrvBind::FromRT(sceneRt),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromRT(mvRt),
			env0Bind,
			env1Bind,
			SSrvBind::FromRT(tonemapRt),
			hasWgiIbl ? wgiClip0Bind : SSrvBind::Null(),
			hasWgiIbl ? wgiClip1Bind : SSrvBind::Null()
		};
		SUavBind uavs[2] = { SUavBind::FromTex2D(m_ssrRawTex), SUavBind::FromTex2D(m_ssrMetaTex) };
		SDescriptorIndex smps[3] = { SmpPointClamp(), SmpLinearClamp(), SmpLinearWrap() };

		DispatchCS(m_shared->csSsrTrace.get(), cb, hasWgiIbl ? wgiSpecCb : SCbvSlice{},
			srvs, 11, uavs, 2, smps, 3, gx, gy, 1u);
	}

	// Pass 2: Roughness-adaptive 3x3 spatial reuse + reflection-parallax temporal resolve
	{
		SSrvBind srvs[5] = {
			SSrvBind::FromTex2D(m_ssrRawTex),
			SSrvBind::FromTex2D(m_ssrMetaTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex2D(m_ssrResolvedTex[prevIdx]),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_ssrResolvedTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csSsrResolve.get(), cb, {}, srvs, 5, uavs, 1, smps, 1, gx, gy, 1u);
	}

	m_ssrCurrentIdx = curIdx;
	m_ssrHistoryValid = true;
	m_ssrBuiltThisFrame = true;
}

void CNativeGraphics::ApplySSRToScene(CDx12RenderTarget* sceneRt, u32 width, u32 height)
{
	if (!m_ssrBuiltThisFrame || !sceneRt)
		return;
	DrawFullscreenApply(sceneRt, SSrvBind::FromTex2D(m_ssrResolvedTex[m_ssrCurrentIdx]),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 5, EBlendMode::AlphaBlend);
}

ID3DDepthStencilView* CNativeGraphics::EnsureRainOcclusionTarget()
{
	if (m_rainOccRT && m_rainOccRT->pZRT)
		return m_rainOccRT->pZRT;

	m_rainOccRT.create("$user$native_rain_occ", RAIN_OCC_RES, RAIN_OCC_RES, D3DFMT_D24S8);
	return m_rainOccRT ? m_rainOccRT->pZRT : nullptr;
}

void CNativeGraphics::SetRainOcclusionState(const Fmatrix& viewProj, bool valid)
{
	m_rainOccViewProj = viewProj;
	m_rainOccValid = valid;
}

void CNativeGraphics::DispatchAndApplyWetness(CDx12RenderTarget* posRt, CDx12RenderTarget* diffuseRt,
	CDx12RenderTarget* mvRt, const SSrvBind& rainOccBind, const Fmatrix& rainOccVp, bool rainOccValid,
	u32 width, u32 height, bool /*isSVP*/)
{
	m_wetnessBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_wetness || !m_hizBuiltThisFrame ||
		!posRt || !diffuseRt || !m_shared || !m_shared->csWetness || !m_shared->psWetnessApply)
		return;

	const auto& RE = Device.m_rt_env;
	float rainDens = 0.0f;
	float wetFactor = 0.0f;
	float windDir = 0.0f;
	float windVel = 0.0f;
	if (RE.valid)
	{
		rainDens = RE.rain_density;
		wetFactor = RE.wetness_factor;
		windDir = RE.wind_direction;
		windVel = RE.wind_velocity;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		rainDens = desc.rain_density;
		wetFactor = g_pGamePersistent->Environment().wetness_factor;
		windDir = desc.wind_direction;
		windVel = desc.wind_velocity;
	}

	const bool underground = (ps_ssfx_is_underground != 0);
	const float effectiveWet = (ps_r4_native_wetness_override >= 0.0f)
		? clampr(ps_r4_native_wetness_override, 0.0f, 1.0f)
		: clampr(wetFactor, 0.0f, 1.0f);

	if (underground || effectiveWet < 0.003f)
		return;

	const float windAngle = -windDir;
	const float windX = _sin(windAngle);
	const float windZ = _cos(windAngle);
	const float windNorm = clampr(windVel * 0.001f, 0.0f, 1.0f);
	const float timeSec = Device.m_rt_view.fTimeGlobal;

	m_cbData.mRainOccViewProj = rainOccVp;
	m_cbData.vSsrFog.w = underground ? 1.0f : 0.0f;
	m_cbData.vWetParams.set(effectiveWet, clampr(rainDens, 0.0f, 1.0f), clampr(ps_r4_native_puddle_amount, 0.0f, 2.0f), timeSec);
	m_cbData.vRainWind.set(windX, windZ, windNorm, (rainOccValid && rainOccBind.srv.IsValid()) ? 1.0f : 0.0f);
	const SCbvSlice cb = UploadFrameCB();

	// Pass 1: Compute PBR porosity darkening, dynamic puddles, ripples, and wall rain streaks
	{
		const u32 gx = (m_width + 7u) / 8u;
		const u32 gy = (m_height + 7u) / 8u;
		SSrvBind srvs[4] = { SSrvBind::FromRT(posRt), SSrvBind::FromRT(diffuseRt), SSrvBind::FromRT(mvRt), rainOccBind };
		SUavBind uavs[2] = { SUavBind::FromTex2D(m_wetNormTex), SUavBind::FromTex2D(m_wetColorTex) };
		SDescriptorIndex smps[1] = { SmpShadowCmp() };
		DispatchCS(m_shared->csWetness.get(), cb, {}, srvs, 4, uavs, 2, smps, 1, gx, gy, 1u);
	}

	// Pass 2: 1-draw MRT fullscreen write back into rt_Position (.xy write-masked!) and rt_Color (RGBA)
	{
		CDx12RenderTarget* mrt[2] = { posRt, diffuseRt };
		SSrvBind psSrvs[2] = { SSrvBind::FromTex2D(m_wetNormTex), SSrvBind::FromTex2D(m_wetColorTex) };
		DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psWetnessApply.get(), {}, {},
			mrt, 2, nullptr, width, height, psSrvs, 2, nullptr, 0, EBlendMode::WetnessMrt);
	}

	m_wetnessBuiltThisFrame = true;
}

void CNativeGraphics::DispatchAndApplyTAA(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* mvRt, u32 width, u32 height, bool isSVP, bool seedHistory)
{
	if (!ps_r4_native_graphics || !ps_r4_native_taa || !m_hizBuiltThisFrame ||
		!sceneRt || !posRt || !m_shared || !m_shared->csTaa || !m_shared->psRcasApply)
		return;

	if (seedHistory)
		m_taaHistoryValid = false;

	const u32 prevIdx = m_taaCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	const float sharp = clampr(ps_r4_native_rcas_sharpness, 0.0f, 1.0f);

	float jitterU = 0.0f, jitterV = 0.0f;
	if (!isSVP)
	{
		const u32 f = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwFrame : Device.dwFrame;
		float jx = 0.0f, jy = 0.0f;
		GetUpscalerHalton16Px(f, jx, jy);
		jitterU = jx / float(_max(width, 1u));
		jitterV = -jy / float(_max(height, 1u));
	}

	m_cbData.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	m_cbData.vTaaParams.set(m_taaHistoryValid ? 1.0f : 0.0f, sharp, jitterU, jitterV);
	m_cbData.vMisc.w = (!isSVP && Device.m_rt_view.pda_3d_active) ? 1.0f : 0.0f;
	const SCbvSlice cb = UploadFrameCB();

	// Pass 1: Compute TAA (3x3 closest-depth velocity dilation + 5-tap Catmull-Rom + Karis YCoCg variance clip)
	{
		const u32 gx = (m_width + 7u) / 8u;
		const u32 gy = (m_height + 7u) / 8u;
		SSrvBind srvs[4] = {
			SSrvBind::FromRT(sceneRt),
			SSrvBind::FromTex2D(m_taaHistoryTex[prevIdx]),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_taaHistoryTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csTaa.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u);
	}

	// Pass 2: AMD FidelityFX RCAS sharpening & write back directly into sceneRt
	{
		CDx12RenderTarget* outRts[1] = { sceneRt };
		SSrvBind psSrvs[2] = { SSrvBind::FromTex2D(m_taaHistoryTex[curIdx]), SSrvBind::FromRT(mvRt) };
		DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psRcasApply.get(), cb, {},
			outRts, 1, nullptr, width, height, psSrvs, 2, nullptr, 0, EBlendMode::Replace);
	}

	m_taaCurrentIdx = curIdx;
	m_taaHistoryValid = true;
}

void CNativeGraphics::DispatchAndExportBloom(CDx12RenderTarget* sceneRt, u32 dstWidth, u32 dstHeight, bool isSVP)
{
	if (!ps_r4_native_graphics || !ps_r4_native_bloom || !m_hizBuiltThisFrame ||
		!sceneRt || !m_shared || !m_shared->csBloomDown || !m_shared->csBloomUp || !m_shared->psBloomExport)
		return;

	const auto& RE = Device.m_rt_env;
	float envThreshold = 1.05f;
	float envExposure = 1.0f;
	if (ps_ssfx_bloom_use_presets && RE.valid)
	{
		envThreshold = clampr(RE.bloom_threshold * 0.28f, 0.55f, 2.2f);
		envExposure = clampr(RE.bloom_exposure * 0.35f, 0.35f, 2.2f);
	}

	const float threshold = clampr(ps_r4_native_bloom_threshold * (ps_ssfx_bloom_use_presets ? (envThreshold / 1.05f) : 1.0f), 0.25f, 3.5f);
	const float softKnee = threshold * 0.45f;
	const float intensity = clampr(ps_r4_native_bloom_intensity * envExposure * (isSVP ? 0.70f : 1.0f), 0.0f, 3.5f);
	const float filterRadius = clampr(ps_ssfx_bloom_2.x > 0.1f ? (ps_ssfx_bloom_2.x * 0.42f) : 1.15f, 0.75f, 1.65f);

	SDescriptorIndex smps[1] = { SmpLinearClamp() };

	// 1. 6-Mip 13-tap Jimenez + Karis Downsample Pyramid (1/2 -> 1/64)
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		const u32 srcW = (m == 0) ? m_width : m_bloomW[m - 1];
		const u32 srcH = (m == 0) ? m_height : m_bloomH[m - 1];
		const u32 dstW = m_bloomW[m];
		const u32 dstH = m_bloomH[m];

		m_cbData.vMisc.z = (m == 0) ? 1.0f : 0.0f;
		m_cbData.vBloomParams.set(threshold, softKnee, intensity, filterRadius);
		m_cbData.vBloomPass.set(float(srcW), float(srcH), float(dstW), float(dstH));

		SSrvBind srvs[1] = { (m == 0) ? SSrvBind::FromRT(sceneRt) : SSrvBind::FromTex2D(m_bloomDownTex[m - 1]) };
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_bloomDownTex[m]) };
		DispatchCS(m_shared->csBloomDown.get(), UploadFrameCB(), {}, srvs, 1, uavs, 1, smps, 1,
			(dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);
	}

	// 2. 5-Step 9-tap Progressive Tent Upsample (1/64 -> 1/2)
	for (int m = int(BLOOM_MIPS) - 2; m >= 0; --m)
	{
		const u32 lowW = m_bloomW[m + 1];
		const u32 lowH = m_bloomH[m + 1];
		const u32 dstW = m_bloomW[m];
		const u32 dstH = m_bloomH[m];

		m_cbData.vBloomParams.set(threshold, softKnee, intensity, filterRadius);
		m_cbData.vBloomPass.set(float(lowW), float(lowH), float(dstW), float(dstH));

		SSrvBind srvs[2] = {
			(m == int(BLOOM_MIPS) - 2) ? SSrvBind::FromTex2D(m_bloomDownTex[m + 1]) : SSrvBind::FromTex2D(m_bloomUpTex[m + 1]),
			SSrvBind::FromTex2D(m_bloomDownTex[m])
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_bloomUpTex[m]) };
		DispatchCS(m_shared->csBloomUp.get(), UploadFrameCB(), {}, srvs, 2, uavs, 1, smps, 1,
			(dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);
	}

	// 3. Composite final Karis bloom additively onto sceneRt (RGB only, preserves alpha)
	{
		CDx12RenderTarget* outRts[1] = { sceneRt };
		SSrvBind psSrvs[1] = { SSrvBind::FromTex2D(m_bloomUpTex[0]) };
		DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psBloomExport.get(), UploadFrameCB(), {},
			outRts, 1, nullptr, dstWidth, dstHeight, psSrvs, 1, smps, 1, EBlendMode::Additive);
	}
}

void CNativeGraphics::PopulateSkyCloudCB(bool sunEnabled, bool isSVP)
{
	const auto& RV = Device.m_rt_view;
	const auto& RE = Device.m_rt_env;

	Fvector3 skyCol = { 0.45f, 0.55f, 0.72f };
	Fvector3 fogCol = { 0.48f, 0.52f, 0.58f };
	Fvector3 hemiCol = { 0.35f, 0.38f, 0.42f };
	Fvector3 envSunCol = { 0.85f, 0.80f, 0.72f };
	Fvector3 envSunDir = { 0.25f, -0.75f, 0.60f };
	float cloudsAlpha = 0.45f;
	float rainDens = 0.0f;
	float fogFar = 250.0f;
	float windDir = 0.0f;
	float windVel = 0.0f;

	if (RE.valid)
	{
		skyCol = RE.sky_color;
		fogCol = RE.fog_color;
		hemiCol.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z);
		envSunCol = RE.sun_color;
		envSunDir = RE.sun_dir;
		cloudsAlpha = RE.clouds_color.w;
		rainDens = RE.rain_density;
		fogFar = RE.fog_far;
		windDir = RE.wind_direction;
		windVel = RE.wind_velocity;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		skyCol = desc.sky_color;
		fogCol = desc.fog_color;
		hemiCol.set(desc.hemi_color.x, desc.hemi_color.y, desc.hemi_color.z);
		envSunCol = desc.sun_color;
		envSunDir = desc.sun_dir;
		cloudsAlpha = desc.clouds_color.w;
		rainDens = desc.rain_density;
		fogFar = desc.fog_far;
		windDir = desc.wind_direction;
		windVel = desc.wind_velocity;
	}

	Fvector3 toSunW = { -envSunDir.x, -envSunDir.y, -envSunDir.z };
	Fvector3 sunCol = envSunCol;
	float sunActive = 0.0f;
	if (RImplementation.Lights.sun_adapted)
	{
		light* sun = static_cast<light*>(RImplementation.Lights.sun_adapted._get());
		const float lum = sun->color.r * 0.3f + sun->color.g * 0.59f + sun->color.b * 0.11f;
		if (lum > 0.002f)
		{
			toSunW.set(-sun->direction.x, -sun->direction.y, -sun->direction.z);
			sunCol.set(sun->color.r, sun->color.g, sun->color.b);
			sunActive = sunEnabled ? 1.0f : clampr(lum * 2.0f, 0.0f, 1.0f);
		}
	}
	else
	{
		const float lum = sunCol.x * 0.3f + sunCol.y * 0.59f + sunCol.z * 0.11f;
		if (lum > 0.004f)
			sunActive = clampr(lum * 1.5f, 0.0f, 1.0f);
	}
	if (toSunW.square_magnitude() > 1e-6f)
		toSunW.normalize();
	else
		toSunW.set(0.0f, 1.0f, 0.0f);

	const float nowSec = RV.fTimeGlobal;
	const float windAngle = -windDir;
	const float windX = _sin(windAngle);
	const float windZ = _cos(windAngle);
	const float windNorm = clampr(windVel * 0.001f, 0.0f, 1.0f);
	if (m_cloudLastTime < 0.0f)
	{
		m_cloudLastTime = nowSec;
	}
	else if (nowSec > m_cloudLastTime)
	{
		const float dt = clampr(nowSec - m_cloudLastTime, 0.0f, 0.15f);
		const float speedMps = 14.0f + windNorm * 48.0f + clampr(rainDens, 0.0f, 1.0f) * 24.0f;
		m_cloudWindAccumX = fmodf(m_cloudWindAccumX + windX * speedMps * dt, 100000.0f);
		m_cloudWindAccumZ = fmodf(m_cloudWindAccumZ + windZ * speedMps * dt, 100000.0f);
		m_cloudLastTime = nowSec;
	}

	const bool underground = (ps_ssfx_is_underground != 0);
	const float rainClamped = clampr(rainDens, 0.0f, 1.0f);
	const float covMult = clampr(ps_r4_native_clouds_coverage, 0.0f, 2.0f);
	const float weatherCov = Device.m_rt_env.valid ? Device.m_rt_env.weather_cloud_coverage : -1.0f;
	float baseCov = 0.24f;
	if (cloudsAlpha > 0.02f)
	{
		const float alphaCov = 0.20f + clampr(cloudsAlpha, 0.0f, 1.0f) * 0.62f;
		baseCov = (weatherCov >= 0.0f) ? (alphaCov * 0.55f + weatherCov * 0.45f) : alphaCov;
	}
	else if (weatherCov >= 0.0f)
	{
		baseCov = weatherCov;
	}
	const float rawCov = clampr(_max(baseCov, 0.04f + rainClamped * 0.78f), 0.04f, 0.95f);
	const float coverage = clampr(rawCov * covMult, 0.02f, 0.98f);
	const float densityScale = 0.85f + rainClamped * 0.65f;

	const float skyBlend = (ps_r4_native_sky >= 2) ? clampr(ps_r4_native_sky_blend, 0.0f, 1.0f) : 0.0f;
	const float aerialStrength = (ps_r4_native_sky == 1) ? 1.0f : skyBlend;
	const float cloudsOn = (ps_r4_native_clouds && m_cloudsBuiltThisFrame) ? 1.0f : 0.0f;
	const float cloudTemporal = (m_cloudHistoryValid && !isSVP) ? 0.86f : 0.0f;

	constexpr float shadowExtent = 1200.0f;
	const float snapX = floorf(RV.vCameraPosition.x / 8.0f) * 8.0f;
	const float snapZ = floorf(RV.vCameraPosition.z / 8.0f) * 8.0f;
	const float sunElevFade = clampr((toSunW.y - 0.06f) / 0.22f, 0.0f, 1.0f);
	const float shadowStrength = (ps_r4_native_clouds && ps_r4_native_cloud_shadows && !underground)
		? (sunActive * sunElevFade * (1.0f - rainClamped * 0.35f) * 0.88f)
		: 0.0f;

	Fvector3 clampedSunCol = { _max(sunCol.x, 0.0f), _max(sunCol.y, 0.0f), _max(sunCol.z, 0.0f) };
	const float sunColLum = clampedSunCol.x * 0.2126f + clampedSunCol.y * 0.7152f + clampedSunCol.z * 0.0722f;
	if (sunColLum > 0.001f)
	{
		const float compressedLum = sunColLum / (1.0f + sunColLum * 0.45f);
		clampedSunCol.mul(compressedLum / sunColLum);
	}

	const float skyRawLum = _max(skyCol.x, 0.0f) * 0.2126f + _max(skyCol.y, 0.0f) * 0.7152f + _max(skyCol.z, 0.0f) * 0.0722f;
	const float fogRawLum = _max(fogCol.x, 0.0f) * 0.2126f + _max(fogCol.y, 0.0f) * 0.7152f + _max(fogCol.z, 0.0f) * 0.0722f;
	const float dayLuma = _max(skyRawLum, _max(fogRawLum, sunColLum * 0.65f));
	const float dayFactor = clampr((dayLuma - 0.14f) / 0.30f, 0.0f, 1.0f);
	const float nightGamma = 2.05f - 1.05f * dayFactor;
	auto linNight = [nightGamma](const Fvector3& c) -> Fvector3 {
		return Fvector3{
			powf(_max(c.x, 0.0f), nightGamma),
			powf(_max(c.y, 0.0f), nightGamma),
			powf(_max(c.z, 0.0f), nightGamma)
		};
	};
	const Fvector3 adjSkyCol = linNight(skyCol);
	const Fvector3 adjFogCol = linNight(fogCol);
	const Fvector3 adjHemiCol = linNight(hemiCol);
	const float nightSunScale = 0.22f + 0.78f * dayFactor;
	clampedSunCol.mul(nightSunScale);

	m_cbData.vSsrEnv.set(adjHemiCol.x, adjHemiCol.y, adjHemiCol.z, rainClamped);
	m_cbData.vSsrFog.w = underground ? 1.0f : 0.0f;
	m_cbData.vSkyParams.set(skyBlend, cloudsOn, coverage, densityScale);
	m_cbData.vSkyColor.set(adjSkyCol.x, adjSkyCol.y, adjSkyCol.z, aerialStrength);
	m_cbData.vCloudParams.set(float(m_halfWidth), float(m_halfHeight), float(m_frameCounter), cloudTemporal);
	m_cbData.vCloudColor.set(clampedSunCol.x, clampedSunCol.y, clampedSunCol.z, rainClamped);
	m_cbData.vCloudWind.set(m_cloudWindAccumX, m_cloudWindAccumZ, 1200.0f, 3100.0f);
	m_cbData.vCloudShadowParams.set(snapX, snapZ, shadowExtent, shadowStrength);
	m_cbData.vSunDirWorld.set(toSunW.x, toSunW.y, toSunW.z, sunActive);
	m_cbData.vFogColorWorld.set(adjFogCol.x, adjFogCol.y, adjFogCol.z, _max(fogFar, 80.0f));
}

void CNativeGraphics::DispatchCloudsAndShadows(bool sunEnabled, bool isSVP)
{
	if (!ps_r4_native_graphics || !ps_r4_native_clouds || !m_hizBuiltThisFrame ||
		!m_shared || !m_shared->csClouds || !m_shared->csCloudsTemporal ||
		!m_shared->cloudNoiseTex.IsValid() || !m_cloudRawTex.IsValid())
		return;
	if (ps_ssfx_is_underground != 0)
		return;

	PopulateSkyCloudCB(sunEnabled, isSVP);
	const SCbvSlice cb = UploadFrameCB();

	const u32 gx = (m_halfWidth + 7u) / 8u;
	const u32 gy = (m_halfHeight + 7u) / 8u;
	const u32 prevIdx = m_cloudCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Half-res 2x2 Bayer checkerboard volumetric cloud raymarcher
	{
		SSrvBind srvs[3] = {
			SSrvBind::FromTex3D(m_shared->cloudNoiseTex),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromTex2D(m_hizTex)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_cloudRawTex) };
		SDescriptorIndex smps[1] = { SmpLinearWrap() };
		DispatchCS(m_shared->csClouds.get(), cb, {}, srvs, 3, uavs, 1, smps, 1, gx, gy, 1u);
	}

	// Pass 2: Half-res temporal reprojection & 3x3 neighborhood clamp
	{
		SSrvBind srvs[2] = {
			SSrvBind::FromTex2D(m_cloudRawTex),
			SSrvBind::FromTex2D(m_cloudResolvedTex[prevIdx])
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_cloudResolvedTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csCloudsTemporal.get(), cb, {}, srvs, 2, uavs, 1, smps, 1, gx, gy, 1u);
	}

	// Pass 3: 256x256 world-space moving cloud shadow map (main pass only; SVP shares it)
	bool builtShadow = false;
	if (!isSVP && ps_r4_native_cloud_shadows && m_shared->csCloudShadow && m_cloudShadowTex.IsValid() &&
		m_cbData.vCloudShadowParams.w > 0.005f)
	{
		SSrvBind srvs[1] = { SSrvBind::FromTex3D(m_shared->cloudNoiseTex) };
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_cloudShadowTex) };
		SDescriptorIndex smps[1] = { SmpLinearWrap() };
		DispatchCS(m_shared->csCloudShadow.get(), cb, {}, srvs, 1, uavs, 1, smps, 1,
			CLOUD_SHADOW_RES / 8u, CLOUD_SHADOW_RES / 8u, 1u);
		builtShadow = true;
	}

	m_cloudCurrentIdx = curIdx;
	m_cloudHistoryValid = true;
	m_cloudsBuiltThisFrame = true;
	m_cloudShadowBuiltThisFrame = builtShadow;
}

void CNativeGraphics::ApplyCloudShadowsToAccumulator(CDx12RenderTarget* accumRt, CDx12RenderTarget* posRt,
	const SSrvBind& cloudShadowBind, u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !ps_r4_native_clouds || !ps_r4_native_cloud_shadows ||
		!accumRt || !posRt || !cloudShadowBind.srv.IsValid() || !m_shared || !m_shared->psCloudShadowApply)
		return;
	if (ps_ssfx_is_underground != 0)
		return;

	PopulateSkyCloudCB(true, false);
	if (m_cbData.vCloudShadowParams.w <= 0.005f)
		return;

	CDx12RenderTarget* outRts[1] = { accumRt };
	SSrvBind srvs[2] = { SSrvBind::FromRT(posRt), cloudShadowBind };
	SDescriptorIndex smps[1] = { SmpLinearClamp() };
	DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psCloudShadowApply.get(), UploadFrameCB(), {},
		outRts, 1, nullptr, width, height, srvs, 2, smps, 1, EBlendMode::Multiply);
}

void CNativeGraphics::ApplySkyAndCloudsToScene(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* tonemapRt, u32 width, u32 height, bool isSVP)
{
	if (!ps_r4_native_graphics || (!ps_r4_native_sky && !ps_r4_native_clouds) ||
		!sceneRt || !posRt || !tonemapRt || !m_shared || !m_shared->psSkyApply)
		return;
	if (ps_ssfx_is_underground != 0)
		return;

	PopulateSkyCloudCB(true, isSVP);

	CDx12RenderTarget* outRts[1] = { sceneRt };
	SSrvBind srvs[3] = {
		SSrvBind::FromRT(posRt),
		SSrvBind::FromTex2D(m_cloudResolvedTex[m_cloudCurrentIdx]),
		SSrvBind::FromRT(tonemapRt)
	};
	SDescriptorIndex smps[1] = { SmpLinearClamp() };
	DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psSkyApply.get(), UploadFrameCB(), {},
		outRts, 1, nullptr, width, height, srvs, 3, smps, 1, EBlendMode::BeerLambert);
}

bool CNativeGraphics::DispatchAndExportHistogramExposure(CDx12RenderTarget* bloomLumRt,
	CDx12RenderTarget* prevLumRt, CDx12RenderTarget* dstLumRt,
	float middleGray, float lowLum, float adaptDt, float tonemapAmount)
{
	if (!m_shared || !m_shared->csHistBuild || !m_shared->csHistAdapt || !m_shared->psExposureExport ||
		!m_histBuf.IsValid() || !m_exposureOutTex.IsValid() ||
		!bloomLumRt || !prevLumRt || !dstLumRt)
		return false;

	m_cbData.vExposureParams.set(
		clampr(middleGray, 0.05f, 2.0f),
		clampr(lowLum, 0.01f, 1.0f),
		clampr(adaptDt, 0.0f, 1.0f),
		clampr(tonemapAmount, 0.0f, 1.0f));
	const SCbvSlice cb = UploadFrameCB();

	// Pass 1: Build 256-bin center-weighted log-luminance histogram from rt_Bloom_1 (256x256)
	{
		SSrvBind srvs[1] = { SSrvBind::FromRT(bloomLumRt) };
		SUavBind uavs[1] = { SUavBind::FromBuffer(m_histBuf) };
		DispatchCS(m_shared->csHistBuild.get(), cb, {}, srvs, 1, uavs, 1, nullptr, 0, 16u, 16u, 1u);
	}

	// Pass 2: Percentile-trimmed log average + asymmetric human-eye temporal adaptation (clears histogram in-place)
	{
		SSrvBind srvs[1] = { SSrvBind::FromRT(prevLumRt) };
		SUavBind uavs[2] = { SUavBind::FromBuffer(m_histBuf), SUavBind::FromTex2D(m_exposureOutTex) };
		DispatchCS(m_shared->csHistAdapt.get(), cb, {}, srvs, 1, uavs, 2, nullptr, 0, 1u, 1u, 1u);
	}

	// Pass 3: 1-pixel export directly into rt_LUM_pool[1]
	{
		CDx12RenderTarget* outRts[1] = { dstLumRt };
		SSrvBind psSrvs[1] = { SSrvBind::FromTex2D(m_exposureOutTex) };
		DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psExposureExport.get(), {}, {},
			outRts, 1, nullptr, 1u, 1u, psSrvs, 1, nullptr, 0, EBlendMode::Replace);
	}

	return true;
}

void CNativeGraphics::ApplyAgXTonemap(CDx12RenderTarget* dstRt, CDx12RenderTarget* srcRt,
	u32 width, u32 height, int mode, float exposureMult)
{
	if (!m_shared || !m_shared->psAgxApply || !dstRt || !srcRt || mode <= 0)
		return;

	m_cbData.vTonemapParams.set(float(clampr(mode, 1, 2)), clampr(exposureMult, 0.25f, 3.0f), 1.0f, 0.0f);

	CDx12RenderTarget* outRts[1] = { dstRt };
	SSrvBind psSrvs[1] = { SSrvBind::FromRT(srcRt) };
	DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psAgxApply.get(), UploadFrameCB(), {},
		outRts, 1, nullptr, width, height, psSrvs, 1, nullptr, 0, EBlendMode::Replace);
}

bool CNativeGraphics::EnsureWaterSceneCopy(CDx12RenderTarget* sceneRt)
{
	if (!sceneRt || !sceneRt->IsValid())
		return false;

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	const u32 w = sceneRt->GetWidth();
	const u32 h = sceneRt->GetHeight();
	const DXGI_FORMAT fmt = sceneRt->GetFormat();
	if (w == 0 || h == 0)
		return false;

	if (!m_waterSceneTex.IsValid() || m_waterSceneTex.GetWidth() != w ||
		m_waterSceneTex.GetHeight() != h || m_waterSceneTex.GetFormat() != fmt)
	{
		if (!m_waterSceneTex.Create("NativeWaterSceneCopy", w, h, fmt, 1, false, false, false))
			return false;
	}

	m_waterSceneTex.CopyFromRT(dev.GetCommandList(), sceneRt);
	return true;
}

bool CNativeGraphics::RenderWater(CDx12RenderTarget* sceneRt, ID3DDepthStencilView* depthDsv,
	CDx12RenderTarget* posRt,
	const SSrvBind& env0Bind, const SSrvBind& env1Bind,
	CDx12RenderTarget* tonemapRt,
	const SSrvBind& rainOccBind, const Fmatrix& rainOccVp, bool rainOccValid,
	u32 width, u32 height, bool isSVP, bool clearGraph)
{
	auto& mapWater = RImplementation.GMBase.RGraph.mapWater;
	if (mapWater.empty())
		return false;

	if (!ps_r4_native_graphics || !ps_r4_native_water || !m_hizBuiltThisFrame ||
		!sceneRt || !depthDsv || !posRt || !m_shared ||
		!m_shared->csWaterWaves || !m_shared->vsWater || !m_shared->vsWaterPosOnly || !m_shared->psWater ||
		!m_shared->waterWavesTex.IsValid())
	{
		if (clearGraph)
			mapWater.clear();
		return false;
	}

	auto& dev = CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return false;

	if (!EnsureWaterSceneCopy(sceneRt))
		return false;

	const auto& RV = Device.m_rt_view;
	const auto& RE = Device.m_rt_env;

	Fvector3 skyCol = { 0.45f, 0.55f, 0.72f };
	Fvector3 fogCol = { 0.48f, 0.52f, 0.58f };
	Fvector3 hemiCol = { 0.35f, 0.38f, 0.42f };
	Fvector3 ambientCol = { 0.14f, 0.16f, 0.18f };
	Fvector3 envSunCol = { 0.85f, 0.80f, 0.72f };
	Fvector3 envSunDir = { 0.25f, -0.75f, 0.60f };
	float fogNear = 10.0f;
	float fogFar = 250.0f;
	float rainDens = 0.0f;
	float wetness = 0.0f;
	float windDir = 0.0f;
	float windVel = 0.0f;
	float envWeight = 0.0f;
	float skyRot = 0.0f;
	float cloudsAlpha = 0.0f;

	if (RE.valid)
	{
		skyCol = RE.sky_color;
		fogCol = RE.fog_color;
		hemiCol.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z);
		ambientCol = RE.ambient;
		envSunCol = RE.sun_color;
		envSunDir = RE.sun_dir;
		fogNear = RE.fog_near;
		fogFar = RE.fog_far;
		rainDens = RE.rain_density;
		wetness = RE.wetness_factor;
		windDir = RE.wind_direction;
		windVel = RE.wind_velocity;
		envWeight = RE.weight;
		skyRot = RE.sky_rotation;
		cloudsAlpha = RE.clouds_color.w;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		skyCol = desc.sky_color;
		fogCol = desc.fog_color;
		hemiCol.set(desc.hemi_color.x, desc.hemi_color.y, desc.hemi_color.z);
		ambientCol = desc.ambient;
		envSunCol = desc.sun_color;
		envSunDir = desc.sun_dir;
		fogNear = desc.fog_near;
		fogFar = desc.fog_far;
		rainDens = desc.rain_density;
		wetness = g_pGamePersistent->Environment().wetness_factor;
		windDir = desc.wind_direction;
		windVel = desc.wind_velocity;
		envWeight = desc.weight;
		skyRot = desc.sky_rotation;
		cloudsAlpha = desc.clouds_color.w;
	}

	Fvector3 toSunW = { -envSunDir.x, -envSunDir.y, -envSunDir.z };
	Fvector3 sunCol = envSunCol;
	float sunActive = 0.0f;
	if (RImplementation.Lights.sun_adapted)
	{
		light* sun = static_cast<light*>(RImplementation.Lights.sun_adapted._get());
		const float lum = sun->color.r * 0.3f + sun->color.g * 0.59f + sun->color.b * 0.11f;
		if (lum > 0.002f)
		{
			toSunW.set(-sun->direction.x, -sun->direction.y, -sun->direction.z);
			sunCol.set(sun->color.r, sun->color.g, sun->color.b);
			sunActive = clampr(lum * 2.0f, 0.0f, 1.0f);
		}
	}
	else
	{
		const float lum = sunCol.x * 0.3f + sunCol.y * 0.59f + sunCol.z * 0.11f;
		if (lum > 0.004f)
			sunActive = clampr(lum * 1.5f, 0.0f, 1.0f);
	}
	if (toSunW.square_magnitude() > 1e-6f)
		toSunW.normalize();
	else
		toSunW.set(0.0f, 1.0f, 0.0f);

	const float windAngle = -windDir;
	const float windX = _sin(windAngle);
	const float windZ = _cos(windAngle);
	const float windNorm = clampr(windVel * 0.001f, 0.0f, 1.0f);
	const float rainClamped = clampr(rainDens, 0.0f, 1.0f);
	const bool underground = (ps_ssfx_is_underground != 0);

	static const float kWaterSsrSteps[3] = { 12.0f, 20.0f, 32.0f };
	static const float kWaterRainScale[3] = { 0.65f, 1.0f, 1.15f };
	static const float kWaterFoamScale[3] = { 0.75f, 1.0f, 1.10f };
	const int q = clampr(ps_r4_native_water_quality, 0, 2);

	float ssrSteps = kWaterSsrSteps[q];
	if (isSVP)
		ssrSteps = (ps_r__svp_skip_ssr == 0) ? 12.0f : 0.0f;

	const float turbidity = clampr(ps_r4_native_water_turbidity, 0.1f, 4.0f);
	const float reflStrength = clampr(ps_r4_native_water_reflections, 0.0f, 2.0f);
	const float causticsStrength = clampr(ps_r4_native_water_caustics, 0.0f, 2.0f);

	Fmatrix lastWorld = Fidentity;
	m_cbData.mView = RV.mView;
	m_cbData.mInvView = RV.mInvView;
	m_cbData.mProj = RV.mProject;
	m_cbData.mRainOccViewProj = rainOccVp;
	m_cbData.mWaterWorld = lastWorld;

	const float skyBlend = (ps_r4_native_sky >= 2) ? clampr(ps_r4_native_sky_blend, 0.0f, 1.0f) : 0.0f;
	const float weatherCov = RE.valid ? RE.weather_cloud_coverage : -1.0f;
	float baseCov = 0.24f;
	if (cloudsAlpha > 0.02f)
	{
		const float alphaCov = 0.20f + clampr(cloudsAlpha, 0.0f, 1.0f) * 0.62f;
		baseCov = (weatherCov >= 0.0f) ? (alphaCov * 0.55f + weatherCov * 0.45f) : alphaCov;
	}
	else if (weatherCov >= 0.0f)
	{
		baseCov = weatherCov;
	}
	const float cloudCov = clampr(_max(baseCov, 0.20f + rainClamped * 0.72f) * clampr(ps_r4_native_clouds_coverage, 0.0f, 2.0f), 0.02f, 0.98f);

	m_cbData.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	m_cbData.vProjParams.set(RV.mProject._11, RV.mProject._22, RV.mProject._31, RV.mProject._32);
	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	m_cbData.vWetParams.set(clampr(wetness, 0.0f, 1.0f), rainClamped, clampr(ps_r4_native_puddle_amount, 0.0f, 2.0f), RV.fTimeGlobal);
	m_cbData.vRainWind.set(windX, windZ, windNorm, (rainOccValid && rainOccBind.srv.IsValid()) ? 1.0f : 0.0f);
	m_cbData.vSkyParams.set(skyBlend, (ps_r4_native_clouds && m_cloudsBuiltThisFrame) ? 1.0f : 0.0f, cloudCov, skyRot);
	m_cbData.vSkyColor.set(skyCol.x, skyCol.y, skyCol.z, 1.0f);
	m_cbData.vCloudColor.set(sunCol.x, sunCol.y, sunCol.z, rainClamped);
	m_cbData.vSunDirWorld.set(toSunW.x, toSunW.y, toSunW.z, sunActive);
	m_cbData.vSsrEnv.set(hemiCol.x, hemiCol.y, hemiCol.z, rainClamped);
	m_cbData.vSsrFog.set(fogNear, 1.0f / _max(fogFar - fogNear, 1.0f), 140.0f, underground ? 1.0f : 0.0f);
	m_cbData.vFogColorWorld.set(fogCol.x, fogCol.y, fogCol.z, fogFar);
	m_cbData.vWaterAmbient.set(ambientCol.x, ambientCol.y, ambientCol.z, (RImplementation.o.dx11_hdr10 != 0) ? 1.0f : 0.0f);
	extern Fvector4 ps_ssfx_fog;
	const bool ssfxFogActive = (RImplementation.o.ssfx_fog != 0) && (ps_ssfx_fog.x > 0.001f || ps_ssfx_fog.y > 0.001f);
	m_cbData.vWaterFog.set(ps_ssfx_fog.x, ps_ssfx_fog.y, ps_ssfx_fog.z, ssfxFogActive ? 1.0f : 0.0f);
	m_cbData.vWaterParams1.set(1.0f, turbidity, reflStrength, causticsStrength);
	m_cbData.vWaterParams2.set(ssrSteps, kWaterRainScale[q], kWaterFoamScale[q], clampr(envWeight, 0.0f, 1.0f));
	SCbvSlice cb = UploadFrameCB();

	// Step 1: Dispatch 512x512 seamless trochoidal wave + Voronoi caustic generator once per frame
	if (s_r5WaterWavesFrame != RV.dwFrame)
	{
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_shared->waterWavesTex) };
		DispatchCS(m_shared->csWaterWaves.get(), cb, {}, nullptr, 0, uavs, 1, nullptr, 0,
			WATER_WAVE_RES / 8u, WATER_WAVE_RES / 8u, 1u);
		s_r5WaterWavesFrame = RV.dwFrame;
	}

	// Step 2: Render all level water meshes with full PBR shading into sceneRt using read-only hardware depth
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	auto& be = CDx12Backend::Instance();

	const D3D12_RESOURCE_STATES srvAll = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	m_waterSceneTex.TransitionTo(cmd, srvAll);
	m_shared->waterWavesTex.TransitionTo(cmd, srvAll);
	m_hizTex.TransitionTo(cmd, srvAll);
	m_shared->stbnTex.TransitionTo(cmd, srvAll);

	CDx12RenderTarget* outRts[1] = { sceneRt };
	be.SetRenderTargets(1, outRts, depthDsv->isSwapchainDepth ? nullptr : depthDsv->ownerRT,
		false, depthDsv->isSwapchainDepth);
	be.SetViewport(0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f);
	be.SetScissor(0, 0, int(width), int(height));

	be.SetGS(nullptr);
	be.SetHS(nullptr);
	be.SetDS(nullptr);
	be.SetPS(m_shared->psWater.get());
	be.SetCullMode(D3D12_CULL_MODE_NONE);
	be.MutableState().rasterizer.DepthClipEnable = TRUE;
	be.SetDepthState(true, false, D3D12_COMPARISON_FUNC_LESS_EQUAL);
	be.SetStencilState(false);

	auto& bd = be.MutableState().blend;
	bd.AlphaToCoverageEnable = FALSE;
	bd.IndependentBlendEnable = FALSE;
	auto& rt0 = bd.RenderTarget[0];
	rt0.BlendEnable = TRUE;
	rt0.LogicOpEnable = FALSE;
	rt0.SrcBlend = D3D12_BLEND_SRC_ALPHA;
	rt0.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
	rt0.BlendOp = D3D12_BLEND_OP_ADD;
	rt0.SrcBlendAlpha = D3D12_BLEND_ZERO;
	rt0.DestBlendAlpha = D3D12_BLEND_ONE;
	rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
	rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;

	be.SetStageCBV(EShaderStage::Vertex, 0, cb.gpuAddr, cb.sizeBytes);
	be.SetStageCBV(EShaderStage::Pixel, 0, cb.gpuAddr, cb.sizeBytes);

	SSrvBind psSrvs[9] = {
		SSrvBind::FromTex2D(m_waterSceneTex),
		SSrvBind::FromRT(posRt),
		SSrvBind::FromTex2D(m_shared->waterWavesTex),
		SSrvBind::FromTex2D(m_hizTex),
		SSrvBind::FromTex3D(m_shared->stbnTex),
		rainOccBind,
		env0Bind,
		env1Bind,
		SSrvBind::FromRT(tonemapRt)
	};
	for (u32 i = 0; i < 9u; ++i)
	{
		if (psSrvs[i].rt)
			be.SetPsSRV(i, psSrvs[i].srv, psSrvs[i].rt);
		else
			be.SetPsSRV(i, psSrvs[i].srv, nullptr);
	}
	be.SetStageSampler(EShaderStage::Pixel, 0, SmpPointClamp());
	be.SetStageSampler(EShaderStage::Pixel, 1, SmpLinearClamp());
	be.SetStageSampler(EShaderStage::Pixel, 2, SmpLinearWrap());
	be.SetStageSampler(EShaderStage::Pixel, 3, SmpShadowCmp());

	std::sort(mapWater.begin(), mapWater.end());

	bool drewAny = false;
	for (auto& N : mapWater)
	{
		dxRender_Visual* V = N.pVisual;
		if (!V)
			continue;

		Fvisual* fv = dynamic_cast<Fvisual*>(V);
		if (!fv || !fv->rm_geom || !fv->rm_geom->vb || !fv->rm_geom->ib || !fv->rm_geom->dcl)
			continue;

		u32 startIndex = fv->iBase;
		u32 numTris = fv->dwPrimitives;
		if (V->Type == MT_PROGRESSIVE)
		{
			if (const FProgressive* fp = dynamic_cast<const FProgressive*>(V))
			{
				const FSlideWindowItem& swi = fp->GetSWI();
				if (swi.count > 0 && swi.sw)
				{
					startIndex = fv->iBase + swi.sw[0].offset;
					numTris = swi.sw[0].num_tris;
				}
			}
		}
		if (numTris == 0)
			continue;

		SDeclaration* dcl = fv->rm_geom->dcl._get();
		const u32 elemCount = static_cast<u32>(dcl->dx10_dcl_code.size());
		if (elemCount == 0)
			continue;

		bool hasNormal = false;
		bool hasColor = false;
		for (u32 i = 0; i < elemCount; ++i)
		{
			const D3D12_INPUT_ELEMENT_DESC& e = dcl->dx10_dcl_code[i];
			if (!e.SemanticName)
				continue;
			if (e.SemanticIndex == 0 && _stricmp(e.SemanticName, "NORMAL") == 0)
				hasNormal = true;
			else if (e.SemanticIndex == 0 && _stricmp(e.SemanticName, "COLOR") == 0)
				hasColor = true;
		}
		const bool posOnly = !(hasNormal && hasColor);

		const Fmatrix& world = N.pMatrix ? *N.pMatrix : Fidentity;
		if (memcmp(&world, &lastWorld, sizeof(Fmatrix)) != 0)
		{
			lastWorld = world;
			m_cbData.mWaterWorld = world;
			cb = UploadFrameCB();
			be.SetStageCBV(EShaderStage::Vertex, 0, cb.gpuAddr, cb.sizeBytes);
			be.SetStageCBV(EShaderStage::Pixel, 0, cb.gpuAddr, cb.sizeBytes);
		}

		be.SetVS(posOnly ? m_shared->vsWaterPosOnly.get() : m_shared->vsWater.get());
		const uint64_t layoutHash = CDx12PsoCache::HashBytes(
			dcl->dx10_dcl_code.data(), elemCount * sizeof(D3D12_INPUT_ELEMENT_DESC));
		be.SetInputLayout(dcl->dx10_dcl_code.data(), elemCount, layoutHash);
		be.SetVertexBuffer(0, fv->rm_geom->vb, fv->rm_geom->vb_stride, 0);
		be.SetIndexBuffer(fv->rm_geom->ib, DXGI_FORMAT_R16_UINT, 0);

		be.DrawIndexed(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, numTris * 3u, startIndex, int32_t(fv->vBase));
		RCache.stat.calls++;
		RCache.stat.polys += numTris;
		drewAny = true;
	}

	for (u32 i = 0; i < 9u; ++i)
		be.SetPsSRV(i, {});
	ResetRCacheAfterNativePass();

	if (clearGraph)
		mapWater.clear();

	return drewAny;
}
