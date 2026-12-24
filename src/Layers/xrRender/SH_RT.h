#ifndef SH_RT_H
#define SH_RT_H
#pragma once

//////////////////////////////////////////////////////////////////////////
class CRT : public xr_resource_named
{
public:
	CRT();
	~CRT();
#if defined(USE_DX11) || defined(USE_DX12)
	void	create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount = 1, bool useUAV = false, bool mips = false );
#elif defined(USE_DX10)
	void create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount = 1, bool mips = false);
#else
	void create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount = 1);
#endif
	void destroy();
	void reset_begin();
	void reset_end();
	IC BOOL valid() { return !!pTexture; }

public:
	ID3DTexture2D* pSurface;
	ID3DRenderTargetView* pRT;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	ID3DDepthStencilView*	pZRT;
	ID3DShaderResourceView* pCachedSRV;
	D3D_TEXTURE2D_DESC		CachedDesc;

#if defined(USE_DX11) || defined(USE_DX12)
	ID3D11UnorderedAccessView*	pUAView;
#endif

#endif	//	USE_DX10
	ref_texture pTexture;

	u32 dwWidth;
	u32 dwHeight;
	D3DFORMAT fmt;
#if defined(USE_DX12)
	bool m_useUAV = false;
	bool m_hasMips = false;
#endif

	u64 _order;
};

struct resptrcode_crt : public resptr_base<CRT>
{
#if defined(USE_DX11) || defined(USE_DX12)
	void				create			(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount = 1, bool useUAV = false, bool mips = false );
#elif defined(USE_DX10)
	void create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount = 1, bool mips = false);
#else
	void create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount = 1);
#endif
	void destroy() { _set(NULL); }
};

typedef resptr_core<CRT, resptrcode_crt> ref_rt;

// destination bytes one full copy of this target moves, read from the stored dims so no per-frame GetDesc
IC u32 rt_copy_bytes(const ref_rt& t)
{
	if (!t)
		return 0;
	u32 bpp = 4;
	if (t->fmt == D3DFMT_A16B16G16R16F) bpp = 8;
	else if (t->fmt == D3DFMT_R16F || t->fmt == D3DFMT_L16) bpp = 2;
	return t->dwWidth * t->dwHeight * bpp;
}

/*	//	DX10 cut 
//////////////////////////////////////////////////////////////////////////
class		CRTC	:	public xr_resource_named	{
public:
	IDirect3DCubeTexture9*	pSurface;
	IDirect3DSurface9*		pRT[6];
	ref_texture				pTexture;

	u32						dwSize;
	D3DFORMAT				fmt;

	u64						_order;

	CRTC					();
	~CRTC					();

	void				create			(LPCSTR name, u32 size, D3DFORMAT f);
	void				destroy			();
	void				reset_begin		();
	void				reset_end		();
	IC BOOL				valid			()	{ return !pTexture; }
};
struct 		resptrcode_crtc	: public resptr_base<CRTC>
{
	void				create			(LPCSTR Name, u32 size, D3DFORMAT f);
	void				destroy			()	{ _set(NULL);		}
};
typedef	resptr_core<CRTC,resptrcode_crtc>		ref_rtc;
*/

#endif // SH_RT_H
