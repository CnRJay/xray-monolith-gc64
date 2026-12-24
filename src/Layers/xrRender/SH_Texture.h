#ifndef SH_TEXTURE_H
#define SH_TEXTURE_H
#pragma once

#include <atomic>
#include <mutex>
#include "../../xrCore/xr_resource.h"

class ENGINE_API CAviPlayerCustom;
class CTheoraSurface;
class CGIFAnimationPlayer;

class ECORE_API CTexture : public xr_resource_named
{
public:
	//	Since DX10 allows up to 128 unique textures, 
	//	distance between enum values should be at leas 128
	enum ResourceShaderType //	Don't change this since it's hardware-dependent
	{
		rstPixel = 0,
		//	Default texture offset
		rstVertex = D3DVERTEXTEXTURESAMPLER0,
		rstGeometry = rstVertex + 256,
		rstHull = rstGeometry + 256,
		rstDomain = rstHull + 256,
		rstCompute = rstDomain + 256,
		rstInvalid = rstCompute + 256
	};

public:
	void __stdcall apply_load(u32 stage);
	void __stdcall apply_theora(u32 stage);
	void __stdcall apply_avi(u32 stage);
	void __stdcall apply_seq(u32 stage);
    void __stdcall apply_gif(u32 stage);
	void __stdcall apply_normal(u32 stage);

	void Preload();
	void Load();
	void PostLoad();
	void Unload(void);
	//	void								Apply			(u32 dwStage);

	void surface_set(ID3DBaseTexture* surf);
	ID3DBaseTexture* surface_get();

	IC BOOL isUser() { return flags.bUser; }
	IC u32 get_Width()
	{
		desc_enshure();
		return desc.Width;
	}

	IC u32 get_Height()
	{
		desc_enshure();
		return desc.Height;
	}

	void video_Sync(u32 _time) { m_play_time = _time; }
	void video_Play(BOOL looped, u32 _time = 0xFFFFFFFF);
	void video_Pause(BOOL state);
	void video_Stop();
	BOOL video_IsPlaying();

	CTexture();
	virtual ~CTexture();

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	ID3DShaderResourceView*				get_SRView() {return m_pSRView;}
#endif
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	void								view_set(ID3DBaseTexture* surf, ID3DShaderResourceView* view);
	void								surface_set_cached(ID3DBaseTexture* surf, ID3DShaderResourceView* srv, const D3D_TEXTURE2D_DESC& cachedDesc);
#endif	//	USE_DX10
#if defined(USE_DX11)
	void								SwapStreamedSurface(ID3DBaseTexture* newSurf, ID3D11ShaderResourceView* newSrv, u32 newMemBytes);
#endif

	// Lock-free atomic texture load state (0 = Unloaded, 1 = Queued/Loading, 2 = Loaded).
	// Eliminates non-atomic bitfield data races on flags.bLoaded / flags.bLoading / flags.bLoadedAsStaging.
	IC bool								IsLoaded() const { return m_load_state.load(std::memory_order_acquire) == 2; }
	IC bool								IsLoading() const { return m_load_state.load(std::memory_order_acquire) == 1; }
	IC void								WaitForLoad() const { while (m_load_state.load(std::memory_order_acquire) == 1) { SwitchToThread(); } }
	IC bool								TryClaimLoad() { u8 expected = 0; return m_load_state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire); }
	bool								QueueAsyncLoad();
	void								LoadClaimed();

private:
	IC void wait_for_loading() const { WaitForLoad(); }
	IC BOOL desc_valid() { wait_for_loading(); return pSurface==desc_cache; }
	IC void desc_enshure() { wait_for_loading(); if (!desc_valid()) desc_update(); }
	void desc_update();
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	void								Apply			(u32 dwStage);
	void								ProcessStaging();
	D3D_USAGE							GetUsage();
#endif	//	USE_DX10

	//	Class data
public: //	Public class members (must be encapsulated furthur)
	std::atomic<u8>						m_load_state{ 0 };
	std::atomic<bool>					m_loaded_as_staging{ false };
	std::mutex							m_staging_mutex;
	struct
	{
		u32 bLoaded : 1;
		u32 bLoading : 1;
		u32 bUser : 1;
		u32 seqCycles : 1;
		u32 MemoryUsage : 27;
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		u32					bLoadedAsStaging: 1;
#endif	//	USE_DX10
	} flags;

    u32 dwLastUsedFrame = 0; // frame index of last Apply() call — used for eviction
    // Set by owners that copy the surface instead of applying it, eviction skips these
    bool bNoEvict = false;
    bool bStreamed = false; // Managed by CTextureStreamer (mip-level streaming)

	// Texels per UV unit the draws since the last streamer scan need, as log2 * 1024. 0 = not drawn, 0xffff = full size
	IC void NoteNeed(u16 need) { if (m_need.load(std::memory_order_relaxed) < need) m_need.store(need, std::memory_order_relaxed); }
	IC u16 TakeNeed() { return m_need.exchange(0, std::memory_order_relaxed); }
	std::atomic<u16> m_need{ 0 };

	xr_delegate<void(u32)> bind;


	CAviPlayerCustom* pAVI;
	CTheoraSurface* pTheora;
	float m_material;
	shared_str m_bumpmap;

	bool m_is_hot = false;		//--DSR-- HeatVision
	bool m_is_glowing = false;	//--DSR-- SilencerOverheat

	union
	{
		u32 m_play_time; // sync theora time
		u32 seqMSPF; // Sequence data milliseconds per frame
	};

private:
	// has been set via unsafe_fast_set
	// This is a quick hack to prevent release of invalid textures
	bool unsafe_set = false;  
	ID3DBaseTexture* pSurface;
	// Sequence data
	xr_vector<ID3DBaseTexture*> seqDATA;

	// Description
	ID3DBaseTexture* desc_cache;
	D3D_TEXTURE2D_DESC desc;

    CGIFAnimationPlayer* gifPlayer;

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	ID3DShaderResourceView*			m_pSRView;
	// Sequence view data
	xr_vector<ID3DShaderResourceView*>m_seqSRView;
#endif	//	USE_DX10
};

struct resptrcode_texture : public resptr_base<CTexture>
{
	void create(LPCSTR _name);
	void destroy() { _set(NULL); }
	// No load wait: Preload() set m_bumpmap in _CreateTexture(), Load() only re-stores it if the description changed
	shared_str bump_get() { return _get()->m_bumpmap; }
	bool bump_exist() { return 0!=bump_get().size(); }
};

typedef resptr_core<CTexture, resptrcode_texture>
ref_texture;

#endif
