#include "stdafx.h"
#include "dx12_texture.h"
#include "dx12_device.h"
#include "dx12_backend.h"
#include "../xrRenderPC_R5/r5_texture_streamer.h"
#include "../xrRender/SH_Texture.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/dxRenderDeviceRender.h"

xr_dedicated_task_group textures_load_tasks;

void fix_texture_name(LPSTR fn)
{
	LPSTR _ext = strext(fn);
	if (_ext &&
		(0 == stricmp(_ext, ".tga") ||
		 0 == stricmp(_ext, ".dds") ||
		 0 == stricmp(_ext, ".bmp") ||
		 0 == stricmp(_ext, ".ogm") ||
		 0 == stricmp(_ext, ".gif")))
	{
		*_ext = 0;
	}
}

CTexture::CTexture()
{
	pSurface = nullptr;
	pAVI = nullptr;
	pTheora = nullptr;
	gifPlayer = nullptr;
	desc_cache = nullptr;
	seqMSPF = 0;
	flags.MemoryUsage = 0;
	flags.bUser = false;
	flags.seqCycles = false;
	m_load_state.store(0, std::memory_order_relaxed);
	m_loaded_as_staging.store(false, std::memory_order_relaxed);
	m_material = 1.0f;
	m_is_hot = false;
	m_is_glowing = false;
	m_pSRView = nullptr;
	ZeroMemory(&desc, sizeof(desc));
	bind = fastdelegate::MakeDelegate(this, &CTexture::apply_load);
}

CTexture::~CTexture()
{
	Unload();
	if (DEV)
		DEV->_DeleteTexture(this);
}

void CTexture::desc_update()
{
	desc_cache = pSurface;
	ZeroMemory(&desc, sizeof(desc));
	if (pSurface)
	{
		desc.Width = pSurface->GetWidth();
		desc.Height = pSurface->GetHeight();
		desc.Format = pSurface->GetFormat();
		desc.MipLevels = 1;
		desc.ArraySize = 1;
	}
}

void CTexture::surface_set(ID3DBaseTexture* surf)
{
	if (surf)
		surf->AddRef();

	_RELEASE(pSurface);
	_RELEASE(m_pSRView);

	pSurface = surf;
	desc_cache = nullptr;

	if (pSurface)
	{
		if (pSurface->renderTarget)
			m_pSRView = xrDX12::SDx12SrvView::FromRenderTarget(pSurface->renderTarget, false);
		else if (pSurface->texture)
			m_pSRView = xrDX12::SDx12SrvView::FromTexture(pSurface->texture);
	}

	// Invalidate RCache texture slots referencing this wrapper (e.g. t_LUM_src/dest, t_envmap_0/1, tsky0/1)
	// so set_Textures() always re-binds the updated SRV instead of keeping the prior surface bound.
	// Guard against parallel DeferredUpload() PPL threads and decoupled Main-Thread mid-frame loads.
	if (xrDX12::CDx12Device::Instance().IsFrameActive() &&
		(!Device.IsDecoupledRenderActive() || CRenderThread::IsOnRenderThread()))
		RCache.InvalidateTextureSlot(this);
}

void CTexture::view_set(ID3DBaseTexture* surf, ID3DShaderResourceView* view)
{
	if (surf)
		surf->AddRef();
	if (view)
		view->AddRef();

	_RELEASE(pSurface);
	_RELEASE(m_pSRView);

	pSurface = surf;
	m_pSRView = view;
	desc_cache = nullptr;
	if (xrDX12::CDx12Device::Instance().IsFrameActive() &&
		(!Device.IsDecoupledRenderActive() || CRenderThread::IsOnRenderThread()))
		RCache.InvalidateTextureSlot(this);
}

ID3DBaseTexture* CTexture::surface_get()
{
	if (pSurface)
		pSurface->AddRef();
	return pSurface;
}

void CTexture::Preload()
{
	if (!cName.size())
		return;
	if (DEV)
	{
		m_bumpmap = DEV->m_textures_description.GetBumpName(cName);
		m_material = DEV->m_textures_description.GetMaterial(cName);
	}
}

bool CTexture::QueueAsyncLoad()
{
	if (IsLoaded())
		return false;

	if (!TryClaimLoad())
		return false;

	ref_texture self(this);
	textures_load_tasks.run([self]()
	{
		PROF_THREAD("X-Ray Texture Load");
		self->LoadClaimed();
	});
	return true;
}

void CTexture::Load()
{
	if (IsLoaded())
		return;

	if (!TryClaimLoad())
	{
		WaitForLoad();
		return;
	}

	LoadClaimed();
}

