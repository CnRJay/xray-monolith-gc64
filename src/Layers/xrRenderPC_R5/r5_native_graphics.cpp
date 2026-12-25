#include "stdafx.h"
#include "r5_native_graphics.h"
#include "r5.h"
#include "r5_upscaler.h"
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

namespace
{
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
	return SSrvBind::FromTex2D(m_contactResolvedTex[m_contactCurrentIdx]);
}

SSrvBind CNativeGraphics::GetSsrSrvBind()
{
	return SSrvBind::FromTex2D(m_ssrResolvedTex[m_ssrCurrentIdx]);
}

void CNativeGraphics::ReleaseSizeResources()
{
	m_hizTex.Destroy();
	m_gtaoRawTex.Destroy();
	for (int i = 0; i < 2; ++i) m_gtaoResolvedTex[i].Destroy();
	m_contactRawTex.Destroy();
	for (int i = 0; i < 2; ++i) m_contactResolvedTex[i].Destroy();
	m_ssrRawTex.Destroy();
	m_ssrMetaTex.Destroy();
	for (int i = 0; i < 2; ++i) m_ssrResolvedTex[i].Destroy();
	for (int i = 0; i < 2; ++i) m_taaHistoryTex[i].Destroy();
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		m_bloomDownTex[m].Destroy();
		m_bloomW[m] = 0;
		m_bloomH[m] = 0;
	}
	for (u32 m = 0; m < BLOOM_MIPS - 1; ++m)
		m_bloomUpTex[m].Destroy();
	m_scratchTransientHeap.Destroy(CDx12Device::Instance().GetCurrentFrameFenceTarget());

	m_width = 0;
	m_height = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_hizMipCount = 0;
	m_prevViewProjValid = false;
	m_historyValid = false;
	m_contactHistoryValid = false;
	m_contactCurrentIdx = 0;
	m_ssrHistoryValid = false;
	m_taaHistoryValid = false;
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_ssrBuiltThisFrame = false;
}

