#include "stdafx.h"
#include "r4_native_graphics.h"
#include "r4_shader_cache.h"
#include "r4_upscaler.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../xrRender/light.h"
#include "../xrRender/xrRender_console.h"
#include <d3dcompiler.h>
#include <cmath>
#include <vector>

namespace
{
	bool CompileNativeShader(LPCSTR fileName, LPCSTR target, const D3D_SHADER_MACRO* defines, ID3DBlob** outBlob)
	{
		return CDX11ShaderCache::Instance().CompileOrLoadFromFile(
			fileName, "main", target, defines, CDX11ShaderCache::kNativeStrictFlags, outBlob, "NATIVE_GFX");
	}

	bool CreateTex2DUavSrv(u32 w, u32 h, DXGI_FORMAT fmt,
		ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, ID3D11UnorderedAccessView** uav)
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = w;
		td.Height = h;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = fmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, tex)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = fmt;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MipLevels = 1;
		if (FAILED(HW.pDevice->CreateShaderResourceView(*tex, &sd, srv)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
		ud.Format = fmt;
		ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
		ud.Texture2D.MipSlice = 0;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(*tex, &ud, uav)))
			return false;

		return true;
	}

	void UnbindComputeSlots()
	{
		ID3D11UnorderedAccessView* nullUavs[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
		ID3D11ShaderResourceView* nullSrvs[12] = {};
		HW.pContext->CSSetUnorderedAccessViews(0, 5, nullUavs, nullptr);
		HW.pContext->CSSetShaderResources(0, 12, nullSrvs);
		HW.pContext->CSSetShader(nullptr, nullptr, 0);
		RCache.InvalidateCSResources(12);
	}

	// Deterministic 32x32 toroidal Void-and-Cluster blue-noise tile generator (~1-2 ms at init)
	void GenerateBlueNoiseTile32(std::vector<float>& outTile, u32 seed)
	{
		constexpr int N = 32;
		constexpr int NN = N * N;
		outTile.assign(NN, 0.0f);

		// Precompute toroidal Gaussian energy LUT (sigma = 1.9 pixels)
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

		// Simple xorshift32 for initial sparse binary pattern (~10% ones)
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

		// Relax initial pattern by swapping tightest cluster with largest void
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

		// Phase 1: rank initial ones by removing tightest cluster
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

		// Phase 2: rank remaining zeros by inserting into largest void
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
}

CNativeGraphics::CNativeGraphics() = default;

CNativeGraphics::~CNativeGraphics()
{
	Destroy();
}

void CNativeGraphics::ReleaseSizeResources()
{
	for (u32 i = 0; i < MAX_HIZ_MIPS; ++i)
	{
		_RELEASE(m_hizMipUavs[i]);
		_RELEASE(m_hizMipSrvs[i]);
	}
	_RELEASE(m_hizSrv);
	_RELEASE(m_hizTex);

	_RELEASE(m_gtaoRawUav);
	_RELEASE(m_gtaoRawSrv);
	_RELEASE(m_gtaoRawTex);

	for (int i = 0; i < 2; ++i)
	{
		_RELEASE(m_gtaoResolvedUav[i]);
		_RELEASE(m_gtaoResolvedSrv[i]);
		_RELEASE(m_gtaoResolvedTex[i]);
	}

	_RELEASE(m_contactRawUav);
	_RELEASE(m_contactRawSrv);
	_RELEASE(m_contactRawTex);

	for (int i = 0; i < 2; ++i)
	{
		_RELEASE(m_contactResolvedUav[i]);
		_RELEASE(m_contactResolvedSrv[i]);
		_RELEASE(m_contactResolvedTex[i]);
	}

	_RELEASE(m_ssrRawUav);
	_RELEASE(m_ssrRawSrv);
	_RELEASE(m_ssrRawTex);

	_RELEASE(m_ssrMetaUav);
	_RELEASE(m_ssrMetaSrv);
	_RELEASE(m_ssrMetaTex);

	for (int i = 0; i < 2; ++i)
	{
		_RELEASE(m_ssrResolvedUav[i]);
		_RELEASE(m_ssrResolvedSrv[i]);
		_RELEASE(m_ssrResolvedTex[i]);
	}

	for (int i = 0; i < 2; ++i)
	{
		_RELEASE(m_taaHistoryUav[i]);
		_RELEASE(m_taaHistorySrv[i]);
		_RELEASE(m_taaHistoryTex[i]);
	}

	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		_RELEASE(m_bloomDownUav[m]);
		_RELEASE(m_bloomDownSrv[m]);
		_RELEASE(m_bloomDownTex[m]);
		m_bloomW[m] = 0;
		m_bloomH[m] = 0;
	}
	for (u32 m = 0; m < BLOOM_MIPS - 1; ++m)
	{
		_RELEASE(m_bloomUpUav[m]);
		_RELEASE(m_bloomUpSrv[m]);
		_RELEASE(m_bloomUpTex[m]);
	}

	m_width = 0;
	m_height = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_hizMipCount = 0;
	m_prevViewProjValid = false;
	m_historyValid = false;
	m_contactHistoryValid = false;
	m_ssrHistoryValid = false;
	m_taaHistoryValid = false;
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_contactUsedDynamicLight = false;
	m_ssrBuiltThisFrame = false;
}

void CNativeGraphics::Destroy()
{
	ReleaseSizeResources();

	_RELEASE(m_upscaleMvUav);
	_RELEASE(m_upscaleMvSrv);
	_RELEASE(m_upscaleMvTex);
	_RELEASE(m_upscaleReactUav);
	_RELEASE(m_upscaleReactSrv);
	_RELEASE(m_upscaleReactTex);
	_RELEASE(m_upscaleCompUav);
	_RELEASE(m_upscaleCompSrv);
	_RELEASE(m_upscaleCompTex);
	_RELEASE(m_upscaleDeltaUav);
	_RELEASE(m_upscaleDeltaSrv);
	_RELEASE(m_upscaleDeltaTex);
	_RELEASE(m_upscaleOutUav);
	_RELEASE(m_upscaleOutSrv);
	_RELEASE(m_upscaleOutTex);
	m_upscaleInW = m_upscaleInH = 0;
	m_upscaleOutW = m_upscaleOutH = 0;
	m_upscaleDeltaValidThisFrame = false;

	_RELEASE(m_histUav);
	_RELEASE(m_histBuf);
	_RELEASE(m_exposureOutUav);
	_RELEASE(m_exposureOutSrv);
	_RELEASE(m_exposureOutTex);

	_RELEASE(m_stbnSrv);
	_RELEASE(m_stbnTex);

	_RELEASE(m_csHiZBuild);
	_RELEASE(m_csHiZBuildMsaa);
	_RELEASE(m_csHiZReduce);

	_RELEASE(m_csGtao);
	_RELEASE(m_csGtaoMsaa);
	_RELEASE(m_csGtaoDenoise);
	_RELEASE(m_csGtaoDenoiseMsaa);

	_RELEASE(m_csContact);
	_RELEASE(m_csContactMsaa);
	_RELEASE(m_csContactDenoise);
	_RELEASE(m_csContactDenoiseMsaa);

	_RELEASE(m_csSsrTrace);
	_RELEASE(m_csSsrTraceMsaa);
	_RELEASE(m_csSsrResolve);
	_RELEASE(m_csSsrResolveMsaa);
	_RELEASE(m_psSsrApply);

	_RELEASE(m_psHudStamp);

	_RELEASE(m_csTaa);
	_RELEASE(m_csTaaMsaa);
	_RELEASE(m_csMvPrepare);
	_RELEASE(m_csMvPrepareMsaa);
	_RELEASE(m_csReactiveDelta);
	_RELEASE(m_psRcasApply);
	_RELEASE(m_psRcasApplyMsaa);
	_RELEASE(m_psPosHeatUpscale);
	_RELEASE(m_psPosHeatUpscaleMsaa);
	_RELEASE(m_psDepthUpscale);

	_RELEASE(m_csBloomDown);
	_RELEASE(m_csBloomUp);
	_RELEASE(m_psBloomExport);

	_RELEASE(m_csHistBuild);
	_RELEASE(m_csHistAdapt);
	_RELEASE(m_psExposureExport);

	_RELEASE(m_vsApply);
	_RELEASE(m_psApply);
	_RELEASE(m_psApplyMsaa);

	_RELEASE(m_cbFrame);
	_RELEASE(m_smpPointClamp);
	_RELEASE(m_smpLinearClamp);
	_RELEASE(m_smpLinearWrap);
	_RELEASE(m_blendReplace);
	_RELEASE(m_blendMultiply);
	_RELEASE(m_blendAddRgb);
	_RELEASE(m_blendAlpha);
	_RELEASE(m_blendWriteBlue);
	_RELEASE(m_dsDisabled);
	_RELEASE(m_dsDepthWriteAlways);
	_RELEASE(m_dsHudStamp);
	_RELEASE(m_rsNoCull);
	_RELEASE(m_rsHudStamp);

	m_shadersReady = false;
	m_initAttempted = false;
}

bool CNativeGraphics::EnsureSTBN()
{
	if (m_stbnSrv)
		return true;

	constexpr u32 N = 32;
	constexpr u32 SLICES = 64;

	std::vector<float> baseTiles[4];
	static const u32 kSeeds[4] = { 0x13579BDFu, 0x2468ACE0u, 0xA5A55A5Au, 0xCAFEBABEu };
	for (int c = 0; c < 4; ++c)
		GenerateBlueNoiseTile32(baseTiles[c], kSeeds[c]);

	// Golden-ratio temporal progression across 64 Z slices gives high-frequency spatial & temporal blue noise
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

	D3D11_TEXTURE3D_DESC td{};
	td.Width = N;
	td.Height = N;
	td.Depth = SLICES;
	td.MipLevels = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.Usage = D3D11_USAGE_IMMUTABLE;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	D3D11_SUBRESOURCE_DATA initData{};
	initData.pSysMem = volData.data();
	initData.SysMemPitch = N * 4;
	initData.SysMemSlicePitch = N * N * 4;

	if (FAILED(HW.pDevice->CreateTexture3D(&td, &initData, &m_stbnTex)))
		return false;

	D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
	sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
	sd.Texture3D.MipLevels = 1;
	if (FAILED(HW.pDevice->CreateShaderResourceView(m_stbnTex, &sd, &m_stbnSrv)))
		return false;

	return true;
}