void CTexture::LoadClaimed()
{
	flags.bUser = false;
	desc_cache = nullptr;

	if (!cName.size())
	{
		m_load_state.store(2, std::memory_order_release);
		return;
	}

	if (cName[0] == '$')
	{
		// User-managed render target ($user$...)
		flags.bUser = true;
		bind = fastdelegate::MakeDelegate(this, &CTexture::apply_normal);
		m_load_state.store(2, std::memory_order_release);
		return;
	}

	Preload();

	std::shared_ptr<xrDX12::CDx12Texture> tex;
	u32 streamedBytes = 0;
	if (!CTextureStreamerDX12::Instance().TryLoadTexture(this, cName.c_str(), tex, streamedBytes))
	{
		tex = xrDX12::CDx12TextureManager::Instance().Load(cName.c_str());
	}
	if (!tex)
		tex = xrDX12::CDx12TextureManager::Instance().GetWhiteTexture();

	if (tex)
	{
		auto* handle = xrDX12::SDx12ResourceHandle::FromTexture(tex);
		surface_set(handle);
		handle->Release();
		const u64 actualBytes = streamedBytes ? u64(streamedBytes) : tex->GetGpuAllocBytes();
		const u64 estBytes = actualBytes ? actualBytes : (static_cast<u64>(tex->GetWidth()) * static_cast<u64>(tex->GetHeight()));
		flags.MemoryUsage = static_cast<u32>(std::min<u64>(estBytes, (1ull << 27) - 1ull));
	}

	bind = fastdelegate::MakeDelegate(this, &CTexture::apply_normal);
	m_load_state.store(2, std::memory_order_release);
}

void CTexture::PostLoad()
{
	bind = fastdelegate::MakeDelegate(this, &CTexture::apply_normal);
}

void CTexture::Unload()
{
	WaitForLoad();
	CTextureStreamerDX12::Instance().UnregisterTexture(this);
	m_load_state.store(0, std::memory_order_release);
	m_loaded_as_staging.store(false, std::memory_order_release);
	_RELEASE(m_pSRView);
	_RELEASE(pSurface);
	for (auto* s : seqDATA) _RELEASE(s);
	seqDATA.clear();
	for (auto* v : m_seqSRView) _RELEASE(v);
	m_seqSRView.clear();
	desc_cache = nullptr;
	bind = fastdelegate::MakeDelegate(this, &CTexture::apply_load);
}

void CTexture::Apply(u32 dwStage)
{
	dwLastUsedFrame = Device.dwFrame;

	// Advance dynamic .seq / .ogm texture if needed
	if (pSurface && pSurface->texture && xrDX12::CDx12Device::Instance().IsFrameActive())
	{
		pSurface->texture->UpdateDynamic(
			xrDX12::CDx12Device::Instance().GetCommandList(),
			xrDX12::CDx12Device::Instance().GetFrameIndex());
	}

	if (dwStage < rstVertex)
	{
		SRVSManager.SetPSResource(dwStage, m_pSRView);
	}
	else if (dwStage < rstGeometry)
	{
		SRVSManager.SetVSResource(dwStage - rstVertex, m_pSRView);
	}
	else if (dwStage < rstHull)
	{
		SRVSManager.SetGSResource(dwStage - rstGeometry, m_pSRView);
	}
	else if (dwStage < rstDomain)
	{
		SRVSManager.SetHSResource(dwStage - rstHull, m_pSRView);
	}
	else if (dwStage < rstCompute)
	{
		SRVSManager.SetDSResource(dwStage - rstDomain, m_pSRView);
	}
	else if (dwStage < rstInvalid)
	{
		SRVSManager.SetCSResource(dwStage - rstCompute, m_pSRView);
	}
}

void __stdcall CTexture::apply_load(u32 dwStage)
{
	if (!IsLoaded())
		Load();
	else
		PostLoad();
	bind(dwStage);
}

void __stdcall CTexture::apply_normal(u32 dwStage)
{
	Apply(dwStage);
}

void __stdcall CTexture::apply_seq(u32 dwStage)
{
	Apply(dwStage);
}

void __stdcall CTexture::apply_theora(u32 dwStage)
{
	Apply(dwStage);
}

void __stdcall CTexture::apply_avi(u32 dwStage)
{
	Apply(dwStage);
}

void __stdcall CTexture::apply_gif(u32 dwStage)
{
	Apply(dwStage);
}

void CTexture::video_Play(BOOL looped, u32 _time)
{
	if (pSurface && pSurface->texture)
		pSurface->texture->VideoPlay(looped != FALSE, _time);
}

void CTexture::video_Pause(BOOL /*state*/)
{
}

void CTexture::video_Stop()
{
	if (pSurface && pSurface->texture)
		pSurface->texture->VideoStop();
}

BOOL CTexture::video_IsPlaying()
{
	if (pSurface && pSurface->texture)
		return pSurface->texture->VideoIsPlaying() ? TRUE : FALSE;
	return FALSE;
}

void CTexture::ProcessStaging() {}
D3D_USAGE CTexture::GetUsage() { return D3D_USAGE_DEFAULT; }

void resptrcode_texture::create(LPCSTR _name)
{
	_set(DEV ? DEV->_CreateTexture(_name) : nullptr);
}
