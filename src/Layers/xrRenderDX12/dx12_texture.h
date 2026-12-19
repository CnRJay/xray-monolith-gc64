#pragma once

// ============================================================================
// xrRenderDX12 — Native Zero-D3DX11 DDS / SEQ / OGM Texture & Manager
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"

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
		bool CreateFromRaw2D(uint32_t width, uint32_t height, DXGI_FORMAT fmt, const void* data, uint32_t rowPitch, const wchar_t* debugName = nullptr);
		bool CreateFromRaw3D(uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT fmt, const void* data, uint32_t rowPitch, uint32_t slicePitch, const wchar_t* debugName = nullptr);
		bool CreateFromDDSMemory(const void* ddsBytes, size_t ddsSize, const wchar_t* debugName = nullptr);
		bool CreateFromTheora(const char* ogmFullPath);
		bool CreateFromSequence(const std::vector<std::shared_ptr<CDx12Texture>>& frames, uint32_t msPerFrame, bool cycled);

		// Adopts an already-uploaded GPU texture (e.g. Copy Queue streamed mip chain) and creates its persistent SRV
		bool InitFromUploadedResource(SGpuAllocation& alloc, uint32_t width, uint32_t height, uint32_t mipLevels, DXGI_FORMAT fmt);

		// Zero-churn async streaming override: redirects GetActiveSrvIndex() / GetResource() to promoted hi-res texture
		void SetStreamedOverride(const std::shared_ptr<CDx12Texture>& target) { m_streamOverride = target; }
		const std::shared_ptr<CDx12Texture>& GetStreamedOverride() const { return m_streamOverride; }

		void Destroy(uint64_t retireFenceValue = 0);

		// Advances .seq or .ogm video frame (uploads new frame onto cmdList if needed)
		void UpdateDynamic(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot);

		// Video controls for IUISequenceVideoItem
		bool IsVideo() const { return m_theora != nullptr; }
		bool VideoIsPlaying() const;
		void VideoSync(uint32_t timeMs);
		void VideoPlay(bool looped, uint32_t timeMs = 0xFFFFFFFFu);
		void VideoStop();

		uint32_t         GetWidth() const { return m_streamOverride ? m_streamOverride->m_width : m_width; }
		uint32_t         GetHeight() const { return m_streamOverride ? m_streamOverride->m_height : m_height; }
		uint32_t         GetMipLevels() const { return m_streamOverride ? m_streamOverride->m_mipLevels : m_mipLevels; }
		DXGI_FORMAT      GetFormat() const { return m_streamOverride ? m_streamOverride->m_format : m_format; }
		uint64_t         GetGpuAllocBytes() const { return m_streamOverride ? m_streamOverride->m_gpuAlloc.sizeBytes : m_gpuAlloc.sizeBytes; }
		SDescriptorIndex GetActiveSrvIndex() const;
		SDescriptorIndex GetBaseSrvIndex() const { return m_srvIndex; }
		ID3D12Resource*  GetResource() const { return m_streamOverride ? m_streamOverride->m_gpuAlloc.resource : m_gpuAlloc.resource; }
		ID3D12Resource*  GetBaseResource() const { return m_gpuAlloc.resource; }
		bool             IsValid() const { return GetActiveSrvIndex().IsValid(); }

	private:
		std::shared_ptr<CDx12Texture>           m_streamOverride;
		SGpuAllocation                          m_gpuAlloc;
		SDescriptorIndex                        m_srvIndex;
		uint32_t                                m_width = 0;
		uint32_t                                m_height = 0;
		uint32_t                                m_mipLevels = 1;
		DXGI_FORMAT                             m_format = DXGI_FORMAT_UNKNOWN;
		EResourceState                          m_state = EResourceState::ShaderResourceAll;

		// Optional .seq animation frames
		std::vector<std::shared_ptr<CDx12Texture>> m_seqFrames;
		uint32_t                                   m_seqMsPerFrame = 0;
		bool                                       m_seqCycled = true;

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

		uint32_t GetLoadedCount() const;

	private:
		CDx12TextureManager() = default;
		static std::string NormalizeName(const char* name);
		std::shared_ptr<CDx12Texture> GetFallbackForKey(const std::string& key) const;

		std::mutex                                                  m_mutex;
		std::unordered_map<std::string, std::shared_ptr<CDx12Texture>> m_cache;
		std::unordered_set<std::string>                             m_levelKeys;
		std::shared_ptr<CDx12Texture>                               m_whiteTex;
		std::shared_ptr<CDx12Texture>                               m_greyTex;
	};
}