bool CNativeGraphics::ShareImmutableFrom(const CNativeGraphics* master)
{
	if (!master || !master->m_shadersReady || !HW.pDevice || !HW.pContext)
		return false;

	auto addRefCopy = [](auto& dst, auto* src)
	{
		dst = src;
		if (dst) dst->AddRef();
	};

	addRefCopy(m_csHiZBuild, master->m_csHiZBuild);
	addRefCopy(m_csHiZBuildMsaa, master->m_csHiZBuildMsaa);
	addRefCopy(m_csHiZReduce, master->m_csHiZReduce);

	addRefCopy(m_csGtao, master->m_csGtao);
	addRefCopy(m_csGtaoMsaa, master->m_csGtaoMsaa);
	addRefCopy(m_csGtaoDenoise, master->m_csGtaoDenoise);
	addRefCopy(m_csGtaoDenoiseMsaa, master->m_csGtaoDenoiseMsaa);

	addRefCopy(m_csContact, master->m_csContact);
	addRefCopy(m_csContactMsaa, master->m_csContactMsaa);
	addRefCopy(m_csContactDenoise, master->m_csContactDenoise);
	addRefCopy(m_csContactDenoiseMsaa, master->m_csContactDenoiseMsaa);

	addRefCopy(m_vsApply, master->m_vsApply);
	addRefCopy(m_psApply, master->m_psApply);
	addRefCopy(m_psApplyMsaa, master->m_psApplyMsaa);

	addRefCopy(m_csSsrTrace, master->m_csSsrTrace);
	addRefCopy(m_csSsrTraceMsaa, master->m_csSsrTraceMsaa);
	addRefCopy(m_csSsrResolve, master->m_csSsrResolve);
	addRefCopy(m_csSsrResolveMsaa, master->m_csSsrResolveMsaa);
	addRefCopy(m_psSsrApply, master->m_psSsrApply);

	addRefCopy(m_psHudStamp, master->m_psHudStamp);

	addRefCopy(m_csTaa, master->m_csTaa);
	addRefCopy(m_csTaaMsaa, master->m_csTaaMsaa);
	addRefCopy(m_csMvPrepare, master->m_csMvPrepare);
	addRefCopy(m_csMvPrepareMsaa, master->m_csMvPrepareMsaa);
	addRefCopy(m_csReactiveDelta, master->m_csReactiveDelta);
	addRefCopy(m_psRcasApply, master->m_psRcasApply);
	addRefCopy(m_psRcasApplyMsaa, master->m_psRcasApplyMsaa);
	addRefCopy(m_psPosHeatUpscale, master->m_psPosHeatUpscale);
	addRefCopy(m_psPosHeatUpscaleMsaa, master->m_psPosHeatUpscaleMsaa);
	addRefCopy(m_psDepthUpscale, master->m_psDepthUpscale);

	addRefCopy(m_csBloomDown, master->m_csBloomDown);
	addRefCopy(m_csBloomUp, master->m_csBloomUp);
	addRefCopy(m_psBloomExport, master->m_psBloomExport);

	addRefCopy(m_csHistBuild, master->m_csHistBuild);
	addRefCopy(m_csHistAdapt, master->m_csHistAdapt);
	addRefCopy(m_psExposureExport, master->m_psExposureExport);

	addRefCopy(m_smpPointClamp, master->m_smpPointClamp);
	addRefCopy(m_smpLinearClamp, master->m_smpLinearClamp);
	addRefCopy(m_smpLinearWrap, master->m_smpLinearWrap);
	addRefCopy(m_blendReplace, master->m_blendReplace);
	addRefCopy(m_blendMultiply, master->m_blendMultiply);
	addRefCopy(m_blendAddRgb, master->m_blendAddRgb);
	addRefCopy(m_blendAlpha, master->m_blendAlpha);
	addRefCopy(m_blendWriteBlue, master->m_blendWriteBlue);
	addRefCopy(m_dsDisabled, master->m_dsDisabled);
	addRefCopy(m_dsDepthWriteAlways, master->m_dsDepthWriteAlways);
	addRefCopy(m_dsHudStamp, master->m_dsHudStamp);
	addRefCopy(m_rsNoCull, master->m_rsNoCull);
	addRefCopy(m_rsHudStamp, master->m_rsHudStamp);

	addRefCopy(m_stbnTex, master->m_stbnTex);
	addRefCopy(m_stbnSrv, master->m_stbnSrv);

	D3D11_BUFFER_DESC cbd{};
	cbd.ByteWidth = (sizeof(SNativeFrameCB) + 15u) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cbFrame)))
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	if (!EnsureExposureResources())
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	m_shadersReady = true;
	return true;
}

void CNativeGraphics::DetectGBufferEncoding(bool& outStereoNormals, bool& outSqrtHemi)
{
	static int s_cached = -1;
	if (s_cached < 0)
	{
		bool stereo = false;
		bool sqrtHemi = false;
		string_path pname;
		strconcat(sizeof(pname), pname, ::Render->getShaderPath(), "gbuffer_stage.h");
		if (IReader* R = FS.r_open("$game_shaders$", pname))
		{
			xr_string src(static_cast<const char*>(R->pointer()), R->length());
			FS.r_close(R);
			// Atmospherics v2.69 replaces spherical atan2/N.z packing with stereographic norm.xy / (1 - norm.z)
			// (unpacked via k = dot(norm, norm); float3(2*norm, k - 1) / (1 + k)) and sqrt-encoded hemi (he * he).
			const bool hasAtan2 = (src.find("atan2") != xr_string::npos);
			const bool hasStereo = (src.find("k - 1.0") != xr_string::npos) ||
				(src.find("1.0f - min(norm.z") != xr_string::npos) ||
				(src.find("1.0 - min(norm.z") != xr_string::npos);
			stereo = hasStereo && !hasAtan2;
			sqrtHemi = (src.find("he * he") != xr_string::npos) && (src.find("sqrt( saturate(hemi)") != xr_string::npos || src.find("sqrt(saturate(hemi)") != xr_string::npos);
		}
		s_cached = (stereo ? 1 : 0) | (sqrtHemi ? 2 : 0);
		Msg("* [NATIVE_GFX] Detected G-Buffer encoding (%s): normals=%s, hemi=%s",
			pname, stereo ? "stereographic" : "spherical", sqrtHemi ? "sqrt" : "linear");
	}
	outStereoNormals = (s_cached & 1) != 0;
	outSqrtHemi = (s_cached & 2) != 0;
}

