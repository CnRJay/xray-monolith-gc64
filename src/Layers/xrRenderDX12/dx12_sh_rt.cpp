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
	m_useUAV = false;
	m_hasMips = false;
}

CRT::~CRT()
{
	destroy();
	if (DEV)
		DEV->_DeleteRT(this);
}

void CRT::create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 /*SampleCount*/, bool useUAV, bool mips)
{
	if (pSurface)
		return;
	if (!Name || !Name[0] || w == 0 || h == 0)
		return;

	_order = CPU::GetCLK();
	dwWidth = w;
	dwHeight = h;
	fmt = f;
	m_useUAV = useUAV;
	m_hasMips = mips;

	const bool isDepth = xrDX12::IsDepthD3DFORMAT(fmt);
	const DXGI_FORMAT dxgiFmt = xrDX12::ConvertD3DFORMAT(fmt);

	auto* rt = new xrDX12::CDx12RenderTarget();
	bool ok = false;
	if (isDepth)
		ok = rt->CreateDepthStencil(Name, w, h, dxgiFmt, 1.0f, 0);
	else
	{
		float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		auto matchBase = [&](const char* base) -> bool
		{
			const size_t blen = strlen(base);
			return (0 == _strnicmp(Name, base, blen)) && (Name[blen] == '\0' || 0 == _stricmp(Name + blen, "_svp"));
		};
		if (matchBase("$user$generic1"))
		{
			clearCol[0] = 127.0f / 255.0f; clearCol[1] = 127.0f / 255.0f;
			clearCol[2] = 0.0f;            clearCol[3] = 127.0f / 255.0f;
		}
		else if (matchBase("$user$lum_pool_0") || matchBase("$user$lum_pool_1"))
		{
			clearCol[0] = clearCol[1] = clearCol[2] = clearCol[3] = 1.5f;
		}
		else if (matchBase("$user$ssao_temp") ||
			matchBase("$user$ssfx_ao") ||
			matchBase("$user$ssfx_sss") ||
			matchBase("$user$ssfx_sss_ext") ||
			matchBase("$user$ssfx_sss_ext2") ||
			matchBase("$user$ssfx_sss_tmp"))
		{
			clearCol[0] = clearCol[1] = clearCol[2] = clearCol[3] = 1.0f;
		}
		else if (matchBase("$user$ssfx") ||
			matchBase("$user$ssfx_temp") ||
			matchBase("$user$ssfx_temp2") ||
			matchBase("$user$ssfx_water"))
		{
			clearCol[3] = 1.0f;
		}
		u32 mipLevels = 1;
		if (mips)
		{
			u32 dim = std::max(w, h);
			while (dim > 1) { dim >>= 1; ++mipLevels; }
		}
		ok = rt->CreateColor(Name, w, h, dxgiFmt, useUAV, mipLevels, clearCol);
	}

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
		create(*cName, dwWidth, dwHeight, fmt, 1, m_useUAV, m_hasMips);
}

void resptrcode_crt::create(LPCSTR Name, u32 w, u32 h, D3DFORMAT f, u32 SampleCount, bool useUAV, bool mips)
{
	_set(DEV ? DEV->_CreateRT(Name, w, h, f, SampleCount, useUAV, mips) : nullptr);
}
