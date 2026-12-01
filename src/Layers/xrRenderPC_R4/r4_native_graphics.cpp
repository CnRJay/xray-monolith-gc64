#include "stdafx.h"
#include "r4_native_graphics.h"
#include "r4_upscaler.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../xrRender/light.h"
#include "../xrRender/FVisual.h"
#include "../xrRender/FProgressive.h"
#include "../xrRender/xrRender_console.h"
#include <d3dcompiler.h>
#include <cmath>
#include <vector>

namespace
{
	// Shared across Main & SVP viewports so the 512x512 trochoidal wave/caustics map dispatches at most once per frame
	u32 s_waterWavesFrame = u32(-1);
	class CNativeShaderInclude : public ID3DInclude
	{
	public:
		HRESULT __stdcall Open(D3D_INCLUDE_TYPE /*IncludeType*/, LPCSTR pFileName, LPCVOID /*pParentData*/,
			LPCVOID* ppData, UINT* pBytes) override
		{
			string_path path;
			strconcat(sizeof(path), path, ::Render->getShaderPath(), pFileName);
			IReader* R = FS.r_open("$game_shaders$", path);
			if (!R)
				return E_FAIL;

			const u32 sz = R->length();
			void* mem = xr_malloc(sz);
			CopyMemory(mem, R->pointer(), sz);
			FS.r_close(R);

			*ppData = mem;
			*pBytes = sz;
			return S_OK;
		}

		HRESULT __stdcall Close(LPCVOID pData) override
		{
			void* ptr = const_cast<void*>(pData);
			xr_free(ptr);
			return S_OK;
		}
	};

	bool CompileNativeShader(LPCSTR fileName, LPCSTR target, const D3D_SHADER_MACRO* defines, ID3DBlob** outBlob)
	{
		string_path path;
		strconcat(sizeof(path), path, ::Render->getShaderPath(), fileName);
		IReader* R = FS.r_open("$game_shaders$", path);
		if (!R)
		{
			Msg("! [NATIVE_GFX] Missing shader file: %s", path);
			return false;
		}

		CNativeShaderInclude includer;
		ID3DBlob* errBlob = nullptr;
		UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS;
		HRESULT hr = D3DCompile(R->pointer(), R->length(), fileName, defines, &includer, "main", target, flags, 0, outBlob, &errBlob);
		FS.r_close(R);

		if (FAILED(hr))
		{
			Msg("! [NATIVE_GFX] Failed to compile %s (%s): %s", fileName, target,
				errBlob ? (LPCSTR)errBlob->GetBufferPointer() : "unknown error");
			_RELEASE(errBlob);
			return false;
		}
		_RELEASE(errBlob);
		return true;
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
		ID3D11ShaderResourceView* nullSrvs[10] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
		HW.pContext->CSSetUnorderedAccessViews(0, 5, nullUavs, nullptr);
		HW.pContext->CSSetShaderResources(0, 10, nullSrvs);
		HW.pContext->CSSetShader(nullptr, nullptr, 0);
		RCache.InvalidateCSResources(10);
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

	_RELEASE(m_contactResolvedUav);
	_RELEASE(m_contactResolvedSrv);
	_RELEASE(m_contactResolvedTex);

	_RELEASE(m_ssgiRawUav);
	_RELEASE(m_ssgiRawSrv);
	_RELEASE(m_ssgiRawTex);

	_RELEASE(m_ssgiPingUav);
	_RELEASE(m_ssgiPingSrv);
	_RELEASE(m_ssgiPingTex);

	for (int i = 0; i < 2; ++i)
	{
		_RELEASE(m_ssgiResolvedUav[i]);
		_RELEASE(m_ssgiResolvedSrv[i]);
		_RELEASE(m_ssgiResolvedTex[i]);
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

	_RELEASE(m_wetNormUav);
	_RELEASE(m_wetNormSrv);
	_RELEASE(m_wetNormTex);

	_RELEASE(m_wetColorUav);
	_RELEASE(m_wetColorSrv);
	_RELEASE(m_wetColorTex);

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

	_RELEASE(m_cloudRawUav);
	_RELEASE(m_cloudRawSrv);
	_RELEASE(m_cloudRawTex);

	for (int i = 0; i < 2; ++i)
	{
		_RELEASE(m_cloudResolvedUav[i]);
		_RELEASE(m_cloudResolvedSrv[i]);
		_RELEASE(m_cloudResolvedTex[i]);
	}

	_RELEASE(m_waterSceneSrv);
	_RELEASE(m_waterSceneTex);
	m_waterSceneW = 0;
	m_waterSceneH = 0;
	m_waterSceneFmt = DXGI_FORMAT_UNKNOWN;

	m_width = 0;
	m_height = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_hizMipCount = 0;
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

	_RELEASE(m_cloudShadowUav);
	_RELEASE(m_cloudShadowSrv);
	_RELEASE(m_cloudShadowTex);

	_RELEASE(m_upscaleMvUav);
	_RELEASE(m_upscaleMvSrv);
	_RELEASE(m_upscaleMvTex);
	_RELEASE(m_upscaleReactUav);
	_RELEASE(m_upscaleReactSrv);
	_RELEASE(m_upscaleReactTex);
	_RELEASE(m_upscaleOutUav);
	_RELEASE(m_upscaleOutSrv);
	_RELEASE(m_upscaleOutTex);
	m_upscaleInW = m_upscaleInH = 0;
	m_upscaleOutW = m_upscaleOutH = 0;

	_RELEASE(m_cloudNoiseUav);
	_RELEASE(m_cloudNoiseSrv);
	_RELEASE(m_cloudNoiseTex);

	_RELEASE(m_histUav);
	_RELEASE(m_histBuf);
	_RELEASE(m_exposureOutUav);
	_RELEASE(m_exposureOutSrv);
	_RELEASE(m_exposureOutTex);

	_RELEASE(m_rainOccSrv);
	_RELEASE(m_rainOccDsv);
	_RELEASE(m_rainOccTex);
	m_rainOccValid = false;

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

	_RELEASE(m_csSsgi);
	_RELEASE(m_csSsgiMsaa);
	_RELEASE(m_csSsgiTemporal);
	_RELEASE(m_csSsgiTemporalMsaa);
	_RELEASE(m_csSsgiAtrous);
	_RELEASE(m_csSsgiAtrousMsaa);
	_RELEASE(m_psSsgiApply);
	_RELEASE(m_psSsgiApplyMsaa);

	_RELEASE(m_csSsrTrace);
	_RELEASE(m_csSsrTraceMsaa);
	_RELEASE(m_csSsrResolve);
	_RELEASE(m_csSsrResolveMsaa);
	_RELEASE(m_psSsrApply);

	_RELEASE(m_csWetness);
	_RELEASE(m_csWetnessMsaa);
	_RELEASE(m_psWetnessApply);
	_RELEASE(m_psRainStorm);
	_RELEASE(m_psRainStormMsaa);

	_RELEASE(m_csTaa);
	_RELEASE(m_csTaaMsaa);
	_RELEASE(m_csMvPrepare);
	_RELEASE(m_csMvPrepareMsaa);
	_RELEASE(m_psRcasApply);
	_RELEASE(m_psRcasApplyMsaa);
	_RELEASE(m_psPosHeatUpscale);
	_RELEASE(m_psPosHeatUpscaleMsaa);

	_RELEASE(m_csBloomDown);
	_RELEASE(m_csBloomUp);
	_RELEASE(m_psBloomExport);

	_RELEASE(m_csCloudNoise);
	_RELEASE(m_csClouds);
	_RELEASE(m_csCloudsTemporal);
	_RELEASE(m_csCloudShadow);
	_RELEASE(m_psSkyApply);
	_RELEASE(m_psSkyApplyMsaa);
	_RELEASE(m_psCloudShadowApply);
	_RELEASE(m_psCloudShadowApplyMsaa);

	_RELEASE(m_csHistBuild);
	_RELEASE(m_csHistAdapt);
	_RELEASE(m_psExposureExport);
	_RELEASE(m_psAgxApply);

	_RELEASE(m_csWaterWaves);
	_RELEASE(m_vsWater);
	_RELEASE(m_vsWaterPosOnly);
	_RELEASE(m_vsWaterBlob);
	_RELEASE(m_vsWaterPosOnlyBlob);
	_RELEASE(m_psWater);
	_RELEASE(m_psWaterMsaa);

	_RELEASE(m_waterWavesUav);
	_RELEASE(m_waterWavesSrv);
	_RELEASE(m_waterWavesTex);
	s_waterWavesFrame = u32(-1);

	for (auto& kv : m_waterLayouts)
		_RELEASE(kv.second.layout);
	m_waterLayouts.clear();

	_RELEASE(m_vsApply);
	_RELEASE(m_psApply);
	_RELEASE(m_psApplyMsaa);

	_RELEASE(m_cbFrame);
	_RELEASE(m_smpPointClamp);
	_RELEASE(m_smpLinearClamp);
	_RELEASE(m_smpLinearWrap);
	_RELEASE(m_smpShadowCmp);
	_RELEASE(m_blendReplace);
	_RELEASE(m_blendMultiply);
	_RELEASE(m_blendAddRgb);
	_RELEASE(m_blendAlpha);
	_RELEASE(m_blendPremulTrans);
	_RELEASE(m_blendWetApply);
	_RELEASE(m_dsDisabled);
	_RELEASE(m_dsDepthReadOnly);
	_RELEASE(m_rsNoCull);
	_RELEASE(m_rsWater);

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

	addRefCopy(m_csSsgi, master->m_csSsgi);
	addRefCopy(m_csSsgiMsaa, master->m_csSsgiMsaa);
	addRefCopy(m_csSsgiTemporal, master->m_csSsgiTemporal);
	addRefCopy(m_csSsgiTemporalMsaa, master->m_csSsgiTemporalMsaa);
	addRefCopy(m_csSsgiAtrous, master->m_csSsgiAtrous);
	addRefCopy(m_csSsgiAtrousMsaa, master->m_csSsgiAtrousMsaa);
	addRefCopy(m_psSsgiApply, master->m_psSsgiApply);
	addRefCopy(m_psSsgiApplyMsaa, master->m_psSsgiApplyMsaa);

	addRefCopy(m_csSsrTrace, master->m_csSsrTrace);
	addRefCopy(m_csSsrTraceMsaa, master->m_csSsrTraceMsaa);
	addRefCopy(m_csSsrResolve, master->m_csSsrResolve);
	addRefCopy(m_csSsrResolveMsaa, master->m_csSsrResolveMsaa);
	addRefCopy(m_psSsrApply, master->m_psSsrApply);

	addRefCopy(m_csWetness, master->m_csWetness);
	addRefCopy(m_csWetnessMsaa, master->m_csWetnessMsaa);
	addRefCopy(m_psWetnessApply, master->m_psWetnessApply);
	addRefCopy(m_psRainStorm, master->m_psRainStorm);
	addRefCopy(m_psRainStormMsaa, master->m_psRainStormMsaa);

	addRefCopy(m_csTaa, master->m_csTaa);
	addRefCopy(m_csTaaMsaa, master->m_csTaaMsaa);
	addRefCopy(m_csMvPrepare, master->m_csMvPrepare);
	addRefCopy(m_csMvPrepareMsaa, master->m_csMvPrepareMsaa);
	addRefCopy(m_psRcasApply, master->m_psRcasApply);
	addRefCopy(m_psRcasApplyMsaa, master->m_psRcasApplyMsaa);
	addRefCopy(m_psPosHeatUpscale, master->m_psPosHeatUpscale);
	addRefCopy(m_psPosHeatUpscaleMsaa, master->m_psPosHeatUpscaleMsaa);

	addRefCopy(m_csBloomDown, master->m_csBloomDown);
	addRefCopy(m_csBloomUp, master->m_csBloomUp);
	addRefCopy(m_psBloomExport, master->m_psBloomExport);

	addRefCopy(m_csCloudNoise, master->m_csCloudNoise);
	addRefCopy(m_csClouds, master->m_csClouds);
	addRefCopy(m_csCloudsTemporal, master->m_csCloudsTemporal);
	addRefCopy(m_csCloudShadow, master->m_csCloudShadow);
	addRefCopy(m_psSkyApply, master->m_psSkyApply);
	addRefCopy(m_psSkyApplyMsaa, master->m_psSkyApplyMsaa);
	addRefCopy(m_psCloudShadowApply, master->m_psCloudShadowApply);
	addRefCopy(m_psCloudShadowApplyMsaa, master->m_psCloudShadowApplyMsaa);

	addRefCopy(m_csHistBuild, master->m_csHistBuild);
	addRefCopy(m_csHistAdapt, master->m_csHistAdapt);
	addRefCopy(m_psExposureExport, master->m_psExposureExport);
	addRefCopy(m_psAgxApply, master->m_psAgxApply);

	addRefCopy(m_csWaterWaves, master->m_csWaterWaves);
	addRefCopy(m_vsWater, master->m_vsWater);
	addRefCopy(m_vsWaterPosOnly, master->m_vsWaterPosOnly);
	addRefCopy(m_vsWaterBlob, master->m_vsWaterBlob);
	addRefCopy(m_vsWaterPosOnlyBlob, master->m_vsWaterPosOnlyBlob);
	addRefCopy(m_psWater, master->m_psWater);
	addRefCopy(m_psWaterMsaa, master->m_psWaterMsaa);

	addRefCopy(m_smpPointClamp, master->m_smpPointClamp);
	addRefCopy(m_smpLinearClamp, master->m_smpLinearClamp);
	addRefCopy(m_smpLinearWrap, master->m_smpLinearWrap);
	addRefCopy(m_smpShadowCmp, master->m_smpShadowCmp);
	addRefCopy(m_blendReplace, master->m_blendReplace);
	addRefCopy(m_blendMultiply, master->m_blendMultiply);
	addRefCopy(m_blendAddRgb, master->m_blendAddRgb);
	addRefCopy(m_blendAlpha, master->m_blendAlpha);
	addRefCopy(m_blendPremulTrans, master->m_blendPremulTrans);
	addRefCopy(m_blendWetApply, master->m_blendWetApply);
	addRefCopy(m_dsDisabled, master->m_dsDisabled);
	addRefCopy(m_dsDepthReadOnly, master->m_dsDepthReadOnly);
	addRefCopy(m_rsNoCull, master->m_rsNoCull);
	addRefCopy(m_rsWater, master->m_rsWater);

	addRefCopy(m_stbnTex, master->m_stbnTex);
	addRefCopy(m_stbnSrv, master->m_stbnSrv);
	addRefCopy(m_cloudNoiseTex, master->m_cloudNoiseTex);
	addRefCopy(m_cloudNoiseSrv, master->m_cloudNoiseSrv);
	addRefCopy(m_waterWavesTex, master->m_waterWavesTex);
	addRefCopy(m_waterWavesSrv, master->m_waterWavesSrv);
	addRefCopy(m_waterWavesUav, master->m_waterWavesUav);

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

bool CNativeGraphics::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_initAttempted)
		return false;
	m_initAttempted = true;

	// Zero-stutter fast path for secondary viewports (TargetSVP): share all 49 compiled shaders,
	// pipeline states, 32x32x64 STBN blue noise, and 64x64x64 3D cloud noise from TargetMain instead
	// of re-compiling HLSL and regenerating 3D noise on the CPU mid-ADS.
	if (RImplementation.TargetMain && RImplementation.TargetMain->m_native_gfx &&
		RImplementation.TargetMain->m_native_gfx != this &&
		RImplementation.TargetMain->m_native_gfx->m_shadersReady)
	{
		return ShareImmutableFrom(RImplementation.TargetMain->m_native_gfx);
	}

	D3D_SHADER_MACRO msaaMacros[] = { { "USE_MSAA", "1" }, { nullptr, nullptr } };

	auto loadCS = [](LPCSTR fn, const D3D_SHADER_MACRO* defs, ID3D11ComputeShader** outCS) -> bool
	{
		ID3DBlob* blob = nullptr;
		if (!CompileNativeShader(fn, "cs_5_0", defs, &blob))
			return false;
		HRESULT hr = HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outCS);
		_RELEASE(blob);
		return SUCCEEDED(hr);
	};