bool CNativeGraphics::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_initAttempted)
		return false;
	m_initAttempted = true;

	// Zero-stutter fast path for secondary viewports (TargetSVP): share all compiled shaders,
	// pipeline states, and 32x32x64 STBN blue noise from TargetMain instead
	// of re-compiling HLSL and regenerating 3D noise on the CPU mid-ADS.
	if (RImplementation.TargetMain && RImplementation.TargetMain->m_native_gfx &&
		RImplementation.TargetMain->m_native_gfx != this &&
		RImplementation.TargetMain->m_native_gfx->m_shadersReady)
	{
		return ShareImmutableFrom(RImplementation.TargetMain->m_native_gfx);
	}

	bool stereoNormals = false;
	bool sqrtHemi = false;
	DetectGBufferEncoding(stereoNormals, sqrtHemi);

	D3D_SHADER_MACRO baseMacros[4]{};
	D3D_SHADER_MACRO msaaMacros[4]{};
	{
		u32 bi = 0;
		if (stereoNormals) baseMacros[bi++] = { "GBUF_NORMAL_STEREOGRAPHIC", "1" };
		if (sqrtHemi)      baseMacros[bi++] = { "GBUF_HEMI_SQRT", "1" };
		baseMacros[bi] = { nullptr, nullptr };

		u32 mi = 0;
		msaaMacros[mi++] = { "USE_MSAA", "1" };
		if (stereoNormals) msaaMacros[mi++] = { "GBUF_NORMAL_STEREOGRAPHIC", "1" };
		if (sqrtHemi)      msaaMacros[mi++] = { "GBUF_HEMI_SQRT", "1" };
		msaaMacros[mi] = { nullptr, nullptr };
	}
	const D3D_SHADER_MACRO* pBaseMacros = baseMacros[0].Name ? baseMacros : nullptr;

	auto loadCS = [](LPCSTR fn, const D3D_SHADER_MACRO* defs, ID3D11ComputeShader** outCS) -> bool
	{
		ID3DBlob* blob = nullptr;
		if (!CompileNativeShader(fn, "cs_5_0", defs, &blob))
			return false;
		HRESULT hr = HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outCS);
		_RELEASE(blob);
		return SUCCEEDED(hr);
	};

	if (!loadCS("native_hiz_build.cs", pBaseMacros, &m_csHiZBuild) ||
		!loadCS("native_hiz_build.cs", msaaMacros, &m_csHiZBuildMsaa) ||
		!loadCS("native_hiz_reduce.cs", pBaseMacros, &m_csHiZReduce) ||
		!loadCS("native_gtao.cs", pBaseMacros, &m_csGtao) ||
		!loadCS("native_gtao.cs", msaaMacros, &m_csGtaoMsaa) ||
		!loadCS("native_gtao_denoise.cs", pBaseMacros, &m_csGtaoDenoise) ||
		!loadCS("native_gtao_denoise.cs", msaaMacros, &m_csGtaoDenoiseMsaa) ||
		!loadCS("native_contact_shadows.cs", pBaseMacros, &m_csContact) ||
		!loadCS("native_contact_shadows.cs", msaaMacros, &m_csContactMsaa) ||
		!loadCS("native_contact_shadows_denoise.cs", pBaseMacros, &m_csContactDenoise) ||
		!loadCS("native_contact_shadows_denoise.cs", msaaMacros, &m_csContactDenoiseMsaa) ||
		!loadCS("native_ssr_trace.cs", pBaseMacros, &m_csSsrTrace) ||
		!loadCS("native_ssr_trace.cs", msaaMacros, &m_csSsrTraceMsaa) ||
		!loadCS("native_ssr_resolve.cs", pBaseMacros, &m_csSsrResolve) ||
		!loadCS("native_ssr_resolve.cs", msaaMacros, &m_csSsrResolveMsaa) ||
		!loadCS("native_taa.cs", pBaseMacros, &m_csTaa) ||
		!loadCS("native_taa.cs", msaaMacros, &m_csTaaMsaa) ||
		!loadCS("native_mv_prepare.cs", pBaseMacros, &m_csMvPrepare) ||
		!loadCS("native_mv_prepare.cs", msaaMacros, &m_csMvPrepareMsaa) ||
		!loadCS("native_reactive_delta.cs", pBaseMacros, &m_csReactiveDelta) ||
		!loadCS("native_bloom_down.cs", pBaseMacros, &m_csBloomDown) ||
		!loadCS("native_bloom_up.cs", pBaseMacros, &m_csBloomUp) ||
		!loadCS("native_histogram_build.cs", pBaseMacros, &m_csHistBuild) ||
		!loadCS("native_histogram_adapt.cs", pBaseMacros, &m_csHistAdapt))
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	{
		ID3DBlob* vsBlob = nullptr;
		if (!CompileNativeShader("native_apply.vs", "vs_5_0", nullptr, &vsBlob) ||
			FAILED(HW.pDevice->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vsApply)))
		{
			_RELEASE(vsBlob);
			Destroy();
			m_initAttempted = true;
			return false;
		}
		_RELEASE(vsBlob);
	}

	auto loadPS = [](LPCSTR fn, const D3D_SHADER_MACRO* defs, ID3D11PixelShader** outPS) -> bool
	{
		ID3DBlob* blob = nullptr;
		if (!CompileNativeShader(fn, "ps_5_0", defs, &blob))
			return false;
		HRESULT hr = HW.pDevice->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outPS);
		_RELEASE(blob);
		return SUCCEEDED(hr);
	};

	const D3D_SHADER_MACRO msaaOnlyMacros[] = { { "USE_MSAA", "1" }, { nullptr, nullptr } };
	const D3D_SHADER_MACRO depthOnlyMacros[] = { { "DEPTH_ONLY", "1" }, { nullptr, nullptr } };
	if (!loadPS("native_apply.ps", pBaseMacros, &m_psApply) ||
		!loadPS("native_apply.ps", msaaMacros, &m_psApplyMsaa) ||
		!loadPS("native_ssr_apply.ps", nullptr, &m_psSsrApply) ||
		!loadPS("native_rcas_apply.ps", nullptr, &m_psRcasApply) ||
		!loadPS("native_rcas_apply.ps", msaaOnlyMacros, &m_psRcasApplyMsaa) ||
		!loadPS("native_pos_heat_upscale.ps", pBaseMacros, &m_psPosHeatUpscale) ||
		!loadPS("native_pos_heat_upscale.ps", msaaMacros, &m_psPosHeatUpscaleMsaa) ||
		!loadPS("native_pos_heat_upscale.ps", depthOnlyMacros, &m_psDepthUpscale) ||
		!loadPS("native_bloom_export.ps", nullptr, &m_psBloomExport) ||
		!loadPS("native_exposure_export.ps", nullptr, &m_psExposureExport))
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	{
		static const char kHudStampPS[] = "float4 main() : SV_Target { return float4(0.0f, 0.0f, 1.0f, 0.0f); }\n";
		std::vector<u8> hudBytecode;
		ID3DBlob* hudErr = nullptr;
		if (FAILED(CDX11ShaderCache::Instance().CompileOrLoadFromSource(
				"native_hud_stamp.ps", kHudStampPS, UINT(sizeof(kHudStampPS) - 1), "main", "ps_5_0", nullptr,
				CDX11ShaderCache::kNativeFastFlags, 0, false, hudBytecode, &hudErr)) ||
			hudBytecode.empty() ||
			FAILED(HW.pDevice->CreatePixelShader(hudBytecode.data(), hudBytecode.size(), nullptr, &m_psHudStamp)))
		{
			_RELEASE(hudErr);
			Destroy();
			m_initAttempted = true;
			return false;
		}
		_RELEASE(hudErr);
	}

	// Constant buffer
	{
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = (sizeof(SNativeFrameCB) + 15u) & ~15u;
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(HW.pDevice->CreateBuffer(&bd, nullptr, &m_cbFrame)))
		{
			Destroy();
			m_initAttempted = true;
			return false;
		}
	}

	// Samplers
	{
		D3D11_SAMPLER_DESC pt{};
		pt.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		pt.AddressU = pt.AddressV = pt.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		pt.MaxLOD = D3D11_FLOAT32_MAX;
		HW.pDevice->CreateSamplerState(&pt, &m_smpPointClamp);

		D3D11_SAMPLER_DESC ln{};
		ln.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		ln.AddressU = ln.AddressV = ln.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		ln.MaxLOD = D3D11_FLOAT32_MAX;
		HW.pDevice->CreateSamplerState(&ln, &m_smpLinearClamp);

		D3D11_SAMPLER_DESC lw{};
		lw.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		lw.AddressU = lw.AddressV = lw.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		lw.MaxLOD = D3D11_FLOAT32_MAX;
		HW.pDevice->CreateSamplerState(&lw, &m_smpLinearWrap);
	}

	// Blend, DepthStencil, Rasterizer states for lightweight apply passes
	{
		D3D11_BLEND_DESC br{};
		br.RenderTarget[0].BlendEnable = FALSE;
		br.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		HW.pDevice->CreateBlendState(&br, &m_blendReplace);

		D3D11_BLEND_DESC bm{};
		bm.RenderTarget[0].BlendEnable = TRUE;
		bm.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;
		bm.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
		bm.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		bm.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
		bm.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
		bm.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		bm.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		HW.pDevice->CreateBlendState(&bm, &m_blendMultiply);

		D3D11_BLEND_DESC ba{};
		ba.RenderTarget[0].BlendEnable = TRUE;
		ba.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
		ba.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
		ba.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		ba.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
		ba.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
		ba.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		ba.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		HW.pDevice->CreateBlendState(&ba, &m_blendAddRgb);

		D3D11_BLEND_DESC bal{};
		bal.RenderTarget[0].BlendEnable = TRUE;
		bal.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
		bal.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		bal.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		bal.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
		bal.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
		bal.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		bal.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		HW.pDevice->CreateBlendState(&bal, &m_blendAlpha);

		// Blue-channel-only write mask for stamping HUD mask into rt_ssfx_motion_vectors.b (preserves RG velocity & A skip mask)
		D3D11_BLEND_DESC bblue{};
		bblue.RenderTarget[0].BlendEnable = FALSE;
		bblue.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_BLUE;
		HW.pDevice->CreateBlendState(&bblue, &m_blendWriteBlue);

		D3D11_DEPTH_STENCIL_DESC dsd{};
		dsd.DepthEnable = FALSE;
		dsd.StencilEnable = FALSE;
		HW.pDevice->CreateDepthStencilState(&dsd, &m_dsDisabled);

		D3D11_DEPTH_STENCIL_DESC dswa{};
		dswa.DepthEnable = TRUE;
		dswa.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		dswa.DepthFunc = D3D11_COMPARISON_ALWAYS;
		dswa.StencilEnable = FALSE;
		HW.pDevice->CreateDepthStencilState(&dswa, &m_dsDepthWriteAlways);

		// Passes only where existing hardware depth < 0.02005 (rmNear HUD depth range [0..0.02]) and geometry stencil bit 0x01 is set
		D3D11_DEPTH_STENCIL_DESC dshud{};
		dshud.DepthEnable = TRUE;
		dshud.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		dshud.DepthFunc = D3D11_COMPARISON_GREATER;
		dshud.StencilEnable = TRUE;
		dshud.StencilReadMask = 0x01;
		dshud.StencilWriteMask = 0x00;
		dshud.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
		dshud.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
		dshud.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
		dshud.FrontFace.StencilFunc = D3D11_COMPARISON_EQUAL;
		dshud.BackFace = dshud.FrontFace;
		HW.pDevice->CreateDepthStencilState(&dshud, &m_dsHudStamp);

		D3D11_RASTERIZER_DESC rsd{};
		rsd.FillMode = D3D11_FILL_SOLID;
		rsd.CullMode = D3D11_CULL_NONE;
		rsd.DepthClipEnable = FALSE;
		HW.pDevice->CreateRasterizerState(&rsd, &m_rsNoCull);

		D3D11_RASTERIZER_DESC rsh{};
		rsh.FillMode = D3D11_FILL_SOLID;
		rsh.CullMode = D3D11_CULL_NONE;
		rsh.DepthClipEnable = TRUE;
		HW.pDevice->CreateRasterizerState(&rsh, &m_rsHudStamp);
	}

	if (!EnsureSTBN() || !EnsureExposureResources())
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	m_shadersReady = true;
	Msg("* [NATIVE_GFX] Native DX11 Compute Graphics (Hi-Z + STBN + XeGTAO + Contact Shadows + GGX SSR + TAA/RCAS + Karis Bloom + 256-Bin Exposure) initialized.");
	return true;
}

bool CNativeGraphics::EnsureSizeResources(u32 width, u32 height)
{
	if (width < 16 || height < 16)
		return false;
	if (m_width == width && m_height == height && m_hizTex != nullptr)
		return true;

	ReleaseSizeResources();

	// Compute mip count (clamped to MAX_HIZ_MIPS, guaranteed >= 5 for w,h >= 16)
	u32 mips = 1;
	u32 maxDim = _max(width, height);
	while (maxDim > 1 && mips < MAX_HIZ_MIPS)
	{
		maxDim >>= 1;
		++mips;
	}

	// Hi-Z Min/Max Linear Depth Pyramid (R16G16_FLOAT)
	{
		D3D11_TEXTURE2D_DESC td{};
		td.Width = width;
		td.Height = height;
		td.MipLevels = mips;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R16G16_FLOAT;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_hizTex)))
		{
			ReleaseSizeResources();
			return false;
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = td.Format;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MostDetailedMip = 0;
		sd.Texture2D.MipLevels = mips;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_hizTex, &sd, &m_hizSrv)))
		{
			ReleaseSizeResources();
			return false;
		}

		for (u32 m = 0; m < mips; ++m)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC msd{};
			msd.Format = td.Format;
			msd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			msd.Texture2D.MostDetailedMip = m;
			msd.Texture2D.MipLevels = 1;
			if (FAILED(HW.pDevice->CreateShaderResourceView(m_hizTex, &msd, &m_hizMipSrvs[m])))
			{
				ReleaseSizeResources();
				return false;
			}

			D3D11_UNORDERED_ACCESS_VIEW_DESC mud{};
			mud.Format = td.Format;
			mud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			mud.Texture2D.MipSlice = m;
			if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_hizTex, &mud, &m_hizMipUavs[m])))
			{
				ReleaseSizeResources();
				return false;
			}
		}
	}

	const u32 halfW = (width + 1u) / 2u;
	const u32 halfH = (height + 1u) / 2u;

	// XeGTAO buffers (half-res raw visibility, full-res edge-aware bilateral upsample & history)
	if (!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16_FLOAT, &m_gtaoRawTex, &m_gtaoRawSrv, &m_gtaoRawUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_gtaoResolvedTex[0], &m_gtaoResolvedSrv[0], &m_gtaoResolvedUav[0]) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_gtaoResolvedTex[1], &m_gtaoResolvedSrv[1], &m_gtaoResolvedUav[1]))
	{
		ReleaseSizeResources();
		return false;
	}

	// Contact Shadows buffers (raw R8_UNORM + double-buffered R16G16_FLOAT shadow & signed depth for temporal stability)
	if (!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R8_UNORM, &m_contactRawTex, &m_contactRawSrv, &m_contactRawUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16_FLOAT, &m_contactResolvedTex[0], &m_contactResolvedSrv[0], &m_contactResolvedUav[0]) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16_FLOAT, &m_contactResolvedTex[1], &m_contactResolvedSrv[1], &m_contactResolvedUav[1]))
	{
		ReleaseSizeResources();
		return false;
	}

	// Stochastic Hi-Z GGX SSR buffers
	if (!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssrRawTex, &m_ssrRawSrv, &m_ssrRawUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, &m_ssrMetaTex, &m_ssrMetaSrv, &m_ssrMetaUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssrResolvedTex[0], &m_ssrResolvedSrv[0], &m_ssrResolvedUav[0]) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssrResolvedTex[1], &m_ssrResolvedSrv[1], &m_ssrResolvedUav[1]))
	{
		ReleaseSizeResources();
		return false;
	}

	// Native Compute TAA FP16 double-buffered history
	if (!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_taaHistoryTex[0], &m_taaHistorySrv[0], &m_taaHistoryUav[0]) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_taaHistoryTex[1], &m_taaHistorySrv[1], &m_taaHistoryUav[1]))
	{
		ReleaseSizeResources();
		return false;
	}

	// Native Compute 6-Mip Karis Dual-Kawase Bloom pyramid (1/2 -> 1/64)
	{
		u32 bw = _max(1u, width / 2u);
		u32 bh = _max(1u, height / 2u);
		for (u32 m = 0; m < BLOOM_MIPS; ++m)
		{
			m_bloomW[m] = bw;
			m_bloomH[m] = bh;
			if (!CreateTex2DUavSrv(bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_bloomDownTex[m], &m_bloomDownSrv[m], &m_bloomDownUav[m]))
			{
				ReleaseSizeResources();
				return false;
			}
			if (m < BLOOM_MIPS - 1)
			{
				if (!CreateTex2DUavSrv(bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_bloomUpTex[m], &m_bloomUpSrv[m], &m_bloomUpUav[m]))
				{
					ReleaseSizeResources();
					return false;
				}
			}
			bw = _max(1u, bw / 2u);
			bh = _max(1u, bh / 2u);
		}
	}

	const FLOAT neutralGtao[4] = { 0.0f, 0.5f, 1.0f, 1.0f };
	const FLOAT neutralShadow[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	const FLOAT neutralContactHist[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
	const FLOAT zero4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	HW.pContext->ClearUnorderedAccessViewFloat(m_gtaoRawUav, neutralShadow);
	HW.pContext->ClearUnorderedAccessViewFloat(m_gtaoResolvedUav[0], neutralGtao);
	HW.pContext->ClearUnorderedAccessViewFloat(m_gtaoResolvedUav[1], neutralGtao);
	HW.pContext->ClearUnorderedAccessViewFloat(m_contactRawUav, neutralShadow);
	HW.pContext->ClearUnorderedAccessViewFloat(m_contactResolvedUav[0], neutralContactHist);
	HW.pContext->ClearUnorderedAccessViewFloat(m_contactResolvedUav[1], neutralContactHist);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrRawUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrMetaUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrResolvedUav[0], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrResolvedUav[1], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_taaHistoryUav[0], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_taaHistoryUav[1], zero4);
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		if (m_bloomDownUav[m])
			HW.pContext->ClearUnorderedAccessViewFloat(m_bloomDownUav[m], zero4);
		if (m < BLOOM_MIPS - 1 && m_bloomUpUav[m])
			HW.pContext->ClearUnorderedAccessViewFloat(m_bloomUpUav[m], zero4);
	}

	m_width = width;
	m_height = height;
	m_halfWidth = halfW;
	m_halfHeight = halfH;
	m_hizMipCount = mips;
	m_prevViewProjValid = false;
	m_historyValid = false;
	m_contactHistoryValid = false;
	m_ssrHistoryValid = false;
	m_taaHistoryValid = false;
	Msg("* [NATIVE_GFX] Allocated Hi-Z (%ux%u, %u mips), XeGTAO, Contact Shadows, GGX SSR, TAA+RCAS, and 6-Mip Karis Bloom.",
		width, height, mips);
	return true;
}

