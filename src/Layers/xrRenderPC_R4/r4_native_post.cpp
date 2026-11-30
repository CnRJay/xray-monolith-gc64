#include "stdafx.h"
#include "r4_native_post.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrEngine/ShadersExternalData.h"
#include <d3dcompiler.h>

extern int ps_r4_native_graphics;
extern int ps_r4_native_dof;
extern float ps_r4_native_dof_strength;
extern int ps_r4_native_mblur;
extern float ps_r4_native_mblur_strength;
extern int ps_r4_native_visor_rain;
extern float ps_r4_native_visor_rain_strength;
extern Fvector4 ps_ssfx_wpn_dof_1;
extern float ps_ssfx_wpn_dof_2;

namespace
{
	template <typename T>
	void SafeReleasePost(T*& ptr)
	{
		if (ptr)
		{
			ptr->Release();
			ptr = nullptr;
		}
	}

	ID3D11ComputeShader* CompilePostCS(LPCSTR relPath, bool msaa)
	{
		string_path fullPath;
		FS.update_path(fullPath, "$game_shaders$", relPath);
		if (!FS.exist(fullPath))
		{
			Msg("! [NativePost] Missing shader file: %s", fullPath);
			return nullptr;
		}

		WCHAR wpath[MAX_PATH * 2];
		MultiByteToWideChar(CP_ACP, 0, fullPath, -1, wpath, sizeof(wpath) / sizeof(wpath[0]));

		const D3D_SHADER_MACRO msaaMacros[] = { { "MSAA_SAMPLES", "1" }, { nullptr, nullptr } };
		ID3DBlob* blob = nullptr;
		ID3DBlob* err = nullptr;
		const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
		HRESULT hr = D3DCompileFromFile(wpath, msaa ? msaaMacros : nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
			"main", "cs_5_0", flags, 0, &blob, &err);
		if (FAILED(hr))
		{
			Msg("! [NativePost] Failed to compile %s: hr=0x%08X %s",
				relPath, (u32)hr, err ? (const char*)err->GetBufferPointer() : "");
			SafeReleasePost(err);
			return nullptr;
		}
		SafeReleasePost(err);
		ID3D11ComputeShader* cs = nullptr;
		HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs);
		SafeReleasePost(blob);
		return cs;
	}

	DXGI_FORMAT ToUavCompatibleFormat(DXGI_FORMAT fmt)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:
			return DXGI_FORMAT_R8G8B8A8_UNORM;
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:
			return DXGI_FORMAT_B8G8R8A8_UNORM;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS:
			return DXGI_FORMAT_R16G16B16A16_FLOAT;
		case DXGI_FORMAT_R11G11B10_FLOAT:
			return DXGI_FORMAT_R11G11B10_FLOAT;
		default:
			return fmt;
		}
	}
}

CNativePost::CNativePost()
{
}

CNativePost::~CNativePost()
{
	Destroy();
}

void CNativePost::DestroySizeResources()
{
	SafeReleasePost(m_cocUav);
	SafeReleasePost(m_cocSrv);
	SafeReleasePost(m_cocTex);
	SafeReleasePost(m_tileMaxUav);
	SafeReleasePost(m_tileMaxSrv);
	SafeReleasePost(m_tileMaxTex);
	SafeReleasePost(m_scratchUav);
	SafeReleasePost(m_scratchSrv);
	SafeReleasePost(m_scratchTex);
	m_width = 0;
	m_height = 0;
	m_sceneFmt = DXGI_FORMAT_UNKNOWN;
}

void CNativePost::DestroyShaders()
{
	for (int i = 0; i < 2; ++i)
	{
		SafeReleasePost(m_csDofCoc[i]);
		SafeReleasePost(m_csMblurApply[i]);
	}
	SafeReleasePost(m_csDofBlur);
	SafeReleasePost(m_csMblurTile);
	SafeReleasePost(m_csVisorRain);
	SafeReleasePost(m_cb);
	SafeReleasePost(m_smpLinearClamp);
	m_shadersAttempted = false;
	m_shadersReady = false;
}

void CNativePost::Destroy()
{
	DestroySizeResources();
	DestroyShaders();
	m_visorWetness = 0.0f;
}

