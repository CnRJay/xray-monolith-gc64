#include "stdafx.h"
#include "r4_native_world_gi.h"
#include "r4_native_graphics.h"
#include "r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"

namespace
{
	template <typename T>
	void SafeRelWgi(T*& ptr)
	{
		if (ptr)
		{
			ptr->Release();
			ptr = nullptr;
		}
	}

	ID3D11ComputeShader* CompileWgiCS(LPCSTR relPath, bool msaa, bool stereoNormals, bool sqrtHemi)
	{
		D3D_SHADER_MACRO macros[4]{};
		u32 mi = 0;
		if (msaa)          macros[mi++] = { "MSAA_SAMPLES", "1" };
		if (stereoNormals) macros[mi++] = { "GBUF_NORMAL_STEREOGRAPHIC", "1" };
		if (sqrtHemi)      macros[mi++] = { "GBUF_HEMI_SQRT", "1" };
		macros[mi] = { nullptr, nullptr };
		ID3DBlob* blob = nullptr;
		if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
			relPath, "main", "cs_5_0", mi > 0 ? macros : nullptr,
			CDX11ShaderCache::kNativeFastFlags, &blob, "NativeWorldGI"))
			return nullptr;
		ID3D11ComputeShader* cs = nullptr;
		HW.pDevice->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs);
		SafeRelWgi(blob);
		return cs;
	}

	ID3D11PixelShader* CompileWgiPS(LPCSTR relPath, bool msaa, bool stereoNormals, bool sqrtHemi)
	{
		D3D_SHADER_MACRO macros[4]{};
		u32 mi = 0;
		if (msaa)          macros[mi++] = { "MSAA_SAMPLES", "1" };
		if (stereoNormals) macros[mi++] = { "GBUF_NORMAL_STEREOGRAPHIC", "1" };
		if (sqrtHemi)      macros[mi++] = { "GBUF_HEMI_SQRT", "1" };
		macros[mi] = { nullptr, nullptr };
		ID3DBlob* blob = nullptr;
		if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
			relPath, "main", "ps_5_0", mi > 0 ? macros : nullptr,
			CDX11ShaderCache::kNativeFastFlags, &blob, "NativeWorldGI"))
			return nullptr;
		ID3D11PixelShader* ps = nullptr;
		HW.pDevice->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps);
		SafeRelWgi(blob);
		return ps;
	}

	ID3D11VertexShader* CompileWgiVS(LPCSTR relPath)
	{
		ID3DBlob* blob = nullptr;
		if (!CDX11ShaderCache::Instance().CompileOrLoadFromFile(
			relPath, "main", "vs_5_0", nullptr,
			CDX11ShaderCache::kNativeFastFlags, &blob, "NativeWorldGI"))
			return nullptr;
		ID3D11VertexShader* vs = nullptr;
		HW.pDevice->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &vs);
		SafeRelWgi(blob);
		return vs;
	}
}

CNativeWorldGI::CNativeWorldGI()
{
}

CNativeWorldGI::~CNativeWorldGI()
{
	Destroy();
}

void CNativeWorldGI::ResetHistory()
{
	m_clipValid = false;
	m_builtThisFrame = false;
	m_forceClearNext = true;
	m_giHistoryValid = false;
}

void CNativeWorldGI::DestroySizeResources()
{
	for (int i = 0; i < 2; ++i)
	{
		SafeRelWgi(m_giHalfUav[i]);
		SafeRelWgi(m_giHalfSrv[i]);
		SafeRelWgi(m_giHalfTex[i]);
	}
	m_giHistoryValid = false;
	m_width = 0;
	m_height = 0;
	m_halfW = 0;
	m_halfH = 0;
}

void CNativeWorldGI::Destroy()
{
	DestroySizeResources();

	for (int c = 0; c < 2; ++c)
	{
		for (int p = 0; p < 2; ++p)
		{
			SafeRelWgi(m_radUav[c][p]);
			SafeRelWgi(m_radSrv[c][p]);
			SafeRelWgi(m_radTex[c][p]);
			SafeRelWgi(m_normUav[c][p]);
			SafeRelWgi(m_normSrv[c][p]);
			SafeRelWgi(m_normTex[c][p]);
		}
	}

	SafeRelWgi(m_vsFullscreen);
	SafeRelWgi(m_csDecay);
	SafeRelWgi(m_csPropagate);
	for (int i = 0; i < 2; ++i)
	{
		SafeRelWgi(m_csInject[i]);
		SafeRelWgi(m_csGather[i]);
		SafeRelWgi(m_psApply[i]);
	}

	SafeRelWgi(m_cb);
	SafeRelWgi(m_specFallbackCb);
	SafeRelWgi(m_smpLinearWrap);
	SafeRelWgi(m_smpLinearClamp);
	SafeRelWgi(m_blendAdd);
	SafeRelWgi(m_rsNoCull);
	SafeRelWgi(m_dsDisable);

	m_attempted = false;
	m_ready = false;
	ResetHistory();
}

