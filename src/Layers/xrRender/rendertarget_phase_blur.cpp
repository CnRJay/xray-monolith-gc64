#include "stdafx.h"


IC bool SortLights(light* i, light* j)
{
	if (i->sss_priority != j->sss_priority)
		return i->sss_priority < j->sss_priority;
	return i->distance < j->distance;
}

void CRenderTarget::phase_blur()
{
	//Get common data
	u32 Offset = 0;
	float d_Z = EPS_S;
	float d_W = 1.0f;
	u32 C = color_rgba(0, 0, 0, 255);

	//Full resolution
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	Fvector2 p0, p1;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);
#else
	p0.set(0.5f / w, 0.5f / h);
	p1.set((w + 0.5f) / w, (h + 0.5f) / h);
#endif

	///////////////////////////////////////////////////////////////////////////////////
	////Horizontal blur
	///////////////////////////////////////////////////////////////////////////////////
	w = float(Device.m_rt_view.dwWidth) * 0.5f;
	h = float(Device.m_rt_view.dwHeight) * 0.5f;

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	u_setrt(rt_blur_h_2, 0, 0, 0);
#else
	u_setrt(rt_blur_h_2, 0, 0, rt_blur_2_zb);
#endif
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_blur->E[0]);
	RCache.set_c("blur_params", 1.0, 0.0, w, h);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////////////
	////Final blur
	///////////////////////////////////////////////////////////////////////////////////
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	u_setrt(rt_blur_2, 0, 0, 0);
#else
	u_setrt(rt_blur_2, 0, 0, rt_blur_2_zb);
#endif
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_blur->E[1]);
	RCache.set_c("blur_params", 0.0, 1.0, w, h);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////////////
	////Horizontal blur / Half res
	///////////////////////////////////////////////////////////////////////////////////
	w = float(Device.m_rt_view.dwWidth) * 0.25f;
	h = float(Device.m_rt_view.dwHeight) * 0.25f;

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	u_setrt(rt_blur_h_4, 0, 0, 0);
#else
	u_setrt(rt_blur_h_4, 0, 0, rt_blur_4_zb);
#endif
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_blur->E[2]);
	RCache.set_c("blur_params", 1.0, 0.0, w, h);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////////////
	////Final blur
	///////////////////////////////////////////////////////////////////////////////////
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	u_setrt(rt_blur_4, 0, 0, 0);
#else
	u_setrt(rt_blur_4, 0, 0, rt_blur_4_zb);
#endif
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_blur->E[3]);
	RCache.set_c("blur_params", 0.0, 1.0, w, h);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////////////
	////Horizontal blur
	///////////////////////////////////////////////////////////////////////////////////
	w = float(Device.m_rt_view.dwWidth) * 0.125f;
	h = float(Device.m_rt_view.dwHeight) * 0.125f;

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	u_setrt(rt_blur_h_8, 0, 0, 0);
#else
	u_setrt(rt_blur_h_8, 0, 0, rt_blur_8_zb);
#endif
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_blur->E[4]);
	RCache.set_c("blur_params", 1.0, 0.0, w, h);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////////////
	////Final blur
	///////////////////////////////////////////////////////////////////////////////////
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	u_setrt(rt_blur_8, 0, 0, 0);
#else
	u_setrt(rt_blur_8, 0, 0, rt_blur_8_zb);
#endif
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_blur->E[5]);
	RCache.set_c("blur_params", 0.0, 1.0, w, h);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////////////
};

#if defined(USE_DX11) || defined(USE_DX12)

