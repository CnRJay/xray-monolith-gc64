#pragma once

#if defined(USE_DX12)

#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_texture.h"
#include "../xrRenderDX12/dx12_directstorage.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class CTexture;
struct SDdsSource;

// ============================================================================
// Native DX12 Copy-Queue Asynchronous Texture Streamer (CTextureStreamerDX12)
// ============================================================================
// Mirrors CTextureStreamer's zero-overhead mip-tail + LRU budgeting policy
// while executing all promoted mip-chain DMA uploads on EQueueType::Copy
// (zero Direct-queue stalls, background CPU staging pack, fence-driven atomic
// bindless SRV promotion, and instant zero-IO LRU demotion under VRAM pressure).

class CTextureStreamerDX12
{
public:
	static CTextureStreamerDX12& Instance();

	// Called from CTexture::Load() when ps_r4_tex_stream != 0.
	// Loads ONLY the tiny mip-tail (<= 128x128) on frame 1 and schedules Copy-Queue promotion on demand.
	bool TryLoadTexture(CTexture* tex, LPCSTR rawName, std::shared_ptr<xrDX12::CDx12Texture>& outTex, u32& outMemBytes);

	// Called from CTexture::Unload()
	void UnregisterTexture(CTexture* tex);

	// Called once per frame on the Render Thread
	void Update(u32 curFrame);

	// Cleanly drains IO worker & in-flight Copy Queue batches before device destroy
	void DrainAndShutdown();

	// Called on large camera teleports (e.g. same-map fast travel) to shed far-side textures before VRAM pressure hits
	void NotifyCameraTeleport(u32 curFrame);

	// Console command helper (`r4_tex_stream_dump`) + `r5_info` telemetry
	void DumpStats();
	void GetTelemetry(u32& outTracked, u32& outPromoted, u32& outCopyUploads, u64& outResidentBytes, u64& outSavedBytes);

	// Monotonic generation bumped whenever any streamed texture promotes, demotes, or unregisters.
	// Consumers holding GPU-side bindless SRV tables (e.g. CDxrManagerDX12) check this to refresh
	// on the exact same frame before any demoted SRV/VRAM allocation can be reclaimed.
	u64 GetSrvVersion() const { return m_srvVersion.load(std::memory_order_acquire); }

	// Shared streamable-name classification (also used by CTextureCompressor)
	static bool IsStreamableName(LPCSTR lowerName, int& outPriorityBoost);

private:
	CTextureStreamerDX12() = default;
	~CTextureStreamerDX12();

	struct SMipLayout
	{
		u32 width = 0;
		u32 height = 0;
		u32 rowPitch = 0;
		u32 slicePitch = 0;
		u64 fileOffset = 0;
	};

	struct SDdsInfo
	{
		u32         width = 0;
		u32         height = 0;
		u32         mipCount = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		u64         dataOffset = 0;
		u64         fileSize = 0;
		SMipLayout  mips[16]{};
	};

	struct SStreamEntry
	{
		CTexture*                             tex = nullptr;
		u64                                   generation = 0;
		u32                                   listIdx = u32(-1);
		std::string                           resolvedPath;
		SDdsInfo                              dds{};
		u32                                   minAllowedMip = 0;
		u32                                   tailMip = 0;
		u32                                   floorMip = 0; // Lowest quality VRAM pressure may ask for (<= 512 px)
		u32                                   currentMip = 0;
		u32                                   tailBytes = 0;
		u32                                   hiBytes = 0;
		std::shared_ptr<xrDX12::CDx12Texture> tailTex;
		std::shared_ptr<xrDX12::CDx12Texture> hiTex;
		u32                                   lastUsedFrame = 0;
		u32                                   lastPromotedFrame = 0;
		int                                   priorityBoost = 0;
		float                                 log2MinDim = 0.f; // Cached log2(min(width, height))
		u16                                   need = 0xffff;    // Sharpness in use, see CTexture::NoteNeed
		u16                                   needPeak = 0;     // Highest need below that since needFrame
		u32                                   needFrame = 0;
		bool                                  pinned = false;
		bool                                  inFlight = false;
		bool                                  forceCopyQueue = false;
		bool                                  alive = true;
	};

	struct SPromoteRequest
	{
		CTexture*   tex = nullptr;
		u64         generation = 0;
		std::string resolvedPath;
		SDdsInfo    dds{};
		u32         targetMip = 0;
		u32         bytes = 0;
		bool        forceCopyQueue = false;
	};

	struct SDsFileMipReq
	{
		u32 subresource = 0;
		u64 fileOffset = 0;
		u32 byteSize = 0;
		u32 width = 0;
		u32 height = 0;
	};