void CNativeGraphics::Destroy()
{
	ReleaseSizeResources();

	m_histBuf.Destroy();
	m_exposureOutTex.Destroy();

	m_upscaleMvTex.Destroy();
	m_upscaleReactTex.Destroy();
	m_upscaleCompTex.Destroy();
	m_upscaleDeltaTex.Destroy();
	m_upscaleOutTex.Destroy();
	m_upscaleInW = 0;
	m_upscaleInH = 0;
	m_upscaleOutW = 0;
	m_upscaleOutH = 0;
	m_upscaleOutFmt = DXGI_FORMAT_UNKNOWN;
	m_upscaleDeltaValidThisFrame = false;

	m_shared.reset();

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

	// Zero-stutter fast path for TargetSVP: share all compiled shaders and STBN from TargetMain
	if (RImplementation.TargetMain && RImplementation.TargetMain->m_native_gfx &&
		RImplementation.TargetMain->m_native_gfx != this &&
		RImplementation.TargetMain->m_native_gfx->m_shadersReady &&
		RImplementation.TargetMain->m_native_gfx->m_shared)
	{
		m_shared = RImplementation.TargetMain->m_native_gfx->m_shared;
		if (!EnsureExposureResources())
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
	st->csSsrTrace        = CompileShader("native_ssr_trace.cs", EShaderStage::Compute);
	st->csSsrResolve      = CompileShader("native_ssr_resolve.cs", EShaderStage::Compute);
	st->csTaa             = CompileShader("native_taa.cs", EShaderStage::Compute);
	st->csMvPrepare       = CompileShader("native_mv_prepare.cs", EShaderStage::Compute);
	st->csReactiveDelta   = CompileShader("native_reactive_delta.cs", EShaderStage::Compute);
	st->csBloomDown       = CompileShader("native_bloom_down.cs", EShaderStage::Compute);
	st->csBloomUp         = CompileShader("native_bloom_up.cs", EShaderStage::Compute);
	st->csHistBuild       = CompileShader("native_histogram_build.cs", EShaderStage::Compute);
	st->csHistAdapt       = CompileShader("native_histogram_adapt.cs", EShaderStage::Compute);

	st->vsApply           = CompileShader("native_apply.vs", EShaderStage::Vertex);

	st->psApply           = CompileShader("native_apply.ps", EShaderStage::Pixel);
	st->psSsrApply        = CompileShader("native_ssr_apply.ps", EShaderStage::Pixel);
	st->psRcasApply       = CompileShader("native_rcas_apply.ps", EShaderStage::Pixel);
	st->psPosHeatUpscale  = CompileShader("native_pos_heat_upscale.ps", EShaderStage::Pixel);
	{
		const SShaderMacroDef depthMacro{ "DEPTH_ONLY", "1" };
		st->psDepthUpscale = CompileShader("native_pos_heat_upscale.ps", EShaderStage::Pixel, &depthMacro, 1);
	}
	st->psBloomExport     = CompileShader("native_bloom_export.ps", EShaderStage::Pixel);
	st->psExposureExport  = CompileShader("native_exposure_export.ps", EShaderStage::Pixel);

	static const char kHudStampPS[] = "float4 main() : SV_Target { return float4(0.0f, 0.0f, 1.0f, 0.0f); }\n";
	st->psHudStamp = CompileShaderFromSource("native_hud_stamp.ps", kHudStampPS, sizeof(kHudStampPS) - 1, EShaderStage::Pixel);

	if (!st->csHiZBuild || !st->csHiZReduce || !st->csGtao || !st->csGtaoDenoise ||
		!st->csContact || !st->csContactDenoise ||
		!st->csSsrTrace || !st->csSsrResolve || !st->csTaa || !st->csMvPrepare || !st->csReactiveDelta ||
		!st->csBloomDown || !st->csBloomUp || !st->csHistBuild || !st->csHistAdapt ||
		!st->vsApply || !st->psApply || !st->psSsrApply ||
		!st->psRcasApply || !st->psPosHeatUpscale || !st->psDepthUpscale ||
		!st->psBloomExport || !st->psExposureExport || !st->psHudStamp)
	{
		Msg("! [DX12 NATIVE_GFX] Failed to compile one or more core native shaders.");
		Destroy();
		m_initAttempted = true;
		return false;
	}

	if (!EnsureSTBN(*st) || !EnsureExposureResources())
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	m_shared = std::move(st);
	m_shadersReady = true;
	Msg("* [DX12 NATIVE_GFX] Native DX12 Compute Graphics (Hi-Z + STBN + XeGTAO + Contact Shadows + GGX SSR + TAA/RCAS + Karis Bloom + 256-Bin Exposure) initialized.");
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
		!m_gtaoRawTex.Create("NativeGtaoRaw", halfW, halfH, DXGI_FORMAT_R16_FLOAT, 1, true) ||
		!m_gtaoResolvedTex[0].Create("NativeGtaoRes0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_gtaoResolvedTex[1].Create("NativeGtaoRes1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_contactResolvedTex[0].Create("NativeContactRes0", width, height, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
		!m_contactResolvedTex[1].Create("NativeContactRes1", width, height, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
		!m_ssrResolvedTex[0].Create("NativeSsrRes0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_ssrResolvedTex[1].Create("NativeSsrRes1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_taaHistoryTex[0].Create("NativeTaaHist0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_taaHistoryTex[1].Create("NativeTaaHist1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
	{
		ReleaseSizeResources();
		return false;
	}

	// Alias non-overlapping transient scratch textures on a single placed DEFAULT heap:
	//   Group A: m_contactRawTex (offset 0)
	//   Group C: m_ssrRawTex (offset 0) + m_ssrMetaTex
	//   Group D: m_bloomDownTex[0..5] + m_bloomUpTex[0..4] (offset 0)
	// m_gtaoRawTex stays out, XeGTAO can run on the async queue while contact shadows run on Direct.
	auto alignUp = [](uint64_t v, uint64_t a) -> uint64_t { return (v + a - 1ull) & ~(a - 1ull); };
	uint64_t aContact = 0, aSsrRaw = 0, aSsrMeta = 0;
	const uint64_t szContact = CDx12NativeTexture2D::QueryAllocationInfo(width, height, DXGI_FORMAT_R8_UNORM, 1, true, aContact);
	const uint64_t szSsrRaw  = CDx12NativeTexture2D::QueryAllocationInfo(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, aSsrRaw);
	const uint64_t szSsrMeta = CDx12NativeTexture2D::QueryAllocationInfo(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true, aSsrMeta);
	const uint64_t offSsrMeta = alignUp(szSsrRaw, aSsrMeta);
	const uint64_t endGroupC  = offSsrMeta + szSsrMeta;

	uint64_t offBloomDown[BLOOM_MIPS]{};
	uint64_t offBloomUp[BLOOM_MIPS - 1]{};
	uint64_t curBloom = 0;
	{
		u32 bw = _max(1u, width / 2u);
		u32 bh = _max(1u, height / 2u);
		for (u32 m = 0; m < BLOOM_MIPS; ++m)
		{
			m_bloomW[m] = bw;
			m_bloomH[m] = bh;
			uint64_t al = 0;
			const uint64_t sz = CDx12NativeTexture2D::QueryAllocationInfo(bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true, al);
			curBloom = alignUp(curBloom, al);
			offBloomDown[m] = curBloom;
			curBloom += sz;
			if (m < BLOOM_MIPS - 1)
			{
				curBloom = alignUp(curBloom, al);
				offBloomUp[m] = curBloom;
				curBloom += sz;
			}
			bw = _max(1u, bw / 2u);
			bh = _max(1u, bh / 2u);
		}
	}
	const uint64_t endGroupD = curBloom;
	const uint64_t heapBytes = std::max<uint64_t>({ szContact, endGroupC, endGroupD });
	const uint64_t logicalBytes = szContact + endGroupC + endGroupD;

	bool aliasedOk = (heapBytes > 0) && m_scratchTransientHeap.Create("NativeScratchTransientHeap", heapBytes);
	if (aliasedOk)
	{
		aliasedOk =
			m_contactRawTex.CreatePlaced(m_scratchTransientHeap, 0, "NativeContactRaw", width, height, DXGI_FORMAT_R8_UNORM, 1, true) &&
			m_ssrRawTex.CreatePlaced(m_scratchTransientHeap, 0, "NativeSsrRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) &&
			m_ssrMetaTex.CreatePlaced(m_scratchTransientHeap, offSsrMeta, "NativeSsrMeta", width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true);
		for (u32 m = 0; m < BLOOM_MIPS && aliasedOk; ++m)
		{
			char nm[64];
			xr_sprintf(nm, "NativeBloomDown%u", m);
			aliasedOk = m_bloomDownTex[m].CreatePlaced(m_scratchTransientHeap, offBloomDown[m], nm,
				m_bloomW[m], m_bloomH[m], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true);
			if (aliasedOk && m < BLOOM_MIPS - 1)
			{
				xr_sprintf(nm, "NativeBloomUp%u", m);
				aliasedOk = m_bloomUpTex[m].CreatePlaced(m_scratchTransientHeap, offBloomUp[m], nm,
					m_bloomW[m], m_bloomH[m], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true);
			}
		}
		if (aliasedOk)
		{
			m_scratchTransientHeap.ReportLogicalBytes(logicalBytes);
		}
		else
		{
			// Fallback to independent allocations if placed resource creation failed
			m_contactRawTex.Destroy();
			m_ssrRawTex.Destroy();
			m_ssrMetaTex.Destroy();
			for (u32 m = 0; m < BLOOM_MIPS; ++m) m_bloomDownTex[m].Destroy();
			for (u32 m = 0; m < BLOOM_MIPS - 1; ++m) m_bloomUpTex[m].Destroy();
			m_scratchTransientHeap.Destroy(dev.GetCurrentFrameFenceTarget());
		}
	}

	if (!aliasedOk)
	{
		if (!m_contactRawTex.Create("NativeContactRaw", width, height, DXGI_FORMAT_R8_UNORM, 1, true) ||
			!m_ssrRawTex.Create("NativeSsrRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
			!m_ssrMetaTex.Create("NativeSsrMeta", width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true))
		{
			ReleaseSizeResources();
			return false;
		}
		for (u32 m = 0; m < BLOOM_MIPS; ++m)
		{
			char nm[64];
			xr_sprintf(nm, "NativeBloomDown%u", m);
			if (!m_bloomDownTex[m].Create(nm, m_bloomW[m], m_bloomH[m], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
			{
				ReleaseSizeResources();
				return false;
			}
			if (m < BLOOM_MIPS - 1)
			{
				xr_sprintf(nm, "NativeBloomUp%u", m);
				if (!m_bloomUpTex[m].Create(nm, m_bloomW[m], m_bloomH[m], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
				{
					ReleaseSizeResources();
					return false;
				}
			}
		}
	}

	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	m_gtaoRawTex.ClearUavFloat(cmd, 1.0f, 1.0f, 1.0f, 1.0f);
	m_gtaoResolvedTex[0].ClearUavFloat(cmd, 0.0f, 0.5f, 1.0f, 1.0f);
	m_gtaoResolvedTex[1].ClearUavFloat(cmd, 0.0f, 0.5f, 1.0f, 1.0f);
	m_contactResolvedTex[0].ClearUavFloat(cmd, 1.0f, 0.0f, 0.0f, 0.0f);
	m_contactResolvedTex[1].ClearUavFloat(cmd, 1.0f, 0.0f, 0.0f, 0.0f);
	m_ssrResolvedTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_ssrResolvedTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_taaHistoryTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	m_taaHistoryTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
	if (!aliasedOk)
	{
		m_contactRawTex.ClearUavFloat(cmd, 1.0f, 1.0f, 1.0f, 1.0f);
		m_ssrRawTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		m_ssrMetaTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		for (u32 m = 0; m < BLOOM_MIPS; ++m)
		{
			m_bloomDownTex[m].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
			if (m < BLOOM_MIPS - 1)
				m_bloomUpTex[m].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		}
	}

	m_width = width;
	m_height = height;
	m_halfWidth = halfW;
	m_halfHeight = halfH;
	m_hizMipCount = mips;
	InvalidateHistory();
	Msg("* [DX12 NATIVE_GFX] Allocated Hi-Z (%ux%u, %u mips), XeGTAO (%ux%u raw), Contact Shadows, GGX SSR, TAA+RCAS, and 6-Mip Karis Bloom (Transient Heap: %.1f MB phys / %.1f MB logical, saved %.1f MB).",
		width, height, mips, halfW, halfH,
		double(m_scratchTransientHeap.GetHeapSizeBytes()) / (1024.0 * 1024.0),
		double(m_scratchTransientHeap.GetLogicalBytes()) / (1024.0 * 1024.0),
		double(m_scratchTransientHeap.GetSavedBytes()) / (1024.0 * 1024.0));
	return true;
}

SCbvSlice CNativeGraphics::UploadFrameCB() const
{
	return UploadCB(&m_cbData, sizeof(m_cbData));
}

void CNativeGraphics::StampHudMask(CDx12RenderTarget* mvRt, ID3DDepthStencilView* depthDsv, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_HUD_MASK_STAMP);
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

void CNativeGraphics::BuildHiZPyramid(CDx12RenderTarget* posRt, CDx12RenderTarget* mvRt, u32 width, u32 height, bool isSVP)
{
	PIX_EVENT(NATIVE_HIZ_PYRAMID);
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_ssrBuiltThisFrame = false;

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
		InvalidateHistory(true);
	m_prevCamPos = RV.vCameraPosition;

	Fmatrix viewProj;
	viewProj.mul(RV.mProject, RV.mView);

	m_cbData.mView = RV.mView;
	m_cbData.mInvView = RV.mInvView;
	m_cbData.mProj = RV.mProject;
	m_cbData.mPrevViewProj = m_prevViewProjValid ? m_prevViewProj : viewProj;

	m_cbData.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	m_cbData.vHalfScreenParams.set(float(m_halfWidth), float(m_halfHeight), 1.0f / float(m_halfWidth), 1.0f / float(m_halfHeight));
	m_cbData.vProjParams.set(RV.mProject._11, RV.mProject._22, RV.mProject._31, RV.mProject._32);
	m_cbData.vSunDirView.set(0.f, -1.f, 0.f, 0.f);
	m_cbData.vHiZParams.set(float(width), float(height), float(width), float(height));
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);

	// Transition ALL mips of m_hizTex to UAV explicitly so Pass 1 + Pass 2 subresource transitions stay 100% D3D12-valid
	m_hizTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	// Pass 1: Extract Mip 0 (HUD-excluded) + LDS downsample Mips 1..4 in one dispatch
	{
		SSrvBind srvs[2] = { SSrvBind::FromRT(posRt), SSrvBind::FromRT(mvRt) };
		SUavBind uavs[5]{};
		for (u32 m = 0; m < 5u; ++m)
			uavs[m].uav = m_hizTex.GetMipUav(m);
		// Pass res=m_hizTex on uavs[0] only (with statePtr=nullptr) so DispatchCS emits a single UAV barrier without whole-resource transition
		uavs[0].res = m_hizTex.GetResource();

		DispatchCS(m_shared->csHiZBuild.get(), UploadFrameCB(), {}, srvs, 2, uavs, 5, nullptr, 0,
			(width + 15u) / 16u, (height + 15u) / 16u, 1u);
	}

	// Pass 2: Conservative odd-dimension reduction for remaining mips (starts earlier than mip 5
	// whenever a mip 0..3 dimension is odd so non-multiple-of-16 resolutions never drop edge texels)
	u32 reduceStartMip = 5;
	for (u32 m = 1; m < 5 && m < m_hizMipCount; ++m)
	{
		const u32 srcW = _max(width >> (m - 1), 1u);
		const u32 srcH = _max(height >> (m - 1), 1u);
		if ((srcW > 1u && (srcW & 1u) != 0u) || (srcH > 1u && (srcH & 1u) != 0u))
		{
			reduceStartMip = m;
			break;
		}
	}

	if (m_hizMipCount > reduceStartMip)
	{
		for (u32 m = reduceStartMip; m < m_hizMipCount; ++m)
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

		// Bring remaining UAV subresources (0..reduceStartMip-2 and N-1) to unified SRV state via barrier batcher
		const D3D12_RESOURCE_STATES srvAll = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		for (u32 i = 0; i + 1u < reduceStartMip; ++i)
			m_hizTex.TransitionSubresource(cmd, i, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, srvAll);
		m_hizTex.TransitionSubresource(cmd, m_hizMipCount - 1u, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, srvAll);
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
		if (!L || !L->vis.visible || L->flags.bHudMode)
			continue;
		const float lRange = L->rt_range();
		if (lRange < 1.0f)
			continue;
		const Fvector& lPos = L->rt_position();
		const Fcolor& lCol = L->rt_color();
		const float dSq = camPos.distance_to_sqr(lPos);
		const float maxR = _min(lRange * 1.15f, 16.0f);
		if (dSq > maxR * maxR)
			continue;
		const float lum = lCol.r * 0.3f + lCol.g * 0.59f + lCol.b * 0.11f;
		if (lum < 0.05f)
			continue;
		float hyst = 1.0f;
		if (m_hasPrevDomDynLight && lPos.distance_to_sqr(m_prevDomDynLightPos) < 2.25f)
			hyst = 1.45f;
		const float score = (lum * lRange * weightBoost * hyst) / (1.5f + dSq * 0.22f);
		if (score > m_domDynLightScore)
		{
			m_domDynLightScore = score;
			m_domDynLightPos = lPos;
			m_hasDomDynLight = true;
		}
	}
}

void CNativeGraphics::DispatchContactShadows(CDx12RenderTarget* posRt, CDx12RenderTarget* mvRt,
	bool sunEnabled, bool isSVP)
{
	PIX_EVENT(NATIVE_CONTACT_SHADOWS);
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

	static const float kStepsByQuality[3] = { 10.0f, 12.0f, 18.0f };
	const int q = clampr(ps_r4_native_contact_shadows_quality, 0, 2);
	const float userLen = clampr(ps_r4_native_contact_shadows_len, 0.2f, 2.0f);
	const float userStrength = clampr(ps_r4_native_contact_shadows_strength, 0.1f, 1.5f);
	const float compatLen = (ps_ssfx_sss.x > 0.05f) ? clampr(ps_ssfx_sss.x, 0.35f, 2.0f) : 1.0f;

	// Exact HUD-to-world horizontal view scale tan(hud_fov/2) / tan(world_fov/2) = mProject._11 / mProjectHud._11
	// so HUD weapon contact shadows march in true HUD view space at any HUD FOV or ADS zoom.
	const auto& RV = Device.m_rt_view;
	const float worldProj11 = _abs(RV.mProject._11);
	const float hudProj11 = _abs(RV.mProjectHud._11);
	const float hudViewScale = (worldProj11 > 1e-4f && hudProj11 > 1e-4f)
		? clampr(worldProj11 / hudProj11, 0.15f, 4.0f) : 1.0f;

	const float contactTemporal = (m_contactHistoryValid && !isSVP) ? 0.35f : 0.0f;
	m_cbData.vSunDirView.set(sunDirView.x, sunDirView.y, sunDirView.z, sunActive);
	m_cbData.vGtaoExtra.z = contactTemporal;
	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrExtra.w = hudViewScale;
	m_cbData.vContactParams.set(userLen * compatLen, kStepsByQuality[q], 0.05f, 0.10f * clampr(userLen, 0.55f, 1.35f));
	// Low uses a fixed checkerboard; Medium and High trace full resolution for crisp grass and HUD weapon details.
	const bool checkerboard = (q == 0);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, checkerboard ? 1.0f : 0.0f, clampr(userStrength, 0.1f, 1.5f));
	const SCbvSlice cb = UploadFrameCB();

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Hi-Z Contact Shadow raymarch
	{
		if (m_contactRawTex.IsPlaced())
			m_contactRawTex.BeginAliasedUse(CDx12Device::Instance().GetCommandList());
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_hizTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_contactRawTex) };
		SDescriptorIndex smps[1] = { SmpPointClamp() };
		DispatchCS(m_shared->csContact.get(), cb, {}, srvs, 4, uavs, 1, smps, 1,
			checkerboard ? ((m_width + 1u) / 2u + 7u) / 8u : gx, gy, 1u);
	}

	// Pass 2: 3x3 depth+normal edge-preserving bilateral denoise + border-aware temporal stabilization
	const u32 prevIdx = m_contactCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_contactRawTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex2D(m_contactResolvedTex[prevIdx]),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_contactResolvedTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csContactDenoise.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u);
	}

	m_contactCurrentIdx = curIdx;
	m_contactHistoryValid = true;
	m_contactBuiltThisFrame = true;
}

void CNativeGraphics::PrepareAsyncGTAO(ID3D12GraphicsCommandList* directCmd)
{
	// On legacy barrier fallback, PIXEL_SHADER_RESOURCE is invalid on D3D12_COMMAND_LIST_TYPE_COMPUTE queues
	const D3D12_RESOURCE_STATES srvState = CDx12Device::Instance().IsEnhancedBarriersActive()
		? (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
		: D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	m_hizTex.TransitionTo(directCmd, srvState);
	m_gtaoResolvedTex[m_gtaoCurrentIdx].TransitionTo(directCmd, srvState);
	m_gtaoResolvedTex[1u - m_gtaoCurrentIdx].TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
	m_gtaoRawTex.TransitionTo(directCmd, D3D12_RESOURCE_STATE_COMMON);
}

void CNativeGraphics::DispatchGTAO(CDx12RenderTarget* posRt, CDx12RenderTarget* mvRt, bool isSVP, ID3D12GraphicsCommandList* asyncCmd)
{
	PIX_EVENT(NATIVE_XEGTAO);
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
	const float minOcc = (ps_ssfx_ao_setup1.w > 0.01f) ? clampr(ps_ssfx_ao_setup1.w, 0.14f, 0.45f) : 0.22f;
	const float temporal = (m_historyValid && !isSVP) ? 0.52f : 0.0f;

	m_cbData.vHalfScreenParams.set(float(m_halfWidth), float(m_halfHeight), 1.0f / float(m_halfWidth), 1.0f / float(m_halfHeight));
	m_cbData.vGtaoParams.set(radius, intensity, kSlices[q], kSteps[q]);
	m_cbData.vGtaoExtra.set(maxDist, hudInt > 0.01f ? hudInt : 0.85f, temporal, float(m_frameCounter & 63u));
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, minOcc);
	const SCbvSlice cb = UploadFrameCB();

	const u32 hgx = (m_halfWidth + 7u) / 8u;
	const u32 hgy = (m_halfHeight + 7u) / 8u;
	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Half-res Intel XeGTAO horizon integration + Bent Normals
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_hizTex),
			SSrvBind::FromRT(posRt),
			SSrvBind::FromTex3D(m_shared->stbnTex),
			SSrvBind::FromRT(mvRt)
		};
		if (asyncCmd)
		{
			srvs[0] = srvs[0].ReadOnly();
			srvs[2] = srvs[2].ReadOnly();
		}
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_gtaoRawTex) };
		SDescriptorIndex smps[1] = { SmpPointClamp() };
		DispatchCS(m_shared->csGtao.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, hgx, hgy, 1u, asyncCmd);
	}

	// Pass 2: 3x3 depth+normal bilateral denoise + neighborhood-clamped temporal stabilization
	const u32 prevIdx = m_gtaoCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	{
		SSrvBind srvs[4] = {
			SSrvBind::FromTex2D(m_gtaoRawTex),
			SSrvBind::FromRT(posRt),
			asyncCmd ? SSrvBind::FromTex2D(m_gtaoResolvedTex[prevIdx]).ReadOnly() : SSrvBind::FromTex2D(m_gtaoResolvedTex[prevIdx]),
			SSrvBind::FromRT(mvRt)
		};
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_gtaoResolvedTex[curIdx]) };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DispatchCS(m_shared->csGtaoDenoise.get(), cb, {}, srvs, 4, uavs, 1, smps, 1, gx, gy, 1u, asyncCmd);
	}
	if (asyncCmd)
	{
		m_gtaoRawTex.TransitionTo(asyncCmd, D3D12_RESOURCE_STATE_COMMON);
		m_gtaoResolvedTex[curIdx].TransitionTo(asyncCmd, D3D12_RESOURCE_STATE_COMMON);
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

	const CDx12ShaderModule* activePs = (mode == 5) ? m_shared->psSsrApply.get() : m_shared->psApply.get();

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
	PIX_EVENT(NATIVE_GTAO_EXPORT);
	if (!m_gtaoBuiltThisFrame || !dstRt)
		return;
	DrawFullscreenApply(dstRt, SSrvBind::FromTex2D(m_gtaoResolvedTex[m_gtaoCurrentIdx]),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 0, EBlendMode::Replace);
}