#if defined(USE_DX12)
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_rt.h"
#define SSFX_COPY_RT(dst, src) copy_rt((dst), (src))
#define SSFX_CLEAR_RT(rt, rgba) clear_rt_neutral((rt), (rgba)[0], (rgba)[1], (rgba)[2], (rgba)[3])
#define SSFX_GEN_MIPS(rt) do { \
	auto& _dev = xrDX12::CDx12Device::Instance(); \
	if ((rt) && (rt)->pSurface && (rt)->pSurface->renderTarget && _dev.IsFrameActive() && _dev.GetCommandList()) { \
		RCache.unbind_texture(&*(rt)->pTexture); \
		(rt)->pSurface->renderTarget->GenerateMips(_dev.GetCommandList()); \
	} \
} while (0)
#define SSFX_COPY_BEGIN(kind, bytes) ((void)0)
#define SSFX_COPY_END(kind) ((void)0)
#else
static inline void ssfx_copy_rt_dx11(const ref_rt& dst, const ref_rt& src)
{
	if (!dst || !src || !dst->pTexture || !src->pTexture)
		return;
	ID3DBaseTexture* dst_s = dst->pTexture->surface_get();
	ID3DBaseTexture* src_s = src->pTexture->surface_get();
	if (dst_s && src_s)
		HW.pContext->CopyResource(dst_s, src_s);
	_RELEASE(dst_s);
	_RELEASE(src_s);
}
#define SSFX_COPY_RT(dst, src) ssfx_copy_rt_dx11((dst), (src))
#define SSFX_CLEAR_RT(rt, rgba) HW.pContext->ClearRenderTargetView((rt)->pRT, (rgba))
#define SSFX_GEN_MIPS(rt) do { \
	if ((rt) && (rt)->pTexture && (rt)->pTexture->get_SRView()) \
		HW.pContext->GenerateMips((rt)->pTexture->get_SRView()); \
} while (0)
#define SSFX_COPY_BEGIN(kind, bytes) svp_copy_begin((kind), (bytes))
#define SSFX_COPY_END(kind) svp_copy_end((kind))
#endif

