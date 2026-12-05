#include "stdafx.h"
#include "r5_native_post.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrEngine/ShadersExternalData.h"

extern int      ps_r4_native_graphics;
extern int      ps_r4_native_dof;
extern float    ps_r4_native_dof_strength;
extern int      ps_r4_native_mblur;
extern float    ps_r4_native_mblur_strength;
extern int      ps_r4_native_visor_rain;
extern float    ps_r4_native_visor_rain_strength;
extern Fvector4 ps_ssfx_wpn_dof_1;
extern float    ps_ssfx_wpn_dof_2;

namespace
{
	static DXGI_FORMAT ToUavCompatFmt(DXGI_FORMAT fmt)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:   return DXGI_FORMAT_R8G8B8A8_UNORM;
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:   return DXGI_FORMAT_B8G8R8A8_UNORM;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
		default: return fmt;
		}
	}
}

void CNativePost::DestroySizeResources()
{
	m_cocTex.Destroy();
	m_tileMaxTex.Destroy();
	m_scratchTex.Destroy();
	m_width = m_height = 0;
	m_sceneFmt = DXGI_FORMAT_UNKNOWN;
}

void CNativePost::Destroy()
{
	DestroySizeResources();
	m_csDofCoc.reset();
	m_csDofBlur.reset();
	m_csMblurTile.reset();
	m_csMblurApply.reset();
	m_csVisorRain.reset();
	m_shadersAttempted = false;
	m_shadersReady = false;
	m_visorWetness = 0.0f;
}

bool CNativePost::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted)
		return false;
	m_shadersAttempted = true;

	using xrDX12::EShaderStage;
	using xrDX12::NativePass::CompileShader;
	m_csDofCoc     = CompileShader("native_dof_coc.cs", EShaderStage::Compute);
	m_csDofBlur    = CompileShader("native_dof_blur.cs", EShaderStage::Compute);
	m_csMblurTile  = CompileShader("native_mblur_tile.cs", EShaderStage::Compute);
	m_csMblurApply = CompileShader("native_mblur_apply.cs", EShaderStage::Compute);
	m_csVisorRain  = CompileShader("native_visor_rain.cs", EShaderStage::Compute);

	m_shadersReady = (m_csDofCoc && m_csDofBlur && m_csMblurTile && m_csMblurApply && m_csVisorRain);
	if (m_shadersReady)
		Msg("* [DX12 NativePost] Bokeh DoF / Tile-Max Motion Blur / Visor Rain initialized.");
	return m_shadersReady;
}