void CNativeGraphics::UploadFrameCB()
{
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (SUCCEEDED(HW.pContext->Map(m_cbFrame, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		CopyMemory(mapped.pData, &m_cbData, sizeof(m_cbData));
		HW.pContext->Unmap(m_cbFrame, 0);
	}
}

void CNativeGraphics::StampHudMask(ID3D11RenderTargetView* mvRtv, ID3D11DepthStencilView* depthDsv, u32 width, u32 height)
{
	if (!ps_r4_native_graphics || !mvRtv || !depthDsv || !HW.pDevice || !HW.pContext || width == 0 || height == 0)
		return;
	if (!EnsureShaders() || !m_vsApply || !m_psHudStamp || !m_blendWriteBlue || !m_dsHudStamp || !m_rsHudStamp)
		return;

	PIX_EVENT(NATIVE_HUD_MASK_STAMP);

	SNativePassStateGuard guard(HW.pContext, 0u, true);

	HW.pContext->OMSetRenderTargets(1, &mvRtv, depthDsv);

	// m_vsApply outputs z_ndc = 0.0 -> viewport maps it to MinDepth = 0.02005 (just past rmNear MaxDepth = 0.02).
	// Combined with DepthFunc = GREATER, this passes exclusively for HUD pixels (including per-sample under MSAA).
	D3D11_VIEWPORT vp{};
	vp.TopLeftX = 0.0f;
	vp.TopLeftY = 0.0f;
	vp.Width = float(width);
	vp.Height = float(height);
	vp.MinDepth = 0.02005f;
	vp.MaxDepth = 1.0f;
	HW.pContext->RSSetViewports(1, &vp);

	const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->OMSetBlendState(m_blendWriteBlue, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsHudStamp, 0x01);
	HW.pContext->RSSetState(m_rsHudStamp);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(m_psHudStamp, nullptr, 0);
	HW.pContext->Draw(3, 0);
}

void CNativeGraphics::BuildHiZPyramid(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv, u32 width, u32 height, bool msaa, bool isSVP)
{
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_contactUsedDynamicLight = false;
	m_ssrBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !posSrv || !HW.pDevice || !HW.pContext)
		return;
	if (!EnsureShaders() || !EnsureSizeResources(width, height))
		return;

	PIX_EVENT(NATIVE_HIZ_PYRAMID);

	const auto& RV = Device.m_rt_view;
	m_viewCtx = SRenderViewContext::CaptureCurrent(
		width, height,
		RImplementation.Target ? RImplementation.Target->get_width() : width,
		RImplementation.Target ? RImplementation.Target->get_height() : height,
		isSVP, msaa, m_prevViewProj, m_frameCounter);
	m_renderGraph.BeginFrame(m_viewCtx);
	if (m_prevViewProjValid && m_prevCamPos.distance_to_sqr(RV.vCameraPosition) > 625.0f)
	{
		InvalidateHistory(true);
	}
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
	UploadFrameCB();

	// Unbind RTVs/DSV briefly to prevent any SRV hazard on rt_Position
	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	// Pass 1: Extract Mip 0 (HUD-excluded) + LDS downsample Mips 1..4 in one dispatch
	{
		ID3D11ShaderResourceView* srvs[2] = { posSrv, motionVecSrv };
		ID3D11UnorderedAccessView* uavs[5] = {
			m_hizMipUavs[0],
			m_hizMipUavs[1],
			m_hizMipUavs[2],
			m_hizMipUavs[3],
			m_hizMipUavs[4]
		};
		HW.pContext->CSSetShader(msaa ? m_csHiZBuildMsaa : m_csHiZBuild, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 2, srvs);
		HW.pContext->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
		HW.pContext->Dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1u);
		UnbindComputeSlots();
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
		HW.pContext->CSSetShader(m_csHiZReduce, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);

		for (u32 m = reduceStartMip; m < m_hizMipCount; ++m)
		{
			const u32 srcW = _max(width >> (m - 1), 1u);
			const u32 srcH = _max(height >> (m - 1), 1u);
			const u32 dstW = _max(width >> m, 1u);
			const u32 dstH = _max(height >> m, 1u);

			m_cbData.vHiZParams.set(float(srcW), float(srcH), float(dstW), float(dstH));
			UploadFrameCB();

			HW.pContext->CSSetShaderResources(0, 1, &m_hizMipSrvs[m - 1]);
			HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_hizMipUavs[m], nullptr);
			HW.pContext->Dispatch((dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);

			ID3D11UnorderedAccessView* nullUav = nullptr;
			ID3D11ShaderResourceView* nullSrv = nullptr;
			HW.pContext->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
			HW.pContext->CSSetShaderResources(0, 1, &nullSrv);
		}
		HW.pContext->CSSetShader(nullptr, nullptr, 0);
		RCache.InvalidateCSResources(1);
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_prevView = RV.mView;
	m_prevProj = RV.mProject;
	m_prevViewProj = viewProj;
	m_prevViewProjValid = true;
	m_frameCounter++;
	m_hizBuiltThisFrame = true;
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
		// Stickiness bonus for the previously tracked light prevents flickering campfires from ping-ponging selection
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

void CNativeGraphics::DispatchContactShadows(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
	bool sunEnabled, bool msaa, bool isSVP)
{
	m_contactBuiltThisFrame = false;
	m_contactUsedDynamicLight = false;

	if (!ps_r4_native_graphics || !ps_r4_native_contact_shadows || !m_hizBuiltThisFrame || !posSrv)
		return;

	PIX_EVENT(NATIVE_CONTACT_SHADOWS);

	Fvector sunDirView = { 0.f, -1.f, 0.f };
	float sunActive = 0.0f;
	if (sunEnabled && RImplementation.Lights.sun_adapted)
	{
		light* sun = (light*)RImplementation.Lights.sun_adapted._get();
		const float lum = sun->color.r * 0.3f + sun->color.g * 0.59f + sun->color.b * 0.11f;
		if (lum > 0.002f)
		{
			Device.m_rt_view.mView.transform_dir(sunDirView, sun->direction);
			sunDirView.normalize_safe();
			sunActive = 1.0f;
		}
	}

	// Night / Underground fallback: trace crisp contact shadows from the dominant nearby dynamic light
	// (player headlamp/flashlight, campfire, or overhead bunker lamp) so night raids and labs stay grounded!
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
			sunActive = 2.0f; // Dynamic-light positional contact shadow mode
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
	m_contactUsedDynamicLight = (sunActive > 1.5f);
	m_cbData.vSunDirView.set(sunDirView.x, sunDirView.y, sunDirView.z, sunActive);
	m_cbData.vGtaoExtra.z = contactTemporal;
	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrExtra.w = hudViewScale;
	m_cbData.vContactParams.set(userLen * compatLen, kStepsByQuality[q], 0.05f, 0.10f * clampr(userLen, 0.55f, 1.35f));
	// Low uses a fixed checkerboard; Medium and High trace full resolution for crisp grass and HUD weapon details.
	const bool checkerboard = (q == 0);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, checkerboard ? 1.0f : 0.0f, clampr(userStrength, 0.1f, 1.5f));
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Hi-Z Contact Shadow raymarch
	{
		ID3D11ShaderResourceView* srvs[4] = { m_hizSrv, posSrv, m_stbnSrv, motionVecSrv };
		HW.pContext->CSSetShader(msaa ? m_csContactMsaa : m_csContact, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpPointClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_contactRawUav, nullptr);
		HW.pContext->Dispatch(checkerboard ? ((m_width + 1u) / 2u + 7u) / 8u : gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: 3x3 depth+normal edge-preserving bilateral denoise + border-aware temporal stabilization
	const u32 prevIdx = m_contactCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	{
		ID3D11ShaderResourceView* srvs[4] = { m_contactRawSrv, posSrv, m_contactResolvedSrv[prevIdx], motionVecSrv };
		HW.pContext->CSSetShader(msaa ? m_csContactDenoiseMsaa : m_csContactDenoise, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_contactResolvedUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_contactCurrentIdx = curIdx;
	m_contactHistoryValid = true;
	m_contactBuiltThisFrame = true;
}

void CNativeGraphics::DispatchGTAO(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
	bool msaa, bool isSVP)
{
	m_gtaoBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_gtao || !m_hizBuiltThisFrame || !posSrv)
		return;

	PIX_EVENT(NATIVE_XEGTAO);

	static const float kSlices[3] = { 2.0f, 2.0f, 3.0f };
	static const float kSteps[3]  = { 2.0f, 3.0f, 3.0f };
	const int q = isSVP ? 0 : clampr(ps_r4_native_gtao_quality, 0, 2);

	const float radius = clampr(ps_r4_native_gtao_radius, 0.2f, 4.0f);
	const float intensity = clampr(ps_r4_native_gtao_intensity, 0.0f, 3.0f);
	const float maxDist = (ps_ssfx_ao_setup1.x > 10.0f) ? clampr(ps_ssfx_ao_setup1.x, 30.0f, 300.0f) : 150.0f;
	const float hudInt = clampr(ps_ssfx_ao_setup1.y, 0.0f, 1.5f);
	const float minOcc = (ps_ssfx_ao_setup1.w > 0.01f) ? clampr(ps_ssfx_ao_setup1.w, 0.14f, 0.45f) : 0.22f;
	const float temporal = (m_historyValid && !isSVP) ? 0.52f : 0.0f;

	m_cbData.vGtaoParams.set(radius, intensity, kSlices[q], kSteps[q]);
	m_cbData.vGtaoExtra.set(maxDist, hudInt > 0.01f ? hudInt : 0.85f, temporal, float(m_frameCounter & 63u));
	m_cbData.vHalfScreenParams.set(float(m_halfWidth), float(m_halfHeight),
		1.0f / float(m_halfWidth), 1.0f / float(m_halfHeight));
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, minOcc);
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	const u32 hgx = (m_halfWidth + 7u) / 8u;
	const u32 hgy = (m_halfHeight + 7u) / 8u;
	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Half-res Intel XeGTAO horizon integration + Bent Normals
	{
		ID3D11ShaderResourceView* srvs[4] = { m_hizSrv, posSrv, m_stbnSrv, motionVecSrv };
		HW.pContext->CSSetShader(msaa ? m_csGtaoMsaa : m_csGtao, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpPointClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_gtaoRawUav, nullptr);
		HW.pContext->Dispatch(hgx, hgy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: Full-res 3x3 depth+normal bilateral upsample + neighborhood-clamped temporal stabilization
	const u32 prevIdx = m_gtaoCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	{
		ID3D11ShaderResourceView* srvs[4] = { m_gtaoRawSrv, posSrv, m_gtaoResolvedSrv[prevIdx], motionVecSrv };
		HW.pContext->CSSetShader(msaa ? m_csGtaoDenoiseMsaa : m_csGtaoDenoise, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_gtaoResolvedUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_gtaoCurrentIdx = curIdx;
	m_historyValid = true;
	m_gtaoBuiltThisFrame = true;
}

void CNativeGraphics::DrawFullscreenApply(ID3D11RenderTargetView* targetRtv, ID3D11ShaderResourceView* srcSrv,
	ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
	ID3D11ShaderResourceView* accumSrv, u32 width, u32 height, int mode, int blendMode, bool msaa)
{
	if (!targetRtv || !srcSrv || !m_shadersReady)
		return;

	m_cbData.vMisc.z = float(mode);
	UploadFrameCB();

	SNativePassStateGuard guard(HW.pContext, 4u, true);

	D3D11_VIEWPORT vp{};
	vp.TopLeftX = 0.0f;
	vp.TopLeftY = 0.0f;
	vp.Width = float(width);
	vp.Height = float(height);
	vp.MinDepth = 0.0f;
	vp.MaxDepth = 1.0f;
	HW.pContext->RSSetViewports(1, &vp);

	ID3D11BlendState* activeBlend = m_blendReplace;
	if (blendMode == 1)
		activeBlend = m_blendMultiply;
	else if (blendMode == 2)
		activeBlend = m_blendAddRgb;
	else if (blendMode == 3)
		activeBlend = m_blendAlpha;

	ID3D11PixelShader* activePs = (msaa ? m_psApplyMsaa : m_psApply);
	if (mode == 5)
		activePs = m_psSsrApply;

	const FLOAT zeroFactor[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->OMSetRenderTargets(1, &targetRtv, nullptr);
	HW.pContext->OMSetBlendState(activeBlend, zeroFactor, 0xFFFFFFFFu);
	HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->HSSetShader(nullptr, nullptr, 0);
	HW.pContext->DSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(activePs, nullptr, 0);

	ID3D11ShaderResourceView* srvs[4] = {
		srcSrv,
		posSrv ? posSrv : srcSrv,
		diffuseSrv ? diffuseSrv : srcSrv,
		accumSrv ? accumSrv : srcSrv
	};
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetShaderResources(0, 4, srvs);
	HW.pContext->PSSetSamplers(0, 1, &m_smpLinearClamp);

	HW.pContext->Draw(3, 0);
}

void CNativeGraphics::ExportGTAO(ID3D11RenderTargetView* dstRtv, u32 width, u32 height)
{
	if (!m_gtaoBuiltThisFrame || !dstRtv)
		return;
	PIX_EVENT(NATIVE_GTAO_EXPORT);
	DrawFullscreenApply(dstRtv, m_gtaoResolvedSrv[m_gtaoCurrentIdx], nullptr, nullptr, nullptr, width, height, 0, 0, false);
}

void CNativeGraphics::ApplyGTAOStandalone(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* diffuseSrv, ID3D11ShaderResourceView* accumSrv,
	u32 width, u32 height, bool msaa)
{
	if (!m_gtaoBuiltThisFrame || !sceneRtv)
		return;
	PIX_EVENT(NATIVE_GTAO_APPLY);
	DrawFullscreenApply(sceneRtv, m_gtaoResolvedSrv[m_gtaoCurrentIdx], posSrv, diffuseSrv, accumSrv, width, height, 1, 1, msaa);
}

void CNativeGraphics::ExportContactShadows(ID3D11RenderTargetView* dstRtv, u32 width, u32 height)
{
	if (!m_contactBuiltThisFrame || !dstRtv)
		return;
	PIX_EVENT(NATIVE_CONTACT_EXPORT);
	DrawFullscreenApply(dstRtv, m_contactResolvedSrv[m_contactCurrentIdx], nullptr, nullptr, nullptr, width, height, 2, 0, false);
}

void CNativeGraphics::ApplyContactShadowsToAccumulator(ID3D11RenderTargetView* accumRtv, u32 width, u32 height)
{
	if (!m_contactBuiltThisFrame || !accumRtv)
		return;
	PIX_EVENT(NATIVE_CONTACT_APPLY);
	DrawFullscreenApply(accumRtv, m_contactResolvedSrv[m_contactCurrentIdx], nullptr, nullptr, nullptr, width, height, 3, 1, false);
}

void CNativeGraphics::ApplyNightContactShadowsToScene(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
	u32 width, u32 height, bool msaa)
{
	if (!m_contactBuiltThisFrame || !sceneRtv || !posSrv)
		return;
	PIX_EVENT(NATIVE_NIGHT_CONTACT_APPLY);
	DrawFullscreenApply(sceneRtv, m_contactResolvedSrv[m_contactCurrentIdx], posSrv, nullptr, nullptr, width, height, 4, 1, msaa);
}

void CNativeGraphics::ApplyInteriorDarkness(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* accumSrv, u32 width, u32 height, bool msaa)
{
	// Underground levels are already lit for darkness, night vision packs other data into the scene color
	extern Fvector4 ps_dev_param_8;
	if (!m_hizBuiltThisFrame || !sceneRtv || !posSrv || !accumSrv ||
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
	PIX_EVENT(NATIVE_INTERIOR_DARKNESS);
	DrawFullscreenApply(sceneRtv, m_hizSrv, posSrv, nullptr, accumSrv, width, height, 7, 1, msaa);
}

void CNativeGraphics::DispatchSSR(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
	ID3D11ShaderResourceView* sceneSrv, ID3D11ShaderResourceView* motionVecSrv,
	ID3D11ShaderResourceView* env0Srv, ID3D11ShaderResourceView* env1Srv,
	ID3D11ShaderResourceView* tonemapSrv, bool msaa, bool isSVP,
	ID3D11Buffer* wgiSpecCb,
	ID3D11ShaderResourceView* wgiClip0Srv,
	ID3D11ShaderResourceView* wgiClip1Srv)
{
	m_ssrBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_ssr || !m_hizBuiltThisFrame || !posSrv || !diffuseSrv || !sceneSrv)
		return;

	PIX_EVENT(NATIVE_GGX_SSR);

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
	const float computeScale = CNativeUpscalerManager::Instance().GetComputeScaleBudget(ps_r4_upscaler, ps_r4_upscaler_quality);
	const float scaledSteps = _max(12.0f, floorf(kSteps[q] * computeScale + 0.5f));

	const float userInt = clampr(ps_r4_native_ssr_intensity, 0.0f, 2.0f);
	const float worldInt = (ps_ssfx_ssr_2.x > 0.01f ? clampr(ps_ssfx_ssr_2.x, 0.05f, 2.5f) : 1.0f) * userInt;
	const float skyInt = (ps_ssfx_ssr_2.y > 0.05f ? clampr(ps_ssfx_ssr_2.y, 0.2f, 2.5f) : 1.0f) * userInt;
	const float wpnInt = (ps_ssfx_ssr_2.z > 0.01f ? clampr(ps_ssfx_ssr_2.z, 0.0f, 1.5f) : 0.7f) * userInt;
	// Keep weapon SSR blend subtle so direct fire/sun specular highlights on gun metal are never overwritten
	const float maxWpn = (ps_ssfx_ssr_2.w > 0.001f ? clampr(ps_ssfx_ssr_2.w * 0.22f, 0.02f, 0.22f) : 0.04f) * clampr(userInt, 0.0f, 1.25f);

	const float maxRough = clampr(ps_r4_native_ssr_max_roughness, 0.1f, 0.95f);
	const float temporal = (m_ssrHistoryValid && !isSVP) ? 0.82f : 0.0f;
	const bool underground = (ps_ssfx_is_underground != 0);
	const float sunLuma = clampr(sunCol.x * 0.2126f + sunCol.y * 0.7152f + sunCol.z * 0.0722f, 0.0f, 2.0f);

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrParams.set(worldInt, skyInt, wpnInt, maxWpn);
	m_cbData.vSsrConfig.set(scaledSteps, maxRough, temporal, envWeight);
	m_cbData.vSsrEnv.set(hemiCol.x * 1.05f, hemiCol.y * 1.05f, hemiCol.z * 1.05f, rainDens);
	m_cbData.vSsrFog.set(fogNear, 1.0f / _max(fogFar - fogNear, 1.0f), 140.0f, underground ? 1.0f : 0.0f);
	m_cbData.vSkyColor.set(skyCol.x, skyCol.y, skyCol.z, 1.0f);
	m_cbData.vFogColorWorld.set(fogCol.x, fogCol.y, fogCol.z, fogFar);
	m_cbData.vSsrExtra.set(sunLuma, skyRot, 0.0f, 0.0f);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;
	const u32 prevIdx = m_ssrCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Tile-early-out Mirror Puddle + Stochastic GGX VNDF + Hierarchical Hi-Z Raymarch + World-Space Local Specular IBL
	{
		const bool hasWgiIbl = (wgiSpecCb && wgiClip0Srv && wgiClip1Srv && !isSVP);
		ID3D11Buffer* cbs[2] = { m_cbFrame, hasWgiIbl ? wgiSpecCb : nullptr };
		ID3D11ShaderResourceView* srvs[11] = {
			m_hizSrv,
			posSrv,
			diffuseSrv,
			sceneSrv,
			m_stbnSrv,
			motionVecSrv,
			env0Srv,
			env1Srv,
			tonemapSrv,
			hasWgiIbl ? wgiClip0Srv : nullptr,
			hasWgiIbl ? wgiClip1Srv : nullptr
		};
		ID3D11SamplerState* smps[3] = { m_smpPointClamp, m_smpLinearClamp, m_smpLinearWrap };
		ID3D11UnorderedAccessView* uavs[2] = { m_ssrRawUav, m_ssrMetaUav };

		HW.pContext->CSSetShader(msaa ? m_csSsrTraceMsaa : m_csSsrTrace, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 2, cbs);
		HW.pContext->CSSetShaderResources(0, 11, srvs);
		HW.pContext->CSSetSamplers(0, 3, smps);
		HW.pContext->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		ID3D11Buffer* nullCb1 = nullptr;
		HW.pContext->CSSetConstantBuffers(1, 1, &nullCb1);
		UnbindComputeSlots();
	}

	// Pass 2: Roughness-adaptive 3x3 spatial reuse (mirror-sharp on puddles) + reflection-parallax temporal resolve
	{
		ID3D11ShaderResourceView* srvs[5] = {
			m_ssrRawSrv,
			m_ssrMetaSrv,
			posSrv,
			m_ssrResolvedSrv[prevIdx],
			motionVecSrv
		};
		HW.pContext->CSSetShader(msaa ? m_csSsrResolveMsaa : m_csSsrResolve, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 5, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_ssrResolvedUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_ssrCurrentIdx = curIdx;
	m_ssrHistoryValid = true;
	m_ssrBuiltThisFrame = true;
}

void CNativeGraphics::ApplySSRToScene(ID3D11RenderTargetView* sceneRtv, u32 width, u32 height)
{
	if (!m_ssrBuiltThisFrame || !sceneRtv)
		return;
	PIX_EVENT(NATIVE_SSR_APPLY);
	DrawFullscreenApply(sceneRtv, m_ssrResolvedSrv[m_ssrCurrentIdx], nullptr, nullptr, nullptr, width, height, 5, 3, false);
}

void CNativeGraphics::DispatchAndApplyTAA(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
	u32 width, u32 height, bool msaa, bool isSVP, bool seedHistory)
{
	if (!ps_r4_native_graphics || (!ps_r4_native_taa && ps_r4_upscaler < 2) || !m_hizBuiltThisFrame ||
		!sceneSrv || !sceneRtv || !posSrv || !m_csTaa || !m_psRcasApply)
		return;

	PIX_EVENT(NATIVE_TAA_RCAS);

	if (seedHistory)
		m_taaHistoryValid = false;

	const u32 prevIdx = m_taaCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	const float sharp = clampr(ps_r4_native_rcas_sharpness, 0.0f, 1.0f);

	// Exact UV-space shift applied to rasterized geometry by ssfx_jitter (+jx/W, -jy/H).
	// Bypassed pixels (True PIP scope lens, 3D PDA screen, history reset) sample at uv + (jitterU, jitterV)
	// so jittered lens/HUD geometry resolves rock-solid with zero frame-to-frame vibration.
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
		else
			GetUpscalerHalton16Px(f, jx, jy);
		jitterU = jx / float(_max(width, 1u));
		jitterV = -jy / float(_max(height, 1u));
	}

	m_cbData.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	m_cbData.vTaaParams.set(m_taaHistoryValid ? 1.0f : 0.0f, sharp, jitterU, jitterV);
	m_cbData.vMisc.w = (!isSVP && Device.m_rt_view.pda_3d_active) ? 1.0f : 0.0f;
	UploadFrameCB();

	// Unbind RTVs before reading rt_Generic_0 as SRV in compute
	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	// Pass 1: Compute TAA (3x3 closest-depth velocity dilation + 5-tap Catmull-Rom + Karis YCoCg variance clipping)
	{
		const u32 gx = (m_width + 7u) / 8u;
		const u32 gy = (m_height + 7u) / 8u;
		ID3D11ShaderResourceView* srvs[4] = { sceneSrv, m_taaHistorySrv[prevIdx], posSrv, motionVecSrv };

		HW.pContext->CSSetShader(msaa ? m_csTaaMsaa : m_csTaa, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_taaHistoryUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: AMD FidelityFX RCAS sharpening & write back directly into rt_Generic_0 (zero CopyResource!)
	{
		ID3D11BlendState* oldBlend = nullptr;
		FLOAT oldBlendFactor[4]{};
		UINT oldSampleMask = 0xFFFFFFFF;
		HW.pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

		ID3D11DepthStencilState* oldDs = nullptr;
		UINT oldStencilRef = 0;
		HW.pContext->OMGetDepthStencilState(&oldDs, &oldStencilRef);

		ID3D11RasterizerState* oldRs = nullptr;
		HW.pContext->RSGetState(&oldRs);

		UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
		HW.pContext->RSGetViewports(&numVps, oldVps);

		D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		HW.pContext->IAGetPrimitiveTopology(&oldTopo);

		ID3D11InputLayout* oldLayout = nullptr;
		HW.pContext->IAGetInputLayout(&oldLayout);

		ID3D11VertexShader* oldVs = nullptr;
		ID3D11PixelShader* oldPs = nullptr;
		ID3D11GeometryShader* oldGs = nullptr;
		HW.pContext->VSGetShader(&oldVs, nullptr, nullptr);
		HW.pContext->PSGetShader(&oldPs, nullptr, nullptr);
		HW.pContext->GSGetShader(&oldGs, nullptr, nullptr);

		ID3D11RenderTargetView* outRtv[1] = { sceneRtv };
		HW.pContext->OMSetRenderTargets(1, outRtv, nullptr);

		D3D11_VIEWPORT vp{};
		vp.TopLeftX = 0.0f;
		vp.TopLeftY = 0.0f;
		vp.Width = float(width);
		vp.Height = float(height);
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;
		HW.pContext->RSSetViewports(1, &vp);

		const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
		HW.pContext->OMSetBlendState(m_blendReplace, bf, 0xFFFFFFFF);
		HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
		HW.pContext->RSSetState(m_rsNoCull);

		HW.pContext->IASetInputLayout(nullptr);
		HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
		HW.pContext->GSSetShader(nullptr, nullptr, 0);
		HW.pContext->PSSetShader(msaa ? m_psRcasApplyMsaa : m_psRcasApply, nullptr, 0);

		ID3D11ShaderResourceView* psSrvs[2] = { m_taaHistorySrv[curIdx], motionVecSrv };
		ID3D11Buffer* oldPsCb = nullptr;
		HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);
		HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->PSSetShaderResources(0, 2, psSrvs);
		HW.pContext->Draw(3, 0);

		ID3D11ShaderResourceView* nullSrvs[2]{};
		HW.pContext->PSSetShaderResources(0, 2, nullSrvs);
		RCache.InvalidatePSResources(2);
		HW.pContext->PSSetConstantBuffers(0, 1, &oldPsCb);
		_RELEASE(oldPsCb);

		HW.pContext->VSSetShader(oldVs, nullptr, 0);
		HW.pContext->PSSetShader(oldPs, nullptr, 0);
		HW.pContext->GSSetShader(oldGs, nullptr, 0);
		HW.pContext->IASetInputLayout(oldLayout);
		HW.pContext->IASetPrimitiveTopology(oldTopo);
		if (numVps > 0) HW.pContext->RSSetViewports(numVps, oldVps);
		HW.pContext->RSSetState(oldRs);
		HW.pContext->OMSetDepthStencilState(oldDs, oldStencilRef);
		HW.pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);

		_RELEASE(oldVs);
		_RELEASE(oldPs);
		_RELEASE(oldGs);
		_RELEASE(oldLayout);
		_RELEASE(oldRs);
		_RELEASE(oldDs);
		_RELEASE(oldBlend);
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_taaCurrentIdx = curIdx;
	m_taaHistoryValid = true;
}

void CNativeGraphics::DispatchAndExportBloom(ID3D11ShaderResourceView* sceneSrv, ID3D11ShaderResourceView* emissiveSrv,
	ID3D11ShaderResourceView* motionVecSrv, ID3D11RenderTargetView* bloomDstRtv,
	u32 dstWidth, u32 dstHeight, bool isSVP)
{
	if (!ps_r4_native_graphics || !ps_r4_native_bloom || !m_hizBuiltThisFrame ||
		!sceneSrv || !bloomDstRtv || !m_csBloomDown || !m_csBloomUp || !m_psBloomExport || !m_blendAddRgb)
		return;

	PIX_EVENT(NATIVE_KARIS_BLOOM);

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

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	// 1. 6-Mip 13-tap Jimenez + Karis Downsample Pyramid (1/2 -> 1/64)
	// NOTE: UnbindComputeSlots() clears CSSetShader(nullptr), so re-bind CS + sampler every mip!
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
		UploadFrameCB();

		ID3D11ShaderResourceView* srcs[4] = { (m == 0) ? sceneSrv : m_bloomDownSrv[m - 1] };
		if (m == 0)
		{
			srcs[1] = emissiveSrv;
			srcs[2] = m_hizSrv;
			srcs[3] = motionVecSrv;
		}
		HW.pContext->CSSetShader(m_csBloomDown, nullptr, 0);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srcs);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_bloomDownUav[m], nullptr);
		HW.pContext->Dispatch((dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);
		UnbindComputeSlots();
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
		UploadFrameCB();

		ID3D11ShaderResourceView* lowSrv = (m == int(BLOOM_MIPS) - 2) ? m_bloomDownSrv[m + 1] : m_bloomUpSrv[m + 1];
		ID3D11ShaderResourceView* srvs[2] = { lowSrv, m_bloomDownSrv[m] };
		HW.pContext->CSSetShader(m_csBloomUp, nullptr, 0);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 2, srvs);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_bloomUpUav[m], nullptr);
		HW.pContext->Dispatch((dstW + 7u) / 8u, (dstH + 7u) / 8u, 1u);
		UnbindComputeSlots();
	}

	// 3. Composite final Karis bloom directly onto the scene RT (additive RGB, preserves scene alpha).
	// Avoids relying on modded combine_2_naa.ps bloom.a contracts (e.g. blend_soft vs physical lerp).
	{
		ID3D11BlendState* oldBlend = nullptr;
		FLOAT oldBlendFactor[4]{};
		UINT oldSampleMask = 0xFFFFFFFF;
		HW.pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

		ID3D11DepthStencilState* oldDs = nullptr;
		UINT oldStencilRef = 0;
		HW.pContext->OMGetDepthStencilState(&oldDs, &oldStencilRef);

		ID3D11RasterizerState* oldRs = nullptr;
		HW.pContext->RSGetState(&oldRs);

		UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
		HW.pContext->RSGetViewports(&numVps, oldVps);

		D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		HW.pContext->IAGetPrimitiveTopology(&oldTopo);

		ID3D11InputLayout* oldLayout = nullptr;
		HW.pContext->IAGetInputLayout(&oldLayout);

		ID3D11VertexShader* oldVs = nullptr;
		ID3D11PixelShader* oldPs = nullptr;
		ID3D11GeometryShader* oldGs = nullptr;
		HW.pContext->VSGetShader(&oldVs, nullptr, nullptr);
		HW.pContext->PSGetShader(&oldPs, nullptr, nullptr);
		HW.pContext->GSGetShader(&oldGs, nullptr, nullptr);

		ID3D11RenderTargetView* outRtv[1] = { bloomDstRtv };
		HW.pContext->OMSetRenderTargets(1, outRtv, nullptr);

		D3D11_VIEWPORT vp{};
		vp.TopLeftX = 0.0f;
		vp.TopLeftY = 0.0f;
		vp.Width = float(dstWidth);
		vp.Height = float(dstHeight);
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;
		HW.pContext->RSSetViewports(1, &vp);

		const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
		HW.pContext->OMSetBlendState(m_blendAddRgb, bf, 0xFFFFFFFF);
		HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
		HW.pContext->RSSetState(m_rsNoCull);

		HW.pContext->IASetInputLayout(nullptr);
		HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
		HW.pContext->GSSetShader(nullptr, nullptr, 0);
		HW.pContext->PSSetShader(m_psBloomExport, nullptr, 0);

		ID3D11Buffer* oldPsCb = nullptr;
		ID3D11SamplerState* oldPsSmp = nullptr;
		HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);
		HW.pContext->PSGetSamplers(0, 1, &oldPsSmp);
		HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->PSSetShaderResources(0, 1, &m_bloomUpSrv[0]);
		HW.pContext->PSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->Draw(3, 0);

		ID3D11ShaderResourceView* nullSrv[1]{};
		HW.pContext->PSSetShaderResources(0, 1, nullSrv);
		RCache.InvalidatePSResources(1);
		HW.pContext->PSSetConstantBuffers(0, 1, &oldPsCb);
		HW.pContext->PSSetSamplers(0, 1, &oldPsSmp);
		_RELEASE(oldPsCb);
		_RELEASE(oldPsSmp);

		HW.pContext->VSSetShader(oldVs, nullptr, 0);
		HW.pContext->PSSetShader(oldPs, nullptr, 0);
		HW.pContext->GSSetShader(oldGs, nullptr, 0);
		HW.pContext->IASetInputLayout(oldLayout);
		HW.pContext->IASetPrimitiveTopology(oldTopo);
		if (numVps > 0) HW.pContext->RSSetViewports(numVps, oldVps);
		HW.pContext->RSSetState(oldRs);
		HW.pContext->OMSetDepthStencilState(oldDs, oldStencilRef);
		HW.pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);

		_RELEASE(oldVs);
		_RELEASE(oldPs);
		_RELEASE(oldGs);
		_RELEASE(oldLayout);
		_RELEASE(oldRs);
		_RELEASE(oldDs);
		_RELEASE(oldBlend);
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);
}

bool CNativeGraphics::EnsureExposureResources()
{
	if (m_histUav && m_exposureOutSrv)
		return true;
	if (!HW.pDevice || !HW.pContext)
		return false;

	if (!m_histBuf)
	{
		u32 initZeros[256]{};
		D3D11_BUFFER_DESC bd{};
		bd.ByteWidth = 256u * sizeof(u32);
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		D3D11_SUBRESOURCE_DATA init{};
		init.pSysMem = initZeros;
		if (FAILED(HW.pDevice->CreateBuffer(&bd, &init, &m_histBuf)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
		ud.Format = DXGI_FORMAT_R32_TYPELESS;
		ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		ud.Buffer.FirstElement = 0;
		ud.Buffer.NumElements = 256u;
		ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_histBuf, &ud, &m_histUav)))
			return false;
	}

	if (!m_exposureOutTex)
	{
		if (!CreateTex2DUavSrv(1u, 1u, DXGI_FORMAT_R32_FLOAT, &m_exposureOutTex, &m_exposureOutSrv, &m_exposureOutUav))
			return false;
		const FLOAT one4[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		HW.pContext->ClearUnorderedAccessViewFloat(m_exposureOutUav, one4);
	}

	return true;
}

bool CNativeGraphics::DispatchAndExportHistogramExposure(ID3D11ShaderResourceView* bloomLumSrv,
	ID3D11ShaderResourceView* prevLumSrv, ID3D11RenderTargetView* dstLumRtv,
	float middleGray, float lowLum, float adaptDt, float tonemapAmount)
{
	if (!m_csHistBuild || !m_csHistAdapt || !m_psExposureExport ||
		!m_histUav || !m_exposureOutUav || !m_exposureOutSrv ||
		!bloomLumSrv || !prevLumSrv || !dstLumRtv)
		return false;

	PIX_EVENT(NATIVE_HISTOGRAM_EXPOSURE);

	m_cbData.vExposureParams.set(
		clampr(middleGray, 0.05f, 2.0f),
		clampr(lowLum, 0.01f, 1.0f),
		clampr(adaptDt, 0.0f, 1.0f),
		clampr(tonemapAmount, 0.0f, 1.0f));
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	// Pass 1: Build 256-bin center-weighted log-luminance histogram from rt_Bloom_1 (256x256)
	{
		HW.pContext->CSSetShader(m_csHistBuild, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 1, &bloomLumSrv);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_histUav, nullptr);
		HW.pContext->Dispatch(16u, 16u, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: Percentile-trimmed log average + asymmetric human-eye temporal adaptation (clears histogram in-place)
	{
		ID3D11UnorderedAccessView* uavs[2] = { m_histUav, m_exposureOutUav };
		HW.pContext->CSSetShader(m_csHistAdapt, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 1, &prevLumSrv);
		HW.pContext->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		HW.pContext->Dispatch(1u, 1u, 1u);
		UnbindComputeSlots();
	}

	// Pass 3: 1-pixel export directly into rt_LUM_pool[1]
	{
		ID3D11BlendState* oldBlend = nullptr;
		FLOAT oldBlendFactor[4]{};
		UINT oldSampleMask = 0xFFFFFFFF;
		HW.pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

		ID3D11DepthStencilState* oldDs = nullptr;
		UINT oldStencilRef = 0;
		HW.pContext->OMGetDepthStencilState(&oldDs, &oldStencilRef);

		ID3D11RasterizerState* oldRs = nullptr;
		HW.pContext->RSGetState(&oldRs);

		UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
		HW.pContext->RSGetViewports(&numVps, oldVps);

		D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		HW.pContext->IAGetPrimitiveTopology(&oldTopo);

		ID3D11InputLayout* oldLayout = nullptr;
		HW.pContext->IAGetInputLayout(&oldLayout);

		ID3D11VertexShader* oldVs = nullptr;
		ID3D11PixelShader* oldPs = nullptr;
		ID3D11GeometryShader* oldGs = nullptr;
		HW.pContext->VSGetShader(&oldVs, nullptr, nullptr);
		HW.pContext->PSGetShader(&oldPs, nullptr, nullptr);
		HW.pContext->GSGetShader(&oldGs, nullptr, nullptr);

		ID3D11RenderTargetView* outRtv[1] = { dstLumRtv };
		HW.pContext->OMSetRenderTargets(1, outRtv, nullptr);

		D3D11_VIEWPORT vp{};
		vp.Width = 1.0f;
		vp.Height = 1.0f;
		vp.MaxDepth = 1.0f;
		HW.pContext->RSSetViewports(1, &vp);

		const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
		HW.pContext->OMSetBlendState(m_blendReplace, bf, 0xFFFFFFFF);
		HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
		HW.pContext->RSSetState(m_rsNoCull);

		HW.pContext->IASetInputLayout(nullptr);
		HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
		HW.pContext->GSSetShader(nullptr, nullptr, 0);
		HW.pContext->PSSetShader(m_psExposureExport, nullptr, 0);
		HW.pContext->PSSetShaderResources(0, 1, &m_exposureOutSrv);
		HW.pContext->Draw(3, 0);

		ID3D11ShaderResourceView* nullSrv[1]{};
		HW.pContext->PSSetShaderResources(0, 1, nullSrv);
		RCache.InvalidatePSResources(1);

		HW.pContext->VSSetShader(oldVs, nullptr, 0);
		HW.pContext->PSSetShader(oldPs, nullptr, 0);
		HW.pContext->GSSetShader(oldGs, nullptr, 0);
		HW.pContext->IASetInputLayout(oldLayout);
		HW.pContext->IASetPrimitiveTopology(oldTopo);
		if (numVps > 0) HW.pContext->RSSetViewports(numVps, oldVps);
		HW.pContext->RSSetState(oldRs);
		HW.pContext->OMSetDepthStencilState(oldDs, oldStencilRef);
		HW.pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);

		_RELEASE(oldVs);
		_RELEASE(oldPs);
		_RELEASE(oldGs);
		_RELEASE(oldLayout);
		_RELEASE(oldRs);
		_RELEASE(oldDs);
		_RELEASE(oldBlend);
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);
	return true;
}

void CNativeGraphics::AccumulateUpscalerReactiveDelta(ID3D11ShaderResourceView* preSrv, ID3D11ShaderResourceView* postSrv,
	u32 renderW, u32 renderH, float threshold, float scale, float maxCap, bool accumulate)
{
	if (!preSrv || !postSrv || !HW.pDevice || !HW.pContext || renderW == 0 || renderH == 0)
		return;
	if (!EnsureShaders() || !m_csReactiveDelta)
		return;

	if (m_upscaleInW != renderW || m_upscaleInH != renderH || !m_upscaleDeltaTex || !m_upscaleMvTex || !m_upscaleReactTex || !m_upscaleCompTex)
	{
		_RELEASE(m_upscaleMvUav);
		_RELEASE(m_upscaleMvSrv);
		_RELEASE(m_upscaleMvTex);
		_RELEASE(m_upscaleReactUav);
		_RELEASE(m_upscaleReactSrv);
		_RELEASE(m_upscaleReactTex);
		_RELEASE(m_upscaleCompUav);
		_RELEASE(m_upscaleCompSrv);
		_RELEASE(m_upscaleCompTex);
		_RELEASE(m_upscaleDeltaUav);
		_RELEASE(m_upscaleDeltaSrv);
		_RELEASE(m_upscaleDeltaTex);
		m_upscaleInW = 0;
		m_upscaleInH = 0;
		m_upscaleDeltaValidThisFrame = false;

		if (!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R16G16_FLOAT, &m_upscaleMvTex, &m_upscaleMvSrv, &m_upscaleMvUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleReactTex, &m_upscaleReactSrv, &m_upscaleReactUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleCompTex, &m_upscaleCompSrv, &m_upscaleCompUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleDeltaTex, &m_upscaleDeltaSrv, &m_upscaleDeltaUav))
		{
			_RELEASE(m_upscaleMvUav);
			_RELEASE(m_upscaleMvSrv);
			_RELEASE(m_upscaleMvTex);
			_RELEASE(m_upscaleReactUav);
			_RELEASE(m_upscaleReactSrv);
			_RELEASE(m_upscaleReactTex);
			_RELEASE(m_upscaleCompUav);
			_RELEASE(m_upscaleCompSrv);
			_RELEASE(m_upscaleCompTex);
			_RELEASE(m_upscaleDeltaUav);
			_RELEASE(m_upscaleDeltaSrv);
			_RELEASE(m_upscaleDeltaTex);
			return;
		}
		m_upscaleInW = renderW;
		m_upscaleInH = renderH;
	}

	PIX_EVENT(NATIVE_UPSCALER_REACTIVE_DELTA);

	m_cbData.vScreenParams.set(float(renderW), float(renderH), 1.0f / float(renderW), 1.0f / float(renderH));
	m_cbData.vMisc.set(threshold, scale, maxCap, (accumulate && m_upscaleDeltaValidThisFrame) ? 1.0f : 0.0f);
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	ID3D11ShaderResourceView* srvs[2] = { preSrv, postSrv };
	HW.pContext->CSSetShader(m_csReactiveDelta, nullptr, 0);
	HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->CSSetShaderResources(0, 2, srvs);
	HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_upscaleDeltaUav, nullptr);
	HW.pContext->Dispatch((renderW + 7u) / 8u, (renderH + 7u) / 8u, 1u);
	UnbindComputeSlots();

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_upscaleDeltaValidThisFrame = true;
}

bool CNativeGraphics::PrepareUpscalerMotionVectors(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* rawMvSrv,
	u32 renderW, u32 renderH, bool msaa,
	ID3D11Texture2D** outMvTex, ID3D11Texture2D** outReactTex, ID3D11Texture2D** outCompTex)
{
	if (outMvTex) *outMvTex = nullptr;
	if (outReactTex) *outReactTex = nullptr;
	if (outCompTex) *outCompTex = nullptr;
	if (!posSrv || !HW.pDevice || !HW.pContext || renderW == 0 || renderH == 0)
		return false;
	if (!EnsureShaders() || !m_csMvPrepare)
		return false;

	if (m_upscaleInW != renderW || m_upscaleInH != renderH || !m_upscaleMvTex || !m_upscaleReactTex || !m_upscaleCompTex || !m_upscaleDeltaTex)
	{
		_RELEASE(m_upscaleMvUav);
		_RELEASE(m_upscaleMvSrv);
		_RELEASE(m_upscaleMvTex);
		_RELEASE(m_upscaleReactUav);
		_RELEASE(m_upscaleReactSrv);
		_RELEASE(m_upscaleReactTex);
		_RELEASE(m_upscaleCompUav);
		_RELEASE(m_upscaleCompSrv);
		_RELEASE(m_upscaleCompTex);
		_RELEASE(m_upscaleDeltaUav);
		_RELEASE(m_upscaleDeltaSrv);
		_RELEASE(m_upscaleDeltaTex);
		m_upscaleInW = 0;
		m_upscaleInH = 0;
		m_upscaleDeltaValidThisFrame = false;

		if (!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R16G16_FLOAT, &m_upscaleMvTex, &m_upscaleMvSrv, &m_upscaleMvUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleReactTex, &m_upscaleReactSrv, &m_upscaleReactUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleCompTex, &m_upscaleCompSrv, &m_upscaleCompUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleDeltaTex, &m_upscaleDeltaSrv, &m_upscaleDeltaUav))
		{
			_RELEASE(m_upscaleMvUav);
			_RELEASE(m_upscaleMvSrv);
			_RELEASE(m_upscaleMvTex);
			_RELEASE(m_upscaleReactUav);
			_RELEASE(m_upscaleReactSrv);
			_RELEASE(m_upscaleReactTex);
			_RELEASE(m_upscaleCompUav);
			_RELEASE(m_upscaleCompSrv);
			_RELEASE(m_upscaleCompTex);
			_RELEASE(m_upscaleDeltaUav);
			_RELEASE(m_upscaleDeltaSrv);
			_RELEASE(m_upscaleDeltaTex);
			return false;
		}
		m_upscaleInW = renderW;
		m_upscaleInH = renderH;
	}

	PIX_EVENT(NATIVE_UPSCALER_MV_PREPARE);

	// Ensure view / proj / prevViewProj are populated even when r4_native_graphics == 0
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
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	ID3D11ShaderResourceView* srvs[3] = { posSrv, rawMvSrv, m_upscaleDeltaValidThisFrame ? m_upscaleDeltaSrv : nullptr };
	ID3D11UnorderedAccessView* uavs[3] = { m_upscaleMvUav, m_upscaleReactUav, m_upscaleCompUav };
	HW.pContext->CSSetShader(msaa ? m_csMvPrepareMsaa : m_csMvPrepare, nullptr, 0);
	HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->CSSetShaderResources(0, 3, srvs);
	HW.pContext->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	HW.pContext->Dispatch((renderW + 7u) / 8u, (renderH + 7u) / 8u, 1u);
	UnbindComputeSlots();

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_upscaleDeltaValidThisFrame = false;

	if (outMvTex) *outMvTex = m_upscaleMvTex;
	if (outReactTex) *outReactTex = m_upscaleReactTex;
	if (outCompTex) *outCompTex = m_upscaleCompTex;
	return true;
}

bool CNativeGraphics::EnsureUpscaleOutput(u32 displayW, u32 displayH, bool isHDR,
	ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv)
{
	if (outTex) *outTex = nullptr;
	if (outSrv) *outSrv = nullptr;
	if (!HW.pDevice || displayW == 0 || displayH == 0)
		return false;

	// Match rt_scene_aa / rt_Generic_0 format: R8G8B8A8_UNORM in SDR (halves display-res bandwidth
	// and avoids FP16 conversion overhead in DLSS/FSR/RCAS/AgX), R16G16B16A16_FLOAT in HDR10.
	const DXGI_FORMAT targetFmt = isHDR ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;

	if (m_upscaleOutW != displayW || m_upscaleOutH != displayH || m_upscaleOutFmt != targetFmt || !m_upscaleOutTex)
	{
		_RELEASE(m_upscaleOutUav);
		_RELEASE(m_upscaleOutSrv);
		_RELEASE(m_upscaleOutTex);
		m_upscaleOutW = 0;
		m_upscaleOutH = 0;
		m_upscaleOutFmt = DXGI_FORMAT_UNKNOWN;

		D3D11_TEXTURE2D_DESC td{};
		td.Width = displayW;
		td.Height = displayH;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = targetFmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_upscaleOutTex)))
			return false;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_upscaleOutTex, nullptr, &m_upscaleOutSrv)) ||
			FAILED(HW.pDevice->CreateUnorderedAccessView(m_upscaleOutTex, nullptr, &m_upscaleOutUav)))
		{
			_RELEASE(m_upscaleOutUav);
			_RELEASE(m_upscaleOutSrv);
			_RELEASE(m_upscaleOutTex);
			return false;
		}
		m_upscaleOutW = displayW;
		m_upscaleOutH = displayH;
		m_upscaleOutFmt = targetFmt;
	}

	if (outTex) *outTex = m_upscaleOutTex;
	if (outSrv) *outSrv = m_upscaleOutSrv;
	return true;
}