void CRenderTarget::phase_ssfx_ssr()
{
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	float ScaleFactor = std::min(std::max(ps_ssfx_ssr.x, 1.0f), 2.0f);

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);


	// GLOSS /////////////////////////////////////////////////////////////////
	u_setrt(rt_ssfx_temp3, 0, 0, baseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_ssr->E[5]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	///////////////////////////////////////////////////////////////////////////

	p1.set(1.0f / ScaleFactor, 1.0f / ScaleFactor);

	// Fill VB
	float scale_X = w / ScaleFactor;
	float scale_Y = h / ScaleFactor;

	// SSR ///////////////////////////////////////////////////////////
	u_setrt(rt_ssfx, 0, 0, baseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	if (ScaleFactor > 1.0f)
		set_viewport_size(HW.pContext, scale_X, scale_Y);

	//Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	//Set pass
	RCache.set_Element(s_ssfx_ssr->E[0]);
	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	RCache.set_c("cam_pos", ::Random.randF(-1.0, 1.0), ::Random.randF(-1.0, 1.0), 0.0f, 0.0f);

	RCache.set_c("ssr_setup", ps_ssfx_ssr);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	// COPY SSR RESULT ( ACC ) ////////////////////////////////////////////
	SSFX_COPY_BEGIN(SVP_CP_HIST, rt_copy_bytes(rt_ssfx_ssr));
	SSFX_COPY_RT(rt_ssfx_ssr, rt_ssfx);
	SSFX_COPY_END(SVP_CP_HIST);

	// Disable/Enable Blur if the value is <= 0
	//if (ps_ssfx_ssr.y > 0 || ps_ssfx_ssr.x > 1.0)
	{
		// BLUR PHASE 1 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp, 0, 0, baseZB);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_ssr->E[1]);
		RCache.set_c("blur_params", 1.0, 0.0, scale_X, scale_Y);
		RCache.set_c("ssr_setup", ps_ssfx_ssr);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


		// BLUR PHASE 2 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp2, 0, 0, baseZB);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_ssr->E[2]);
		RCache.set_c("blur_params", 0.0, 1.0, w, h);
		RCache.set_c("ssr_setup", ps_ssfx_ssr);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// COMBINE //////////////////////////////////////////////////////////
	// Reset Viewport
	if (ScaleFactor > 1.0f)
		set_viewport_size(HW.pContext, w, h);

	p1.set(1.0f, 1.0f);

	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
	else
		u_setrt(rt_Generic_0_r, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_ssr->E[3]);
	RCache.set_c("ssr_setup", ps_ssfx_ssr);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
};

void CRenderTarget::phase_ssfx_volumetric_blur()
{
	// Be careful and clear the buffer ( rt_Generic_2 contain unspeakable stuff if no volumetric is written )
	if (!m_bHasActiveVolumetric)
	{
		FLOAT ColorRGBA[4] = { 0.0, 0.0, 0.0, 0.0 };
		SSFX_CLEAR_RT(rt_Generic_2, ColorRGBA);
	}

	if (!m_bHasActiveVolumetric_spot)
	{
		FLOAT ColorRGBA[4] = { 0.0, 0.0, 0.0, 0.0 };
		SSFX_CLEAR_RT(rt_ssfx_volumetric, ColorRGBA);
		return;
	}

	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	FVF::TL* pv;
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	// Volumetric always at volsize res, default 1/8
	set_viewport_size(HW.pContext, w / RImplementation.o.volsize, h / RImplementation.o.volsize);

	ref_rt* rt_VolBlur[2] = { &rt_ssfx_volumetric_tmp, &rt_ssfx_volumetric };
	int pixelsize[4] = { 0, 1, 1, 2 }; // half pixel + pixelsize
	float pixelscale[4] = { 2.0f, 0.5f, 2.0f, 0.5f };

	// BLUR ///////////////////////////////////////////////////////////////////
	for (int b = 0; b < 4; b++)
	{
		u_setrt(*rt_VolBlur[b % 2], 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
		pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
		pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
		pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_volumetric_blur->E[b % 2]);
		RCache.set_c("blur_setup", w / RImplementation.o.volsize, h / RImplementation.o.volsize, pixelsize[b], pixelscale[b]);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// Restore Viewport
	set_viewport_size(HW.pContext, w, h);

	// COMBINE ////////////////////////////////////////////////////////////////
	u_setrt(rt_ssfx_accum, 0, 0, NULL);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_volumetric_blur->E[5]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	SSFX_COPY_BEGIN(SVP_CP_PASS, rt_copy_bytes(rt_Generic_2));
	SSFX_COPY_RT(rt_Generic_2, rt_ssfx_accum);
	SSFX_COPY_END(SVP_CP_PASS);
};

void CRenderTarget::phase_ssfx_water_blur()
{
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(0.5f, 0.5f);

	set_viewport_size(HW.pContext, w / 2, h / 2);

	const float water_res = _max(ps_ssfx_water.x, 1.0f);

	if (ps_ssfx_water.y > 0)
	{
		// BLUR PHASE 1 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp2, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_water_blur->E[0]);
		RCache.set_c("blur_setup", 1, 0, 0, 2.0f / water_res);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

		// BLUR PHASE 2 //////////////////////////////////////////////////////////
		u_setrt(rt_ssfx_temp, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_water_blur->E[1]);
		RCache.set_c("blur_setup", 0, 1, 0, 1.0f);

		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
	else
	{
		SSFX_COPY_RT(rt_ssfx_temp2, rt_ssfx_temp);

		u_setrt(rt_ssfx_temp, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_water_blur->E[2]);
		RCache.set_c("blur_setup", 0, 0, 0, 2.0f / water_res);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	set_viewport_size(HW.pContext, w, h);
	p1.set(1.0f, 1.0f);

};

void CRenderTarget::phase_ssfx_water_waves()
{
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	u32 w = Device.m_rt_view.dwWidth;
	u32 h = Device.m_rt_view.dwHeight;

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	float wind_anim_w = 0.0f;
	float wind_velocity = 0.0f;
	if (CRenderThread::IsOnRenderThread() && Device.m_rt_env.valid)
	{
		wind_anim_w = Device.m_rt_env.wind_anim.w;
		wind_velocity = Device.m_rt_env.wind_velocity;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		wind_anim_w = g_pGamePersistent->Environment().wind_anim.w;
		wind_velocity = g_pGamePersistent->Environment().CurrentEnv->wind_velocity;
	}

#if defined(USE_DX11) || defined(USE_DX12)
	if (RImplementation.o.ssfx_water_waves_build && rt_ssfx_water_waves_tmp && rt_ssfx_water_waves)
	{
		set_viewport_size(HW.pContext, 256, 256);

		// Pass 1: procedural height waves -> rt_ssfx_water_waves_tmp
		u_setrt(rt_ssfx_water_waves_tmp, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		RCache.set_Element(s_ssfx_water_blur->E[5]);
		RCache.set_c("wind_setup", wind_anim_w, wind_velocity, 0, 0);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

		// Pass 2: normal build -> rt_ssfx_water_waves + GenerateMips
		u_setrt(rt_ssfx_water_waves, 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
		pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
		pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
		pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		RCache.set_Element(s_ssfx_water_blur->E[4]);
		RCache.set_c("wind_setup", wind_anim_w, wind_velocity, 0, 0);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

		// Unbind rt_ssfx_water_waves from RTV0 before GenerateMips so D3D11 never sees an RTV/SRV hazard
#if !defined(USE_DX12)
		RCache.set_RT(nullptr, 0);
		RCache.set_ZB(nullptr);
#endif
		SSFX_GEN_MIPS(rt_ssfx_water_waves);

		set_viewport_size(HW.pContext, float(w), float(h));
		return;
	}
#endif

	set_viewport_size(HW.pContext, 512, 512);

	u_setrt(rt_ssfx_water_waves, 0, 0, NULL);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_water_blur->E[5]);
	RCache.set_c("wind_setup", wind_anim_w, wind_velocity, 0, 0);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	set_viewport_size(HW.pContext, float(w), float(h));
};

#if defined(USE_DX11) || defined(USE_DX12)
void CRenderTarget::phase_ssfx_special_pos()
{
	if (!s_ssfx_special_pos || !rt_ssfx_pos_special)
		return;

	PIX_EVENT(phase_ssfx_special_pos);
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);

	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	u_setrt(rt_ssfx_pos_special, 0, 0, NULL);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ssfx_special_pos->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}

bool CRenderTarget::phase_ssfx_build_terrain()
{
	if (!s_ssfx_terrain || !rt_ssfx_terrain_height)
		return false;

	ShaderElement* E = s_ssfx_terrain->E[0]._get();
	if (!E || E->passes.empty() || !E->passes[0] || !E->passes[0]->T)
		return false;

#if defined(USE_DX11) || defined(USE_DX12)
	// Ensure all 4 terrain height/detail source textures have finished async loading before baking
	// into $user$ssfx_terrain_h; otherwise apply_load() would bind NULL and permanently bake zeros.
	bool allLoaded = true;
	for (auto& entry : *E->passes[0]->T)
	{
		CTexture* T = entry.second._get();
		if (!T || T->IsLoaded())
			continue;
		allLoaded = false;
		T->QueueAsyncLoad();
	}
	if (!allLoaded)
		return false;
#endif

	PIX_EVENT(phase_ssfx_build_terrain);
	u32 Offset = 0;
	u32 C = color_rgba(255, 255, 255, 255);
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	u_setrt(rt_ssfx_terrain_height, nullptr, nullptr, nullptr);
	set_viewport_size(HW.pContext, 2048.0f, 2048.0f);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ssfx_terrain->E[0]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

#if defined(USE_DX11) || defined(USE_DX12)
	RCache.set_RT(nullptr, 0);
#endif
	SSFX_GEN_MIPS(rt_ssfx_terrain_height);

	set_viewport_size(HW.pContext, w, h);
	return true;
}

void CRenderTarget::phase_ssfx_rain_ripples()
{
	const float rain_density = (CRenderThread::IsOnRenderThread() && Device.m_rt_env.valid)
		? Device.m_rt_env.rain_density
		: ((g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
			? g_pGamePersistent->Environment().CurrentEnv->rain_density
			: 0.0f);
	if (rain_density < EPS_L)
		return;
	if (!s_ssfx_rain || !rt_ssfx_rain_ripples || !rt_ssfx_rain_ripples_prev)
		return;

	PIX_EVENT(phase_ssfx_rain_ripples);
	u32 Offset = 0;
	u32 C = color_rgba(0, 0, 0, 255);
	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	set_viewport_size(HW.pContext, 512.0f, 512.0f);

	FVF::TL* pv;
	ref_rt* rt_Ripples[2] = { &rt_ssfx_rain_ripples, &rt_ssfx_rain_ripples_prev };

	// Two simulation substeps per frame
	for (int b = 0; b < 2; b++)
	{
		u_setrt(*rt_Ripples[b], 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, d_Z, d_W, C, 0.0f, 1.0f); pv++;
		pv->set(0, 0, d_Z, d_W, C, 0.0f, 0.0f); pv++;
		pv->set(w, h, d_Z, d_W, C, 1.0f, 1.0f); pv++;
		pv->set(w, 0, d_Z, d_W, C, 1.0f, 0.0f); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		RCache.set_Element(s_ssfx_rain->E[2 + b]);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	// Build normal map from ripple heights + mipmaps
	u_setrt(rt_ssfx_rain_ripples, 0, 0, NULL);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, d_Z, d_W, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, d_Z, d_W, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, d_Z, d_W, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	RCache.set_Element(s_ssfx_rain->E[4]);
	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

#if !defined(USE_DX12)
	RCache.set_RT(nullptr, 0);
	RCache.set_ZB(nullptr);
#endif
	SSFX_GEN_MIPS(rt_ssfx_rain_ripples);

	set_viewport_size(HW.pContext, w, h);
}
#endif

void CRenderTarget::phase_ssfx_sss()
{
	PIX_EVENT(SSFX_SSS);
	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(255, 255, 255, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	// Buffer must be cleared for svp scissor hack
	FLOAT ColorRGBA[4] = { 1.0, 1.0, 1.0, 1.0 };
	SSFX_CLEAR_RT(rt_ssfx, ColorRGBA);
	u_setrt(rt_ssfx, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss->E[0]);

	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	RCache.set_c("ssfx_sss", ps_ssfx_sss);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


	// BLUR
	u_setrt(rt_ssfx_temp, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss->E[1]);

	RCache.set_c("blur_setup", 0, 1, 0, 0);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


	// BLUR
	u_setrt(rt_ssfx_temp2, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss->E[2]);

	RCache.set_c("blur_setup", 1, 0, 2, 0);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);


	SSFX_COPY_BEGIN(SVP_CP_PASS, rt_copy_bytes(rt_ssfx_sss));
	SSFX_COPY_RT(rt_ssfx_sss, rt_ssfx_temp2);
	SSFX_COPY_END(SVP_CP_PASS);

};

void CRenderTarget::phase_ssfx_sss_ext(light_Package& LP)
{
	PIX_EVENT(SSFX_SSS_EXT);
	static shared_str strLights("lights_data");
	static xrCriticalSection s_sss_light_slot_cs;
	static light* LightSlot[8];
	static u32 sss_currentframe;

    static auto OnLightDestroy = [](light* l)
    {
        xrCriticalSectionGuard guard(s_sss_light_slot_cs);
        for (int i = 0; i < 8; i++)
        {
            if (LightSlot[i] == l)
                LightSlot[i] = nullptr;
        }
    };

	void* LightData;

	//Constants
	u32 Offset = 0;
	u32 C = color_rgba(255, 255, 255, 255);

	float d_Z = EPS_S;
	float d_W = 1.0f;
	float w = Device.m_rt_view.dwWidth;
	float h = Device.m_rt_view.dwHeight;

	Fvector2 p0, p1;
	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	// Buffer must be cleared for svp scissor hack
	FLOAT ColorRGBA[4] = { 1.0, 1.0, 1.0, 1.0 };
	SSFX_CLEAR_RT(rt_ssfx_sss_tmp, ColorRGBA);
	u_setrt(rt_ssfx_sss_tmp, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss_ext->E[0]);

	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	RCache.set_c("ssfx_sss", ps_ssfx_sss);
	RCache.set_c("id_offset", 0);

	Fvector4* Lights_Array;
	{
		RCache.get_ConstantDirect(strLights, 4 * sizeof(Fvector4) * 2, 0, 0, &LightData);
		Lights_Array = (Fvector4*)LightData;
	}

	VERIFY(Lights_Array);

	if (Lights_Array)
	{
		xrCriticalSectionGuard slot_guard(s_sss_light_slot_cs);
		for (int slot = 0; slot < 8; slot++)
			Lights_Array[slot].set(0, 0, 0, 0);

		static xr_vector<light*> LightsSort;
        LightsSort.clear();
		bool CheckPackage = true;

		// Shadows must render for each viewport
		const u32 cur_vp = CRenderThread::IsOnRenderThread() ? Device.m_rt_view.dwViewport : Device.dwViewport;
		if (cur_vp > sss_currentframe)
		{
			sss_currentframe = cur_vp + 2;

			xr_vector<light*>& source = LP.v_shadowed;

            // demonized: use whatever omni light visible by checking its parent
            // normally it should be omnipart_num 0, but with omnipart_vischeck its not guaranteed, hope its stable
            static xr_unordered_flat_set<light*> omni_parents;
            omni_parents.clear();
			for (u32 it = 0; it < source.size(); it++)
			{
				light* L = source[it];
                light* parent = L->omipart_parent;
				const float l_range = L->rt_range();

				if ((L->omnipart_num == 0 || (parent && omni_parents.find(parent) == omni_parents.end())) && l_range > 1.5f)
				{
                    light* to_insert = L->omnipart_num == 0 ? L : parent;
                    if (to_insert)
                        omni_parents.insert(to_insert);

					if (L->rt_distance() < 800 && L->rt_active())
					{
						L->distance_lpos = Device.m_rt_view.vCameraPosition.distance_to(L->rt_position());

						if (L->distance_lpos <= l_range)
							L->sss_priority = 0;
						else
							L->sss_priority = 1;

						LightsSort.push_back(L);
					}
				}

				// Refresh hierarchy ( Look for a better way? )
				if (L->sss_refresh)
				{
					L->sss_refresh = false;
					int done = 0;

					for (u32 lit = 0; lit < source.size(); lit++)
					{
						light* L2 = source[lit];
						if (L2->omipart_parent == L->omipart_parent)
						{
							L2->sss_id = L->sss_id;
							done++;
							if (done >= 6) break; // Update done.
						}
					}
				}
			}

			// Sort Distance
			std::sort(LightsSort.begin(), LightsSort.end(), SortLights);

			for (int x = 0; x < LightsSort.size(); x++)
			{
				light* L = LightsSort[x];

				bool Add = true;
				int FreeSlot = -1;
				int FarSlot = -1; // furthest low priority light

				for (int slot = 0; slot < 8; slot++)
				{
					if (LightSlot[slot])
					{
						if (LightSlot[slot] == L)
						{
							Add = false;
							break;
						}
						if (LightSlot[slot]->sss_priority > 0 && (FarSlot < 0 || LightSlot[slot]->distance_lpos > LightSlot[FarSlot]->distance_lpos))
							FarSlot = slot;
					}
					else
						FreeSlot = slot;
				}

				// All slots taken, a light that reaches the camera replaces the furthest one that does not
				if (Add && FreeSlot < 0 && FarSlot > -1 && L->sss_priority == 0)
				{
					light* Far = LightSlot[FarSlot];
					Far->sss_id = -1;
					Far->sss_on_light_destroy.clear();
					if (Far->m_parent)
					{
						for (light* Part : Far->m_parent->omnipart)
							if (Part)
								Part->sss_id = -1;
					}
					FreeSlot = FarSlot;
				}

				if (Add && FreeSlot > -1)
				{
					LightSlot[FreeSlot] = L;

					L->sss_id = FreeSlot;
                    L->sss_remove_latency = 0;
                    L->sss_on_light_destroy.bind(OnLightDestroy);

					if (L->flags.type == IRender_Light::OMNIPART)
						L->sss_refresh = true;
				}
			}
		}
		else
		{
			// Don't check the sorted package when the frame is skipped
			CheckPackage = false;
		}

		for (int slot = 0; slot < 8; slot++)
		{
			if (LightSlot[slot])
			{
				light* SL = LightSlot[slot];
				const Fvector sl_pos = SL->rt_position();
				const float sl_range = SL->rt_range();
				const bool sl_active = SL->rt_active();
				const float sl_dist = SL->rt_distance();

				// Check if the light still exist on the sorted Light Package
				bool Remove = true;

				if (CheckPackage)
				{
					for (int x = 0; x < LightsSort.size(); x++)
					{
						light* L = LightsSort[x];

						if (L == SL)
							Remove = false;
					}
				}
				else
				{
					// The distance calc was skipped, check here instead
					SL->distance_lpos = Device.m_rt_view.vCameraPosition.distance_to(sl_pos);
					Remove = false;
				}

				float Dist = SL->distance_lpos;

				if (Dist > (sl_range * 2.0f))
					Remove = true;

				// Remove Light
				if (!sl_active || Remove)
				{
                    // demonized: keep the light pointer for some frames to eliminate flicker, but also check if its actually been disabled
                    SL->sss_remove_latency++;
                    if (!sl_active || SL->sss_remove_latency > 5)
                    {
                        if (SL->flags.type == IRender_Light::OMNIPART)
                            SL->sss_refresh = true;

                        SL->sss_id = -1;
                        SL->sss_on_light_destroy.clear();
                        LightSlot[slot] = NULL;
                    }
				}
				else
				{
                    SL->sss_remove_latency = 0;                  

					// Update Light
					Fvector L_pos;

					Device.m_rt_view.mView.transform_tiny(L_pos, sl_pos);

					// Distance Atte ( Use MaxAtte if the light range is bigger than the max sort range )
					float MaxAtte = 1.0f - (clampr((sl_dist - 780) / -100, 0.f, 1.f));
					float Atte = 1.0f - (clampr((Dist - sl_range * 1.9f) / -(sl_range / 2.0f), 0.f, 1.f));

					// ( Reminder ) The value is inverted ( 1.0 = Fadeout ~ 0.0 = Full Visible )
					Lights_Array[slot].set(L_pos.x, L_pos.y, L_pos.z, std::max(MaxAtte, Atte));

				}
			}
		}
	}

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	SSFX_COPY_BEGIN(SVP_CP_PASS, rt_copy_bytes(rt_ssfx_sss_ext));
	SSFX_COPY_RT(rt_ssfx_sss_ext, rt_ssfx_sss_tmp);
	SSFX_COPY_END(SVP_CP_PASS);

	// SSS Ext 2 -------------------------------------------------------

	// Buffer must be cleared for svp scissor hack
	SSFX_CLEAR_RT(rt_ssfx_sss_tmp, ColorRGBA);
	u_setrt(rt_ssfx_sss_tmp, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss_ext->E[1]);

	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);
	RCache.set_c("id_offset", 1);
	RCache.get_ConstantDirect(strLights, 4 * sizeof(Fvector4) * 2, 0, 0, &LightData);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	SSFX_COPY_BEGIN(SVP_CP_PASS, rt_copy_bytes(rt_ssfx_sss_ext2));
	SSFX_COPY_RT(rt_ssfx_sss_ext2, rt_ssfx_sss_tmp);
	SSFX_COPY_END(SVP_CP_PASS);

	// Combine ---------------------------------------------------------

	// Buffer must be cleared for svp scissor hack
	SSFX_CLEAR_RT(rt_ssfx_sss_tmp, ColorRGBA);
	u_setrt(rt_ssfx_sss_tmp, nullptr, nullptr, nullptr);

	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	// Fill vertex buffer
	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, d_Z, d_W, C, p0.x, p1.y); pv++;
	pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
	pv->set(w, h, d_Z, d_W, C, p1.x, p1.y); pv++;
	pv->set(w, 0, d_Z, d_W, C, p1.x, p0.y); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_sss_ext->E[2]);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
}


void CRenderTarget::phase_ssfx_fog_scattering()
{
	u32 Offset = 0;
	Fvector2 p0, p1;

	u32 C = color_rgba(255, 255, 255, 255);
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	FVF::TL* pv;

	ref_rt* rt_Blur[2] = {&rt_blur_4, &rt_blur_2};
	
	for (int blurp = 0; blurp < 2; blurp++)
	{
		int SampleScale = 1 << (2 - blurp); // 0 = 4 -> 1 = 2

		set_viewport_size(HW.pContext, w / SampleScale, h / SampleScale);

		u_setrt(*rt_Blur[blurp], 0, 0, NULL);
		RCache.set_CullMode(CULL_NONE);
		RCache.set_Stencil(FALSE);

		// Fill vertex buffer
		pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
		pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
		pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
		pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw COLOR
		RCache.set_Element(s_ssfx_fog_scattering->E[2 + blurp]);
		RCache.set_c("blur_setup", w / SampleScale, h / SampleScale, 0, 0);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}

	set_viewport_size(HW.pContext, w, h);

	ref_rt& dest_rt = post_dest_rt();

	// Fog Scattering
	u_setrt(dest_rt, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_fog_scattering->E[0]);
	RCache.set_c("ssfx_scattering_setup", ps_ssfx_fog_scattering,0,0,0);

	RCache.set_Geometry(g_combine);

	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	post_commit(dest_rt);

}

void CRenderTarget::phase_ssfx_motion_blur()
{
	u32 Offset = 0;
	Fvector2 p0, p1;

	u32 C = color_rgba(255, 255, 255, 255);
	float w = float(Device.m_rt_view.dwWidth);
	float h = float(Device.m_rt_view.dwHeight);

	p0.set(0.0f, 0.0f);
	p1.set(1.0f, 1.0f);

	ref_rt& dest_rt = post_dest_rt();

	// Motion Blur
	u_setrt(dest_rt, nullptr, nullptr, nullptr);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
	pv->set(0, h, EPS_S, 1.0f, C, 0.0f, 1.0f); pv++;
	pv->set(0, 0, EPS_S, 1.0f, C, 0.0f, 0.0f); pv++;
	pv->set(w, h, EPS_S, 1.0f, C, 1.0f, 1.0f); pv++;
	pv->set(w, 0, EPS_S, 1.0f, C, 1.0f, 0.0f); pv++;
	RCache.Vertex.Unlock(4, g_combine->vb_stride);

	// Draw COLOR
	RCache.set_Element(s_ssfx_motion_blur->E[0]);

	RCache.set_c("m_current", Matrix_current);
	RCache.set_c("m_previous", Matrix_previous);

	RCache.set_Geometry(g_combine);
	RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

	post_commit(dest_rt);
}

#endif
