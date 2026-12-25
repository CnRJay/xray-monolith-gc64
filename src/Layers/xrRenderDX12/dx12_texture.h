#pragma once

// ============================================================================
// xrRenderDX12 — Native Zero-D3DX11 DDS / SEQ / OGM Texture & Manager
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class CTheoraSurface;

namespace xrDX12
{
	class CDx12Texture
	{
	public:
		CDx12Texture() = default;
		~CDx12Texture();

		bool CreateFromMemoryRGBA8(uint32_t width, uint32_t height, const void* pixels, const wchar_t* debugName = nullptr);
		bool CreateFromRaw1D(uint32_t width, DXGI_FORMAT fmt, const void* data, uint32_t dataSize, const wchar_t* debugName = nullptr);
		bool CreateFromRaw2D(uint32_t width, uint32_t height, DXGI_FORMAT fmt, const void* data, uint32_t rowPitch, const wchar_t* debugName = nullptr);
		bool CreateFromRaw3D(uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT fmt, const void* data, uint32_t rowPitch, uint32_t slicePitch, const wchar_t* debugName = nullptr);
		bool CreateFromDDSMemory(const void* ddsBytes, size_t ddsSize, const wchar_t* debugName = nullptr);
		bool CreateFromTheora(const char* ogmFullPath);
		bool CreateFromGif(const char* gifFullPath);
		bool CreateFromSequence(const std::vector<std::shared_ptr<CDx12Texture>>& frames, uint32_t msPerFrame, bool cycled);

		// Adopts an already-uploaded GPU texture (e.g. Copy Queue streamed mip chain) and creates its persistent SRV
		bool InitFromUploadedResource(SGpuAllocation& alloc, uint32_t width, uint32_t height, uint32_t mipLevels, DXGI_FORMAT fmt);

		// Zero-churn async streaming override: redirects GetActiveSrvIndex() / GetResource() to promoted hi-res texture
		void SetStreamedOverride(const std::shared_ptr<CDx12Texture>& target)
		{
			while (m_streamOverrideLock.test_and_set(std::memory_order_acquire)) {}
			m_streamOverride = target;
			m_streamOverrideLock.clear(std::memory_order_release);
		}
		std::shared_ptr<CDx12Texture> GetStreamedOverride() const
		{
			while (m_streamOverrideLock.test_and_set(std::memory_order_acquire)) {}
			std::shared_ptr<CDx12Texture> copy = m_streamOverride;
			m_streamOverrideLock.clear(std::memory_order_release);
			return copy;
		}

		void Destroy(uint64_t retireFenceValue = 0);

		// Sky textures: every weather's skies are registered at level load but only two or three are drawn at a time.
		// They are read from disk on first use and dropped again once unused.
		bool InitOnDemand(const char* fullPath, const void* ddsBytes, size_t ddsSize);
		// Starts a background load. True once the texture can be drawn without a wait.
		static bool RequestOnDemand(const std::shared_ptr<CDx12Texture>& tex);
		void ReleaseIfIdle(uint64_t retireFenceValue);
		static void AdvanceOnDemandTick() { s_onDemandTick.fetch_add(1, std::memory_order_relaxed); }

		// Advances .seq or .ogm video frame (uploads new frame onto cmdList if needed)
		void UpdateDynamic(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot);

		// Video controls for IUISequenceVideoItem
		bool IsVideo() const { return m_theora != nullptr; }
		bool VideoIsPlaying() const;
		void VideoSync(uint32_t timeMs);
		void VideoPlay(bool looped, uint32_t timeMs = 0xFFFFFFFFu);
		void VideoStop();

		uint32_t         GetWidth() const { auto ov = GetStreamedOverride(); return ov ? ov->m_width : m_width; }
		uint32_t         GetHeight() const { auto ov = GetStreamedOverride(); return ov ? ov->m_height : m_height; }
		uint32_t         GetMipLevels() const { auto ov = GetStreamedOverride(); return ov ? ov->m_mipLevels : m_mipLevels; }
		DXGI_FORMAT      GetFormat() const { auto ov = GetStreamedOverride(); return ov ? ov->m_format : m_format; }
		uint64_t         GetGpuAllocBytes() const { auto ov = GetStreamedOverride(); return ov ? ov->m_gpuAlloc.sizeBytes : m_gpuAlloc.sizeBytes; }
		SDescriptorIndex GetActiveSrvIndex() const;
		SDescriptorIndex GetBaseSrvIndex() const { return m_srvIndex; }
		ID3D12Resource*  GetResource() const;
		ID3D12Resource*  GetBaseResource() const { return m_gpuAlloc.resource; }
		bool             IsValid() const { return GetActiveSrvIndex().IsValid(); }