bool CNativeWorldGI::EnsureResources()
{
	if (m_ready)
		return true;
	if (m_attempted || !HW.pDevice)
		return false;
	m_attempted = true;

	D3D11_BUFFER_DESC cbd = {};
	cbd.ByteWidth = (sizeof(SWgiCB) + 15) & ~15u;
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&cbd, nullptr, &m_cb)))
		return false;

	D3D11_BUFFER_DESC scbd = {};
	scbd.ByteWidth = (sizeof(SWgiSpecFallbackCB) + 15) & ~15u;
	scbd.Usage = D3D11_USAGE_DYNAMIC;
	scbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	scbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(HW.pDevice->CreateBuffer(&scbd, nullptr, &m_specFallbackCb)))
		return false;

	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	HW.pDevice->CreateSamplerState(&sd, &m_smpLinearWrap);

	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	HW.pDevice->CreateSamplerState(&sd, &m_smpLinearClamp);

	D3D11_BLEND_DESC abd = {};
	abd.RenderTarget[0].BlendEnable = TRUE;
	abd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	abd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
	abd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	abd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	abd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	abd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	abd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
	HW.pDevice->CreateBlendState(&abd, &m_blendAdd);

	D3D11_RASTERIZER_DESC rsd = {};
	rsd.FillMode = D3D11_FILL_SOLID;
	rsd.CullMode = D3D11_CULL_NONE;
	rsd.DepthClipEnable = FALSE;
	HW.pDevice->CreateRasterizerState(&rsd, &m_rsNoCull);

	D3D11_DEPTH_STENCIL_DESC dsd = {};
	dsd.DepthEnable = FALSE;
	dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	HW.pDevice->CreateDepthStencilState(&dsd, &m_dsDisable);

	// Allocate 2 toroidal 3D radiance + normal clipmaps (64x32x64 FP16 each)
	auto createVol3D = [](ID3D11Texture3D** tex, ID3D11ShaderResourceView** srv, ID3D11UnorderedAccessView** uav) -> bool
	{
		D3D11_TEXTURE3D_DESC td = {};
		td.Width = GRID_XZ;
		td.Height = GRID_Y;
		td.Depth = GRID_XZ;
		td.MipLevels = 1;
		td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(HW.pDevice->CreateTexture3D(&td, nullptr, tex)))
			return false;
		if (FAILED(HW.pDevice->CreateShaderResourceView(*tex, nullptr, srv)))
			return false;
		if (FAILED(HW.pDevice->CreateUnorderedAccessView(*tex, nullptr, uav)))
			return false;
		return true;
	};

	for (int c = 0; c < 2; ++c)
	{
		for (int p = 0; p < 2; ++p)
		{
			if (!createVol3D(&m_radTex[c][p], &m_radSrv[c][p], &m_radUav[c][p]))
				return false;
			if (!createVol3D(&m_normTex[c][p], &m_normSrv[c][p], &m_normUav[c][p]))
				return false;
		}
	}

	bool stereoNormals = false;
	bool sqrtHemi = false;
	CNativeGraphics::DetectGBufferEncoding(stereoNormals, sqrtHemi);

	m_vsFullscreen = CompileWgiVS("r3\\native_apply.vs");
	m_csDecay = CompileWgiCS("r3\\native_gi_decay.cs", false, stereoNormals, sqrtHemi);
	m_csPropagate = CompileWgiCS("r3\\native_gi_propagate.cs", false, stereoNormals, sqrtHemi);
	m_csInject[0] = CompileWgiCS("r3\\native_gi_inject.cs", false, stereoNormals, sqrtHemi);
	m_csInject[1] = CompileWgiCS("r3\\native_gi_inject.cs", true, stereoNormals, sqrtHemi);
	m_csGather[0] = CompileWgiCS("r3\\native_gi_gather.cs", false, stereoNormals, sqrtHemi);
	m_csGather[1] = CompileWgiCS("r3\\native_gi_gather.cs", true, stereoNormals, sqrtHemi);
	m_psApply[0] = CompileWgiPS("r3\\native_gi_apply.ps", false, stereoNormals, sqrtHemi);
	m_psApply[1] = CompileWgiPS("r3\\native_gi_apply.ps", true, stereoNormals, sqrtHemi);

	m_ready = (m_vsFullscreen && m_csDecay && m_csPropagate && m_csInject[0] && m_csGather[0] && m_psApply[0]);
	if (m_ready)
		Msg("* [NativeWorldGI] 2-Cascade 64x32x64 World-Space Radiance Clipmap GI & Local Specular IBL initialized.");
	return m_ready;
}