void CNativeGraphics::ExportExternalAO(CDx12RenderTarget* dstRt, const SSrvBind& srcBind, u32 width, u32 height)
{
	if (!dstRt || !srcBind.srv.IsValid())
		return;
	DrawFullscreenApply(dstRt, srcBind, SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 0, EBlendMode::Replace);
}

void CNativeGraphics::ApplyExternalAOStandalone(CDx12RenderTarget* sceneRt, const SSrvBind& srcBind,
	CDx12RenderTarget* posRt, CDx12RenderTarget* diffuseRt, CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	if (!sceneRt || !srcBind.srv.IsValid())
		return;
	DrawFullscreenApply(sceneRt, srcBind, SSrvBind::FromRT(posRt), SSrvBind::FromRT(diffuseRt), SSrvBind::FromRT(accumRt),
		width, height, 1, EBlendMode::Multiply);
}

void CNativeGraphics::ApplyGTAOStandalone(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* diffuseRt, CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_GTAO_APPLY);
	if (!m_gtaoBuiltThisFrame || !sceneRt)
		return;
	DrawFullscreenApply(sceneRt, SSrvBind::FromTex2D(m_gtaoResolvedTex[m_gtaoCurrentIdx]),
		SSrvBind::FromRT(posRt), SSrvBind::FromRT(diffuseRt), SSrvBind::FromRT(accumRt),
		width, height, 1, EBlendMode::Multiply);
}