bool CNativePost::EnsureSizeResources(u32 width, u32 height, DXGI_FORMAT sceneFmt)
{
	const DXGI_FORMAT uavFmt = ToUavCompatFmt(sceneFmt);
	if (width == 0 || height == 0)
		return false;
	if (m_width == width && m_height == height && m_sceneFmt == uavFmt && m_scratchTex.IsValid())
		return true;

	DestroySizeResources();
	const u32 tileW = (width + 15u) / 16u;
	const u32 tileH = (height + 15u) / 16u;
	if (!m_cocTex.Create("r5_post_coc", width, height, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
		!m_tileMaxTex.Create("r5_post_tilemax", tileW, tileH, DXGI_FORMAT_R16G16_FLOAT, 1, true) ||
		!m_scratchTex.Create("r5_post_scratch", width, height, uavFmt, 1, true))
		return false;

	m_width = width;
	m_height = height;
	m_sceneFmt = uavFmt;
	return true;
}

bool CNativePost::ExecutePostPasses(
	const SR5ViewContext& vc,
	xrDX12::CDx12RenderTarget* sceneRt,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D& stbnTex,
	u32 width, u32 height,
	bool isPipActive,
	bool isIndoors)
{
	if (!ps_r4_native_graphics || vc.isSVP || !sceneRt || !posRt || !mvRt || !stbnTex.IsValid())
		return false;

	const float dt = clampr(vc.fDeltaTime, 0.001f, 0.1f);
	const float targetWet = (!isIndoors && vc.fRainDensity > 0.02f) ? clampr(vc.fRainDensity * 1.25f, 0.0f, 1.0f) : 0.0f;
	const float rate = (targetWet > m_visorWetness) ? 0.35f : 0.18f;
	m_visorWetness += (targetWet - m_visorWetness) * clampr(dt * rate, 0.0f, 1.0f);
	if (m_visorWetness < 0.004f)
		m_visorWetness = 0.0f;

	const float adsZoom = Device.m_rt_env.valid
		? Device.m_rt_env.hud_params.x
		: ((g_pGamePersistent && g_pGamePersistent->m_pGShaderConstants)
			? g_pGamePersistent->m_pGShaderConstants->hud_params.x : 0.0f);
	const bool scriptDofActive = (ps_ssfx_wpn_dof_1.w > 0.01f);
	const bool nativeAdsDofActive = (!scriptDofActive && adsZoom > 0.12f);

	const bool wantDof = (ps_r4_native_dof != 0 && ps_r4_native_dof_strength > 0.01f
		&& (scriptDofActive || nativeAdsDofActive)
		&& !(isPipActive && ps_r2_nightvision > 0));
	const bool wantMblur = (ps_r4_native_mblur != 0 && ps_r4_native_mblur_strength > 0.01f);
	const bool wantVisor = (ps_r4_native_visor_rain != 0 && ps_r4_native_visor_rain_strength > 0.01f && m_visorWetness > 0.008f);

	if (!wantDof && !wantMblur && !wantVisor)
		return false;

	if (!EnsureShaders() || !EnsureSizeResources(width, height, sceneRt->GetFormat()))
		return false;

	const u32 tileW = (width + 15u) / 16u;
	const u32 tileH = (height + 15u) / 16u;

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
			dofNear = 0.55f; dofFar = 3.5f; dofRadius = 4.5f; dofNearBlur = 0.0f;
		}
		else
		{
			dofNear = 0.45f; dofFar = 1000.0f; dofRadius = 5.5f; dofNearBlur = 0.45f;
		}
	}

	SNativePostCB cb{};
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vTileParams.set(float(tileW), float(tileH), 1.0f / float(tileW), 1.0f / float(tileH));
	cb.vDofParams1.set(dofNear, dofFar, dofRadius, dofWeight);
	cb.vDofParams2.set(dofNear, 1.0f, dofNearBlur, ps_r4_native_dof_strength);
	cb.vMblurParams.set(0.45f * ps_r4_native_mblur_strength, 18.0f * ps_r4_native_mblur_strength, float(vc.frameIndex & 63u), 1.25f);
	cb.vVisorParams.set(m_visorWetness, vc.fRainDensity, vc.fTimeSec, ps_r4_native_visor_rain_strength);
	const float skyLuma = vc.vHemiColor.x * 0.2126f + vc.vHemiColor.y * 0.7152f + vc.vHemiColor.z * 0.0722f;
	cb.vVisorEnv.set(asinf(clampr(vc.vCameraDir.y, -1.0f, 1.0f)), skyLuma, isIndoors ? 1.0f : 0.0f, isPipActive ? 1.0f : 0.0f);

	using namespace xrDX12::NativePass;
	const auto cbSlice = UploadCB(&cb, sizeof(cb));
	const xrDX12::SDescriptorIndex smp[1] = { SmpLinearClamp() };
	ID3D12GraphicsCommandList* cmd = xrDX12::CDx12Device::Instance().GetCommandList();
	bool modified = false;

	if (wantDof)
	{
		const SSrvBind cocSrvs[2] = { SSrvBind::FromRT(posRt), SSrvBind::FromRT(mvRt) };
		const SUavBind cocUav[1]  = { SUavBind::FromTex2D(m_cocTex) };
		DispatchCS(m_csDofCoc.get(), cbSlice, {}, cocSrvs, 2, cocUav, 1, smp, 1, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

		const SSrvBind blurSrvs[3] = { SSrvBind::FromRT(sceneRt), SSrvBind::FromTex2D(m_cocTex), SSrvBind::FromTex3D(stbnTex) };
		const SUavBind blurUav[1]  = { SUavBind::FromTex2D(m_scratchTex) };
		DispatchCS(m_csDofBlur.get(), cbSlice, {}, blurSrvs, 3, blurUav, 1, smp, 1, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

		m_scratchTex.CopyToRT(cmd, sceneRt);
		modified = true;
	}

	if (wantMblur)
	{
		const SSrvBind tileSrvs[1] = { SSrvBind::FromRT(mvRt) };
		const SUavBind tileUav[1]  = { SUavBind::FromTex2D(m_tileMaxTex) };
		DispatchCS(m_csMblurTile.get(), cbSlice, {}, tileSrvs, 1, tileUav, 1, smp, 1, (tileW + 7u) / 8u, (tileH + 7u) / 8u, 1u);

		const SSrvBind mbSrvs[5] = {
			SSrvBind::FromRT(sceneRt), SSrvBind::FromRT(posRt), SSrvBind::FromRT(mvRt),
			SSrvBind::FromTex2D(m_tileMaxTex), SSrvBind::FromTex3D(stbnTex)
		};
		const SUavBind mbUav[1] = { SUavBind::FromTex2D(m_scratchTex) };
		DispatchCS(m_csMblurApply.get(), cbSlice, {}, mbSrvs, 5, mbUav, 1, smp, 1, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

		m_scratchTex.CopyToRT(cmd, sceneRt);
		modified = true;
	}

	if (wantVisor)
	{
		const SSrvBind vrSrvs[2] = { SSrvBind::FromRT(sceneRt), SSrvBind::FromRT(mvRt) };
		const SUavBind vrUav[1]  = { SUavBind::FromTex2D(m_scratchTex) };
		DispatchCS(m_csVisorRain.get(), cbSlice, {}, vrSrvs, 2, vrUav, 1, smp, 1, (width + 7u) / 8u, (height + 7u) / 8u, 1u);

		m_scratchTex.CopyToRT(cmd, sceneRt);
		modified = true;
	}

	if (modified)
		ResetRCacheAfterNativePass();
	return modified;
}
