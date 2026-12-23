#pragma once

#include <d3dcommon.h>
#include <d3dcompiler.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Unified content-addressed DX11 shader binary cache + parallel TBB pre-warm pipeline.
// Replaces thousands of loose shaders_cache/r4/* files with a single atomic binary store
// (appdata/shaders_cache/dx11_cache.bin) plus a persistent permutation manifest
// (appdata/shaders_cache/dx11_manifest.bin) for multi-threaded pre-warming.
class CDX11ShaderCache
{
public:
	static constexpr UINT kNativeStrictFlags =
		D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS;
	static constexpr UINT kNativeFastFlags =
		D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;

	static CDX11ShaderCache& Instance();

	// Initialize cache & manifest from disk, validate GPU/driver/ShaderBus ABI,
	// and migrate/remove legacy loose appdata/shaders_cache/r4/ folder if present.
	void Initialize();

	// Flush dirty cache & manifest atomically and release in-memory resources.
	void Shutdown();

	// Clear cached VFS source snapshots on vid_restart so edited shaders re-hash,
	// flush dirty entries, and re-prewarm native shaders.
	void OnDeviceReset();

	// Atomically write dx11_cache.bin / dx11_manifest.bin if modified since last flush.
	void FlushIfDirty();

	// Console command `r4_shader_cache_clear`: purge in-memory & on-disk cache + manifest.
	void ClearCache();

	// Compile or load from cache for legacy X-Ray shaders (called from CRender::shader_compile).
	// Returns D3D compile HRESULT; on S_OK, outBytecode contains valid DXBC bytes.
	HRESULT CompileOrLoadFromSource(
		LPCSTR shaderName,
		const void* pSrcData,
		UINT srcDataLen,
		LPCSTR pFunctionName,
		LPCSTR pTarget,
		const D3D_SHADER_MACRO* pDefines,
		DWORD compileFlags,
		u64 settingsSig,
		bool recordManifest,
		std::vector<u8>& outBytecode,
		ID3DBlob** ppErrorMsgs);

	// Compile or load from cache for native DX11 shaders (CNativeGraphics, CNativeLighting,
	// CNativeWorldGI, CNativeWindField, CVolumetricFroxels).
	// `relPathOrName` may be either "native_gtao.cs" or "r3\\native_light_cull.cs".
	bool CompileOrLoadFromFile(
		LPCSTR relPathOrName,
		LPCSTR pEntryPoint,
		LPCSTR pTarget,
		const D3D_SHADER_MACRO* pDefines,
		UINT compileFlags,
		ID3DBlob** ppOutBlob,
		LPCSTR logTag);

	// Parallel TBB pre-warm for all built-in native DX11 compute/vertex/pixel shaders.
	void PrewarmNativeShaders();

	// Parallel TBB pre-warm for all previously-seen legacy X-Ray shader permutations
	// matching `settingsSig`. Updates the loading screen live while compiling misses.
	void PrewarmManifest(u64 settingsSig);

#if defined(USE_DX12)
	std::vector<std::vector<u8>> CopyBytecodes();
#endif

	bool IsCollecting() const { return m_collecting; }
	bool IsInitialized() const { return m_initialized; }
	bool IsGBufferStereographic() const { return m_gbufStereographic; }
	bool IsGBufferHemiSq() const { return m_gbufHemiSq; }

private:
	CDX11ShaderCache() = default;
	~CDX11ShaderCache() = default;
	CDX11ShaderCache(const CDX11ShaderCache&) = delete;
	CDX11ShaderCache& operator=(const CDX11ShaderCache&) = delete;

	struct SKey
	{
		u64 h1 = 0;
		u64 h2 = 0;

		bool operator==(const SKey& o) const { return h1 == o.h1 && h2 == o.h2; }
	};

	struct SKeyHash
	{
		size_t operator()(const SKey& k) const { return size_t(k.h1 ^ (k.h2 * 0x9E3779B97F4A7C15ull)); }
	};

	struct SCacheEntry
	{
		std::vector<u8> bytecode;
		u32 crc = 0;
		u32 lastSession = 0;
	};

	struct SManifestMacro
	{
		std::string name;
		std::string value;
	};

	struct SManifestEntry
	{
		std::string sourceRelPath;
		std::string entryPoint;
		std::string target;
		u32 compileFlags = 0;
		u64 settingsSig = 0;
		std::vector<SManifestMacro> defines;
	};

	struct SCachedSourceFile
	{
		std::string normRelPath;
		std::vector<u8> bytes; // null-terminated; logical length is dataSize
		u32 dataSize = 0;
		std::vector<std::string> includes;
		SKey directHash;
		bool exists = false;
	};