bool CNativeWorldGI::EnsureSizeResources(u32 width, u32 height)
{
	if (width == 0 || height == 0 || !HW.pDevice)
		return false;
	const u32 halfW = std::max(width / 2u, 1u);
	const u32 halfH = std::max(height / 2u, 1u);
	if (m_width == width && m_height == height && m_halfW == halfW && m_halfH == halfH && m_giHalfTex[1])
		return true;

	DestroySizeResources();

	D3D11_TEXTURE2D_DESC td = {};
	td.Width = halfW;
	td.Height = halfH;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	for (int i = 0; i < 2; ++i)
	{
		if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &m_giHalfTex[i])) ||
			FAILED(HW.pDevice->CreateShaderResourceView(m_giHalfTex[i], nullptr, &m_giHalfSrv[i])) ||
			FAILED(HW.pDevice->CreateUnorderedAccessView(m_giHalfTex[i], nullptr, &m_giHalfUav[i])))
		{
			DestroySizeResources();
			return false;
		}
	}

	m_width = width;
	m_height = height;
	m_halfW = halfW;
	m_halfH = halfH;
	return true;
}

void CNativeWorldGI::UpdateCB(const SWgiCB& cb)
{
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (SUCCEEDED(HW.pContext->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
	{
		CopyMemory(mapped.pData, &cb, sizeof(cb));
		HW.pContext->Unmap(m_cb, 0);
	}
}

void CNativeWorldGI::Dispatch(
	CRenderGraph& rg,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	ID3D11ShaderResourceView* accumSrv,
	ID3D11ShaderResourceView* mvSrv,
	ID3D11ShaderResourceView* stbnSrv,
	ID3D11ShaderResourceView* dynLightsSrv,
	u32 dynLightCount,
	u32 width, u32 height,
	bool msaa)
{
	m_builtThisFrame = false;

	if (!ps_r4_native_graphics || !ps_r4_native_world_gi || ps_r4_native_world_gi_intensity <= 0.001f)
		return;
	if (!posSrv || !colorSrv || !accumSrv || !mvSrv || !stbnSrv)
		return;
	if (!EnsureResources() || !EnsureSizeResources(width, height))
		return;

	const SRenderViewContext& vc = rg.GetViewContext();
	if (vc.isSVP)
		return;

	// Detect camera teleport / level transition -> clean flush of both 3D clipmaps
	if (!m_clipValid || vc.vCameraPos.distance_to(m_prevCamPos) > 24.0f)
		m_forceClearNext = true;
	m_prevCamPos = vc.vCameraPos;

	auto snapOrigin = [](const Fvector& pos, float voxXZ, float voxY) -> Fvector {
		return Fvector{
			floorf(pos.x / voxXZ + 0.5f) * voxXZ,
			floorf(pos.y / voxY + 0.5f) * voxY,
			floorf(pos.z / voxXZ + 0.5f) * voxXZ
		};
	};

	// Cascade 1 covers mid-distance bounce and changes slowly, so it updates every other frame.
	// Skipped frames keep the origin its contents were built with.
	const bool updateClip1 = m_forceClearNext || (m_frameCounter & 1u) == 0u;

	const Fvector curOrigin[2] = {
		snapOrigin(vc.vCameraPos, CLIP0_VOX_XZ, CLIP0_VOX_Y),
		updateClip1 ? snapOrigin(vc.vCameraPos, CLIP1_VOX_XZ, CLIP1_VOX_Y) : m_prevOrigin[1]
	};
	if (m_forceClearNext)
	{
		m_prevOrigin[0] = curOrigin[0];
		m_prevOrigin[1] = curOrigin[1];
		m_giHistoryValid = false;
	}

	// Fade by elapsed time, not per frame, so light memory lasts the same at any frame rate
	const float frameDt = clampr(vc.fDeltaTime, 0.0f, 0.1f);
	m_clip1Dt = _min(m_clip1Dt + frameDt, 0.2f);
	const float clipDt[2] = { frameDt, m_clip1Dt };
	constexpr float RADIANCE_FADE_SEC = 0.8f;
	constexpr float OCCUPANCY_FADE_SEC = 3.0f;

	// Build base constant buffer
	SWgiCB cb = {};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vHalfParams.set(float(m_halfW), float(m_halfH), 1.0f / float(m_halfW), 1.0f / float(m_halfH));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vClip0Origin.set(curOrigin[0].x, curOrigin[0].y, curOrigin[0].z, CLIP0_VOX_XZ);
	cb.vClip0Prev.set(m_prevOrigin[0].x, m_prevOrigin[0].y, m_prevOrigin[0].z, CLIP0_VOX_Y);
	cb.vClip1Origin.set(curOrigin[1].x, curOrigin[1].y, curOrigin[1].z, CLIP1_VOX_XZ);
	cb.vClip1Prev.set(m_prevOrigin[1].x, m_prevOrigin[1].y, m_prevOrigin[1].z, CLIP1_VOX_Y);
	cb.vSunDirWorld.set(-vc.vSunDirWorld.x, -vc.vSunDirWorld.y, -vc.vSunDirWorld.z, vc.bSunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, vc.fRainDensity);
	cb.vSkyColor.set(vc.vHemiColor.x, vc.vHemiColor.y, vc.vHemiColor.z, ps_ssfx_is_underground ? 1.0f : 0.0f);
	cb.vParams.set(
		clampr(ps_r4_native_world_gi_intensity, 0.0f, 3.0f),
		float(m_frameCounter & 15u),
		float(dynLightsSrv ? std::min(dynLightCount, 48u) : 0u),
		updateClip1 ? 1.0f : 0.0f);
	cb.mPrevViewProj = m_prevViewProj;
	cb.vTemporal.set(m_giHistoryValid ? 0.90f : 0.0f, m_giHistoryValid ? float(m_frameCounter & 63u) : 0.0f, 0.0f, 0.0f);

	const u32 volGX = GRID_XZ / 4u;
	const u32 volGY = GRID_Y / 4u;
	const u32 volGZ = GRID_XZ / 4u;

	PIX_EVENT(NATIVE_WORLD_GI);

	// ------------------------------------------------------------------------
	// Pass 1A: Toroidal Eviction + Temporal Decay + Off-Screen Dynamic Light Injection (Cascade 0 & 1)
	// ------------------------------------------------------------------------
	u32 decayedRad[2]{};
	u32 decayedNorm[2]{};
	for (u32 c = 0; c < 2; ++c)
	{
		if (c == 1u && !updateClip1)
		{
			decayedRad[c] = m_radCur[c];
			decayedNorm[c] = m_normCur[c];
			continue;
		}

		const u32 prevR = m_radCur[c];
		const u32 nextR = 1u - prevR;
		const u32 prevN = m_normCur[c];
		const u32 nextN = 1u - prevN;

		cb.vCascadeSel.set(float(c), m_forceClearNext ? 1.0f : 0.0f,
			expf(-clipDt[c] / OCCUPANCY_FADE_SEC), expf(-clipDt[c] / RADIANCE_FADE_SEC));
		UpdateCB(cb);

		rg.Pass(c == 0u ? "WorldGI_Decay_C0" : "WorldGI_Decay_C1")
			.ReadSRV(m_radSrv[c][prevR])
			.ReadSRV(m_normSrv[c][prevN])
			.ReadSRV(dynLightsSrv)
			.WriteUAV(m_radUav[c][nextR])
			.WriteUAV(m_normUav[c][nextN])
			.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
			{
				ID3D11ShaderResourceView* srvs[3] = { m_radSrv[c][prevR], m_normSrv[c][prevN], dynLightsSrv };
				ID3D11UnorderedAccessView* uavs[2] = { m_radUav[c][nextR], m_normUav[c][nextN] };
				ctx->CSSetShader(m_csDecay, nullptr, 0);
				ctx->CSSetConstantBuffers(0, 1, &m_cb);
				ctx->CSSetShaderResources(0, 3, srvs);
				ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
				ctx->Dispatch(volGX, volGY, volGZ);
			});

		decayedRad[c] = nextR;
		decayedNorm[c] = nextN;
		m_normCur[c] = nextN;
	}

	// ------------------------------------------------------------------------
	// Pass 1B: Quarter-Res Screen-Space Surfel Injection into Both Cascades
	// ------------------------------------------------------------------------
	ID3D11ComputeShader* csInject = m_csInject[msaa ? 1 : 0];
	if (csInject)
	{
		const u32 qW = (width + 3u) / 4u;
		const u32 qH = (height + 3u) / 4u;
		rg.Pass("WorldGI_InjectSurfels")
			.ReadSRV(posSrv)
			.ReadSRV(colorSrv)
			.ReadSRV(accumSrv)
			.ReadSRV(mvSrv)
			.WriteUAV(m_radUav[0][decayedRad[0]])
			.WriteUAV(m_normUav[0][decayedNorm[0]])
			.WriteUAV(m_radUav[1][decayedRad[1]])
			.WriteUAV(m_normUav[1][decayedNorm[1]])
			.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
			{
				ID3D11ShaderResourceView* srvs[4] = { posSrv, colorSrv, accumSrv, mvSrv };
				ID3D11UnorderedAccessView* uavs[4] = {
					m_radUav[0][decayedRad[0]], m_normUav[0][decayedNorm[0]],
					m_radUav[1][decayedRad[1]], m_normUav[1][decayedNorm[1]]
				};
				ctx->CSSetShader(csInject, nullptr, 0);
				ctx->CSSetConstantBuffers(0, 1, &m_cb);
				ctx->CSSetShaderResources(0, 4, srvs);
				ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
				ctx->Dispatch((qW + 7u) / 8u, (qH + 7u) / 8u, 1u);
			});
	}

	// ------------------------------------------------------------------------
	// Pass 2: Anisotropic Wall-Leak-Free 3D Multi-Bounce Radiance Propagation (Cascade 0 & 1)
	// ------------------------------------------------------------------------
	for (u32 c = 0; c < (updateClip1 ? 2u : 1u); ++c)
	{
		const u32 srcR = decayedRad[c];
		const u32 dstR = 1u - srcR;

		cb.vCascadeSel.set(float(c), 0.0f, (c == 0u) ? 0.74f : 0.70f, 0.95f);
		UpdateCB(cb);

		rg.Pass(c == 0u ? "WorldGI_Propagate_C0" : "WorldGI_Propagate_C1")
			.ReadSRV(m_radSrv[c][srcR])
			.ReadSRV(m_normSrv[c][m_normCur[c]])
			.WriteUAV(m_radUav[c][dstR])
			.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
			{
				ID3D11ShaderResourceView* srvs[2] = { m_radSrv[c][srcR], m_normSrv[c][m_normCur[c]] };
				ctx->CSSetShader(m_csPropagate, nullptr, 0);
				ctx->CSSetConstantBuffers(0, 1, &m_cb);
				ctx->CSSetShaderResources(0, 2, srvs);
				ctx->CSSetUnorderedAccessViews(0, 1, &m_radUav[c][dstR], nullptr);
				ctx->Dispatch(volGX, volGY, volGZ);
			});

		m_radCur[c] = dstR;
	}

	// ------------------------------------------------------------------------
	// Pass 3: Half-Res World-Space Diffuse GI Cone Raymarch + Temporal Accumulation
	// ------------------------------------------------------------------------
	ID3D11ComputeShader* csGather = m_csGather[msaa ? 1 : 0];
	const u32 giPrev = m_giCur;
	const u32 giNext = 1u - giPrev;
	if (csGather)
	{
		rg.Pass("WorldGI_ConeGather")
			.ReadSRV(posSrv)
			.ReadSRV(mvSrv)
			.ReadSRV(m_radSrv[0][m_radCur[0]])
			.ReadSRV(m_radSrv[1][m_radCur[1]])
			.ReadSRV(stbnSrv)
			.ReadSRV(m_giHalfSrv[giPrev])
			.WriteUAV(m_giHalfUav[giNext])
			.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
			{
				ID3D11ShaderResourceView* srvs[6] = {
					posSrv, mvSrv,
					m_radSrv[0][m_radCur[0]], m_radSrv[1][m_radCur[1]],
					stbnSrv, m_giHalfSrv[giPrev]
				};
				ctx->CSSetShader(csGather, nullptr, 0);
				ctx->CSSetConstantBuffers(0, 1, &m_cb);
				ctx->CSSetShaderResources(0, 6, srvs);
				ctx->CSSetSamplers(0, 1, &m_smpLinearWrap);
				ctx->CSSetUnorderedAccessViews(0, 1, &m_giHalfUav[giNext], nullptr);
				ctx->Dispatch((m_halfW + 7u) / 8u, (m_halfH + 7u) / 8u, 1u);
			});
		m_giCur = giNext;
		m_giHistoryValid = true;
	}

	// Update tiny Local Specular IBL fallback CB for native_ssr_trace.cs
	if (m_specFallbackCb)
	{
		D3D11_MAPPED_SUBRESOURCE smapped = {};
		if (SUCCEEDED(HW.pContext->Map(m_specFallbackCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &smapped)))
		{
			SWgiSpecFallbackCB scb = {};
			scb.vClip0Origin.set(curOrigin[0].x, curOrigin[0].y, curOrigin[0].z, CLIP0_VOX_XZ);
			scb.vClip0Extra.set(CLIP0_VOX_Y, 1.0f, clampr(ps_r4_native_world_gi_intensity, 0.25f, 2.5f), 0.0f);
			scb.vClip1Origin.set(curOrigin[1].x, curOrigin[1].y, curOrigin[1].z, CLIP1_VOX_XZ);
			scb.vClip1Extra.set(CLIP1_VOX_Y, 0.0f, 0.0f, 0.0f);
			CopyMemory(smapped.pData, &scb, sizeof(scb));
			HW.pContext->Unmap(m_specFallbackCb, 0);
		}
	}

	m_prevOrigin[0] = curOrigin[0];
	m_prevOrigin[1] = curOrigin[1];
	if (updateClip1)
		m_clip1Dt = 0.0f;
	m_prevViewProj = vc.mViewProj;
	m_forceClearNext = false;
	m_clipValid = true;
	m_builtThisFrame = true;
	++m_frameCounter;
}