void CNativeGraphics::ExportContactShadows(CDx12RenderTarget* dstRt, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_CONTACT_EXPORT);
	if (!m_contactBuiltThisFrame || !dstRt)
		return;
	DrawFullscreenApply(dstRt, SSrvBind::FromTex2D(m_contactResolvedTex[m_contactCurrentIdx]),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 2, EBlendMode::Replace);
}

void CNativeGraphics::ApplyContactShadowsToAccumulator(CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_CONTACT_APPLY);
	if (!m_contactBuiltThisFrame || !accumRt)
		return;
	DrawFullscreenApply(accumRt, SSrvBind::FromTex2D(m_contactResolvedTex[m_contactCurrentIdx]),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 3, EBlendMode::Multiply);
}

void CNativeGraphics::ExportExternalContactShadow(CDx12RenderTarget* dstRt, const SSrvBind& srcBind, u32 width, u32 height)
{
	if (!dstRt || !srcBind.srv.IsValid())
		return;
	DrawFullscreenApply(dstRt, srcBind, SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 2, EBlendMode::Replace);
}

void CNativeGraphics::ApplyExternalContactShadowToAccumulator(CDx12RenderTarget* accumRt, const SSrvBind& srcBind, u32 width, u32 height)
{
	if (!accumRt || !srcBind.srv.IsValid())
		return;
	DrawFullscreenApply(accumRt, srcBind, SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 3, EBlendMode::Multiply);
}