void CNativeGraphics::ApplyUpscaledColorWithRCAS(ID3D11ShaderResourceView* srcSrv, ID3D11ShaderResourceView* motionVecSrv,
	ID3D11RenderTargetView* dstRtv, u32 displayW, u32 displayH, float sharpness, bool msaa,
	ID3D11ShaderResourceView* rawLensSrv, float jitterU, float jitterV)
{
	if (!srcSrv || !dstRtv || !HW.pContext || displayW == 0 || displayH == 0)
		return;
	if (!EnsureShaders() || !m_vsApply || !m_psRcasApply)
		return;

	PIX_EVENT(NATIVE_UPSCALER_RCAS_APPLY);

	m_cbData.vScreenParams.set(float(displayW), float(displayH), 1.0f / float(displayW), 1.0f / float(displayH));
	m_cbData.vTaaParams.set(rawLensSrv ? 2.0f : 1.0f, clampr(sharpness, 0.0f, 1.0f),
		rawLensSrv ? jitterU : 0.0f, rawLensSrv ? jitterV : 0.0f);
	UploadFrameCB();

	SNativePassStateGuard guard(HW.pContext, 3u, true);

	ID3D11RenderTargetView* outRtv[1] = { dstRtv };
	HW.pContext->OMSetRenderTargets(1, outRtv, nullptr);

	D3D11_VIEWPORT vp{};
	vp.Width = float(displayW);
	vp.Height = float(displayH);
	vp.MaxDepth = 1.0f;
	HW.pContext->RSSetViewports(1, &vp);

	const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->OMSetBlendState(m_blendReplace, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(msaa ? m_psRcasApplyMsaa : m_psRcasApply, nullptr, 0);

	ID3D11ShaderResourceView* psSrvs[3] = { srcSrv, motionVecSrv, rawLensSrv };
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetShaderResources(0, 3, psSrvs);
	HW.pContext->PSSetSamplers(0, 1, &m_smpLinearClamp);
	HW.pContext->Draw(3, 0);
}


void CNativeGraphics::UpscalePosAndHeat(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* heatSrv,
	ID3D11RenderTargetView* dstPosRtv, ID3D11RenderTargetView* dstHeatRtv,
	u32 displayW, u32 displayH, bool msaa)
{
	if (!posSrv || (!dstPosRtv && !dstHeatRtv) || !HW.pContext || displayW == 0 || displayH == 0)
		return;
	if (!EnsureShaders() || !m_vsApply || !m_psPosHeatUpscale)
		return;

	PIX_EVENT(NATIVE_POS_HEAT_UPSCALE);

	SNativePassStateGuard guard(HW.pContext, 2u, false);

	ID3D11RenderTargetView* outRtvs[2] = { dstPosRtv, dstHeatRtv };
	HW.pContext->OMSetRenderTargets(dstHeatRtv ? 2u : 1u, outRtvs, nullptr);

	D3D11_VIEWPORT vp{};
	vp.Width = float(displayW);
	vp.Height = float(displayH);
	vp.MaxDepth = 1.0f;
	HW.pContext->RSSetViewports(1, &vp);

	const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->OMSetBlendState(m_blendReplace, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(msaa ? m_psPosHeatUpscaleMsaa : m_psPosHeatUpscale, nullptr, 0);

	ID3D11ShaderResourceView* psSrvs[2] = { posSrv, heatSrv };
	HW.pContext->PSSetShaderResources(0, 2, psSrvs);
	HW.pContext->Draw(3, 0);
}

void CNativeGraphics::CopyTextureToRtv(ID3D11RenderTargetView* dstRtv, ID3D11ShaderResourceView* srcSrv, u32 width, u32 height)
{
	if (!dstRtv || !srcSrv || width == 0 || height == 0 || !EnsureShaders())
		return;
	PIX_EVENT(NATIVE_COPY_TEXTURE_TO_RTV);
	DrawFullscreenApply(dstRtv, srcSrv, nullptr, nullptr, nullptr, width, height, 6, 0, false);
}

void CNativeGraphics::CopyDepthToDsv(ID3D11ShaderResourceView* depthSrv, ID3D11DepthStencilView* dstDsv, u32 width, u32 height)
{
	if (!depthSrv || !dstDsv || !HW.pContext || width == 0 || height == 0)
		return;
	if (!EnsureShaders() || !m_vsApply || !m_psDepthUpscale || !m_dsDepthWriteAlways)
		return;

	PIX_EVENT(NATIVE_DEPTH_UPSCALE);

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);

	ID3D11BlendState* oldBlend = nullptr;
	FLOAT oldBlendFactor[4]{};
	UINT oldSampleMask = 0xFFFFFFFF;
	HW.pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

	ID3D11DepthStencilState* oldDs = nullptr;
	UINT oldStencilRef = 0;
	HW.pContext->OMGetDepthStencilState(&oldDs, &oldStencilRef);

	ID3D11RasterizerState* oldRs = nullptr;
	HW.pContext->RSGetState(&oldRs);

	UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	HW.pContext->RSGetViewports(&numVps, oldVps);

	D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	HW.pContext->IAGetPrimitiveTopology(&oldTopo);

	ID3D11InputLayout* oldLayout = nullptr;
	HW.pContext->IAGetInputLayout(&oldLayout);

	ID3D11VertexShader* oldVs = nullptr;
	ID3D11PixelShader* oldPs = nullptr;
	ID3D11GeometryShader* oldGs = nullptr;
	HW.pContext->VSGetShader(&oldVs, nullptr, nullptr);
	HW.pContext->PSGetShader(&oldPs, nullptr, nullptr);
	HW.pContext->GSGetShader(&oldGs, nullptr, nullptr);

	HW.pContext->OMSetRenderTargets(0, nullptr, dstDsv);

	D3D11_VIEWPORT vp{};
	vp.Width = float(width);
	vp.Height = float(height);
	vp.MinDepth = 0.0f;
	vp.MaxDepth = 1.0f;
	HW.pContext->RSSetViewports(1, &vp);

	const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->OMSetBlendState(m_blendReplace, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDepthWriteAlways, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(m_psDepthUpscale, nullptr, 0);

	HW.pContext->PSSetShaderResources(0, 1, &depthSrv);
	HW.pContext->Draw(3, 0);

	ID3D11ShaderResourceView* nullSrv = nullptr;
	HW.pContext->PSSetShaderResources(0, 1, &nullSrv);
	RCache.InvalidatePSResources(1);

	HW.pContext->VSSetShader(oldVs, nullptr, 0);
	HW.pContext->PSSetShader(oldPs, nullptr, 0);
	HW.pContext->GSSetShader(oldGs, nullptr, 0);
	HW.pContext->IASetInputLayout(oldLayout);
	HW.pContext->IASetPrimitiveTopology(oldTopo);
	if (numVps > 0) HW.pContext->RSSetViewports(numVps, oldVps);
	HW.pContext->RSSetState(oldRs);
	HW.pContext->OMSetDepthStencilState(oldDs, oldStencilRef);
	HW.pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);

	_RELEASE(oldVs);
	_RELEASE(oldPs);
	_RELEASE(oldGs);
	_RELEASE(oldLayout);
	_RELEASE(oldRs);
	_RELEASE(oldDs);
	_RELEASE(oldBlend);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);
}