	private:
		void UseOnDemand() const
		{
			if (m_onDemandPath.empty())
				return;
			m_onDemandLastUse.store(s_onDemandTick.load(std::memory_order_relaxed), std::memory_order_relaxed);
			if (!m_onDemandLoaded.load(std::memory_order_acquire))
				const_cast<CDx12Texture*>(this)->LoadOnDemand();
		}
		void LoadOnDemand();

		static std::atomic<uint32_t>            s_onDemandTick;
		std::string                             m_onDemandPath;
		mutable std::mutex                      m_onDemandMutex;
		std::atomic<bool>                       m_onDemandLoaded{ false };
		std::atomic<bool>                       m_onDemandRequested{ false };
		mutable std::atomic<uint32_t>           m_onDemandLastUse{ 0 };

		mutable std::atomic_flag                m_streamOverrideLock = ATOMIC_FLAG_INIT;
		std::shared_ptr<CDx12Texture>           m_streamOverride;
		SGpuAllocation                          m_gpuAlloc;
		SDescriptorIndex                        m_srvIndex;
		uint32_t                                m_width = 0;
		uint32_t                                m_height = 0;
		uint32_t                                m_mipLevels = 1;
		DXGI_FORMAT                             m_format = DXGI_FORMAT_UNKNOWN;
		EResourceState                          m_state = EResourceState::ShaderResourceAll;

		// Optional .seq / .gif animation frames
		std::vector<std::shared_ptr<CDx12Texture>> m_seqFrames;
		uint32_t                                   m_seqMsPerFrame = 0;
		bool                                       m_seqCycled = true;
		std::vector<uint32_t>                      m_gifDelaysMs;
		mutable uint32_t                           m_gifCurrFrame = 0;
		mutable uint32_t                           m_gifTimeAccum = 0;
		mutable uint32_t                           m_gifLastTick = 0;

		// Optional .ogm Theora video decoder
		CTheoraSurface*                         m_theora = nullptr;
		std::vector<uint32_t>                   m_videoScratch;
		uint32_t                                m_videoTexW = 0;
		uint32_t                                m_videoTexH = 0;
		uint32_t                                m_videoSyncTime = 0xFFFFFFFFu;
		uint32_t                                m_videoLastUploadedFrame = 0xFFFFFFFFu;
	};

	class CDx12TextureManager
	{
	public:
		static CDx12TextureManager& Instance();

		bool Init();
		void Shutdown();

		// Resolves and caches a texture by X-Ray name (supports .dds, .seq, .ogm; searches $game_textures$, $level$, $game_saves$)
		std::shared_ptr<CDx12Texture> Load(const char* name, bool noCache = false);
		std::shared_ptr<CDx12Texture> Find(const char* name);
		std::shared_ptr<CDx12Texture> GetWhiteTexture() const { return m_whiteTex; }
		std::shared_ptr<CDx12Texture> GetGreyTexture() const { return m_greyTex; }
		void UnloadLevelTextures();
		void ReleaseIdleSkies(); // once per rendered frame

		uint32_t GetLoadedCount() const;

	private:
		CDx12TextureManager() = default;
		static std::string NormalizeName(const char* name);
		std::shared_ptr<CDx12Texture> GetFallbackForKey(const std::string& key) const;

		std::mutex                                                  m_mutex;
		std::unordered_map<std::string, std::shared_ptr<CDx12Texture>> m_cache;
		std::unordered_set<std::string>                             m_levelKeys;
		std::vector<std::weak_ptr<CDx12Texture>>                    m_skies;
		std::shared_ptr<CDx12Texture>                               m_whiteTex;
		std::shared_ptr<CDx12Texture>                               m_greyTex;
	};
}