void CNativeGraphics::ApplyNightContactShadowsToScene(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_NIGHT_CONTACT_APPLY);
	if (!m_contactBuiltThisFrame || !sceneRt || !posRt)
		return;
	DrawFullscreenApply(sceneRt, SSrvBind::FromTex2D(m_contactResolvedTex[m_contactCurrentIdx]),
		SSrvBind::FromRT(posRt), SSrvBind::Null(), SSrvBind::Null(), width, height, 4, EBlendMode::Multiply);
}

void CNativeGraphics::ApplyInteriorDarkness(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* accumRt, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_INTERIOR_DARKNESS);
	// Underground levels are already lit for darkness, night vision packs other data into the scene color
	extern Fvector4 ps_dev_param_8;
	if (!m_hizBuiltThisFrame || !sceneRt || !posRt || !accumRt ||
		ps_ssfx_is_underground || ps_dev_param_8.x >= 1.f)
		return;

	Fvector4 hemi = { 0.f, 0.f, 0.f, 0.f };
	const auto& RE = Device.m_rt_env;
	if (RE.valid)
		hemi.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z, 0.f);
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
		hemi = g_pGamePersistent->Environment().CurrentEnv->hemi_color;

	// Labs without the underground flag and pitch black nights give almost no sky light, fade out there
	const float day = clampr((hemi.x * 0.2126f + hemi.y * 0.7152f + hemi.z * 0.0722f - 0.05f) / 0.10f, 0.0f, 1.0f);
	const float strength = clampr(ps_r4_native_interior_darkness, 0.0f, 1.0f) * 0.85f * day;
	if (strength < 0.001f)
		return;

	m_cbData.vSsrExtra.z = strength;
	DrawFullscreenApply(sceneRt, SSrvBind::FromRT(posRt), SSrvBind::FromRT(posRt), SSrvBind::Null(), SSrvBind::FromRT(accumRt),
		width, height, 7, EBlendMode::Multiply);
}

void CNativeGraphics::DispatchSSR(CDx12RenderTarget* posRt, CDx12RenderTarget* diffuseRt,
	CDx12RenderTarget* sceneRt, CDx12RenderTarget* mvRt,
	const SSrvBind& env0Bind, const SSrvBind& env1Bind,
	CDx12RenderTarget* tonemapRt, bool isSVP,
	SCbvSlice wgiSpecCb, const SSrvBind& wgiClip0Bind, const SSrvBind& wgiClip1Bind)
{
	PIX_EVENT(NATIVE_GGX_SSR);
	m_ssrBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_ssr || !m_hizBuiltThisFrame || !posRt || !diffuseRt || !sceneRt)
		return;

	const auto& RE = Device.m_rt_env;
	Fvector3 hemiCol = { 0.35f, 0.38f, 0.42f };
	Fvector3 skyCol = { 0.45f, 0.50f, 0.56f };
	Fvector3 fogCol = { 0.40f, 0.44f, 0.48f };
	Fvector3 sunCol = { 0.0f, 0.0f, 0.0f };
	float fogNear = 10.f, fogFar = 250.f, rainDens = 0.f, envWeight = 0.f, skyRot = 0.f;
	if (RE.valid)
	{
		hemiCol.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z);
		skyCol.set(RE.sky_color.x, RE.sky_color.y, RE.sky_color.z);
		fogCol.set(RE.fog_color.x, RE.fog_color.y, RE.fog_color.z);
		sunCol.set(RE.sun_color.x, RE.sun_color.y, RE.sun_color.z);
		fogNear = RE.fog_near;
		fogFar = RE.fog_far;
		rainDens = RE.rain_density;
		envWeight = RE.weight;
		skyRot = RE.sky_rotation;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		hemiCol.set(desc.hemi_color.x, desc.hemi_color.y, desc.hemi_color.z);
		skyCol.set(desc.sky_color.x, desc.sky_color.y, desc.sky_color.z);
		fogCol.set(desc.fog_color.x, desc.fog_color.y, desc.fog_color.z);
		sunCol.set(desc.sun_color.x, desc.sun_color.y, desc.sun_color.z);
		fogNear = desc.fog_near;
		fogFar = desc.fog_far;
		rainDens = desc.rain_density;
		envWeight = desc.weight;
		skyRot = desc.sky_rotation;
	}

	static const float kSteps[3] = { 16.0f, 28.0f, 44.0f };
	const int q = isSVP ? 0 : clampr(ps_r4_native_ssr_quality, 0, 2);
	const float upscaleBudget = isSVP ? 1.0f : CNativeUpscalerManager::Instance().GetComputeScaleBudget(ps_r4_upscaler, ps_r4_upscaler_quality);
	const float raySteps = _max(12.0f, floorf(kSteps[q] * upscaleBudget + 0.5f));

	const float userInt = clampr(ps_r4_native_ssr_intensity, 0.0f, 2.0f);
	const float worldInt = (ps_ssfx_ssr_2.x > 0.01f ? clampr(ps_ssfx_ssr_2.x, 0.05f, 2.5f) : 1.0f) * userInt;
	const float skyInt = (ps_ssfx_ssr_2.y > 0.05f ? clampr(ps_ssfx_ssr_2.y, 0.2f, 2.5f) : 1.0f) * userInt;
	const float wpnInt = (ps_ssfx_ssr_2.z > 0.01f ? clampr(ps_ssfx_ssr_2.z, 0.0f, 1.5f) : 0.7f) * userInt;
	const float maxWpn = (ps_ssfx_ssr_2.w > 0.001f ? clampr(ps_ssfx_ssr_2.w * 0.22f, 0.02f, 0.22f) : 0.04f) * clampr(userInt, 0.0f, 1.25f);

	const float maxRough = clampr(ps_r4_native_ssr_max_roughness, 0.1f, 0.95f);
	const float temporal = (m_ssrHistoryValid && !isSVP) ? 0.82f : 0.0f;
	const bool underground = (ps_ssfx_is_underground != 0);
	const float sunLuma = clampr(sunCol.x * 0.2126f + sunCol.y * 0.7152f + sunCol.z * 0.0722f, 0.0f, 2.0f);

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrParams.set(worldInt, skyInt, wpnInt, maxWpn);
	m_cbData.vSsrConfig.set(raySteps, maxRough, temporal, envWeight);
	m_cbData.vSsrEnv.set(hemiCol.x * 1.05f, hemiCol.y * 1.05f, hemiCol.z * 1.05f, rainDens);
	m_cbData.vSsrFog.set(fogNear, 1.0f / _max(fogFar - fogNear, 1.0f), 140.0f, underground ? 1.0f : 0.0f);
	m_cbData.vSkyColor.set(skyCol.x, skyCol.y, skyCol.z, 1.0f);
	m_cbData.vFogColorWorld.set(fogCol.x, fogCol.y, fogCol.z, fogFar);
	m_cbData.vSsrExtra.set(sunLuma, skyRot, 0.0f, 0.0f);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	const SCbvSlice cb = UploadFrameCB();

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;
	const u32 prevIdx = m_ssrCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Stochastic GGX VNDF + Hi-Z Raymarch + World-Space Local Specular IBL Fallback
	{
		if (m_ssrRawTex.IsPlaced())
		{
			ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList();
			m_ssrRawTex.BeginAliasedUse(cmd);
			m_ssrMetaTex.BeginAliasedUse(cmd);
		}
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
	PIX_EVENT(NATIVE_SSR_APPLY);
	if (!m_ssrBuiltThisFrame || !sceneRt)
		return;
	DrawFullscreenApply(sceneRt, SSrvBind::FromTex2D(m_ssrResolvedTex[m_ssrCurrentIdx]),
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 5, EBlendMode::AlphaBlend);
}

