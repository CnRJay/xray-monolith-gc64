#pragma once

#if defined(USE_DX11)

#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

class CTexture;

// ============================================================================
// Native DX11 Mip-Level Texture Streaming Pool (CTextureStreamer)
// ============================================================================
// Architecture (DX11 now -> 1:1 DX12 DirectStorage / Sampler Feedback seam):
//   1. Native zero-overhead DDS header & mip-slice reader (no D3DX11 full-file read).
//      For loose / MO2-virtualized DDS files, seeks directly to the tiny mip tail
//      (<= 128x128, ~10-21 KB) without ever touching top mips on disk.
//   2. Instant resident mip-tail: every streamable 2D texture is immediately valid
//      and bindable on frame 1 (zero render-thread spin-wait stalls or staging copies).
//   3. Live DXGI 1.4 VRAM budgeting via IDXGIAdapter3::QueryVideoMemoryInfo.
//   4. Dedicated background IO worker creates D3D11_USAGE_DEFAULT + RESOURCE_CLAMP
//      promoted textures off-thread (thread-safe on ID3D11Device).
//   5. Budget-capped render-thread commit swaps SRVs safely at frame start and ramps
//      SetResourceMinLOD smoothly to eliminate harsh sharpness popping.
//   6. Instant zero-IO LRU mip demotion back to the resident tail under VRAM pressure.

class CTextureStreamer
{
public:
	static CTextureStreamer& Instance();

	// Called from CTexture::Load() on any worker/main thread.
	// Returns true if this texture is now managed by the streamer and outSurf/outSrv/outMemBytes are populated.
	// Returns false if the texture should fall back to classic full-texture loading (UI, sky, cubemap, small, non-DDS, etc.).
	bool TryLoadTexture(
		CTexture* tex,
		LPCSTR rawName,
		ID3DBaseTexture*& outSurf,
		ID3D11ShaderResourceView*& outSrv,
		u32& outMemBytes);

	// Called from CTexture::Unload() and CTexture::~CTexture() before releasing surfaces.
	void UnregisterTexture(CTexture* tex);

	// Called when an external consumer calls CTexture::surface_get() on a streamed texture.
	// Pins it to highest priority so it promotes immediately and won't be demoted.
	void PinTexture(CTexture* tex);

	// Called once per frame on the Render Thread BEFORE scene draw calls begin.
	// Commits completed promotions (upload-budget capped), ramps MinLOD fades,
	// dispatches new promotion jobs, and demotes stale textures under VRAM pressure.
	void Update(ID3D11DeviceContext* ctx, u32 curFrame);

	// Called when the camera jumps a large distance (e.g. same-map fast travel) to
	// proactively shed far-side textures before newly spawned destination assets push VRAM over budget.
	void NotifyCameraTeleport(u32 curFrame);

	// Called on device destroy / vid_restart / level unload teardown.
	void DrainAndShutdown();

	// Console command helper (`r4_tex_stream_dump`)
	void DumpStats();
	void GetSoakTelemetry(u32& outTracked, u32& outPromoted, u64& outResidentBytes, u64& outDxgiUsed, u64& outDxgiBudget);

private:
	CTextureStreamer() = default;
	~CTextureStreamer();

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
		u32 width = 0;
		u32 height = 0;
		u32 mipCount = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		u64 dataOffset = 0;
		u64 fileSize = 0;
		bool isLooseFile = false;
		SMipLayout mips[16]{};
	};

	struct SStreamEntry
	{
		CTexture* tex = nullptr;
		u64 generation = 0;
		xr_string resolvedPath;
		SDdsInfo dds{};

		u32 minAllowedMip = 0;  // Respects user `texture_lod`
		u32 tailMip = 0;        // Always-resident mip-tail index
		u32 currentMip = 0;     // Currently bound mip index on CTexture
		u32 tailBytes = 0;      // VRAM bytes of tail texture
		u32 hiBytes = 0;        // VRAM bytes of promoted texture (0 when at tail)

		ID3D11Texture2D* tailTex = nullptr;
		ID3D11ShaderResourceView* tailSrv = nullptr;
		ID3D11Texture2D* hiTex = nullptr;
		ID3D11ShaderResourceView* hiSrv = nullptr;

		float currentMinLod = 0.0f; // For smooth SetResourceMinLOD fade-in
		u32 lastUsedFrame = 0;
		u32 lastPromotedFrame = 0;
		int priorityBoost = 0;  // Higher for weapons, hands, actors
		u32 listIdx = u32(-1);  // Index in m_entryList for O(1) swap-and-pop removal
		bool pinned = false;
		bool inFlight = false;
		bool ramping = false;
		bool alive = true;
	};

	struct SPromoteRequest
	{
		CTexture* tex = nullptr;
		u64 generation = 0;
		xr_string resolvedPath;
		SDdsInfo dds{};
		u32 targetMip = 0;
	};

	struct SPromoteResult
	{
		CTexture* tex = nullptr;
		u64 generation = 0;
		u32 targetMip = 0;
		u32 bytes = 0;
		ID3D11Texture2D* newTex = nullptr;
		ID3D11ShaderResourceView* newSrv = nullptr;
		bool ok = false;
	};

	void EnsureWorkerStarted();
	void WorkerLoop();
	void PollDxgiVramBudget(u32 curFrame);

	static bool IsStreamableName(LPCSTR lowerName, int& outPriorityBoost);
	static bool ResolveDdsPath(LPCSTR rawName, string_path& outResolved);
	static bool ParseDdsHeader(LPCSTR resolvedPath, SDdsInfo& outInfo);
	static bool ReadMipSliceAndCreate(
		LPCSTR resolvedPath,
		const SDdsInfo& info,
		u32 firstMip,
		bool allowResourceClamp,
		ID3D11Texture2D*& outTex,
		ID3D11ShaderResourceView*& outSrv,
		u32& outBytes);

	std::mutex m_mutex;
	std::unordered_map<CTexture*, SStreamEntry*> m_entries;
	std::vector<SStreamEntry*> m_entryList;
	std::vector<SStreamEntry*> m_rampingEntries;
	u64 m_nextGeneration = 1;
	u32 m_lastScanFrame = 0;

	// Background IO & D3D11 resource-creation worker
	std::mutex m_queueMutex;
	std::condition_variable m_queueCv;
	std::deque<SPromoteRequest> m_pendingJobs;
	std::deque<SPromoteResult> m_completedJobs;
	std::thread m_worker;
	std::atomic<bool> m_workerRunning{ false };
	std::atomic<bool> m_workerStop{ false };
	u32 m_inFlightCount = 0;

	// Live accounting & DXGI 1.4 VRAM tracking
	std::vector<IUnknown*> m_deferredRelease;
	u64 m_totalTailBytes = 0;
	u64 m_totalHiBytes = 0;
	u64 m_dxgiBudgetBytes = 0;
	u64 m_dxgiUsageBytes = 0;
	u64 m_effectivePoolBudgetBytes = 2048ull * 1024ull * 1024ull;
	u32 m_lastVramPollFrame = 0;
	u32 m_teleportCleanupUntilFrame = 0;
	u32 m_lastStatsLogFrame = 0;
	u32 m_totalPromotions = 0;
	u32 m_totalDemotions = 0;
	bool m_vramEmergency = false;
};

#endif // USE_DX11
