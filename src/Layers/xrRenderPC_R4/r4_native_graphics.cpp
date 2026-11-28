#include "stdafx.h"
#include "r4_native_graphics.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"
#include "../xrRender/light.h"
#include "../xrRender/xrRender_console.h"
#include <d3dcompiler.h>
#include <cmath>
#include <vector>

namespace
{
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

	m_width = 0;
	m_height = 0;
	m_halfWidth = 0;
	m_halfHeight = 0;
	m_hizMipCount = 0;
	m_historyValid = false;
	m_ssgiHistoryValid = false;
	m_ssrHistoryValid = false;
	m_hizBuiltThisFrame = false;
	m_gtaoBuiltThisFrame = false;
	m_contactBuiltThisFrame = false;
	m_ssgiBuiltThisFrame = false;
	m_ssrBuiltThisFrame = false;
}

void CNativeGraphics::Destroy()
{
	ReleaseSizeResources();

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

	_RELEASE(m_vsApply);
	_RELEASE(m_psApply);
	_RELEASE(m_psApplyMsaa);

	_RELEASE(m_cbFrame);
	_RELEASE(m_smpPointClamp);
	_RELEASE(m_smpLinearClamp);
	_RELEASE(m_blendReplace);
	_RELEASE(m_blendMultiply);
	_RELEASE(m_blendAddRgb);
	_RELEASE(m_blendAlpha);
	_RELEASE(m_dsDisabled);
	_RELEASE(m_rsNoCull);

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

bool CNativeGraphics::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_initAttempted)
		return false;
	m_initAttempted = true;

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
		!loadCS("native_ssr_resolve.cs", msaaMacros, &m_csSsrResolveMsaa))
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

	if (!loadPS("native_apply.ps", nullptr, &m_psApply) ||
		!loadPS("native_apply.ps", msaaMacros, &m_psApplyMsaa) ||
		!loadPS("native_ssgi_apply.ps", nullptr, &m_psSsgiApply) ||
		!loadPS("native_ssgi_apply.ps", msaaMacros, &m_psSsgiApplyMsaa) ||
		!loadPS("native_ssr_apply.ps", nullptr, &m_psSsrApply))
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

		D3D11_DEPTH_STENCIL_DESC dsd{};
		dsd.DepthEnable = FALSE;
		dsd.StencilEnable = FALSE;
		HW.pDevice->CreateDepthStencilState(&dsd, &m_dsDisabled);

		D3D11_RASTERIZER_DESC rsd{};
		rsd.FillMode = D3D11_FILL_SOLID;
		rsd.CullMode = D3D11_CULL_NONE;
		rsd.DepthClipEnable = FALSE;
		HW.pDevice->CreateRasterizerState(&rsd, &m_rsNoCull);
	}

	if (!EnsureSTBN())
	{
		Destroy();
		m_initAttempted = true;
		return false;
	}

	m_shadersReady = true;
	Msg("* [NATIVE_GFX] Native DX11 Compute Graphics (Hi-Z + STBN + XeGTAO + Contact Shadows + Hi-Z SSGI + GGX SSR) initialized.");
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

	const FLOAT neutralGtao[4] = { 0.5f, 0.5f, 1.0f, 1.0f };
	const FLOAT neutralShadow[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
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

	m_width = width;
	m_height = height;
	m_halfWidth = halfW;
	m_halfHeight = halfH;
	m_hizMipCount = mips;
	m_historyValid = false;
	m_ssgiHistoryValid = false;
	m_ssrHistoryValid = false;
	Msg("* [NATIVE_GFX] Allocated Hi-Z (%ux%u, %u mips), XeGTAO, Contact Shadows, Half-Res SSGI (%ux%u), and GGX SSR.",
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

	if (!ps_r4_native_graphics || !posSrv || !HW.pDevice || !HW.pContext)
		return;
	if (!EnsureShaders() || !EnsureSizeResources(width, height))
		return;

	PIX_EVENT(NATIVE_HIZ_PYRAMID);

	const auto& RV = Device.m_rt_view;
	if (m_historyValid && m_prevCamPos.distance_to_sqr(RV.vCameraPosition) > 625.0f)
	{
		m_historyValid = false;
		m_ssgiHistoryValid = false;
		m_ssrHistoryValid = false;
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

	const float userInt = clampr(ps_r4_native_ssr_intensity, 0.0f, 2.0f);
	const float worldInt = (ps_ssfx_ssr_2.x > 0.05f ? clampr(ps_ssfx_ssr_2.x, 0.2f, 2.5f) : 1.0f) * userInt;
	const float skyInt = (ps_ssfx_ssr_2.y > 0.05f ? clampr(ps_ssfx_ssr_2.y, 0.2f, 2.5f) : 1.0f) * userInt;
	const float wpnInt = (ps_ssfx_ssr_2.z > 0.01f ? clampr(ps_ssfx_ssr_2.z, 0.0f, 2.0f) : 0.8f) * userInt;
	const float maxWpn = (ps_ssfx_ssr_2.w > 0.001f ? clampr(ps_ssfx_ssr_2.w, 0.0f, 0.5f) : 0.04f);

	const float maxRough = clampr(ps_r4_native_ssr_max_roughness, 0.1f, 0.95f);
	const float temporal = (m_ssrHistoryValid && !isSVP) ? 0.82f : 0.0f;
	const bool underground = (ps_ssfx_is_underground != 0);

	m_cbData.vGtaoExtra.w = float(m_frameCounter & 63u);
	m_cbData.vSsrParams.set(worldInt, skyInt, wpnInt, maxWpn);
	m_cbData.vSsrConfig.set(kSteps[q], maxRough, temporal, envWeight);
	m_cbData.vSsrEnv.set(hemiCol.x * 2.0f, hemiCol.y * 2.0f, hemiCol.z * 2.0f, rainDens);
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
