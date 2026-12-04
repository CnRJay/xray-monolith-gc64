#include "stdafx.h"
#include "dx12_rt.h"
#include "dx12_common_types.h"
#include "../xrRender/SH_RT.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/dxRenderDeviceRender.h"

CRT::CRT()
{
	pSurface = nullptr;
	pRT = nullptr;
	pZRT = nullptr;
	pUAView = nullptr;
	dwWidth = 0;
	dwHeight = 0;
	fmt = D3DFMT_UNKNOWN;
	_order = 0;
}

CRT::~CRT()
{
	destroy();
	if (DEV)
		DEV->_DeleteRT(this);
}

void CRT::create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 /*SampleCount*/, bool useUAV)
{
	if (pSurface)
		return;
	if (!Name || !Name[0] || w == 0 || h == 0)
		return;

	_order = CPU::GetCLK();
	dwWidth = w;
	dwHeight = h;
	fmt = f;

	const bool isDepth = xrDX12::IsDepthD3DFORMAT(fmt);
	const DXGI_FORMAT dxgiFmt = xrDX12::ConvertD3DFORMAT(fmt);

	auto* rt = new xrDX12::CDx12RenderTarget();
	bool ok = false;
	if (isDepth)
		ok = rt->CreateDepthStencil(Name, w, h, dxgiFmt, 1.0f, 0);
	else
		ok = rt->CreateColor(Name, w, h, dxgiFmt, useUAV, 1, nullptr);

	if (!ok)
	{
		Msg("! [DX12] CRT::create failed for '%s' (%ux%u, fmt=%d)", Name, w, h, int(dxgiFmt));
		rt->Release();
		return;
	}

	pSurface = xrDX12::SDx12ResourceHandle::FromRenderTarget(rt);
	if (isDepth)
		pZRT = xrDX12::SDx12DsvView::FromRenderTarget(rt);
	else
		pRT = xrDX12::SDx12RtvView::FromRenderTarget(rt);

	if (!isDepth && useUAV && rt->GetUavIndex().IsValid())
		pUAView = xrDX12::SDx12UavView::FromRenderTarget(rt);

	pTexture = DEV->_CreateTexture(Name);
	pTexture->surface_set(pSurface);

	// Release our local creation ref (pSurface / pRT / pZRT hold refs)
	rt->Release();
}

void CRT::destroy()
{
	if (pTexture._get())
	{
		pTexture->surface_set(nullptr);
		pTexture = nullptr;
	}
	_RELEASE(pUAView);
	_RELEASE(pRT);
	_RELEASE(pZRT);
	_RELEASE(pSurface);
}

void CRT::reset_begin()
{
	destroy();
}

void CRT::reset_end()
{
	if (cName.size() && dwWidth > 0 && dwHeight > 0)
		create(*cName, dwWidth, dwHeight, fmt, 1, pUAView != nullptr);
}

void resptrcode_crt::create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount, bool useUAV)
{
	_set(DEV ? DEV->_CreateRT(Name, w, h, f, SampleCount, useUAV) : nullptr);
}