	struct SHashState
	{
		u64 h1 = 0xCBF29CE484222325ull;
		u64 h2 = 0x9E3779B97F4A7C15ull;
		void Update(const void* data, size_t len);
		void UpdateU32(u32 v) { Update(&v, sizeof(v)); }
		void UpdateU64(u64 v) { Update(&v, sizeof(v)); }
		void UpdateStr(LPCSTR s);
		void UpdateStr(const std::string& s) { UpdateStr(s.c_str()); }
		SKey Finalize() const;
	};

	class CCachedShaderInclude;

	// Path & VFS source helpers
	std::string NormalizeRelPath(LPCSTR path) const;
	std::string ResolveNativeRelPath(LPCSTR relPathOrName) const;
	std::shared_ptr<const SCachedSourceFile> GetOrLoadSourceFile(const std::string& normRelPath);
	std::shared_ptr<const SCachedSourceFile> ResolveIncludeFile(LPCSTR incName, const std::string& parentDir);
	void PreloadFileTree(const std::string& normRelPath, std::unordered_set<std::string>& visited);
	void HashSourceAndIncludes(
		const void* srcData,
		size_t srcLen,
		const std::vector<std::string>& topIncludes,
		const std::string& parentDir,
		SHashState& state);
	void HashIncludeRecursive(
		LPCSTR incName,
		const std::string& parentDir,
		std::unordered_set<std::string>& visited,
		SHashState& state);

	static void ParseIncludesFromSource(const char* src, size_t len, std::vector<std::string>& outIncludes);
	static std::string GetDirPrefix(const std::string& normRelPath);

	SKey ComputeShaderKey(
		const void* srcData,
		size_t srcLen,
		const std::vector<std::string>& topIncludes,
		const std::string& parentDir,
		LPCSTR entryPoint,
		LPCSTR target,
		const D3D_SHADER_MACRO* defines,
		UINT compileFlags);

	// Cache lookup / insert
	bool LookupBytecode(const SKey& key, std::vector<u8>& outBytecode);
	void StoreBytecode(const SKey& key, const void* bytecode, size_t size);

	// Manifest recording
	void RecordManifestEntry(
		LPCSTR shaderName,
		const void* pSrcData,
		UINT srcDataLen,
		LPCSTR pFunctionName,
		LPCSTR pTarget,
		const D3D_SHADER_MACRO* pDefines,
		DWORD compileFlags,
		u64 settingsSig);
	std::vector<std::string> ScanModels();
	void CollectModelShaders(u64 settingsSig);
	static u64 ComputeManifestEntryId(const SManifestEntry& e);

	// Disk persistence & legacy cleanup
	void DetectGBufferEncoding();
	void BuildNativeMacros(const D3D_SHADER_MACRO* userDefines, std::vector<D3D_SHADER_MACRO>& outMacros) const;
	void QueryGpuSignature(u32& outVendor, u32& outDevice, u32& outRevision, u64& outDriverVer) const;
	void LoadCacheFromDisk();
	void SaveCacheToDisk();
	void LoadManifestFromDisk();
	void SaveManifestToDisk();
	void CleanupLegacyCacheDir();
	void PruneCacheLocked();
	static bool AtomicWriteFile(LPCSTR finalPath, const std::vector<u8>& bytes);

	bool m_initialized = false;
	bool m_collected = false;  // models already gone through for the current options
	bool m_collecting = false; // shaders are only listed, not compiled
	bool m_gbufStereographic = false;
	bool m_gbufHemiSq = false;
	u32 m_gpuVendorId = 0;
	u32 m_gpuDeviceId = 0;
	u32 m_gpuRevision = 0;
	u64 m_gpuDriverVer = 0;
	u32 m_shaderBusVer = 0;
	u32 m_sessionCounter = 1;

	string_path m_cacheFilePath{};
	string_path m_manifestFilePath{};
	string_path m_shaderPathPrefix{};

	std::atomic<bool> m_cacheDirty{ false };
	std::atomic<bool> m_manifestDirty{ false };
	std::atomic<u32> m_statsHits{ 0 };
	std::atomic<u32> m_statsMisses{ 0 };

	// Strict lock ordering: never hold more than one mutex at a time.
	std::mutex m_vfsMutex;
	std::unordered_map<std::string, std::shared_ptr<const SCachedSourceFile>> m_sourceCache;

	std::shared_mutex m_cacheMutex;
	std::unordered_map<SKey, SCacheEntry, SKeyHash> m_entries;

	std::mutex m_manifestMutex;
	std::vector<SManifestEntry> m_manifest;
	std::unordered_set<u64> m_manifestIds;
	std::unordered_set<SKey, SKeyHash> m_failedKeys; // not worth retrying this session
};