void CNativeWorldGI::ApplyToAccumulator(
	CRenderGraph& rg,
	ID3D11RenderTargetView* accumRtv,
	ID3D11ShaderResourceView* posSrv,
	ID3D11ShaderResourceView* colorSrv,
	ID3D11ShaderResourceView* gtaoSrv,
	u32 width, u32 height,
	bool msaa)
{
	if (!m_builtThisFrame || !accumRtv || !posSrv || !colorSrv || !gtaoSrv || !m_giHalfSrv[m_giCur])
		return;
	ID3D11PixelShader* ps = m_psApply[msaa ? 1 : 0];
	if (!ps || !m_vsFullscreen)
		return;

	PIX_EVENT(NATIVE_WORLD_GI_APPLY);
	rg.Pass("WorldGI_Apply")
		.ReadSRV(m_giHalfSrv[m_giCur])
		.ReadSRV(posSrv)
		.ReadSRV(colorSrv)
		.ReadSRV(gtaoSrv)
		.WriteRTV(accumRtv)
		.Execute(HW.pContext, [&](ID3D11DeviceContext* ctx)
		{
			SNativePassStateGuard guard(ctx, 4u, true);

			D3D11_VIEWPORT vp = {};
			vp.Width = float(width);
			vp.Height = float(height);
			vp.MaxDepth = 1.0f;

			ctx->RSSetViewports(1, &vp);
			ctx->RSSetState(m_rsNoCull);
			ctx->OMSetDepthStencilState(m_dsDisable, 0);
			const float bf[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			ctx->OMSetBlendState(m_blendAdd, bf, 0xFFFFFFFF);
			ctx->OMSetRenderTargets(1, &accumRtv, nullptr);

			ctx->IASetInputLayout(nullptr);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->VSSetShader(m_vsFullscreen, nullptr, 0);
			ctx->GSSetShader(nullptr, nullptr, 0);
			ctx->HSSetShader(nullptr, nullptr, 0);
			ctx->DSSetShader(nullptr, nullptr, 0);
			ctx->PSSetShader(ps, nullptr, 0);
			ctx->PSSetConstantBuffers(0, 1, &m_cb);

			ID3D11ShaderResourceView* srvs[4] = { m_giHalfSrv[m_giCur], posSrv, colorSrv, gtaoSrv };
			ctx->PSSetShaderResources(0, 4, srvs);
			ctx->PSSetSamplers(0, 1, &m_smpLinearClamp);
			ctx->Draw(3, 0);
		});
}