bool CNativePost::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted || !HW.pDevice)
		return false;
	m_shadersAttempted = true;

	D3D11_BUFFER_DESC cbd = {};
	cbd.ByteWidth = (sizeof(SNativePostCB) + 15) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)))
		return false;

	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	HW.pDevice->CreateSamplerState(&sd, &m_smpLinearClamp);

	m_csDofCoc[0] = CompilePostCS("r3\\native_dof_coc.cs", false);
	m_csDofCoc[1] = CompilePostCS("r3\\native_dof_coc.cs", true);
	m_csDofBlur = CompilePostCS("r3\\native_dof_blur.cs", false);
	m_csMblurTile = CompilePostCS("r3\\native_mblur_tile.cs", false);
	m_csMblurApply[0] = CompilePostCS("r3\\native_mblur_apply.cs", false);
	m_csMblurApply[1] = CompilePostCS("r3\\native_mblur_apply.cs", true);
	m_csVisorRain = CompilePostCS("r3\\native_visor_rain.cs", false);

	m_shadersReady = (m_csDofCoc[0] && m_csDofBlur && m_csMblurTile && m_csMblurApply[0] && m_csVisorRain);
	if (m_shadersReady)
		Msg("* [NativePost] DX11 Compute Bokeh DoF / Tile-Max Motion Blur / Visor Rain initialized.");
	return m_shadersReady;
}

bool CNativePost::EnsureSizeResources(u32 width, u32 height, DXGI_FORMAT sceneFmt)
{
	const DXGI_FORMAT uavFmt = ToUavCompatibleFormat(sceneFmt);
	if (width == 0 || height == 0 || !HW.pDevice)
		return false;
	if (m_width == width && m_height == height && m_sceneFmt == uavFmt && m_scratchTex && m_cocTex && m_tileMaxTex)
		return true;

	DestroySizeResources();

	auto makeTex = [](u32 w, u32 h, DXGI_FORMAT fmt, ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, ID3D11UnorderedAccessView** uav) -> bool
	{
		D3D11_TEXTURE2D_DESC td = {};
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
		if (FAILED(HW.pDevice->CreateShaderResourceView(*tex, nullptr, srv)))
			return false;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(*tex, nullptr, uav)))
			return false;
		return true;
	};

	const u32 tileW = (width + 15) / 16;
	const u32 tileH = (height + 15) / 16;
	if (!makeTex(width, height, DXGI_FORMAT_R16G16_FLOAT, &m_cocTex, &m_cocSrv, &m_cocUav))
		return false;
	if (!makeTex(tileW, tileH, DXGI_FORMAT_R16G16_FLOAT, &m_tileMaxTex, &m_tileMaxSrv, &m_tileMaxUav))
		return false;
	if (!makeTex(width, height, uavFmt, &m_scratchTex, &m_scratchSrv, &m_scratchUav))
		return false;

	m_width = width;
	m_height = height;
	m_sceneFmt = uavFmt;
	return true;
}

