#pragma once

#if defined(USE_DX11) || defined(USE_DX12)

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Many mods ship textures uncompressed, at four times the VRAM. The first time one is loaded, an idle-priority
// thread writes a BC7 copy to appdata\textures_cache, and from the next load on that copy is used instead.
// The mod's own files are never changed, and a texture that would visibly suffer stays as it is.
class CTextureCompressor
{
public:
	static CTextureCompressor& Instance();

	// Points path at the compressed copy of that file, if there is an up-to-date one
	bool Redirect(string_path& path);
#if defined(USE_DX11)
	// Same for textures that are not streamed: the finished texture, or null
	ID3D11Texture2D* Load(LPCSTR path, int skipTopMips, bool staging, u32& outBytes);
#endif
#if defined(USE_DX12)
	// Same for textures that are not streamed on DX12: reads the cached BC7 DDS bytes into outBytes
	bool LoadBytes(LPCSTR path, std::vector<u8>& outBytes);
#endif
	// Queues the DDS file at path when it is uncompressed. dds: at least its header
	void Consider(LPCSTR path, LPCSTR name, const void* dds, size_t size);
	void Shutdown();

private:
	struct SJob
	{
		xr_string path;
		u64 pathKey, version;
		bool addMips;
	};
	struct SCached
	{
		u64 version;
		u64 size; // 0 = tried and rejected
	};

	~CTextureCompressor() { Shutdown(); }
	static bool Key(LPCSTR path, u64& pathKey, u64& version);
	void EnsureIndex(); // m_mutex held
	xr_string FileName(u64 pathKey, u64 version) const;
	void WorkerLoop();
	bool Compress(const SJob& job, std::vector<u8>& out, u64& sourceBytes);
	void Store(const SJob& job, const std::vector<u8>& data);

	std::mutex m_mutex;
	std::condition_variable m_cv;
	std::deque<SJob> m_jobs;
	std::unordered_set<u64> m_queued;
	std::unordered_map<u64, SCached> m_index;
	string_path m_dir{};
	u64 m_cacheBytes = 0;
	std::thread m_worker;
	std::atomic<bool> m_stop{ false };
};

#endif // USE_DX11 || USE_DX12