	if (!loadCS("native_hiz_build.cs", nullptr, &m_csHiZBuild) ||
		!loadCS("native_hiz_build.cs", msaaMacros, &m_csHiZBuildMsaa) ||
		!loadCS("native_hiz_reduce.cs", nullptr, &m_csHiZReduce) ||
		!loadCS("native_gtao.cs", nullptr, &m_csGtao) ||
		!loadCS("native_gtao.cs", msaaMacros, &m_csGtaoMsaa) ||
		!loadCS("native_gtao_denoise.cs", nullptr, &m_csGtaoDenoise) ||
		!loadCS("native_gtao_denoise.cs", msaaMacros, &m_csGtaoDenoiseMsaa) ||
		!loadCS("native_contact_shadows.cs", nullptr, &m_csContact) ||
		!loadCS("native_contact_shadows.cs", msaaMacros, &m_csContactMsaa) ||
		!loadCS("native_contact_shadows_denoise.cs", nullptr, &m_csContactDenoise) ||
		!loadCS("native_contact_shadows_denoise.cs", msaaMacros, &m_csContactDenoiseMsaa) ||
		!loadCS("native_ssgi.cs", nullptr, &m_csSsgi) ||
		!loadCS("native_ssgi.cs", msaaMacros, &m_csSsgiMsaa) ||
		!loadCS("native_ssgi_temporal.cs", nullptr, &m_csSsgiTemporal) ||
		!loadCS("native_ssgi_temporal.cs", msaaMacros, &m_csSsgiTemporalMsaa) ||
		!loadCS("native_ssgi_atrous.cs", nullptr, &m_csSsgiAtrous) ||
		!loadCS("native_ssgi_atrous.cs", msaaMacros, &m_csSsgiAtrousMsaa) ||
		!loadCS("native_ssr_trace.cs", nullptr, &m_csSsrTrace) ||
		!loadCS("native_ssr_trace.cs", msaaMacros, &m_csSsrTraceMsaa) ||
		!loadCS("native_ssr_resolve.cs", nullptr, &m_csSsrResolve) ||
		!loadCS("native_ssr_resolve.cs", msaaMacros, &m_csSsrResolveMsaa) ||
		!loadCS("native_wetness.cs", nullptr, &m_csWetness) ||
		!loadCS("native_wetness.cs", msaaMacros, &m_csWetnessMsaa) ||
		!loadCS("native_taa.cs", nullptr, &m_csTaa) ||
		!loadCS("native_taa.cs", msaaMacros, &m_csTaaMsaa) ||
		!loadCS("native_mv_prepare.cs", nullptr, &m_csMvPrepare) ||
		!loadCS("native_mv_prepare.cs", msaaMacros, &m_csMvPrepareMsaa) ||
		!loadCS("native_bloom_down.cs", nullptr, &m_csBloomDown) ||
		!loadCS("native_bloom_up.cs", nullptr, &m_csBloomUp) ||
		!loadCS("native_cloud_noise.cs", nullptr, &m_csCloudNoise) ||
		!loadCS("native_clouds.cs", nullptr, &m_csClouds) ||
		!loadCS("native_clouds_temporal.cs", nullptr, &m_csCloudsTemporal) ||
		!loadCS("native_cloud_shadow.cs", nullptr, &m_csCloudShadow) ||
		!loadCS("native_histogram_build.cs", nullptr, &m_csHistBuild) ||
		!loadCS("native_histogram_adapt.cs", nullptr, &m_csHistAdapt) ||
		!loadCS("native_water_waves.cs", nullptr, &m_csWaterWaves))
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

		if (!CompileNativeShader("native_water.vs", "vs_5_0", nullptr, &m_vsWaterBlob) ||
			FAILED(HW.pDevice->CreateVertexShader(m_vsWaterBlob->GetBufferPointer(), m_vsWaterBlob->GetBufferSize(), nullptr, &m_vsWater)))
		{
			Destroy();
			m_initAttempted = true;
			return false;
		}

		D3D_SHADER_MACRO waterPosMacros[] = { { "WATER_POS_ONLY", "1" }, { nullptr, nullptr } };
		if (!CompileNativeShader("native_water.vs", "vs_5_0", waterPosMacros, &m_vsWaterPosOnlyBlob) ||
			FAILED(HW.pDevice->CreateVertexShader(m_vsWaterPosOnlyBlob->GetBufferPointer(), m_vsWaterPosOnlyBlob->GetBufferSize(), nullptr, &m_vsWaterPosOnly)))
		{
			Destroy();
			m_initAttempted = true;
			return false;
		}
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

	if (!loadPS("native_apply.ps", nullptr, &m_psApply) ||
		!loadPS("native_apply.ps", msaaMacros, &m_psApplyMsaa) ||
		!loadPS("native_ssgi_apply.ps", nullptr, &m_psSsgiApply) ||
		!loadPS("native_ssgi_apply.ps", msaaMacros, &m_psSsgiApplyMsaa) ||
		!loadPS("native_ssr_apply.ps", nullptr, &m_psSsrApply) ||
		!loadPS("native_wetness_apply.ps", nullptr, &m_psWetnessApply) ||
		!loadPS("native_rain_storm.ps", nullptr, &m_psRainStorm) ||
		!loadPS("native_rain_storm.ps", msaaMacros, &m_psRainStormMsaa) ||
		!loadPS("native_rcas_apply.ps", nullptr, &m_psRcasApply) ||
		!loadPS("native_rcas_apply.ps", msaaMacros, &m_psRcasApplyMsaa) ||
		!loadPS("native_pos_heat_upscale.ps", nullptr, &m_psPosHeatUpscale) ||
		!loadPS("native_pos_heat_upscale.ps", msaaMacros, &m_psPosHeatUpscaleMsaa) ||
		!loadPS("native_bloom_export.ps", nullptr, &m_psBloomExport) ||
		!loadPS("native_sky_apply.ps", nullptr, &m_psSkyApply) ||
		!loadPS("native_sky_apply.ps", msaaMacros, &m_psSkyApplyMsaa) ||
		!loadPS("native_cloud_shadow_apply.ps", nullptr, &m_psCloudShadowApply) ||
		!loadPS("native_cloud_shadow_apply.ps", msaaMacros, &m_psCloudShadowApplyMsaa) ||
		!loadPS("native_exposure_export.ps", nullptr, &m_psExposureExport) ||
		!loadPS("native_agx_apply.ps", nullptr, &m_psAgxApply) ||
		!loadPS("native_water.ps", nullptr, &m_psWater) ||
		!loadPS("native_water.ps", msaaMacros, &m_psWaterMsaa))
	{
		Destroy();
		m_initAttempted = true;
		return false;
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

		D3D11_SAMPLER_DESC cmp{};
		cmp.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
		cmp.AddressU = cmp.AddressV = cmp.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
		cmp.BorderColor[0] = cmp.BorderColor[1] = cmp.BorderColor[2] = cmp.BorderColor[3] = 1.0f;
		cmp.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
		cmp.MaxLOD = D3D11_FLOAT32_MAX;
		HW.pDevice->CreateSamplerState(&cmp, &m_smpShadowCmp);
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

		// Premultiplied-transmittance blend: Out = SrcRGB + DstRGB * SrcAlpha
		D3D11_BLEND_DESC bpt{};
		bpt.RenderTarget[0].BlendEnable = TRUE;
		bpt.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
		bpt.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
		bpt.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		bpt.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
		bpt.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
		bpt.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		bpt.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		HW.pDevice->CreateBlendState(&bpt, &m_blendPremulTrans);

		// MRT G-Buffer wetness apply: RT0 (rt_Position) writes ONLY R|G normal, preserving Z depth & W hemi/mtl; RT1 (rt_Color) writes RGBA
		D3D11_BLEND_DESC bwet{};
		bwet.IndependentBlendEnable = TRUE;
		bwet.RenderTarget[0].BlendEnable = FALSE;
		bwet.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
		bwet.RenderTarget[1].BlendEnable = FALSE;
		bwet.RenderTarget[1].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		HW.pDevice->CreateBlendState(&bwet, &m_blendWetApply);

		D3D11_DEPTH_STENCIL_DESC dsd{};
		dsd.DepthEnable = FALSE;
		dsd.StencilEnable = FALSE;
		HW.pDevice->CreateDepthStencilState(&dsd, &m_dsDisabled);

		D3D11_DEPTH_STENCIL_DESC dsro{};
		dsro.DepthEnable = TRUE;
		dsro.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		dsro.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		dsro.StencilEnable = FALSE;
		HW.pDevice->CreateDepthStencilState(&dsro, &m_dsDepthReadOnly);

		D3D11_RASTERIZER_DESC rsd{};
		rsd.FillMode = D3D11_FILL_SOLID;
		rsd.CullMode = D3D11_CULL_NONE;
		rsd.DepthClipEnable = FALSE;
		HW.pDevice->CreateRasterizerState(&rsd, &m_rsNoCull);

		D3D11_RASTERIZER_DESC rsw{};
		rsw.FillMode = D3D11_FILL_SOLID;
		rsw.CullMode = D3D11_CULL_NONE;
		rsw.DepthClipEnable = TRUE;
		HW.pDevice->CreateRasterizerState(&rsw, &m_rsWater);
	}