	struct SDsMemMipReq
	{
		u32 subresource = 0;
		u32 memOffset = 0;
		u32 byteSize = 0;
		u32 width = 0;
		u32 height = 0;
	};

	struct SStagedPromotion
	{
		CTexture*                            tex = nullptr;
		u64                                  generation = 0;
		u32                                  targetMip = 0;
		u32                                  width = 0;
		u32                                  height = 0;
		u32                                  subMipCount = 0;
		DXGI_FORMAT                          format = DXGI_FORMAT_UNKNOWN;
		u32                                  bytes = 0;
		u32                                  requestedBytes = 0; // Same as the request, also set when the load failed
		bool                                 ok = false;
		bool                                 useDirectStorage = false;
		xrDX12::SGpuAllocation               dstAlloc;
		xrDX12::SGpuAllocation               stagingAlloc;
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT   footprints[16]{};

		// DirectStorage NVMe file + memory payload (zero CPU staging for aligned top mips!)
		Microsoft::WRL::ComPtr<IDStorageFile> dsFile;
		std::vector<SDsFileMipReq>            dsFileMips;
		std::vector<SDsMemMipReq>             dsMemMips;
		std::vector<u8>                       dsMemBuffer;
	};

	struct SInFlightCopyBatch
	{
		u64                            copyFence = 0;
		std::vector<SStagedPromotion>  items;
	};

	struct SInFlightDsBatch
	{
		u64                            fileFence = 0;
		u64                            memFence = 0;
		u32                            fileStatusSlot = 0;
		u32                            memStatusSlot = 0;
		bool                           hasFileReqs = false;
		bool                           hasMemReqs = false;
		std::vector<SStagedPromotion>  items;
	};

	void EnsureWorkerStarted();
	void WorkerLoop();
	void PollDxgiVramBudget(u32 curFrame);

	static bool ResolveDdsPath(LPCSTR rawName, string_path& outResolved);
	static u32 MipBytes(const SStreamEntry& e, u32 firstMip);
	static void UpdateNeed(SStreamEntry& e, u32 curFrame);
	static u32 AlignedMip(const SStreamEntry& e, u32 mip);
	static int NeedMip(const SStreamEntry& e);
	static u32 TargetMipFromNeed(const SStreamEntry& e, int needMip, u32 bias);
	static u32 TargetMip(const SStreamEntry& e, u32 bias);
	bool DropTopMips(SStreamEntry& e, u32 newMip);
	static bool ParseDdsHeader(SDdsSource& src, SDdsInfo& outInfo);
	static bool ReadAndStageMipSlice(SDdsSource& src, const SDdsInfo& info, u32 firstMip, SStagedPromotion& outStaged);
	static bool PrepareDirectStorageMipSlice(LPCSTR resolvedPath, SDdsSource& src, const SDdsInfo& info, u32 firstMip, SStagedPromotion& outStaged);

	std::mutex                              m_mutex;
	std::unordered_map<CTexture*, SStreamEntry*> m_entries;
	std::vector<SStreamEntry*>              m_entryList;
	u64                                     m_nextGeneration = 1;
	std::atomic<u64>                        m_srvVersion{ 1 };

	std::mutex                              m_queueMutex;
	std::condition_variable                 m_queueCv;
	std::deque<SPromoteRequest>             m_pendingJobs;
	std::deque<SStagedPromotion>            m_stagedJobs;
	std::vector<SInFlightCopyBatch>         m_inFlightCopies;
	std::vector<SInFlightDsBatch>           m_inFlightDs;
	u32                                     m_inFlightCount = 0;
	u64                                     m_inFlightBytes = 0; // Asked for and not on screen yet

	std::thread                             m_workers[2];
	std::atomic<bool>                       m_workerStop{ false };
	std::atomic<bool>                       m_workerRunning{ false };

	u64 m_totalTailBytes = 0;
	u64 m_totalHiBytes = 0;
	u64 m_dxgiBudgetBytes = 0;
	u64 m_dxgiUsageBytes = 0;
	u64 m_effectivePoolBudgetBytes = 2048ull * 1024ull * 1024ull;
	u32 m_lastVramPollFrame = 0;
	u32 m_teleportCleanupUntilFrame = 0;
	u32 m_lastScanFrame = 0;
	u32 m_lastStatsLogFrame = 0;
	u32 m_totalPromotions = 0;
	u32 m_totalDemotions = 0;
	u32 m_totalCopyUploads = 0;
	u32 m_totalDsUploads = 0;
	u32 m_mipBias = 0; // Top mips every texture gives up so that all textures in view fit the budget
	bool m_starved = false; // The last scan had a texture in view that did not fit
	bool m_vramEmergency = false;
	bool m_hasMorePromos = false;
};

#endif // USE_DX12