void CNativePost::UpdateCB(const SNativePostCB& cb)
{
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (SUCCEEDED(HW.pContext->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		CopyMemory(mapped.pData, &cb, sizeof(cb));
		HW.pContext->Unmap(m_cb, 0);
	}
}

bool CNativePost::ExecutePostPasses(
	CRenderGraph& rg,
	ID3D11Texture2D* sceneTex,
	ID3D11ShaderResourceView* sceneSrv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* motionVecSrv,
	ID3D11ShaderResourceView* stbnSrv,
	u32 width, u32 height,
	bool msaa,
	bool isSVP,
	bool isPipActive,
	bool isIndoors)
{
	if (!ps_r4_native_graphics || isSVP || !sceneTex || !sceneSrv || !posSrv || !stbnSrv)
		return false;

	const SRenderViewContext& vc = rg.GetViewContext();

	// Update visor rain accumulation smoothly (builds outdoors in rain, slowly dries indoors)
	const float dt = clampr(vc.fDeltaTime, 0.001f, 0.1f);
	const float targetWet = (!isIndoors && vc.fRainDensity > 0.02f) ? clampr(vc.fRainDensity * 1.25f, 0.0f, 1.0f) : 0.0f;
	const float rate = (targetWet > m_visorWetness) ? 0.35f : 0.18f;
	m_visorWetness += (targetWet - m_visorWetness) * clampr(dt * rate, 0.0f, 1.0f);
	if (m_visorWetness < 0.004f)
		m_visorWetness = 0.0f;

	// Determine ADS DoF parameters: honor mod-driven ps_ssfx_wpn_dof_1 when active,
	// otherwise natively trigger subtle optical ADS DoF from engine zoom factor (hud_params.x).
	const float adsZoom = Device.m_rt_env.valid
		? Device.m_rt_env.hud_params.x
		: ((g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
			? g_pGamePersistent->m_pGShaderConstants->hud_params.x : 0.0f);
	const bool scriptDofActive = (ps_ssfx_wpn_dof_1.w > 0.01f);
	const bool nativeAdsDofActive = (!scriptDofActive && adsZoom > 0.12f);

	const bool wantDof = (ps_r4_native_dof != 0 && ps_r4_native_dof_strength > 0.01f
		&& (scriptDofActive || nativeAdsDofActive)
		&& !(isPipActive && ps_r2_nightvision > 0)
		&& motionVecSrv != nullptr);
	const bool wantMblur = (ps_r4_native_mblur != 0 && ps_r4_native_mblur_strength > 0.01f && motionVecSrv != nullptr);
	const bool wantVisor = (ps_r4_native_visor_rain != 0 && ps_r4_native_visor_rain_strength > 0.01f && m_visorWetness > 0.008f && motionVecSrv != nullptr);

	if (!wantDof && !wantMblur && !wantVisor)
		return false;

	D3D11_TEXTURE2D_DESC sceneDesc = {};
	sceneTex->GetDesc(&sceneDesc);
	if (sceneDesc.SampleDesc.Count > 1)
		return false;

	if (!EnsureShaders() || !EnsureSizeResources(width, height, sceneDesc.Format))
		return false;

	const u32 tileW = (width + 15) / 16;
	const u32 tileH = (height + 15) / 16;

	float dofNear = std::max(ps_ssfx_wpn_dof_1.x, 0.1f);
	float dofFar = std::max(ps_ssfx_wpn_dof_1.y, dofNear + 0.5f);
	float dofRadius = clampr(ps_ssfx_wpn_dof_1.z * 8.0f, 3.0f, 16.0f);
	float dofWeight = clampr(ps_ssfx_wpn_dof_1.w, 0.0f, 1.0f);
	float dofNearBlur = clampr(ps_ssfx_wpn_dof_2, 0.0f, 1.0f);
	if (nativeAdsDofActive)
	{
		const float t = clampr((adsZoom - 0.12f) / 0.80f, 0.0f, 1.0f);
		dofWeight = t * t * (3.0f - 2.0f * t);
		if (isPipActive)
		{
			// True PIP scope lens disc is locked to CoC=0 in native_dof_coc.cs;
			// softly bokeh-blur only the peripheral world outside the optic (> 3.5m).
			dofNear = 0.55f;
			dofFar = 3.5f;
			dofRadius = 4.5f;
			dofNearBlur = 0.0f;
		}
		else
		{
			// Iron sights / reflex ADS: gently soften ultra-close rear weapon receiver without blurring the target.
			dofNear = 0.45f;
			dofFar = 1000.0f;
			dofRadius = 5.5f;
			dofNearBlur = 0.45f;
		}
	}

	SNativePostCB cb = {};
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vTileParams.set(float(tileW), float(tileH), 1.0f / float(tileW), 1.0f / float(tileH));
	cb.vDofParams1.set(dofNear, dofFar, dofRadius, dofWeight);
	cb.vDofParams2.set(dofNear, 1.0f, dofNearBlur, ps_r4_native_dof_strength);
	cb.vMblurParams.set(
		0.45f * ps_r4_native_mblur_strength,
		18.0f * ps_r4_native_mblur_strength,
		float(vc.frameIndex & 63u),
		1.25f);
	cb.vVisorParams.set(m_visorWetness, vc.fRainDensity, vc.fTimeSec, ps_r4_native_visor_rain_strength);
	const float skyLuma = vc.vHemiColor.x * 0.2126f + vc.vHemiColor.y * 0.7152f + vc.vHemiColor.z * 0.0722f;
	cb.vVisorEnv.set(asinf(clampr(vc.vCameraDir.y, -1.0f, 1.0f)), skyLuma, isIndoors ? 1.0f : 0.0f, isPipActive ? 1.0f : 0.0f);
	UpdateCB(cb);

	bool modified = false;

	// 1. Native Separable Bokeh ADS Depth of Field
	if (wantDof)
	{
		ID3D11ComputeShader* csCoc = m_csDofCoc[msaa ? 1 : 0];
		if (csCoc && m_csDofBlur)
		{
			PIX_EVENT(NATIVE_BOKEH_DOF);
			rg.Pass("NativeDoF_CoC")
				.ReadSRV(posSrv)
				.ReadSRV(motionVecSrv)
				.WriteUAV(m_cocUav)
				.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
				{
					ID3D11ShaderResourceView* srvs[2] = { posSrv, motionVecSrv };
					ctx->CSSetShader(csCoc, nullptr, 0);
					ctx->CSSetConstantBuffers(0, 1, &m_cb);
					ctx->CSSetShaderResources(0, 2, srvs);
					ctx->CSSetSamplers(0, 1, &m_smpLinearClamp);
					ctx->CSSetUnorderedAccessViews(0, 1, &m_cocUav, nullptr);
					ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
				});

			rg.Pass("NativeDoF_Blur")
				.ReadSRV(sceneSrv)
				.ReadSRV(m_cocSrv)
				.ReadSRV(stbnSrv)
				.WriteUAV(m_scratchUav)
				.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
				{
					ID3D11ShaderResourceView* srvs[3] = { sceneSrv, m_cocSrv, stbnSrv };
					ctx->CSSetShader(m_csDofBlur, nullptr, 0);
					ctx->CSSetConstantBuffers(0, 1, &m_cb);
					ctx->CSSetShaderResources(0, 3, srvs);
					ctx->CSSetSamplers(0, 1, &m_smpLinearClamp);
					ctx->CSSetUnorderedAccessViews(0, 1, &m_scratchUav, nullptr);
					ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
				});

			HW.pContext->CopyResource(sceneTex, m_scratchTex);
			modified = true;
		}
	}

	// 2. McGuire Tile-Max / Neighbor-Max Motion Blur
	if (wantMblur)
	{
		ID3D11ComputeShader* csApply = m_csMblurApply[msaa ? 1 : 0];
		if (m_csMblurTile && csApply)
		{
			PIX_EVENT(NATIVE_MBLUR);
			rg.Pass("NativeMBlur_TileMax")
				.ReadSRV(motionVecSrv)
				.WriteUAV(m_tileMaxUav)
				.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
				{
					ctx->CSSetShader(m_csMblurTile, nullptr, 0);
					ctx->CSSetConstantBuffers(0, 1, &m_cb);
					ctx->CSSetShaderResources(0, 1, &motionVecSrv);
					ctx->CSSetSamplers(0, 1, &m_smpLinearClamp);
					ctx->CSSetUnorderedAccessViews(0, 1, &m_tileMaxUav, nullptr);
					ctx->Dispatch((tileW + 7) / 8, (tileH + 7) / 8, 1);
				});

			rg.Pass("NativeMBlur_Apply")
				.ReadSRV(sceneSrv)
				.ReadSRV(posSrv)
				.ReadSRV(motionVecSrv)
				.ReadSRV(m_tileMaxSrv)
				.ReadSRV(stbnSrv)
				.WriteUAV(m_scratchUav)
				.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
				{
					ID3D11ShaderResourceView* srvs[5] = { sceneSrv, posSrv, motionVecSrv, m_tileMaxSrv, stbnSrv };
					ctx->CSSetShader(csApply, nullptr, 0);
					ctx->CSSetConstantBuffers(0, 1, &m_cb);
					ctx->CSSetShaderResources(0, 5, srvs);
					ctx->CSSetSamplers(0, 1, &m_smpLinearClamp);
					ctx->CSSetUnorderedAccessViews(0, 1, &m_scratchUav, nullptr);
					ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
				});

			HW.pContext->CopyResource(sceneTex, m_scratchTex);
			modified = true;
		}
	}

	// 3. Refractive Visor / Gasmask Raindrops
	if (wantVisor && m_csVisorRain)
	{
		PIX_EVENT(NATIVE_VISOR_RAIN);
		rg.Pass("NativeVisorRain")
			.ReadSRV(sceneSrv)
			.ReadSRV(motionVecSrv)
			.WriteUAV(m_scratchUav)
			.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
			{
				ID3D11ShaderResourceView* srvs[2] = { sceneSrv, motionVecSrv };
				ctx->CSSetShader(m_csVisorRain, nullptr, 0);
				ctx->CSSetConstantBuffers(0, 1, &m_cb);
				ctx->CSSetShaderResources(0, 2, srvs);
				ctx->CSSetSamplers(0, 1, &m_smpLinearClamp);
				ctx->CSSetUnorderedAccessViews(0, 1, &m_scratchUav, nullptr);
				ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		HW.pContext->CopyResource(sceneTex, m_scratchTex);
		modified = true;
	}

	return modified;
}