void CNativeGraphics::ApplyExternalSSRToScene(CDx12RenderTarget* sceneRt, const SSrvBind& srcBind, u32 width, u32 height)
{
	if (!sceneRt || !srcBind.srv.IsValid())
		return;
	DrawFullscreenApply(sceneRt, srcBind,
		SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(), width, height, 5, EBlendMode::AlphaBlend);
}

void CNativeGraphics::DispatchAndApplyTAA(CDx12RenderTarget* sceneRt, CDx12RenderTarget* posRt,
	CDx12RenderTarget* mvRt, u32 width, u32 height, bool isSVP, bool seedHistory)
{
	PIX_EVENT(NATIVE_TAA_RCAS);
	if (!ps_r4_native_graphics || (!ps_r4_native_taa && ps_r4_upscaler < 2) || !m_hizBuiltThisFrame ||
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
		if (ps_r4_upscaler == 1)
			GetNativeTaaJitterPx(f, jx, jy);
		else if (ps_r4_upscaler == 3 && RImplementation.o.dx10_msaa == 0 &&
			CNativeUpscalerManager::Instance().IsHardwareUpscalerActive(ps_r4_upscaler))
		{
			const u32 dispW = (RImplementation.TargetMain && RImplementation.TargetMain->DisplayWidth > 0)
				? RImplementation.TargetMain->DisplayWidth : width;
			GetFsr3JitterPx(f, width, dispW, jx, jy);
		}
		else if (ps_r4_upscaler >= 2)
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
		SSrvBind psSrvs[3] = { SSrvBind::FromTex2D(m_taaHistoryTex[curIdx]), SSrvBind::FromRT(mvRt), SSrvBind::Null() };
		SDescriptorIndex smps[1] = { SmpLinearClamp() };
		DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psRcasApply.get(), cb, {},
			outRts, 1, nullptr, width, height, psSrvs, 3, smps, 1, EBlendMode::Replace);
	}

	m_taaCurrentIdx = curIdx;
	m_taaHistoryValid = true;
}