	if (!EnsureSTBN() || !EnsureCloudResources() || !EnsureExposureResources() || !EnsureWaterResources())
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	m_shadersReady = true;
	Msg("* [NATIVE_GFX] Native DX11 Compute Graphics (Hi-Z + STBN + XeGTAO + Contact Shadows + Hi-Z SSGI + GGX SSR + Wetness/Puddles + Volumetric Rain + PBR Water + TAA/RCAS + Karis Bloom + Physical Sky & 3D Clouds + 256-Bin Exposure + AgX) initialized.");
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

	// XeGTAO + Bent Normal buffers
	if (!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_gtaoRawTex, &m_gtaoRawSrv, &m_gtaoRawUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_gtaoResolvedTex[0], &m_gtaoResolvedSrv[0], &m_gtaoResolvedUav[0]) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_gtaoResolvedTex[1], &m_gtaoResolvedSrv[1], &m_gtaoResolvedUav[1]))
	{
		ReleaseSizeResources();
		return false;
	}

	// Contact Shadows buffers
	if (!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R8_UNORM, &m_contactRawTex, &m_contactRawSrv, &m_contactRawUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R8_UNORM, &m_contactResolvedTex, &m_contactResolvedSrv, &m_contactResolvedUav))
	{
		ReleaseSizeResources();
		return false;
	}

	// Half-Res Hi-Z SSGI buffers
	const u32 halfW = (width + 1u) / 2u;
	const u32 halfH = (height + 1u) / 2u;
	if (!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssgiRawTex, &m_ssgiRawSrv, &m_ssgiRawUav) ||
		!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssgiPingTex, &m_ssgiPingSrv, &m_ssgiPingUav) ||
		!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssgiResolvedTex[0], &m_ssgiResolvedSrv[0], &m_ssgiResolvedUav[0]) ||
		!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_ssgiResolvedTex[1], &m_ssgiResolvedSrv[1], &m_ssgiResolvedUav[1]))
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

	// Native PBR Wetness & Puddles G-Buffer scratch outputs
	if (!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R16G16_FLOAT, &m_wetNormTex, &m_wetNormSrv, &m_wetNormUav) ||
		!CreateTex2DUavSrv(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, &m_wetColorTex, &m_wetColorSrv, &m_wetColorUav))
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

	// Half-Res 3D Volumetric Clouds buffers (checkerboard raw + double-buffered temporal history)
	if (!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_cloudRawTex, &m_cloudRawSrv, &m_cloudRawUav) ||
		!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_cloudResolvedTex[0], &m_cloudResolvedSrv[0], &m_cloudResolvedUav[0]) ||
		!CreateTex2DUavSrv(halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, &m_cloudResolvedTex[1], &m_cloudResolvedSrv[1], &m_cloudResolvedUav[1]))
	{
		ReleaseSizeResources();
		return false;
	}

	const FLOAT neutralGtao[4] = { 0.5f, 0.5f, 1.0f, 1.0f };
	const FLOAT neutralShadow[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	const FLOAT neutralCloud[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	const FLOAT zero4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	HW.pContext->ClearUnorderedAccessViewFloat(m_gtaoRawUav, neutralGtao);
	HW.pContext->ClearUnorderedAccessViewFloat(m_gtaoResolvedUav[0], neutralGtao);
	HW.pContext->ClearUnorderedAccessViewFloat(m_gtaoResolvedUav[1], neutralGtao);
	HW.pContext->ClearUnorderedAccessViewFloat(m_contactRawUav, neutralShadow);
	HW.pContext->ClearUnorderedAccessViewFloat(m_contactResolvedUav, neutralShadow);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssgiRawUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssgiPingUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssgiResolvedUav[0], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssgiResolvedUav[1], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrRawUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrMetaUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrResolvedUav[0], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_ssrResolvedUav[1], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_wetNormUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_wetColorUav, zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_taaHistoryUav[0], zero4);
	HW.pContext->ClearUnorderedAccessViewFloat(m_taaHistoryUav[1], zero4);
	for (u32 m = 0; m < BLOOM_MIPS; ++m)
	{
		if (m_bloomDownUav[m])
			HW.pContext->ClearUnorderedAccessViewFloat(m_bloomDownUav[m], zero4);
		if (m < BLOOM_MIPS - 1 && m_bloomUpUav[m])
			HW.pContext->ClearUnorderedAccessViewFloat(m_bloomUpUav[m], zero4);
	}
	HW.pContext->ClearUnorderedAccessViewFloat(m_cloudRawUav, neutralCloud);
	HW.pContext->ClearUnorderedAccessViewFloat(m_cloudResolvedUav[0], neutralCloud);
	HW.pContext->ClearUnorderedAccessViewFloat(m_cloudResolvedUav[1], neutralCloud);

	m_width = width;
	m_height = height;
	m_halfWidth = halfW;
	m_halfHeight = halfH;
	m_hizMipCount = mips;
	m_historyValid = false;
	m_ssgiHistoryValid = false;
	m_ssrHistoryValid = false;
	m_taaHistoryValid = false;
	m_cloudHistoryValid = false;
	Msg("* [NATIVE_GFX] Allocated Hi-Z (%ux%u, %u mips), XeGTAO, Contact Shadows, SSGI (%ux%u), GGX SSR, Wetness/Puddles, TAA+RCAS, 6-Mip Karis Bloom, and 3D Volumetric Clouds.",
		width, height, mips, halfW, halfH);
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

void CNativeGraphics::BuildHiZPyramid(ID3D11ShaderResourceView* posSrv, u32 width, u32 height, bool msaa, bool isSVP)
{
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_ssgiBuiltThisFrame = false;
	m_ssrBuiltThisFrame = false;
	m_wetnessBuiltThisFrame = false;
	m_cloudsBuiltThisFrame = false;
	m_cloudShadowBuiltThisFrame = false;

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
	if (m_historyValid && m_prevCamPos.distance_to_sqr(RV.vCameraPosition) > 625.0f)
	{
		m_historyValid = false;
		m_ssgiHistoryValid = false;
		m_ssrHistoryValid = false;
		m_taaHistoryValid = false;
		m_cloudHistoryValid = false;
	}
	m_prevCamPos = RV.vCameraPosition;

	Fmatrix viewProj;
	viewProj.mul(RV.mProject, RV.mView);

	m_cbData.mView = RV.mView;
	m_cbData.mInvView = RV.mInvView;
	m_cbData.mProj = RV.mProject;
	m_cbData.mPrevViewProj = m_historyValid ? m_prevViewProj : viewProj;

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

	// Pass 1: Extract Mip 0 + LDS downsample Mips 1..4 in one dispatch
	{
		ID3D11UnorderedAccessView* uavs[5] = {
			m_hizMipUavs[0],
			m_hizMipUavs[1],
			m_hizMipUavs[2],
			m_hizMipUavs[3],
			m_hizMipUavs[4]
		};
		HW.pContext->CSSetShader(msaa ? m_csHiZBuildMsaa : m_csHiZBuild, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 1, &posSrv);
		HW.pContext->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
		HW.pContext->Dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: Finish remaining tiny tail mips (5..N-1) down to 1x1
	if (m_hizMipCount > 5)
	{
		HW.pContext->CSSetShader(m_csHiZReduce, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);

		for (u32 m = 5; m < m_hizMipCount; ++m)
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

	m_prevViewProj = viewProj;
	m_frameCounter++;
	m_hizBuiltThisFrame = true;
}

void CNativeGraphics::DispatchContactShadows(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
	bool sunEnabled, bool msaa, bool isSVP)
{
	m_contactBuiltThisFrame = false;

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

	static const float kStepsByQuality[3] = { 8.0f, 12.0f, 18.0f };
	const int q = clampr(ps_r4_native_contact_shadows_quality, 0, 2);
	const float userLen = clampr(ps_r4_native_contact_shadows_len, 0.2f, 3.0f);
	const float compatLen = (ps_ssfx_sss.x > 0.05f) ? clampr(ps_ssfx_sss.x, 0.35f, 2.5f) : 1.0f;

	m_cbData.vSunDirView.set(sunDirView.x, sunDirView.y, sunDirView.z, sunActive);
	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vContactParams.set(userLen * compatLen, kStepsByQuality[q], 0.055f, 0.18f * userLen);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 0.92f);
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
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: 3x3 depth+normal edge-preserving bilateral denoise
	{
		ID3D11ShaderResourceView* srvs[2] = { m_contactRawSrv, posSrv };
		HW.pContext->CSSetShader(msaa ? m_csContactDenoiseMsaa : m_csContactDenoise, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 2, srvs);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_contactResolvedUav, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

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
	const float temporal = (m_historyValid && !isSVP) ? 0.68f : 0.0f;

	m_cbData.vGtaoParams.set(radius, intensity, kSlices[q], kSteps[q]);
	m_cbData.vGtaoExtra.set(maxDist, hudInt > 0.01f ? hudInt : 0.85f, temporal, float(m_frameCounter & 63u));
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	const u32 gx = (m_width + 7u) / 8u;
	const u32 gy = (m_height + 7u) / 8u;

	// Pass 1: Intel XeGTAO horizon integration + Bent Normals
	{
		ID3D11ShaderResourceView* srvs[4] = { m_hizSrv, posSrv, m_stbnSrv, motionVecSrv };
		HW.pContext->CSSetShader(msaa ? m_csGtaoMsaa : m_csGtao, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpPointClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_gtaoRawUav, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: 3x3 depth+normal bilateral denoise + neighborhood-clamped temporal stabilization
	const u32 prevIdx = m_gtaoCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	{
		ID3D11ShaderResourceView* srvs[3] = { m_gtaoRawSrv, posSrv, m_gtaoResolvedSrv[prevIdx] };
		HW.pContext->CSSetShader(msaa ? m_csGtaoDenoiseMsaa : m_csGtaoDenoise, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 3, srvs);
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

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);

	ID3D11BlendState* oldBlend = nullptr;
	FLOAT oldBlendFactor[4]{};
	UINT oldSampleMask = 0xFFFFFFFFu;
	HW.pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

	ID3D11DepthStencilState* oldDs = nullptr;
	UINT oldStencilRef = 0;
	HW.pContext->OMGetDepthStencilState(&oldDs, &oldStencilRef);

	ID3D11RasterizerState* oldRs = nullptr;
	HW.pContext->RSGetState(&oldRs);

	D3D11_VIEWPORT oldVp{};
	UINT numVp = 1;
	HW.pContext->RSGetViewports(&numVp, &oldVp);

	ID3D11VertexShader* oldVs = nullptr;
	ID3D11PixelShader* oldPs = nullptr;
	ID3D11GeometryShader* oldGs = nullptr;
	ID3D11HullShader* oldHs = nullptr;
	ID3D11DomainShader* oldDsShader = nullptr;
	ID3D11InputLayout* oldIl = nullptr;
	D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	HW.pContext->VSGetShader(&oldVs, nullptr, nullptr);
	HW.pContext->PSGetShader(&oldPs, nullptr, nullptr);
	HW.pContext->GSGetShader(&oldGs, nullptr, nullptr);
	HW.pContext->HSGetShader(&oldHs, nullptr, nullptr);
	HW.pContext->DSGetShader(&oldDsShader, nullptr, nullptr);
	HW.pContext->IAGetInputLayout(&oldIl);
	HW.pContext->IAGetPrimitiveTopology(&oldTopo);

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
	if (mode == 4)
		activePs = (msaa ? m_psSsgiApplyMsaa : m_psSsgiApply);
	else if (mode == 5)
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

	ID3D11ShaderResourceView* nullSrvs[4] = { nullptr, nullptr, nullptr, nullptr };
	HW.pContext->PSSetShaderResources(0, 4, nullSrvs);

	// Restore exact DX11 state and invalidate RCache wrappers
	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	HW.pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
	HW.pContext->OMSetDepthStencilState(oldDs, oldStencilRef);
	HW.pContext->RSSetState(oldRs);
	if (numVp > 0)
		HW.pContext->RSSetViewports(1, &oldVp);
	HW.pContext->VSSetShader(oldVs, nullptr, 0);
	HW.pContext->PSSetShader(oldPs, nullptr, 0);
	HW.pContext->GSSetShader(oldGs, nullptr, 0);
	HW.pContext->HSSetShader(oldHs, nullptr, 0);
	HW.pContext->DSSetShader(oldDsShader, nullptr, 0);
	HW.pContext->IASetInputLayout(oldIl);
	HW.pContext->IASetPrimitiveTopology(oldTopo);

	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);
	_RELEASE(oldBlend);
	_RELEASE(oldDs);
	_RELEASE(oldRs);
	_RELEASE(oldVs);
	_RELEASE(oldPs);
	_RELEASE(oldGs);
	_RELEASE(oldHs);
	_RELEASE(oldDsShader);
	_RELEASE(oldIl);

	RCache.Invalidate(false);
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
	DrawFullscreenApply(dstRtv, m_contactResolvedSrv, nullptr, nullptr, nullptr, width, height, 2, 0, false);
}

void CNativeGraphics::ApplyContactShadowsToAccumulator(ID3D11RenderTargetView* accumRtv, u32 width, u32 height)
{
	if (!m_contactBuiltThisFrame || !accumRtv)
		return;
	PIX_EVENT(NATIVE_CONTACT_APPLY);
	DrawFullscreenApply(accumRtv, m_contactResolvedSrv, nullptr, nullptr, nullptr, width, height, 3, 1, false);
}

void CNativeGraphics::DispatchSSGI(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* accumSrv,
	ID3D11ShaderResourceView* diffuseSrv, ID3D11ShaderResourceView* motionVecSrv,
	bool msaa, bool isSVP)
{
	m_ssgiBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_ssgi || !m_hizBuiltThisFrame || !posSrv || !accumSrv || !diffuseSrv)
		return;

	PIX_EVENT(NATIVE_HIZ_SSGI);

	static const float kRays[3]  = { 1.0f, 2.0f, 3.0f };
	static const float kSteps[3] = { 8.0f, 8.0f, 10.0f };
	const int q = isSVP ? 0 : clampr(ps_r4_native_ssgi_quality, 0, 2);
	const float computeScale = CNativeUpscalerManager::Instance().GetComputeScaleBudget(ps_r4_upscaler, ps_r4_upscaler_quality);
	const float scaledRays = _max(1.0f, floorf(kRays[q] * computeScale + 0.5f));
	const float scaledSteps = _max(5.0f, floorf(kSteps[q] * computeScale + 0.5f));

	const float intensity = clampr(ps_r4_native_ssgi_intensity, 0.0f, 3.0f);
	const float radius = clampr(ps_r4_native_ssgi_radius, 2.0f, 20.0f);
	const float maxDist = (ps_ssfx_il_setup1.x > 10.0f) ? clampr(ps_ssfx_il_setup1.x, 40.0f, 250.0f) : 140.0f;
	const float hudInt = clampr(ps_ssfx_il_setup1.y, 0.0f, 1.5f);
	const float temporal = (m_ssgiHistoryValid && !isSVP) ? 0.88f : 0.0f;

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsgiParams.set(float(m_halfWidth), float(m_halfHeight),
		1.0f / float(m_halfWidth), 1.0f / float(m_halfHeight));
	m_cbData.vSsgiConfig.set(intensity, radius, scaledRays, scaledSteps);
	m_cbData.vSsgiExtra.set(maxDist, hudInt > 0.01f ? hudInt : 0.85f, 1.0f, temporal);
	m_cbData.vMisc.set(float(m_hizMipCount), isSVP ? 1.0f : 0.0f, 0.0f, 1.0f);
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	const u32 gx = (m_halfWidth + 7u) / 8u;
	const u32 gy = (m_halfHeight + 7u) / 8u;
	const u32 prevIdx = m_ssgiCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Half-res cosine-weighted Hi-Z SSGI raymarch + 2nd-bounce feedback
	{
		ID3D11ShaderResourceView* srvs[7] = {
			m_hizSrv,
			posSrv,
			accumSrv,
			m_stbnSrv,
			m_ssgiResolvedSrv[prevIdx],
			diffuseSrv,
			motionVecSrv
		};
		ID3D11SamplerState* smps[2] = { m_smpPointClamp, m_smpLinearClamp };
		HW.pContext->CSSetShader(msaa ? m_csSsgiMsaa : m_csSsgi, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 7, srvs);
		HW.pContext->CSSetSamplers(0, 2, smps);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_ssgiRawUav, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: SVGF-lite variance-clamped temporal accumulation -> m_ssgiResolvedTex[curIdx]
	{
		ID3D11ShaderResourceView* srvs[3] = { m_ssgiRawSrv, posSrv, m_ssgiResolvedSrv[prevIdx] };
		HW.pContext->CSSetShader(msaa ? m_csSsgiTemporalMsaa : m_csSsgiTemporal, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 3, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_ssgiResolvedUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 3: Edge-preserving A-Trous wavelet filter (step 1: resolved[cur] -> ping)
	{
		m_cbData.vSsgiExtra.z = 1.0f;
		UploadFrameCB();
		ID3D11ShaderResourceView* srvs[2] = { m_ssgiResolvedSrv[curIdx], posSrv };
		HW.pContext->CSSetShader(msaa ? m_csSsgiAtrousMsaa : m_csSsgiAtrous, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 2, srvs);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_ssgiPingUav, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 4: Edge-preserving A-Trous wavelet filter (step 2: ping -> resolved[cur])
	{
		m_cbData.vSsgiExtra.z = 2.0f;
		UploadFrameCB();
		ID3D11ShaderResourceView* srvs[2] = { m_ssgiPingSrv, posSrv };
		HW.pContext->CSSetShader(msaa ? m_csSsgiAtrousMsaa : m_csSsgiAtrous, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 2, srvs);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_ssgiResolvedUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_ssgiCurrentIdx = curIdx;
	m_ssgiHistoryValid = true;
	m_ssgiBuiltThisFrame = true;
}

void CNativeGraphics::ApplySSGIToAccumulator(ID3D11RenderTargetView* accumRtv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* diffuseSrv, u32 width, u32 height, bool msaa)
{
	if (!m_ssgiBuiltThisFrame || !accumRtv || !posSrv || !diffuseSrv)
		return;
	PIX_EVENT(NATIVE_SSGI_APPLY);
	DrawFullscreenApply(accumRtv, m_ssgiResolvedSrv[m_ssgiCurrentIdx], posSrv, diffuseSrv,
		m_gtaoResolvedSrv[m_gtaoCurrentIdx], width, height, 4, 2, msaa);
}

void CNativeGraphics::DispatchSSR(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
	ID3D11ShaderResourceView* sceneSrv, ID3D11ShaderResourceView* motionVecSrv,
	ID3D11ShaderResourceView* env0Srv, ID3D11ShaderResourceView* env1Srv,
	ID3D11ShaderResourceView* tonemapSrv, bool msaa, bool isSVP)
{
	m_ssrBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_ssr || !m_hizBuiltThisFrame || !posSrv || !diffuseSrv || !sceneSrv)
		return;

	PIX_EVENT(NATIVE_GGX_SSR);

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
	const float computeScale = CNativeUpscalerManager::Instance().GetComputeScaleBudget(ps_r4_upscaler, ps_r4_upscaler_quality);
	const float scaledSteps = _max(8.0f, floorf(kSteps[q] * computeScale + 0.5f));

	const float userInt = clampr(ps_r4_native_ssr_intensity, 0.0f, 2.0f);
	const float worldInt = (ps_ssfx_ssr_2.x > 0.05f ? clampr(ps_ssfx_ssr_2.x, 0.2f, 2.5f) : 1.0f) * userInt;
	const float skyInt = (ps_ssfx_ssr_2.y > 0.05f ? clampr(ps_ssfx_ssr_2.y, 0.2f, 2.5f) : 1.0f) * userInt;
	const float wpnInt = (ps_ssfx_ssr_2.z > 0.01f ? clampr(ps_ssfx_ssr_2.z, 0.0f, 1.5f) : 0.7f) * userInt;
	// Keep weapon SSR blend subtle so direct fire/sun specular highlights on gun metal are never overwritten
	const float maxWpn = (ps_ssfx_ssr_2.w > 0.001f ? clampr(ps_ssfx_ssr_2.w * 0.22f, 0.02f, 0.22f) : 0.04f) * clampr(userInt, 0.0f, 1.25f);

	const float maxRough = clampr(ps_r4_native_ssr_max_roughness, 0.1f, 0.95f);
	const float temporal = (m_ssrHistoryValid && !isSVP) ? 0.82f : 0.0f;
	const bool underground = (ps_ssfx_is_underground != 0);

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrParams.set(worldInt, skyInt, wpnInt, maxWpn);
	m_cbData.vSsrConfig.set(scaledSteps, maxRough, temporal, envWeight);
	m_cbData.vSsrEnv.set(hemiCol.x * 1.05f, hemiCol.y * 1.05f, hemiCol.z * 1.05f, rainDens);
	m_cbData.vSsrFog.set(fogNear, 1.0f / _max(fogFar - fogNear, 1.0f), 140.0f, underground ? 1.0f : 0.0f);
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

	// Pass 1: Tile-early-out Stochastic GGX VNDF + Hierarchical Hi-Z Raymarch + Binary Refinement
	{
		ID3D11ShaderResourceView* srvs[9] = {
			m_hizSrv,
			posSrv,
			diffuseSrv,
			sceneSrv,
			m_stbnSrv,
			motionVecSrv,
			env0Srv,
			env1Srv,
			tonemapSrv
		};
		ID3D11SamplerState* smps[2] = { m_smpPointClamp, m_smpLinearClamp };
		ID3D11UnorderedAccessView* uavs[2] = { m_ssrRawUav, m_ssrMetaUav };

		HW.pContext->CSSetShader(msaa ? m_csSsrTraceMsaa : m_csSsrTrace, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 9, srvs);
		HW.pContext->CSSetSamplers(0, 2, smps);
		HW.pContext->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: Roughness-adaptive 3x3 spatial reuse + reflection-parallax temporal resolve
	{
		ID3D11ShaderResourceView* srvs[4] = {
			m_ssrRawSrv,
			m_ssrMetaSrv,
			posSrv,
			m_ssrResolvedSrv[prevIdx]
		};
		HW.pContext->CSSetShader(msaa ? m_csSsrResolveMsaa : m_csSsrResolve, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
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

ID3D11DepthStencilView* CNativeGraphics::EnsureRainOcclusionTarget()
{
	if (m_rainOccDsv)
		return m_rainOccDsv;
	if (!HW.pDevice)
		return nullptr;

	D3D11_TEXTURE2D_DESC td{};
	td.Width = RAIN_OCC_RES;
	td.Height = RAIN_OCC_RES;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R32_TYPELESS;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

	if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_rainOccTex)))
		return nullptr;

	D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
	dsvd.Format = DXGI_FORMAT_D32_FLOAT;
	dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
	if (FAILED(HW.pDevice->CreateDepthStencilView(m_rainOccTex, &dsvd, &m_rainOccDsv)))
	{
		_RELEASE(m_rainOccTex);
		return nullptr;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
	srvd.Format = DXGI_FORMAT_R32_FLOAT;
	srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	srvd.Texture2D.MostDetailedMip = 0;
	srvd.Texture2D.MipLevels = 1;
	if (FAILED(HW.pDevice->CreateShaderResourceView(m_rainOccTex, &srvd, &m_rainOccSrv)))
	{
		_RELEASE(m_rainOccDsv);
		_RELEASE(m_rainOccTex);
		return nullptr;
	}

	return m_rainOccDsv;
}

void CNativeGraphics::SetRainOcclusionState(const Fmatrix& viewProj, bool valid)
{
	m_rainOccViewProj = viewProj;
	m_rainOccValid = valid;
}

void CNativeGraphics::DispatchAndApplyWetness(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* diffuseSrv,
	ID3D11ShaderResourceView* motionVecSrv, ID3D11RenderTargetView* posRtv, ID3D11RenderTargetView* diffuseRtv,
	ID3D11ShaderResourceView* rainOccSrv, const Fmatrix& rainOccVp, bool rainOccValid,
	u32 width, u32 height, bool msaa, bool isSVP)
{
	m_wetnessBuiltThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_wetness || !m_hizBuiltThisFrame ||
		!posSrv || !diffuseSrv || !posRtv || !diffuseRtv || !m_csWetness || !m_psWetnessApply)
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

	PIX_EVENT(NATIVE_WETNESS_PUDDLES);

	const float windAngle = -windDir;
	const float windX = _sin(windAngle);
	const float windZ = _cos(windAngle);
	const float windNorm = clampr(windVel * 0.001f, 0.0f, 1.0f);
	const float timeSec = Device.m_rt_view.fTimeGlobal;

	m_cbData.mRainOccViewProj = rainOccVp;
	m_cbData.vSsrFog.w = underground ? 1.0f : 0.0f;
	m_cbData.vWetParams.set(effectiveWet, clampr(rainDens, 0.0f, 1.0f), clampr(ps_r4_native_puddle_amount, 0.0f, 2.0f), timeSec);
	m_cbData.vRainWind.set(windX, windZ, windNorm, (rainOccValid && rainOccSrv != nullptr) ? 1.0f : 0.0f);
	UploadFrameCB();

	// Save OM targets and unbind before reading rt_Position / rt_Color as SRVs
	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	// Pass 1: Compute PBR porosity darkening, dynamic puddles, ripples, and wall rain streaks
	{
		const u32 gx = (m_width + 7u) / 8u;
		const u32 gy = (m_height + 7u) / 8u;
		ID3D11ShaderResourceView* srvs[4] = { posSrv, diffuseSrv, motionVecSrv, rainOccSrv };
		ID3D11UnorderedAccessView* uavs[2] = { m_wetNormUav, m_wetColorUav };

		HW.pContext->CSSetShader(msaa ? m_csWetnessMsaa : m_csWetness, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 4, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpShadowCmp);
		HW.pContext->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: 1-draw MRT fullscreen write back into rt_Position (.xy write-masked!) and rt_Color (RGBA)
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

		ID3D11RenderTargetView* mrt[2] = { posRtv, diffuseRtv };
		HW.pContext->OMSetRenderTargets(2, mrt, nullptr);

		D3D11_VIEWPORT vp{};
		vp.TopLeftX = 0.0f;
		vp.TopLeftY = 0.0f;
		vp.Width = float(width);
		vp.Height = float(height);
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;
		HW.pContext->RSSetViewports(1, &vp);

		const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
		HW.pContext->OMSetBlendState(m_blendWetApply, bf, 0xFFFFFFFF);
		HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
		HW.pContext->RSSetState(m_rsNoCull);

		HW.pContext->IASetInputLayout(nullptr);
		HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
		HW.pContext->GSSetShader(nullptr, nullptr, 0);
		HW.pContext->PSSetShader(m_psWetnessApply, nullptr, 0);

		ID3D11ShaderResourceView* psSrvs[2] = { m_wetNormSrv, m_wetColorSrv };
		HW.pContext->PSSetShaderResources(0, 2, psSrvs);
		HW.pContext->Draw(3, 0);

		ID3D11ShaderResourceView* nullSrvs[2]{};
		HW.pContext->PSSetShaderResources(0, 2, nullSrvs);
		RCache.InvalidatePSResources(2);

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

	m_wetnessBuiltThisFrame = true;
}

bool CNativeGraphics::RenderStormRain(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* rainOccSrv, const Fmatrix& rainOccVp, bool rainOccValid,
	u32 width, u32 height, bool msaa, bool isSVP)
{
	if (!ps_r4_native_graphics || !ps_r4_native_rain || !m_hizBuiltThisFrame ||
		!sceneRtv || !posSrv || !m_psRainStorm)
		return false;

	const auto& RE = Device.m_rt_env;
	float rainDens = 0.0f;
	float windDir = 0.0f;
	float windVel = 0.0f;
	Fvector3 hemiCol = { 0.35f, 0.38f, 0.42f };
	Fvector3 rainCol = { 0.70f, 0.75f, 0.80f };
	Fvector3 fogCol = { 0.40f, 0.43f, 0.47f };
	Fvector3 sunDirW = { 0.0f, -1.0f, 0.0f };
	if (RE.valid)
	{
		rainDens = RE.rain_density;
		windDir = RE.wind_direction;
		windVel = RE.wind_velocity;
		hemiCol.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z);
		rainCol = RE.rain_color;
		fogCol = RE.fog_color;
		sunDirW = RE.sun_dir;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		rainDens = desc.rain_density;
		windDir = desc.wind_direction;
		windVel = desc.wind_velocity;
		hemiCol.set(desc.hemi_color.x, desc.hemi_color.y, desc.hemi_color.z);
		rainCol = desc.rain_color;
		fogCol = desc.fog_color;
		sunDirW = desc.sun_dir;
	}

	const bool underground = (ps_ssfx_is_underground != 0);
	const float rainInt = clampr(ps_r4_native_rain_intensity, 0.0f, 2.0f);
	if (underground || rainDens < 0.015f || rainInt < 0.01f)
		return false;

	PIX_EVENT(NATIVE_VOLUMETRIC_RAIN);

	const float windAngle = -windDir;
	const float windX = _sin(windAngle);
	const float windZ = _cos(windAngle);
	const float windNorm = clampr(windVel * 0.001f, 0.0f, 1.0f);
	const float timeSec = Device.m_rt_view.fTimeGlobal;

	// Physically lit storm rain tint derived strictly from live sky/hemi/fog luminance (never glowing blue-grey at night)
	const float envLum = _max(hemiCol.x + hemiCol.y + hemiCol.z, fogCol.x + fogCol.y + fogCol.z) * 0.3333f;
	const float nightFloor = 0.004f + 0.014f * clampr(envLum * 2.5f, 0.0f, 1.0f);
	Fvector3 litRain;
	litRain.x = clampr((hemiCol.x * 0.65f + fogCol.x * 0.35f) * (0.45f + 0.65f * rainCol.x) + nightFloor, 0.004f, 0.78f);
	litRain.y = clampr((hemiCol.y * 0.65f + fogCol.y * 0.35f) * (0.45f + 0.65f * rainCol.y) + nightFloor * 1.04f, 0.004f, 0.80f);
	litRain.z = clampr((hemiCol.z * 0.65f + fogCol.z * 0.35f) * (0.45f + 0.65f * rainCol.z) + nightFloor * 1.10f, 0.005f, 0.84f);

	Fvector sunDirV;
	Device.m_rt_view.mView.transform_dir(sunDirV, sunDirW);
	if (sunDirV.square_magnitude() > 1e-6f)
		sunDirV.normalize();

	m_cbData.mRainOccViewProj = rainOccVp;
	m_cbData.vSunDirView.set(sunDirV.x, sunDirV.y, sunDirV.z, 1.0f);
	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrFog.w = underground ? 1.0f : 0.0f;
	m_cbData.vWetParams.set(clampr(rainDens, 0.0f, 1.0f), clampr(rainDens, 0.0f, 1.0f), clampr(ps_r4_native_puddle_amount, 0.0f, 2.0f), timeSec);
	m_cbData.vRainWind.set(windX, windZ, windNorm, (rainOccValid && rainOccSrv != nullptr) ? 1.0f : 0.0f);
	m_cbData.vRainColor.set(litRain.x, litRain.y, litRain.z, rainInt * (isSVP ? 0.75f : 1.0f));
	UploadFrameCB();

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
	HW.pContext->OMSetBlendState(m_blendAlpha, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(msaa ? m_psRainStormMsaa : m_psRainStorm, nullptr, 0);

	ID3D11ShaderResourceView* srvs[4] = { m_hizSrv, posSrv, rainOccSrv, m_stbnSrv };
	ID3D11SamplerState* smps[2] = { m_smpPointClamp, m_smpShadowCmp };
	ID3D11Buffer* oldPsCb = nullptr;
	ID3D11SamplerState* oldPsSmps[2]{};
	HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);
	HW.pContext->PSGetSamplers(0, 2, oldPsSmps);
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetShaderResources(0, 4, srvs);
	HW.pContext->PSSetSamplers(0, 2, smps);
	HW.pContext->Draw(3, 0);

	ID3D11ShaderResourceView* nullSrvs[4]{};
	HW.pContext->PSSetShaderResources(0, 4, nullSrvs);
	RCache.InvalidatePSResources(4);
	HW.pContext->PSSetConstantBuffers(0, 1, &oldPsCb);
	HW.pContext->PSSetSamplers(0, 2, oldPsSmps);
	_RELEASE(oldPsCb);
	for (auto* s : oldPsSmps) _RELEASE(s);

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

	return true;
}

void CNativeGraphics::DispatchAndApplyTAA(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* sceneRtv,
	ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* motionVecSrv,
	u32 width, u32 height, bool msaa, bool isSVP, bool seedHistory)
{
	if (!ps_r4_native_graphics || !ps_r4_native_taa || !m_hizBuiltThisFrame ||
		!sceneSrv || !sceneRtv || !posSrv || !m_csTaa || !m_psRcasApply)
		return;

	PIX_EVENT(NATIVE_TAA_RCAS);

	if (seedHistory)
		m_taaHistoryValid = false;

	const u32 prevIdx = m_taaCurrentIdx;
	const u32 curIdx = 1u - prevIdx;
	const float sharp = clampr(ps_r4_native_rcas_sharpness, 0.0f, 1.0f);

	m_cbData.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	m_cbData.vTaaParams.set(m_taaHistoryValid ? 1.0f : 0.0f, sharp, (!isSVP && Device.m_rt_view.pda_3d_active) ? 1.0f : 0.0f, 0.0f);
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

void CNativeGraphics::DispatchAndExportBloom(ID3D11ShaderResourceView* sceneSrv, ID3D11RenderTargetView* bloomDstRtv,
	u32 dstWidth, u32 dstHeight, bool isSVP)
{
	if (!ps_r4_native_graphics || !ps_r4_native_bloom || !m_hizBuiltThisFrame ||
		!sceneSrv || !bloomDstRtv || !m_csBloomDown || !m_csBloomUp || !m_psBloomExport || !m_blendAddRgb)
		return;

	PIX_EVENT(NATIVE_KARIS_BLOOM);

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
		m_cbData.vBloomParams.set(threshold, softKnee, intensity, filterRadius);
		m_cbData.vBloomPass.set(float(srcW), float(srcH), float(dstW), float(dstH));
		UploadFrameCB();

		ID3D11ShaderResourceView* src = (m == 0) ? sceneSrv : m_bloomDownSrv[m - 1];
		HW.pContext->CSSetShader(m_csBloomDown, nullptr, 0);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 1, &src);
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

bool CNativeGraphics::EnsureCloudResources()
{
	if (m_cloudNoiseSrv && m_cloudShadowSrv)
		return true;
	if (!HW.pDevice || !HW.pContext || !m_csCloudNoise)
		return false;

	// 1. Tileable 64x64x64 3D Perlin-Worley cloud shape & erosion volume (generated once on GPU)
	if (!m_cloudNoiseTex)
	{
		D3D11_TEXTURE3D_DESC td{};
		td.Width = CLOUD_NOISE_RES;
		td.Height = CLOUD_NOISE_RES;
		td.Depth = CLOUD_NOISE_RES;
		td.MipLevels = 1;
		td.Format = DXGI_FORMAT_R8G8_UNORM;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(HW.pDevice->CreateTexture3D(&td, nullptr, &m_cloudNoiseTex)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = td.Format;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
		sd.Texture3D.MostDetailedMip = 0;
		sd.Texture3D.MipLevels = 1;
		if (FAILED(HW.pDevice->CreateShaderResourceView(m_cloudNoiseTex, &sd, &m_cloudNoiseSrv)))
			return false;

		D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
		ud.Format = td.Format;
		ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
		ud.Texture3D.MipSlice = 0;
		ud.Texture3D.FirstWSlice = 0;
		ud.Texture3D.WSize = CLOUD_NOISE_RES;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(m_cloudNoiseTex, &ud, &m_cloudNoiseUav)))
			return false;

		ID3D11RenderTargetView* oldRtvs[8]{};
		ID3D11DepthStencilView* oldDsv = nullptr;
		HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
		ID3D11RenderTargetView* nullRtvs[8]{};
		HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

		HW.pContext->CSSetShader(m_csCloudNoise, nullptr, 0);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_cloudNoiseUav, nullptr);
		HW.pContext->Dispatch(CLOUD_NOISE_RES / 4u, CLOUD_NOISE_RES / 4u, CLOUD_NOISE_RES / 4u);
		UnbindComputeSlots();

		HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
		for (auto* rtv : oldRtvs) _RELEASE(rtv);
		_RELEASE(oldDsv);
	}

	// 2. 256x256 world-space moving cloud shadow map (R8_UNORM)
	if (!m_cloudShadowTex)
	{
		if (!CreateTex2DUavSrv(CLOUD_SHADOW_RES, CLOUD_SHADOW_RES, DXGI_FORMAT_R8_UNORM,
			&m_cloudShadowTex, &m_cloudShadowSrv, &m_cloudShadowUav))
			return false;

		const FLOAT one4[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		HW.pContext->ClearUnorderedAccessViewFloat(m_cloudShadowUav, one4);
	}

	return true;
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

	// Direction TOWARD the sun in world space (X-Ray sun_dir points from sun -> ground)
	Fvector3 toSunW = { -envSunDir.x, -envSunDir.y, -envSunDir.z };
	Fvector3 sunCol = envSunCol;
	float sunActive = 0.0f;
	if (RImplementation.Lights.sun_adapted)
	{
		light* sun = (light*)RImplementation.Lights.sun_adapted._get();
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

	// Smoothly advance cloud wind drift once per simulation time step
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
		// Weather mods like Atmospherics leave clouds_color at 0 and encode mood via weather cycles + skyboxes.
		baseCov = weatherCov;
	}
	const float rawCov = clampr(_max(baseCov, 0.20f + rainClamped * 0.72f), 0.12f, 0.95f);
	const float coverage = clampr(rawCov * covMult, 0.02f, 0.98f);
	const float densityScale = 0.85f + rainClamped * 0.65f;

	// r4_native_sky: 0 = Off, 1 = Mod Skybox + Aerial Perspective (preserves Atmospherics cubemaps), 2 = Procedural Sky Blend
	const float skyBlend = (ps_r4_native_sky >= 2) ? clampr(ps_r4_native_sky_blend, 0.0f, 1.0f) : 0.0f;
	const float aerialStrength = (ps_r4_native_sky == 1) ? 1.0f : skyBlend;
	const float cloudsOn = (ps_r4_native_clouds && m_cloudsBuiltThisFrame) ? 1.0f : 0.0f;
	const float cloudTemporal = (m_cloudHistoryValid && !isSVP) ? 0.86f : 0.0f;

	// Snap world-space cloud shadow box center to 8m grid around camera to eliminate shadow crawl
	constexpr float shadowExtent = 1200.0f;
	const float snapX = floorf(RV.vCameraPosition.x / 8.0f) * 8.0f;
	const float snapZ = floorf(RV.vCameraPosition.z / 8.0f) * 8.0f;
	const float sunElevFade = clampr((toSunW.y - 0.06f) / 0.22f, 0.0f, 1.0f);
	const float shadowStrength = (ps_r4_native_clouds && ps_r4_native_cloud_shadows && !underground)
		? (sunActive * sunElevFade * (1.0f - rainClamped * 0.35f) * 0.88f)
		: 0.0f;

	// Soft-compress extreme weather-mod HDR sun colors (e.g. Atmospherics 3.0..6.0+) while preserving sun hue
	// so 3D volumetric clouds and sky Mie aureole keep crisp silver-lining detail instead of blowing out to flat yellow.
	Fvector3 clampedSunCol = { _max(sunCol.x, 0.0f), _max(sunCol.y, 0.0f), _max(sunCol.z, 0.0f) };
	const float sunColLum = clampedSunCol.x * 0.2126f + clampedSunCol.y * 0.7152f + clampedSunCol.z * 0.0722f;
	if (sunColLum > 0.001f)
	{
		const float compressedLum = sunColLum / (1.0f + sunColLum * 0.45f);
		clampedSunCol.mul(compressedLum / sunColLum);
	}

	m_cbData.vSsrEnv.set(hemiCol.x, hemiCol.y, hemiCol.z, rainClamped);
	m_cbData.vSsrFog.w = underground ? 1.0f : 0.0f;
	m_cbData.vSkyParams.set(skyBlend, cloudsOn, coverage, densityScale);
	m_cbData.vSkyColor.set(_max(skyCol.x, 0.0f), _max(skyCol.y, 0.0f), _max(skyCol.z, 0.0f), aerialStrength);
	m_cbData.vCloudParams.set(float(m_halfWidth), float(m_halfHeight), float(m_frameCounter), cloudTemporal);
	m_cbData.vCloudColor.set(clampedSunCol.x, clampedSunCol.y, clampedSunCol.z, rainClamped);
	m_cbData.vCloudWind.set(m_cloudWindAccumX, m_cloudWindAccumZ, 1200.0f, 3100.0f);
	m_cbData.vCloudShadowParams.set(snapX, snapZ, shadowExtent, shadowStrength);
	m_cbData.vSunDirWorld.set(toSunW.x, toSunW.y, toSunW.z, sunActive);
	m_cbData.vFogColorWorld.set(_max(fogCol.x, 0.0f), _max(fogCol.y, 0.0f), _max(fogCol.z, 0.0f), _max(fogFar, 80.0f));
}

void CNativeGraphics::DispatchCloudsAndShadows(bool sunEnabled, bool isSVP)
{
	if (!ps_r4_native_graphics || !ps_r4_native_clouds || !m_hizBuiltThisFrame ||
		!m_csClouds || !m_csCloudsTemporal || !m_cloudNoiseSrv || !m_cloudRawUav)
		return;
	if (ps_ssfx_is_underground != 0)
		return;

	PIX_EVENT(NATIVE_VOLUMETRIC_CLOUDS);

	PopulateSkyCloudCB(sunEnabled, isSVP);
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	const u32 gx = (m_halfWidth + 7u) / 8u;
	const u32 gy = (m_halfHeight + 7u) / 8u;
	const u32 prevIdx = m_cloudCurrentIdx;
	const u32 curIdx = 1u - prevIdx;

	// Pass 1: Half-res 2x2 Bayer checkerboard volumetric cloud raymarcher
	{
		ID3D11ShaderResourceView* srvs[3] = { m_cloudNoiseSrv, m_stbnSrv, m_hizSrv };
		HW.pContext->CSSetShader(m_csClouds, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 3, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearWrap);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_cloudRawUav, nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 2: Half-res temporal reprojection & 3x3 neighborhood clamp
	{
		ID3D11ShaderResourceView* srvs[2] = { m_cloudRawSrv, m_cloudResolvedSrv[prevIdx] };
		HW.pContext->CSSetShader(m_csCloudsTemporal, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 2, srvs);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearClamp);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_cloudResolvedUav[curIdx], nullptr);
		HW.pContext->Dispatch(gx, gy, 1u);
		UnbindComputeSlots();
	}

	// Pass 3: 256x256 world-space moving cloud shadow map (main pass only; SVP shares it)
	bool builtShadow = false;
	if (!isSVP && ps_r4_native_cloud_shadows && m_csCloudShadow && m_cloudShadowUav && m_cbData.vCloudShadowParams.w > 0.005f)
	{
		HW.pContext->CSSetShader(m_csCloudShadow, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetShaderResources(0, 1, &m_cloudNoiseSrv);
		HW.pContext->CSSetSamplers(0, 1, &m_smpLinearWrap);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_cloudShadowUav, nullptr);
		HW.pContext->Dispatch(CLOUD_SHADOW_RES / 8u, CLOUD_SHADOW_RES / 8u, 1u);
		UnbindComputeSlots();
		builtShadow = true;
	}

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	m_cloudCurrentIdx = curIdx;
	m_cloudHistoryValid = true;
	m_cloudsBuiltThisFrame = true;
	m_cloudShadowBuiltThisFrame = builtShadow;
}

void CNativeGraphics::ApplyCloudShadowsToAccumulator(ID3D11RenderTargetView* accumRtv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* cloudShadowSrv, u32 width, u32 height, bool msaa)
{
	if (!ps_r4_native_graphics || !ps_r4_native_clouds || !ps_r4_native_cloud_shadows ||
		!accumRtv || !posSrv || !cloudShadowSrv || !m_psCloudShadowApply)
		return;
	if (ps_ssfx_is_underground != 0)
		return;

	PIX_EVENT(NATIVE_CLOUD_SHADOW_APPLY);

	PopulateSkyCloudCB(true, false);
	if (m_cbData.vCloudShadowParams.w <= 0.005f)
		return;
	UploadFrameCB();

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

	ID3D11RenderTargetView* outRtv[1] = { accumRtv };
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
	HW.pContext->OMSetBlendState(m_blendMultiply, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(msaa ? m_psCloudShadowApplyMsaa : m_psCloudShadowApply, nullptr, 0);

	ID3D11ShaderResourceView* srvs[2] = { posSrv, cloudShadowSrv };
	ID3D11Buffer* oldPsCb = nullptr;
	ID3D11SamplerState* oldPsSmp = nullptr;
	HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);
	HW.pContext->PSGetSamplers(0, 1, &oldPsSmp);
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetShaderResources(0, 2, srvs);
	HW.pContext->PSSetSamplers(0, 1, &m_smpLinearClamp);
	HW.pContext->Draw(3, 0);

	ID3D11ShaderResourceView* nullSrvs[2]{};
	HW.pContext->PSSetShaderResources(0, 2, nullSrvs);
	RCache.InvalidatePSResources(2);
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


void CNativeGraphics::ApplySkyAndCloudsToScene(ID3D11RenderTargetView* sceneRtv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* tonemapSrv, u32 width, u32 height, bool msaa, bool isSVP)
{
	if (!ps_r4_native_graphics || (!ps_r4_native_sky && !ps_r4_native_clouds) ||
		!sceneRtv || !posSrv || !tonemapSrv || !m_psSkyApply)
		return;
	if (ps_ssfx_is_underground != 0)
		return;

	PIX_EVENT(NATIVE_SKY_CLOUDS_APPLY);

	PopulateSkyCloudCB(true, isSVP);
	UploadFrameCB();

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
	HW.pContext->OMSetBlendState(m_blendPremulTrans, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDisabled, 0);
	HW.pContext->RSSetState(m_rsNoCull);

	HW.pContext->IASetInputLayout(nullptr);
	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->VSSetShader(m_vsApply, nullptr, 0);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(msaa ? m_psSkyApplyMsaa : m_psSkyApply, nullptr, 0);

	ID3D11ShaderResourceView* srvs[3] = { posSrv, m_cloudResolvedSrv[m_cloudCurrentIdx], tonemapSrv };
	ID3D11Buffer* oldPsCb = nullptr;
	ID3D11SamplerState* oldPsSmp = nullptr;
	HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);
	HW.pContext->PSGetSamplers(0, 1, &oldPsSmp);
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetShaderResources(0, 3, srvs);
	HW.pContext->PSSetSamplers(0, 1, &m_smpLinearClamp);
	HW.pContext->Draw(3, 0);

	ID3D11ShaderResourceView* nullSrvs[3]{};
	HW.pContext->PSSetShaderResources(0, 3, nullSrvs);
	RCache.InvalidatePSResources(3);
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

void CNativeGraphics::ApplyAgXTonemap(ID3D11RenderTargetView* dstRtv, ID3D11ShaderResourceView* srcSrv,
	u32 width, u32 height, int mode, float exposureMult)
{
	if (!m_psAgxApply || !dstRtv || !srcSrv || mode <= 0)
		return;

	PIX_EVENT(NATIVE_AGX_TONEMAP);

	m_cbData.vTonemapParams.set(float(clampr(mode, 1, 2)), clampr(exposureMult, 0.25f, 3.0f), 1.0f, 0.0f);
	UploadFrameCB();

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

	ID3D11RenderTargetView* outRtv[1] = { dstRtv };
	HW.pContext->OMSetRenderTargets(1, outRtv, nullptr);

	D3D11_VIEWPORT vp{};
	vp.Width = float(width);
	vp.Height = float(height);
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
	HW.pContext->PSSetShader(m_psAgxApply, nullptr, 0);
	ID3D11Buffer* oldPsCb = nullptr;
	HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetShaderResources(0, 1, &srcSrv);
	HW.pContext->Draw(3, 0);

	ID3D11ShaderResourceView* nullSrv[1]{};
	HW.pContext->PSSetShaderResources(0, 1, nullSrv);
	RCache.InvalidatePSResources(1);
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


bool CNativeGraphics::PrepareUpscalerMotionVectors(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* rawMvSrv,
	u32 renderW, u32 renderH, bool msaa,
	ID3D11Texture2D** outMvTex, ID3D11Texture2D** outReactTex)
{
	if (outMvTex) *outMvTex = nullptr;
	if (outReactTex) *outReactTex = nullptr;
	if (!posSrv || !HW.pDevice || !HW.pContext || renderW == 0 || renderH == 0)
		return false;
	if (!EnsureShaders() || !m_csMvPrepare)
		return false;

	if (m_upscaleInW != renderW || m_upscaleInH != renderH || !m_upscaleMvTex || !m_upscaleReactTex)
	{
		_RELEASE(m_upscaleMvUav);
		_RELEASE(m_upscaleMvSrv);
		_RELEASE(m_upscaleMvTex);
		_RELEASE(m_upscaleReactUav);
		_RELEASE(m_upscaleReactSrv);
		_RELEASE(m_upscaleReactTex);
		m_upscaleInW = 0;
		m_upscaleInH = 0;

		if (!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R16G16_FLOAT, &m_upscaleMvTex, &m_upscaleMvSrv, &m_upscaleMvUav) ||
			!CreateTex2DUavSrv(renderW, renderH, DXGI_FORMAT_R8_UNORM, &m_upscaleReactTex, &m_upscaleReactSrv, &m_upscaleReactUav))
		{
			_RELEASE(m_upscaleMvUav);
			_RELEASE(m_upscaleMvSrv);
			_RELEASE(m_upscaleMvTex);
			_RELEASE(m_upscaleReactUav);
			_RELEASE(m_upscaleReactSrv);
			_RELEASE(m_upscaleReactTex);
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
	m_cbData.vMisc.w = RV.pda_3d_active ? 1.0f : 0.0f;
	UploadFrameCB();

	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);
	ID3D11RenderTargetView* nullRtvs[8]{};
	HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

	ID3D11ShaderResourceView* srvs[2] = { posSrv, rawMvSrv };
	ID3D11UnorderedAccessView* uavs[2] = { m_upscaleMvUav, m_upscaleReactUav };
	HW.pContext->CSSetShader(msaa ? m_csMvPrepareMsaa : m_csMvPrepare, nullptr, 0);
	HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->CSSetShaderResources(0, 2, srvs);
	HW.pContext->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
	HW.pContext->Dispatch((renderW + 7u) / 8u, (renderH + 7u) / 8u, 1u);
	UnbindComputeSlots();

	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	if (outMvTex) *outMvTex = m_upscaleMvTex;
	if (outReactTex) *outReactTex = m_upscaleReactTex;
	return true;
}

bool CNativeGraphics::EnsureUpscaleOutput(u32 displayW, u32 displayH,
	ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv)
{
	if (outTex) *outTex = nullptr;
	if (outSrv) *outSrv = nullptr;
	if (!HW.pDevice || displayW == 0 || displayH == 0)
		return false;

	if (m_upscaleOutW != displayW || m_upscaleOutH != displayH || !m_upscaleOutTex)
	{
		_RELEASE(m_upscaleOutUav);
		_RELEASE(m_upscaleOutSrv);
		_RELEASE(m_upscaleOutTex);
		m_upscaleOutW = 0;
		m_upscaleOutH = 0;

		D3D11_TEXTURE2D_DESC td{};
		td.Width = displayW;
		td.Height = displayH;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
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
	}

	if (outTex) *outTex = m_upscaleOutTex;
	if (outSrv) *outSrv = m_upscaleOutSrv;
	return true;
}

void CNativeGraphics::ApplyUpscaledColorWithRCAS(ID3D11ShaderResourceView* srcSrv, ID3D11ShaderResourceView* motionVecSrv,
	ID3D11RenderTargetView* dstRtv, u32 displayW, u32 displayH, float sharpness, bool msaa)
{
	if (!srcSrv || !dstRtv || !HW.pContext || displayW == 0 || displayH == 0)
		return;
	if (!EnsureShaders() || !m_vsApply || !m_psRcasApply)
		return;

	PIX_EVENT(NATIVE_UPSCALER_RCAS_APPLY);

	m_cbData.vScreenParams.set(float(displayW), float(displayH), 1.0f / float(displayW), 1.0f / float(displayH));
	m_cbData.vTaaParams.set(1.0f, clampr(sharpness, 0.0f, 1.0f), 0.0f, 0.0f);
	UploadFrameCB();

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

	ID3D11ShaderResourceView* psSrvs[2] = { srcSrv, motionVecSrv };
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


void CNativeGraphics::UpscalePosAndHeat(ID3D11ShaderResourceView* posSrv, ID3D11ShaderResourceView* heatSrv,
	ID3D11RenderTargetView* dstPosRtv, ID3D11RenderTargetView* dstHeatRtv,
	u32 displayW, u32 displayH, bool msaa)
{
	if (!posSrv || (!dstPosRtv && !dstHeatRtv) || !HW.pContext || displayW == 0 || displayH == 0)
		return;
	if (!EnsureShaders() || !m_vsApply || !m_psPosHeatUpscale)
		return;

	PIX_EVENT(NATIVE_POS_HEAT_UPSCALE);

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

	ID3D11RenderTargetView* outRtvs[2] = { dstPosRtv, dstHeatRtv };
	HW.pContext->OMSetRenderTargets(2, outRtvs, nullptr);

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

	ID3D11ShaderResourceView* nullSrvs[2]{};
	HW.pContext->PSSetShaderResources(0, 2, nullSrvs);
	RCache.InvalidatePSResources(2);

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

bool CNativeGraphics::EnsureWaterResources()
{
	if (m_waterWavesTex && m_waterWavesSrv && m_waterWavesUav)
		return true;

	return CreateTex2DUavSrv(WATER_WAVE_RES, WATER_WAVE_RES, DXGI_FORMAT_R16G16B16A16_FLOAT,
		&m_waterWavesTex, &m_waterWavesSrv, &m_waterWavesUav);
}

bool CNativeGraphics::EnsureWaterSceneCopy(ID3D11Texture2D* sceneTex)
{
	if (!sceneTex || !HW.pDevice || !HW.pContext)
		return false;

	D3D11_TEXTURE2D_DESC srcDesc{};
	sceneTex->GetDesc(&srcDesc);
	if (srcDesc.Width == 0 || srcDesc.Height == 0)
		return false;

	if (!m_waterSceneTex || m_waterSceneW != srcDesc.Width || m_waterSceneH != srcDesc.Height || m_waterSceneFmt != srcDesc.Format)
	{
		_RELEASE(m_waterSceneSrv);
		_RELEASE(m_waterSceneTex);
		m_waterSceneW = 0;
		m_waterSceneH = 0;
		m_waterSceneFmt = DXGI_FORMAT_UNKNOWN;

		D3D11_TEXTURE2D_DESC td{};
		td.Width = srcDesc.Width;
		td.Height = srcDesc.Height;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = srcDesc.Format;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_waterSceneTex)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = td.Format;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MostDetailedMip = 0;
		sd.Texture2D.MipLevels = 1;

		if (FAILED(HW.pDevice->CreateShaderResourceView(m_waterSceneTex, &sd, &m_waterSceneSrv)))
		{
			_RELEASE(m_waterSceneTex);
			return false;
		}

		m_waterSceneW = srcDesc.Width;
		m_waterSceneH = srcDesc.Height;
		m_waterSceneFmt = srcDesc.Format;
	}

	if (srcDesc.SampleDesc.Count > 1)
		HW.pContext->ResolveSubresource(m_waterSceneTex, 0, sceneTex, 0, srcDesc.Format);
	else
		HW.pContext->CopyResource(m_waterSceneTex, sceneTex);

	return true;
}

ID3D11InputLayout* CNativeGraphics::GetWaterInputLayout(SDeclaration* dcl, bool& outPosOnly)
{
	outPosOnly = false;
	if (!dcl || !HW.pDevice || !m_vsWaterBlob || !m_vsWaterPosOnlyBlob)
		return nullptr;

	for (const auto& entry : m_waterLayouts)
	{
		if (entry.first._get() == dcl)
		{
			outPosOnly = entry.second.posOnly;
			return entry.second.layout;
		}
	}

	const u32 elemCount = (dcl->dx10_dcl_code.size() > 1) ? u32(dcl->dx10_dcl_code.size() - 1) : 0;
	if (elemCount == 0)
		return nullptr;

	bool hasNormal = false;
	bool hasColor = false;
	for (u32 i = 0; i < elemCount; ++i)
	{
		const D3D_INPUT_ELEMENT_DESC& e = dcl->dx10_dcl_code[i];
		if (!e.SemanticName)
			continue;
		if (e.SemanticIndex == 0 && _stricmp(e.SemanticName, "NORMAL") == 0)
			hasNormal = true;
		else if (e.SemanticIndex == 0 && _stricmp(e.SemanticName, "COLOR") == 0)
			hasColor = true;
	}

	ID3D11InputLayout* layout = nullptr;
	bool posOnly = !(hasNormal && hasColor);

	if (!posOnly)
	{
		if (FAILED(HW.pDevice->CreateInputLayout(dcl->dx10_dcl_code.data(), elemCount,
			m_vsWaterBlob->GetBufferPointer(), m_vsWaterBlob->GetBufferSize(), &layout)))
		{
			posOnly = true;
		}
	}

	if (posOnly && !layout)
	{
		if (FAILED(HW.pDevice->CreateInputLayout(dcl->dx10_dcl_code.data(), elemCount,
			m_vsWaterPosOnlyBlob->GetBufferPointer(), m_vsWaterPosOnlyBlob->GetBufferSize(), &layout)))
		{
			return nullptr;
		}
	}

	SWaterLayoutEntry cacheEntry{};
	cacheEntry.layout = layout;
	cacheEntry.posOnly = posOnly;
	m_waterLayouts.emplace_back(ref_declaration(dcl), cacheEntry);

	outPosOnly = posOnly;
	return layout;
}

bool CNativeGraphics::RenderWater(ID3D11Texture2D* sceneTex, ID3D11RenderTargetView* sceneRtv,
	ID3D11DepthStencilView* depthDsv, ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* env0Srv, ID3D11ShaderResourceView* env1Srv,
	ID3D11ShaderResourceView* tonemapSrv, ID3D11ShaderResourceView* rainOccSrv,
	const Fmatrix& rainOccVp, bool rainOccValid,
	u32 width, u32 height, bool msaa, bool isSVP, bool clearGraph)
{
	auto& mapWater = RImplementation.GMBase.RGraph.mapWater;
	if (mapWater.empty())
		return false;

	if (!ps_r4_native_graphics || !ps_r4_native_water || !m_hizBuiltThisFrame ||
		!sceneTex || !sceneRtv || !depthDsv || !posSrv ||
		!m_csWaterWaves || !m_vsWater || !m_vsWaterPosOnly || !m_psWater || !m_psWaterMsaa ||
		!m_waterWavesSrv || !m_waterWavesUav || !m_dsDepthReadOnly || !m_rsWater)
	{
		if (clearGraph)
			mapWater.clear();
		return false;
	}

	PIX_EVENT(NATIVE_PBR_WATER);
	PROF_EVENT("CNativeGraphics::RenderWater", PROF_CAT(Rendering));

	if (!EnsureWaterSceneCopy(sceneTex))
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

	// Direction TOWARD sun in world space
	Fvector3 toSunW = { -envSunDir.x, -envSunDir.y, -envSunDir.z };
	Fvector3 sunCol = envSunCol;
	float sunActive = 0.0f;
	if (RImplementation.Lights.sun_adapted)
	{
		light* sun = (light*)RImplementation.Lights.sun_adapted._get();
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

	// Quality tiers: 0=Low, 1=Medium, 2=High
	static const float kWaterSsrSteps[3] = { 12.0f, 20.0f, 32.0f };
	static const float kWaterRainScale[3] = { 0.65f, 1.0f, 1.15f };
	static const float kWaterFoamScale[3] = { 0.75f, 1.0f, 1.10f };
	const int q = clampr(ps_r4_native_water_quality, 0, 2);

	const float computeScale = CNativeUpscalerManager::Instance().GetComputeScaleBudget(ps_r4_upscaler, ps_r4_upscaler_quality);
	float ssrSteps = _max(12.0f, floorf(kWaterSsrSteps[q] * computeScale + 0.5f));
	if (isSVP)
		ssrSteps = (ps_r__svp_skip_ssr == 0) ? 12.0f : 0.0f;

	const float waveStrength = 1.0f;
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
	m_cbData.vRainWind.set(windX, windZ, windNorm, (rainOccValid && rainOccSrv) ? 1.0f : 0.0f);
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
	m_cbData.vWaterParams1.set(waveStrength, turbidity, reflStrength, causticsStrength);
	m_cbData.vWaterParams2.set(ssrSteps, kWaterRainScale[q], kWaterFoamScale[q], clampr(envWeight, 0.0f, 1.0f));
	UploadFrameCB();

	// Save current DX11 pipeline state so RCache stays 100% consistent after our pass
	ID3D11RenderTargetView* oldRtvs[8]{};
	ID3D11DepthStencilView* oldDsv = nullptr;
	HW.pContext->OMGetRenderTargets(8, oldRtvs, &oldDsv);

	ID3D11BlendState* oldBlend = nullptr;
	FLOAT oldBlendFactor[4]{};
	UINT oldSampleMask = 0xFFFFFFFF;
	HW.pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

	ID3D11DepthStencilState* oldDsState = nullptr;
	UINT oldStencilRef = 0;
	HW.pContext->OMGetDepthStencilState(&oldDsState, &oldStencilRef);

	ID3D11RasterizerState* oldRs = nullptr;
	HW.pContext->RSGetState(&oldRs);

	UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	HW.pContext->RSGetViewports(&numVps, oldVps);

	D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	HW.pContext->IAGetPrimitiveTopology(&oldTopo);

	ID3D11InputLayout* oldLayout = nullptr;
	HW.pContext->IAGetInputLayout(&oldLayout);

	ID3D11Buffer* oldVb = nullptr;
	UINT oldVbStride = 0;
	UINT oldVbOffset = 0;
	HW.pContext->IAGetVertexBuffers(0, 1, &oldVb, &oldVbStride, &oldVbOffset);

	ID3D11Buffer* oldIb = nullptr;
	DXGI_FORMAT oldIbFmt = DXGI_FORMAT_R16_UINT;
	UINT oldIbOffset = 0;
	HW.pContext->IAGetIndexBuffer(&oldIb, &oldIbFmt, &oldIbOffset);

	ID3D11VertexShader* oldVs = nullptr;
	ID3D11PixelShader* oldPs = nullptr;
	ID3D11GeometryShader* oldGs = nullptr;
	ID3D11HullShader* oldHs = nullptr;
	ID3D11DomainShader* oldDs = nullptr;
	HW.pContext->VSGetShader(&oldVs, nullptr, nullptr);
	HW.pContext->PSGetShader(&oldPs, nullptr, nullptr);
	HW.pContext->GSGetShader(&oldGs, nullptr, nullptr);
	HW.pContext->HSGetShader(&oldHs, nullptr, nullptr);
	HW.pContext->DSGetShader(&oldDs, nullptr, nullptr);

	ID3D11Buffer* oldVsCb = nullptr;
	ID3D11Buffer* oldPsCb = nullptr;
	HW.pContext->VSGetConstantBuffers(0, 1, &oldVsCb);
	HW.pContext->PSGetConstantBuffers(0, 1, &oldPsCb);

	ID3D11SamplerState* oldPsSmps[4]{};
	HW.pContext->PSGetSamplers(0, 4, oldPsSmps);

	// Step 1: Dispatch 512x512 seamless trochoidal wave + Voronoi caustic generator at most once per frame
	if (s_waterWavesFrame != RV.dwFrame)
	{
		ID3D11RenderTargetView* nullRtvs[8]{};
		HW.pContext->OMSetRenderTargets(8, nullRtvs, nullptr);

		HW.pContext->CSSetShader(m_csWaterWaves, nullptr, 0);
		HW.pContext->CSSetConstantBuffers(0, 1, &m_cbFrame);
		HW.pContext->CSSetUnorderedAccessViews(0, 1, &m_waterWavesUav, nullptr);
		HW.pContext->Dispatch(WATER_WAVE_RES / 8u, WATER_WAVE_RES / 8u, 1u);
		UnbindComputeSlots();

		s_waterWavesFrame = RV.dwFrame;
	}

	// Step 2: Render all level water meshes with full PBR shading into sceneRtv using read-only hardware depth
	ID3D11RenderTargetView* outRtv[1] = { sceneRtv };
	HW.pContext->OMSetRenderTargets(1, outRtv, depthDsv);

	D3D11_VIEWPORT vp{};
	vp.TopLeftX = 0.0f;
	vp.TopLeftY = 0.0f;
	vp.Width = float(width);
	vp.Height = float(height);
	vp.MinDepth = 0.0f;
	vp.MaxDepth = 1.0f;
	HW.pContext->RSSetViewports(1, &vp);

	const FLOAT bf[4] = { 0.f, 0.f, 0.f, 0.f };
	HW.pContext->OMSetBlendState(m_blendAlpha, bf, 0xFFFFFFFF);
	HW.pContext->OMSetDepthStencilState(m_dsDepthReadOnly, 0);
	HW.pContext->RSSetState(m_rsWater);

	HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	HW.pContext->GSSetShader(nullptr, nullptr, 0);
	HW.pContext->HSSetShader(nullptr, nullptr, 0);
	HW.pContext->DSSetShader(nullptr, nullptr, 0);
	HW.pContext->PSSetShader(msaa ? m_psWaterMsaa : m_psWater, nullptr, 0);
	HW.pContext->VSSetConstantBuffers(0, 1, &m_cbFrame);
	HW.pContext->PSSetConstantBuffers(0, 1, &m_cbFrame);

	ID3D11ShaderResourceView* psSrvs[9] = {
		m_waterSceneSrv,
		posSrv,
		m_waterWavesSrv,
		m_hizSrv,
		m_stbnSrv,
		rainOccSrv,
		env0Srv,
		env1Srv,
		tonemapSrv
	};
	ID3D11SamplerState* psSmps[4] = {
		m_smpPointClamp,
		m_smpLinearClamp,
		m_smpLinearWrap,
		m_smpShadowCmp
	};
	HW.pContext->PSSetShaderResources(0, 9, psSrvs);
	HW.pContext->PSSetSamplers(0, 4, psSmps);

	std::sort(mapWater.begin(), mapWater.end());

	ID3D11VertexShader* boundVs = nullptr;
	ID3D11InputLayout* boundLayout = nullptr;
	ID3D11Buffer* boundVb = nullptr;
	ID3D11Buffer* boundIb = nullptr;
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

		bool posOnly = false;
		ID3D11InputLayout* layout = GetWaterInputLayout(fv->rm_geom->dcl._get(), posOnly);
		if (!layout)
			continue;

		const Fmatrix& world = N.pMatrix ? *N.pMatrix : Fidentity;
		if (memcmp(&world, &lastWorld, sizeof(Fmatrix)) != 0)
		{
			lastWorld = world;
			m_cbData.mWaterWorld = world;
			UploadFrameCB();
		}

		ID3D11VertexShader* targetVs = posOnly ? m_vsWaterPosOnly : m_vsWater;
		if (targetVs != boundVs)
		{
			HW.pContext->VSSetShader(targetVs, nullptr, 0);
			boundVs = targetVs;
		}
		if (layout != boundLayout)
		{
			HW.pContext->IASetInputLayout(layout);
			boundLayout = layout;
		}
		if (fv->rm_geom->vb != boundVb)
		{
			const UINT stride = fv->rm_geom->vb_stride;
			const UINT offset = 0;
			HW.pContext->IASetVertexBuffers(0, 1, &fv->rm_geom->vb, &stride, &offset);
			boundVb = fv->rm_geom->vb;
		}
		if (fv->rm_geom->ib != boundIb)
		{
			HW.pContext->IASetIndexBuffer(fv->rm_geom->ib, DXGI_FORMAT_R16_UINT, 0);
			boundIb = fv->rm_geom->ib;
		}

		HW.pContext->DrawIndexed(numTris * 3u, startIndex, fv->vBase);
		RCache.stat.calls++;
		RCache.stat.polys += numTris;
		drewAny = true;
	}

	// Unbind SRVs and restore DX11 pipeline state
	ID3D11ShaderResourceView* nullSrvs[9]{};
	HW.pContext->PSSetShaderResources(0, 9, nullSrvs);
	RCache.InvalidatePSResources(9);
	HW.pContext->PSSetSamplers(0, 4, oldPsSmps);
	HW.pContext->VSSetConstantBuffers(0, 1, &oldVsCb);
	HW.pContext->PSSetConstantBuffers(0, 1, &oldPsCb);
	HW.pContext->VSSetShader(oldVs, nullptr, 0);
	HW.pContext->PSSetShader(oldPs, nullptr, 0);
	HW.pContext->GSSetShader(oldGs, nullptr, 0);
	HW.pContext->HSSetShader(oldHs, nullptr, 0);
	HW.pContext->DSSetShader(oldDs, nullptr, 0);
	HW.pContext->IASetInputLayout(oldLayout);
	HW.pContext->IASetPrimitiveTopology(oldTopo);
	HW.pContext->IASetVertexBuffers(0, 1, &oldVb, &oldVbStride, &oldVbOffset);
	HW.pContext->IASetIndexBuffer(oldIb, oldIbFmt, oldIbOffset);
	if (numVps > 0) HW.pContext->RSSetViewports(numVps, oldVps);
	HW.pContext->RSSetState(oldRs);
	HW.pContext->OMSetDepthStencilState(oldDsState, oldStencilRef);
	HW.pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
	HW.pContext->OMSetRenderTargets(8, oldRtvs, oldDsv);

	for (auto* s : oldPsSmps) _RELEASE(s);
	_RELEASE(oldVsCb);
	_RELEASE(oldPsCb);
	_RELEASE(oldVs);
	_RELEASE(oldPs);
	_RELEASE(oldGs);
	_RELEASE(oldHs);
	_RELEASE(oldDs);
	_RELEASE(oldVb);
	_RELEASE(oldIb);
	_RELEASE(oldLayout);
	_RELEASE(oldRs);
	_RELEASE(oldDsState);
	_RELEASE(oldBlend);
	for (auto* rtv : oldRtvs) _RELEASE(rtv);
	_RELEASE(oldDsv);

	if (clearGraph)
		mapWater.clear();

	return drewAny;
}