void CNativeGraphics::DispatchAndExportBloom(CDx12RenderTarget* sceneRt, CDx12RenderTarget* emissiveRt,
	CDx12RenderTarget* mvRt, u32 dstWidth, u32 dstHeight, bool isSVP)
{
	PIX_EVENT(NATIVE_KARIS_BLOOM);
	if (!ps_r4_native_graphics || !ps_r4_native_bloom || !m_hizBuiltThisFrame ||
		!sceneRt || !m_shared || !m_shared->csBloomDown || !m_shared->csBloomUp || !m_shared->psBloomExport)
		return;

	const auto& RE = Device.m_rt_env;
	float envThreshold = 1.05f;
	float envExposure = 1.0f;
	float skyScale = 1.0f;
	if (ps_ssfx_bloom_use_presets && RE.valid)
	{
		// Weather configs give the threshold on a 1..10 log scale. Map it to linear scene brightness
		// (3.5 = middle grey, 10 = tonemapper white) to match the recovered highlights in the shader.
		envThreshold = 0.18f * powf(2.0f, (clampr(RE.bloom_threshold, 1.0f, 10.0f) - 3.5f) * (6.064f / 6.5f));
		skyScale = clampr(RE.bloom_sky_intensity / 0.6f, 0.0f, 4.0f);
		envExposure = clampr(RE.bloom_exposure * 0.35f, 0.35f, 2.2f);
	}

	const float threshold = clampr(ps_r4_native_bloom_threshold * (ps_ssfx_bloom_use_presets ? (envThreshold / 1.05f) : 1.0f), 0.45f, 6.0f);
	const float softKnee = threshold * 0.5f;
	const float intensity = clampr(ps_r4_native_bloom_intensity * envExposure * (isSVP ? 0.70f : 1.0f), 0.0f, 3.5f);
	const float filterRadius = clampr(ps_ssfx_bloom_2.x > 0.1f ? (ps_ssfx_bloom_2.x * 0.42f) : 1.15f, 0.75f, 1.65f);

	SDescriptorIndex smps[1] = { SmpLinearClamp() };

	// 1. 6-Mip 13-tap Jimenez + Karis Downsample Pyramid (1/2 -> 1/64)
	if (m_bloomDownTex[0].IsPlaced())
	{
		ID3D12GraphicsCommandList* cmd = CDx12Device::Instance().GetCommandList();
		for (u32 m = 0; m < BLOOM_MIPS; ++m)
		{
			m_bloomDownTex[m].BeginAliasedUse(cmd);
			if (m < BLOOM_MIPS - 1)
				m_bloomUpTex[m].BeginAliasedUse(cmd);
		}
	}
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		const u32 srcW = (m == 0) ? m_width : m_bloomW[m - 1];
		const u32 srcH = (m == 0) ? m_height : m_bloomH[m - 1];
		const u32 dstW = m_bloomW[m];
		const u32 dstH = m_bloomH[m];

		m_cbData.vMisc.z = (m == 0) ? 1.0f : 0.0f;
		m_cbData.vMisc.w = skyScale;
		m_cbData.vBloomParams.set(threshold, softKnee, intensity, filterRadius);
		m_cbData.vBloomPass.set(float(srcW), float(srcH), float(dstW), float(dstH));

		SSrvBind srvs[4] = { (m == 0) ? SSrvBind::FromRT(sceneRt) : SSrvBind::FromTex2D(m_bloomDownTex[m - 1]) };
		if (m == 0)
		{
			if (emissiveRt)
				srvs[1] = SSrvBind::FromRT(emissiveRt);
			srvs[2] = SSrvBind::FromTex2D(m_hizTex);
			if (mvRt)
				srvs[3] = SSrvBind::FromRT(mvRt);
		}
		SUavBind uavs[1] = { SUavBind::FromTex2D(m_bloomDownTex[m]) };
		DispatchCS(m_shared->csBloomDown.get(), UploadFrameCB(), {}, srvs, 4, uavs, 1, smps, 1,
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

bool CNativeGraphics::DispatchAndExportHistogramExposure(CDx12RenderTarget* bloomLumRt,
	CDx12RenderTarget* prevLumRt, CDx12RenderTarget* dstLumRt,
	float middleGray, float lowLum, float adaptDt, float tonemapAmount)
{
	PIX_EVENT(NATIVE_HISTOGRAM_EXPOSURE);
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

void CNativeGraphics::AccumulateUpscalerReactiveDelta(CDx12RenderTarget* preRt, CDx12RenderTarget* postRt,
	u32 renderW, u32 renderH, float threshold, float scale, float maxCap, bool accumulate)
{
	PIX_EVENT(NATIVE_UPSCALER_REACTIVE_DELTA);
	if (!preRt || !preRt->IsValid() || !postRt || !postRt->IsValid() || renderW == 0 || renderH == 0)
		return;
	if (!EnsureShaders() || !m_shared || !m_shared->csReactiveDelta)
		return;

	if (m_upscaleInW != renderW || m_upscaleInH != renderH ||
		!m_upscaleMvTex.IsValid() || !m_upscaleReactTex.IsValid() ||
		!m_upscaleCompTex.IsValid() || !m_upscaleDeltaTex.IsValid())
	{
		m_upscaleMvTex.Destroy();
		m_upscaleReactTex.Destroy();
		m_upscaleCompTex.Destroy();
		m_upscaleDeltaTex.Destroy();
		m_upscaleInW = 0;
		m_upscaleInH = 0;
		m_upscaleDeltaValidThisFrame = false;

		if (!m_upscaleMvTex.Create("NativeUpscaleMV", renderW, renderH, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
			!m_upscaleReactTex.Create("NativeUpscaleReact", renderW, renderH, DXGI_FORMAT_R8_UNORM, 1, true) ||
			!m_upscaleCompTex.Create("NativeUpscaleComp", renderW, renderH, DXGI_FORMAT_R8_UNORM, 1, true) ||
			!m_upscaleDeltaTex.Create("NativeUpscaleDelta", renderW, renderH, DXGI_FORMAT_R8_UNORM, 1, true))
		{
			m_upscaleMvTex.Destroy();
			m_upscaleReactTex.Destroy();
			m_upscaleCompTex.Destroy();
			m_upscaleDeltaTex.Destroy();
			return;
		}
		m_upscaleInW = renderW;
		m_upscaleInH = renderH;
	}

	m_cbData.vScreenParams.set(float(renderW), float(renderH), 1.0f / float(renderW), 1.0f / float(renderH));
	m_cbData.vMisc.set(threshold, scale, maxCap, (accumulate && m_upscaleDeltaValidThisFrame) ? 1.0f : 0.0f);

	SSrvBind srvs[2] = { SSrvBind::FromRT(preRt), SSrvBind::FromRT(postRt) };
	SUavBind uavs[1] = { SUavBind::FromTex2D(m_upscaleDeltaTex) };
	DispatchCS(m_shared->csReactiveDelta.get(), UploadFrameCB(), {}, srvs, 2, uavs, 1, nullptr, 0,
		(renderW + 7u) / 8u, (renderH + 7u) / 8u, 1u);

	m_upscaleDeltaValidThisFrame = true;
}

bool CNativeGraphics::PrepareUpscalerMotionVectors(CDx12RenderTarget* posRt, CDx12RenderTarget* rawMvRt,
	u32 renderW, u32 renderH,
	CDx12NativeTexture2D** outMvTex, CDx12NativeTexture2D** outReactTex, CDx12NativeTexture2D** outCompTex)
{
	PIX_EVENT(NATIVE_UPSCALER_MV_PREPARE);
	if (outMvTex) *outMvTex = nullptr;
	if (outReactTex) *outReactTex = nullptr;
	if (outCompTex) *outCompTex = nullptr;
	if (!posRt || !posRt->IsValid() || renderW == 0 || renderH == 0)
		return false;
	if (!EnsureShaders() || !m_shared || !m_shared->csMvPrepare)
		return false;

	if (m_upscaleInW != renderW || m_upscaleInH != renderH ||
		!m_upscaleMvTex.IsValid() || !m_upscaleReactTex.IsValid() ||
		!m_upscaleCompTex.IsValid() || !m_upscaleDeltaTex.IsValid())
	{
		m_upscaleMvTex.Destroy();
		m_upscaleReactTex.Destroy();
		m_upscaleCompTex.Destroy();
		m_upscaleDeltaTex.Destroy();
		m_upscaleInW = 0;
		m_upscaleInH = 0;
		m_upscaleDeltaValidThisFrame = false;

		if (!m_upscaleMvTex.Create("NativeUpscaleMV", renderW, renderH, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
			!m_upscaleReactTex.Create("NativeUpscaleReact", renderW, renderH, DXGI_FORMAT_R8_UNORM, 1, true) ||
			!m_upscaleCompTex.Create("NativeUpscaleComp", renderW, renderH, DXGI_FORMAT_R8_UNORM, 1, true) ||
			!m_upscaleDeltaTex.Create("NativeUpscaleDelta", renderW, renderH, DXGI_FORMAT_R8_UNORM, 1, true))
		{
			m_upscaleMvTex.Destroy();
			m_upscaleReactTex.Destroy();
			m_upscaleCompTex.Destroy();
			m_upscaleDeltaTex.Destroy();
			return false;
		}
		m_upscaleInW = renderW;
		m_upscaleInH = renderH;
	}

	const auto& RV = Device.m_rt_view;
	Fmatrix prevVp;
	prevVp.mul(RV.mProject_prev, RV.mView_prev);
	m_cbData.mView = RV.mView;
	m_cbData.mInvView = RV.mInvView;
	m_cbData.mProj = RV.mProject;
	m_cbData.mPrevViewProj = prevVp;
	m_cbData.vScreenParams.set(float(renderW), float(renderH), 1.0f / float(renderW), 1.0f / float(renderH));
	m_cbData.vProjParams.set(RV.mProject._11, RV.mProject._22, RV.mProject._31, RV.mProject._32);
	m_cbData.vMisc.z = m_upscaleDeltaValidThisFrame ? 1.0f : 0.0f;
	m_cbData.vMisc.w = RV.pda_3d_active ? 1.0f : 0.0f;

	SSrvBind srvs[3] = { SSrvBind::FromRT(posRt), SSrvBind::FromRT(rawMvRt), SSrvBind::FromTex2D(m_upscaleDeltaTex) };
	SUavBind uavs[3] = { SUavBind::FromTex2D(m_upscaleMvTex), SUavBind::FromTex2D(m_upscaleReactTex), SUavBind::FromTex2D(m_upscaleCompTex) };
	DispatchCS(m_shared->csMvPrepare.get(), UploadFrameCB(), {}, srvs, 3, uavs, 3, nullptr, 0,
		(renderW + 7u) / 8u, (renderH + 7u) / 8u, 1u);

	m_upscaleDeltaValidThisFrame = false;

	if (outMvTex) *outMvTex = &m_upscaleMvTex;
	if (outReactTex) *outReactTex = &m_upscaleReactTex;
	if (outCompTex) *outCompTex = &m_upscaleCompTex;
	return true;
}

bool CNativeGraphics::EnsureUpscaleOutput(u32 displayW, u32 displayH, bool isHDR, CDx12NativeTexture2D** outTex)
{
	if (outTex) *outTex = nullptr;
	if (displayW == 0 || displayH == 0 || !CDx12Device::Instance().IsFrameActive())
		return false;

	const DXGI_FORMAT targetFmt = isHDR ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
	if (m_upscaleOutW != displayW || m_upscaleOutH != displayH || m_upscaleOutFmt != targetFmt || !m_upscaleOutTex.IsValid())
	{
		m_upscaleOutTex.Destroy();
		m_upscaleOutW = 0;
		m_upscaleOutH = 0;
		m_upscaleOutFmt = DXGI_FORMAT_UNKNOWN;

		if (!m_upscaleOutTex.Create("NativeUpscaleOut", displayW, displayH, targetFmt, 1, true, true, false))
			return false;
		m_upscaleOutW = displayW;
		m_upscaleOutH = displayH;
		m_upscaleOutFmt = targetFmt;
	}

	if (outTex) *outTex = &m_upscaleOutTex;
	return true;
}

void CNativeGraphics::ApplyUpscaledColorWithRCAS(const SSrvBind& srcBind, CDx12RenderTarget* mvRt,
	CDx12RenderTarget* dstRt, u32 displayW, u32 displayH, float sharpness,
	CDx12RenderTarget* rawLensRt, float jitterU, float jitterV)
{
	PIX_EVENT(NATIVE_UPSCALER_RCAS_APPLY);
	if (!srcBind.srv.IsValid() || !dstRt || displayW == 0 || displayH == 0)
		return;
	if (!EnsureShaders() || !m_shared || !m_shared->vsApply || !m_shared->psRcasApply)
		return;

	m_cbData.vScreenParams.set(float(displayW), float(displayH), 1.0f / float(displayW), 1.0f / float(displayH));
	m_cbData.vTaaParams.set(rawLensRt ? 2.0f : 1.0f, clampr(sharpness, 0.0f, 1.0f),
		rawLensRt ? jitterU : 0.0f, rawLensRt ? jitterV : 0.0f);
	const SCbvSlice cb = UploadFrameCB();

	CDx12RenderTarget* outRts[1] = { dstRt };
	SSrvBind psSrvs[3] = { srcBind, SSrvBind::FromRT(mvRt), rawLensRt ? SSrvBind::FromRT(rawLensRt) : SSrvBind::Null() };
	SDescriptorIndex smps[1] = { SmpLinearClamp() };
	DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psRcasApply.get(), cb, {},
		outRts, 1, nullptr, displayW, displayH, psSrvs, 3, smps, 1, EBlendMode::Replace);
}

void CNativeGraphics::UpscalePosAndHeat(CDx12RenderTarget* posRt, CDx12RenderTarget* heatRt,
	CDx12RenderTarget* dstPosRt, CDx12RenderTarget* dstHeatRt, u32 displayW, u32 displayH)
{
	PIX_EVENT(NATIVE_POS_HEAT_UPSCALE);
	if (!posRt || (!dstPosRt && !dstHeatRt) || displayW == 0 || displayH == 0)
		return;
	if (!EnsureShaders() || !m_shared || !m_shared->vsApply || !m_shared->psPosHeatUpscale)
		return;

	CDx12RenderTarget* outRts[2] = { dstPosRt, dstHeatRt };
	const u32 rtvCount = dstHeatRt ? 2u : 1u;
	SSrvBind psSrvs[2] = { SSrvBind::FromRT(posRt), SSrvBind::FromRT(heatRt) };
	DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psPosHeatUpscale.get(), {}, {},
		outRts, rtvCount, nullptr, displayW, displayH, psSrvs, 2, nullptr, 0, EBlendMode::Replace);
}

void CNativeGraphics::CopyTextureToRtv(CDx12RenderTarget* dstRt, const SSrvBind& srcBind, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_COPY_TEXTURE_TO_RTV);
	if (!dstRt || !srcBind.srv.IsValid() || width == 0 || height == 0 || !EnsureShaders())
		return;
	DrawFullscreenApply(dstRt, srcBind, SSrvBind::Null(), SSrvBind::Null(), SSrvBind::Null(),
		width, height, 6, EBlendMode::Replace);
}

void CNativeGraphics::CopyDepthToDsv(CDx12RenderTarget* srcDepthRt, ID3DDepthStencilView* dstDsv, u32 width, u32 height)
{
	PIX_EVENT(NATIVE_DEPTH_UPSCALE);
	if (!srcDepthRt || !srcDepthRt->IsValid() || !dstDsv || width == 0 || height == 0)
		return;
	if (!EnsureShaders() || !m_shared || !m_shared->vsApply || !m_shared->psDepthUpscale)
		return;

	SSrvBind psSrvs[1] = { SSrvBind::FromRT(srcDepthRt) };
	DrawFullscreenPS(m_shared->vsApply.get(), m_shared->psDepthUpscale.get(), {}, {},
		nullptr, 0, dstDsv->isSwapchainDepth ? nullptr : dstDsv->ownerRT,
		width, height, psSrvs, 1, nullptr, 0, EBlendMode::Replace,
		true, D3D12_COMPARISON_FUNC_ALWAYS, 0.0f, 1.0f, true, dstDsv->isSwapchainDepth);
}
