#include "stdafx.h"
#include "r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/dxRenderDeviceRender.h"
#include "../../xrEngine/x_ray.h"
#include "../../xrEngine/IGame_Level.h"
#include "../../xrEngine/fmesh.h"
#if defined(USE_DX12)
#include "../xrRenderDX12/dx12_device.h"
#endif
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <tbb/task_arena.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <thread>

void fix_texture_name(LPSTR fn);

namespace
{
	constexpr u32 kCacheMagic = 0x31435358u;     // 'XSC1'
	constexpr u32 kCacheVersion = 1u;
	constexpr u32 kManifestMagic = 0x314D5358u;  // 'XSM1'
	constexpr u32 kManifestVersion = 1u;
	constexpr u32 kMaxManifestEntries = 16384u;
	constexpr u32 kKeepRecentSessions = 4u;
	constexpr size_t kMaxCacheBytes = 192ull * 1024ull * 1024ull;
	constexpr size_t kPruneTargetBytes = 160ull * 1024ull * 1024ull;

	u64 SplitMix64(u64 x)
	{
		x += 0x9E3779B97F4A7C15ull;
		x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
		x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
		return x ^ (x >> 31);
	}

	void EnsureParentDirs(LPCSTR filePath)
	{
		if (!filePath || !filePath[0])
			return;
		string_path tmp;
		xr_strcpy(tmp, filePath);
		for (char* p = tmp; *p; ++p)
		{
			if (*p == '/')
				*p = '\\';
		}
		for (char* p = tmp; *p; ++p)
		{
			if (*p == '\\' && p > tmp && *(p - 1) != ':')
			{
				*p = 0;
				CreateDirectoryA(tmp, nullptr);
				*p = '\\';
			}
		}
	}

	void DeleteDirectoryRecursive(const std::string& dirPath)
	{
		std::string pattern = dirPath + "\\*";
		WIN32_FIND_DATAA ffd{};
		HANDLE hFind = FindFirstFileA(pattern.c_str(), &ffd);
		if (hFind != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (strcmp(ffd.cFileName, ".") == 0 || strcmp(ffd.cFileName, "..") == 0)
					continue;
				std::string child = dirPath + "\\" + ffd.cFileName;
				if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				{
					DeleteDirectoryRecursive(child);
				}
				else
				{
					SetFileAttributesA(child.c_str(), FILE_ATTRIBUTE_NORMAL);
					DeleteFileA(child.c_str());
				}
			} while (FindNextFileA(hFind, &ffd));
			FindClose(hFind);
		}
		RemoveDirectoryA(dirPath.c_str());
	}

	template <typename T>
	void AppendPod(std::vector<u8>& buf, const T& v)
	{
		const u8* p = reinterpret_cast<const u8*>(&v);
		buf.insert(buf.end(), p, p + sizeof(T));
	}

	void AppendString(std::vector<u8>& buf, const std::string& s)
	{
		const u32 len = u32(s.size());
		AppendPod(buf, len);
		if (len > 0)
		{
			const u8* p = reinterpret_cast<const u8*>(s.data());
			buf.insert(buf.end(), p, p + len);
		}
	}

	template <typename T>
	bool ReadPod(const u8*& cur, const u8* end, T& out)
	{
		if (size_t(end - cur) < sizeof(T))
			return false;
		CopyMemory(&out, cur, sizeof(T));
		cur += sizeof(T);
		return true;
	}

	bool ReadString(const u8*& cur, const u8* end, std::string& out, u32 maxLen = 4096u)
	{
		u32 len = 0;
		if (!ReadPod(cur, end, len) || len > maxLen || size_t(end - cur) < len)
			return false;
		out.assign(reinterpret_cast<const char*>(cur), len);
		cur += len;
		return true;
	}
}

// -----------------------------------------------------------------------------
// Dual 64-bit stream hasher (128-bit collision-free key)
// -----------------------------------------------------------------------------
void CDX11ShaderCache::SHashState::Update(const void* data, size_t len)
{
	if (!data || len == 0)
		return;
	const u8* bytes = static_cast<const u8*>(data);
	size_t i = 0;
	for (; i + 8 <= len; i += 8)
	{
		u64 v = 0;
		CopyMemory(&v, bytes + i, 8);
		h1 ^= v;
		h1 *= 0x100000001B3ull;
		h1 ^= (h1 >> 33);

		h2 ^= SplitMix64(v + u64(i));
		h2 = (h2 << 27) | (h2 >> 37);
		h2 *= 0x94D049BB133111EBull;
	}
	for (; i < len; ++i)
	{
		const u64 b = bytes[i];
		h1 ^= b;
		h1 *= 0x100000001B3ull;

		h2 ^= (b + 0x9E3779B97F4A7C15ull + (h2 << 6) + (h2 >> 2));
		h2 *= 0xBF58476D1CE4E5B9ull;
	}
}

void CDX11ShaderCache::SHashState::UpdateStr(LPCSTR s)
{
	if (!s)
	{
		UpdateU32(0xFFFFFFFFu);
		return;
	}
	const u32 len = u32(strlen(s));
	UpdateU32(len);
	if (len > 0)
		Update(s, len);
}

CDX11ShaderCache::SKey CDX11ShaderCache::SHashState::Finalize() const
{
	SKey k;
	k.h1 = SplitMix64(h1 ^ (h2 >> 17));
	k.h2 = SplitMix64(h2 ^ (h1 << 13) ^ 0xA0761D6478BD642Full);
	return k;
}

// -----------------------------------------------------------------------------
// Thread-safe RAM-backed ID3DInclude implementation
// -----------------------------------------------------------------------------
class CDX11ShaderCache::CCachedShaderInclude : public ID3DInclude
{
public:
	CCachedShaderInclude(CDX11ShaderCache& cache, std::string rootParentDir)
		: m_cache(cache), m_rootParentDir(std::move(rootParentDir))
	{
	}

	HRESULT __stdcall Open(
		D3D_INCLUDE_TYPE /*IncludeType*/,
		LPCSTR pFileName,
		LPCVOID pParentData,
		LPCVOID* ppData,
		UINT* pBytes) override
	{
		if (!pFileName || !pFileName[0] || !ppData || !pBytes)
			return E_FAIL;

		std::string parentDir = m_rootParentDir;
		if (pParentData)
		{
			auto it = m_pinned.find(pParentData);
			if (it != m_pinned.end() && it->second)
				parentDir = CDX11ShaderCache::GetDirPrefix(it->second->normRelPath);
		}

		auto file = m_cache.ResolveIncludeFile(pFileName, parentDir);
		if (!file || !file->exists)
			return E_FAIL;

		const void* ptr = file->bytes.data();
		m_pinned[ptr] = file;
		*ppData = ptr;
		*pBytes = file->dataSize;
		return S_OK;
	}

	HRESULT __stdcall Close(LPCVOID pData) override
	{
		if (pData)
			m_pinned.erase(pData);
		return S_OK;
	}

private:
	CDX11ShaderCache& m_cache;
	std::string m_rootParentDir;
	std::unordered_map<LPCVOID, std::shared_ptr<const SCachedSourceFile>> m_pinned;
};

// -----------------------------------------------------------------------------
// Singleton & lifecycle
// -----------------------------------------------------------------------------
CDX11ShaderCache& CDX11ShaderCache::Instance()
{
	static CDX11ShaderCache s_instance;
	return s_instance;
}

void CDX11ShaderCache::QueryGpuSignature(u32& outVendor, u32& outDevice, u32& outRevision, u64& outDriverVer) const
{
	outVendor = 0;
	outDevice = 0;
	outRevision = 0;
	outDriverVer = 0;

#if defined(USE_DX12)
	if (IDXGIAdapter4* adapter = xrDX12::CDx12Device::Instance().GetAdapter())
	{
		DXGI_ADAPTER_DESC3 desc{};
		if (SUCCEEDED(adapter->GetDesc3(&desc)))
		{
			outVendor = desc.VendorId;
			outDevice = desc.DeviceId;
			outRevision = desc.Revision;
		}
		LARGE_INTEGER umdVer{};
		if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umdVer)))
			outDriverVer = u64(umdVer.QuadPart);
	}
#else
	if (HW.m_pAdapter)
	{
		DXGI_ADAPTER_DESC desc{};
		if (SUCCEEDED(HW.m_pAdapter->GetDesc(&desc)))
		{
			outVendor = desc.VendorId;
			outDevice = desc.DeviceId;
			outRevision = desc.Revision;
		}
		LARGE_INTEGER umdVer{};
		if (SUCCEEDED(HW.m_pAdapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umdVer)))
		{
			outDriverVer = u64(umdVer.QuadPart);
		}
	}
#endif
}

void CDX11ShaderCache::Initialize()
{
	if (m_initialized)
		return;

	xr_strcpy(m_shaderPathPrefix, ::Render ? ::Render->getShaderPath() : "r3\\");
#if defined(USE_DX12)
	FS.update_path(m_cacheFilePath, "$app_data_root$", "shaders_cache\\dx12_cache.bin");
	FS.update_path(m_manifestFilePath, "$app_data_root$", "shaders_cache\\dx12_manifest.bin");
#else
	FS.update_path(m_cacheFilePath, "$app_data_root$", "shaders_cache\\dx11_cache.bin");
	FS.update_path(m_manifestFilePath, "$app_data_root$", "shaders_cache\\dx11_manifest.bin");
#endif

	QueryGpuSignature(m_gpuVendorId, m_gpuDeviceId, m_gpuRevision, m_gpuDriverVer);
	m_shaderBusVer = u32(ShaderBus::version());
	m_sessionCounter = 1;
	m_statsHits.store(0, std::memory_order_relaxed);
	m_statsMisses.store(0, std::memory_order_relaxed);
	m_cacheDirty.store(false, std::memory_order_relaxed);
	m_manifestDirty.store(false, std::memory_order_relaxed);

	CleanupLegacyCacheDir();
	DetectGBufferEncoding();
	LoadManifestFromDisk();
	LoadCacheFromDisk();

	m_initialized = true;
}

void CDX11ShaderCache::DetectGBufferEncoding()
{
	m_gbufStereographic = false;
	m_gbufHemiSq = false;

	const std::string gbufPath = ResolveNativeRelPath("gbuffer_stage.h");
	auto file = GetOrLoadSourceFile(gbufPath);
	if (file && file->exists && !file->bytes.empty())
	{
		const char* src = reinterpret_cast<const char*>(file->bytes.data());
		if (strstr(src, "dot(norm, norm)") != nullptr &&
			(strstr(src, "1.0f + k") != nullptr || strstr(src, "1.0 + k") != nullptr))
		{
			m_gbufStereographic = true;
		}
		if (strstr(src, "return he * he;") != nullptr)
		{
			m_gbufHemiSq = true;
		}
	}
	Msg("* [ShaderCache] Active G-Buffer encoding: %s normals, %s hemi.",
		m_gbufStereographic ? "stereographic" : "spherical",
		m_gbufHemiSq ? "squared" : "linear");
}

void CDX11ShaderCache::BuildNativeMacros(const D3D_SHADER_MACRO* userDefines, std::vector<D3D_SHADER_MACRO>& outMacros) const
{
	outMacros.clear();
	bool hasStereo = false;
	bool hasHemi = false;
	if (userDefines)
	{
		for (const D3D_SHADER_MACRO* m = userDefines; m->Name != nullptr; ++m)
		{
			if (strcmp(m->Name, "GBUF_NORMAL_STEREOGRAPHIC") == 0 || strcmp(m->Name, "NATIVE_GBUF_STEREOGRAPHIC") == 0)
				hasStereo = true;
			if (strcmp(m->Name, "GBUF_HEMI_SQRT") == 0 || strcmp(m->Name, "NATIVE_GBUF_HEMI_SQ") == 0)
				hasHemi = true;
			outMacros.push_back(*m);
		}
	}
	if (m_gbufStereographic && !hasStereo)
		outMacros.push_back({ "GBUF_NORMAL_STEREOGRAPHIC", "1" });
	if (m_gbufHemiSq && !hasHemi)
		outMacros.push_back({ "GBUF_HEMI_SQRT", "1" });
	outMacros.push_back({ nullptr, nullptr });
}

void CDX11ShaderCache::Shutdown()
{
	if (!m_initialized)
		return;

	FlushIfDirty();

	const u32 hits = m_statsHits.load(std::memory_order_relaxed);
	const u32 misses = m_statsMisses.load(std::memory_order_relaxed);
	Msg("* [ShaderCache] Shutdown: %u hits, %u misses (%.1f%% hit rate)",
		hits, misses, (hits + misses) > 0 ? (100.0 * double(hits) / double(hits + misses)) : 100.0);

	{
		std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
		m_entries.clear();
	}
	{
		std::lock_guard<std::mutex> lock(m_vfsMutex);
		m_sourceCache.clear();
	}
	{
		std::lock_guard<std::mutex> lock(m_manifestMutex);
		m_manifest.clear();
		m_manifestIds.clear();
	}
	m_initialized = false;
}

void CDX11ShaderCache::OnDeviceReset()
{
	if (!m_initialized)
		return;

	FlushIfDirty();
	{
		std::lock_guard<std::mutex> lock(m_vfsMutex);
		m_sourceCache.clear();
	}
	m_collected = false; // options may have changed the shader defines
	DetectGBufferEncoding();
	QueryGpuSignature(m_gpuVendorId, m_gpuDeviceId, m_gpuRevision, m_gpuDriverVer);
	PrewarmNativeShaders();
}

void CDX11ShaderCache::FlushIfDirty()
{
	if (!m_initialized || !ps_r4_shader_cache)
		return;

	if (m_cacheDirty.exchange(false, std::memory_order_acq_rel))
		SaveCacheToDisk();

	if (m_manifestDirty.exchange(false, std::memory_order_acq_rel))
		SaveManifestToDisk();
}

void CDX11ShaderCache::ClearCache()
{
	{
		std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
		m_entries.clear();
	}
	{
		std::lock_guard<std::mutex> lock(m_manifestMutex);
		m_manifest.clear();
		m_manifestIds.clear();
	}
	{
		std::lock_guard<std::mutex> lock(m_vfsMutex);
		m_sourceCache.clear();
	}
	m_cacheDirty.store(false, std::memory_order_relaxed);
	m_manifestDirty.store(false, std::memory_order_relaxed);
	m_statsHits.store(0, std::memory_order_relaxed);
	m_statsMisses.store(0, std::memory_order_relaxed);

	if (m_cacheFilePath[0])
		DeleteFileA(m_cacheFilePath);
	if (m_manifestFilePath[0])
		DeleteFileA(m_manifestFilePath);

	CleanupLegacyCacheDir();
	Msg("* [ShaderCache] Cleared DX11 shader cache and permutation manifest.");
}

// -----------------------------------------------------------------------------
// Path normalization & VFS source snapshot
// -----------------------------------------------------------------------------
std::string CDX11ShaderCache::NormalizeRelPath(LPCSTR path) const
{
	if (!path)
		return {};
	std::string out;
	out.reserve(strlen(path));
	for (LPCSTR p = path; *p; ++p)
	{
		char c = *p;
		if (c == '/')
			c = '\\';
		c = char(std::tolower(static_cast<unsigned char>(c)));
		if (c == '\\' && !out.empty() && out.back() == '\\')
			continue;
		out.push_back(c);
	}
	while (out.size() >= 2 && out[0] == '.' && out[1] == '\\')
		out.erase(0, 2);
	return out;
}

std::string CDX11ShaderCache::GetDirPrefix(const std::string& normRelPath)
{
	const size_t pos = normRelPath.find_last_of('\\');
	if (pos == std::string::npos)
		return {};
	return normRelPath.substr(0, pos + 1);
}

std::string CDX11ShaderCache::ResolveNativeRelPath(LPCSTR relPathOrName) const
{
	if (!relPathOrName || !relPathOrName[0])
		return {};
	std::string norm = NormalizeRelPath(relPathOrName);
	// If caller already included a folder prefix like "r3\native_pcss_sun.cs", keep it.
	if (norm.find('\\') != std::string::npos)
		return norm;
	std::string prefix = NormalizeRelPath(m_shaderPathPrefix);
	if (!prefix.empty() && prefix.back() != '\\')
		prefix.push_back('\\');
	return prefix + norm;
}

void CDX11ShaderCache::ParseIncludesFromSource(const char* src, size_t len, std::vector<std::string>& outIncludes)
{
	outIncludes.clear();
	if (!src || len == 0)
		return;

	bool inBlockComment = false;
	size_t i = 0;
	while (i < len)
	{
		const size_t lineStart = i;
		while (i < len && src[i] != '\n' && src[i] != '\r')
			++i;
		const size_t lineEnd = i;
		while (i < len && (src[i] == '\n' || src[i] == '\r'))
			++i;

		// Strip comments while scanning for a leading #include directive
		size_t p = lineStart;
		while (p < lineEnd)
		{
			if (inBlockComment)
			{
				if (p + 1 < lineEnd && src[p] == '*' && src[p + 1] == '/')
				{
					inBlockComment = false;
					p += 2;
				}
				else
				{
					++p;
				}
				continue;
			}
			if (src[p] == ' ' || src[p] == '\t')
			{
				++p;
				continue;
			}
			if (p + 1 < lineEnd && src[p] == '/' && src[p + 1] == '*')
			{
				inBlockComment = true;
				p += 2;
				continue;
			}
			break;
		}

		if (!inBlockComment && p < lineEnd && src[p] == '#')
		{
			++p;
			while (p < lineEnd && (src[p] == ' ' || src[p] == '\t'))
				++p;
			if (lineEnd - p >= 7 && memcmp(src + p, "include", 7) == 0)
			{
				p += 7;
				while (p < lineEnd && (src[p] == ' ' || src[p] == '\t'))
					++p;
				if (p < lineEnd && (src[p] == '"' || src[p] == '<'))
				{
					const char closeCh = (src[p] == '"') ? '"' : '>';
					++p;
					const size_t nameStart = p;
					while (p < lineEnd && src[p] != closeCh)
						++p;
					if (p < lineEnd && p > nameStart)
					{
						outIncludes.emplace_back(src + nameStart, p - nameStart);
					}
				}
			}
		}

		// Track any block comment openings/closings on the remainder of the line
		while (p < lineEnd)
		{
			if (inBlockComment)
			{
				if (p + 1 < lineEnd && src[p] == '*' && src[p + 1] == '/')
				{
					inBlockComment = false;
					p += 2;
				}
				else
				{
					++p;
				}
			}
			else
			{
				if (p + 1 < lineEnd && src[p] == '/' && src[p + 1] == '/')
					break;
				if (p + 1 < lineEnd && src[p] == '/' && src[p + 1] == '*')
				{
					inBlockComment = true;
					p += 2;
				}
				else
				{
					++p;
				}
			}
		}
	}
}

std::shared_ptr<const CDX11ShaderCache::SCachedSourceFile> CDX11ShaderCache::GetOrLoadSourceFile(const std::string& normRelPath)
{
	if (normRelPath.empty())
		return nullptr;

	std::lock_guard<std::mutex> lock(m_vfsMutex);
	auto it = m_sourceCache.find(normRelPath);
	if (it != m_sourceCache.end())
		return it->second;

	auto entry = std::make_shared<SCachedSourceFile>();
	entry->normRelPath = normRelPath;

	IReader* R = FS.r_open("$game_shaders$", normRelPath.c_str());
	if (R)
	{
		const u32 sz = u32(R->length());
		entry->dataSize = sz;
		entry->bytes.resize(size_t(sz) + 1u);
		if (sz > 0)
			CopyMemory(entry->bytes.data(), R->pointer(), sz);
		entry->bytes[sz] = 0;
		FS.r_close(R);

		SHashState hs;
		hs.Update(entry->bytes.data(), entry->dataSize);
		entry->directHash = hs.Finalize();
		ParseIncludesFromSource(reinterpret_cast<const char*>(entry->bytes.data()), entry->dataSize, entry->includes);
		entry->exists = true;
	}
	else
	{
		entry->exists = false;
	}

	m_sourceCache.emplace(normRelPath, entry);
	return entry;
}

std::shared_ptr<const CDX11ShaderCache::SCachedSourceFile> CDX11ShaderCache::ResolveIncludeFile(
	LPCSTR incName,
	const std::string& parentDir)
{
	if (!incName || !incName[0])
		return nullptr;

	// 1. <shaderPath><incName> (matches r4.cpp::includer)
	{
		string_path candidate;
		strconcat(sizeof(candidate), candidate, m_shaderPathPrefix, incName);
		auto f = GetOrLoadSourceFile(NormalizeRelPath(candidate));
		if (f && f->exists)
			return f;
	}

	// 2. <parentDir><incName> (matches D3D_COMPILE_STANDARD_FILE_INCLUDE for nested subdirs)
	if (!parentDir.empty())
	{
		std::string cand = NormalizeRelPath((parentDir + incName).c_str());
		auto f = GetOrLoadSourceFile(cand);
		if (f && f->exists)
			return f;
	}

	// 3. Direct path under $game_shaders$ (matches r4.cpp::includer fallback)
	{
		auto f = GetOrLoadSourceFile(NormalizeRelPath(incName));
		if (f && f->exists)
			return f;
	}

	return nullptr;
}

void CDX11ShaderCache::PreloadFileTree(const std::string& normRelPath, std::unordered_set<std::string>& visited)
{
	if (normRelPath.empty() || !visited.insert(normRelPath).second)
		return;

	auto f = GetOrLoadSourceFile(normRelPath);
	if (!f || !f->exists)
		return;

	const std::string parentDir = GetDirPrefix(f->normRelPath);
	for (const std::string& inc : f->includes)
	{
		auto incFile = ResolveIncludeFile(inc.c_str(), parentDir);
		if (incFile && incFile->exists)
			PreloadFileTree(incFile->normRelPath, visited);
	}
}

void CDX11ShaderCache::HashIncludeRecursive(
	LPCSTR incName,
	const std::string& parentDir,
	std::unordered_set<std::string>& visited,
	SHashState& state)
{
	state.UpdateStr("INC");
	state.UpdateStr(incName);

	auto file = ResolveIncludeFile(incName, parentDir);
	if (!file || !file->exists)
	{
		state.UpdateStr("MISSING");
		return;
	}

	state.UpdateStr(file->normRelPath);
	if (!visited.insert(file->normRelPath).second)
	{
		state.UpdateStr("SEEN");
		return;
	}

	state.UpdateU64(file->directHash.h1);
	state.UpdateU64(file->directHash.h2);
	state.UpdateU32(file->dataSize);

	const std::string childDir = GetDirPrefix(file->normRelPath);
	for (const std::string& childInc : file->includes)
	{
		HashIncludeRecursive(childInc.c_str(), childDir, visited, state);
	}
}

void CDX11ShaderCache::HashSourceAndIncludes(
	const void* srcData,
	size_t srcLen,
	const std::vector<std::string>& topIncludes,
	const std::string& parentDir,
	SHashState& state)
{
	state.UpdateU64(u64(srcLen));
	state.Update(srcData, srcLen);

	std::unordered_set<std::string> visited;
	for (const std::string& inc : topIncludes)
	{
		HashIncludeRecursive(inc.c_str(), parentDir, visited, state);
	}
}

CDX11ShaderCache::SKey CDX11ShaderCache::ComputeShaderKey(
	const void* srcData,
	size_t srcLen,
	const std::vector<std::string>& topIncludes,
	const std::string& parentDir,
	LPCSTR entryPoint,
	LPCSTR target,
	const D3D_SHADER_MACRO* defines,
	UINT compileFlags)
{
	SHashState state;
	state.UpdateU32(kCacheVersion);
	state.UpdateU32(m_shaderBusVer);
	state.UpdateU32(compileFlags);
	state.UpdateStr(entryPoint ? entryPoint : "");
	state.UpdateStr(target ? target : "");

	// Hash preprocessor macros in exact order
	u32 macroCount = 0;
	if (defines)
	{
		for (const D3D_SHADER_MACRO* m = defines; m->Name != nullptr; ++m)
		{
			++macroCount;
			state.UpdateStr(m->Name);
			state.UpdateStr(m->Definition ? m->Definition : "");
		}
	}
	state.UpdateU32(macroCount);

	HashSourceAndIncludes(srcData, srcLen, topIncludes, parentDir, state);
	return state.Finalize();
}

// -----------------------------------------------------------------------------
// In-memory cache access
// -----------------------------------------------------------------------------
bool CDX11ShaderCache::LookupBytecode(const SKey& key, std::vector<u8>& outBytecode)
{
	std::shared_lock<std::shared_mutex> lock(m_cacheMutex);
	auto it = m_entries.find(key);
	if (it == m_entries.end())
		return false;

	const SCacheEntry& e = it->second;
	if (e.bytecode.empty())
		return false;

	if (crc32(e.bytecode.data(), u32(e.bytecode.size())) != e.crc)
		return false;

	outBytecode = e.bytecode;
	// Safe benign update: lastSession is only inspected during single-threaded Flush/Prune
	const_cast<SCacheEntry&>(e).lastSession = m_sessionCounter;
	return true;
}

void CDX11ShaderCache::StoreBytecode(const SKey& key, const void* bytecode, size_t size)
{
	if (!bytecode || size == 0)
		return;

	SCacheEntry e;
	e.bytecode.resize(size);
	CopyMemory(e.bytecode.data(), bytecode, size);
	e.crc = crc32(e.bytecode.data(), u32(size));
	e.lastSession = m_sessionCounter;

	{
		std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
		m_entries[key] = std::move(e);
	}
	m_cacheDirty.store(true, std::memory_order_release);
}

// -----------------------------------------------------------------------------
// Manifest recording for legacy X-Ray shaders
// -----------------------------------------------------------------------------
u64 CDX11ShaderCache::ComputeManifestEntryId(const SManifestEntry& e)
{
	SHashState hs;
	hs.UpdateStr(e.sourceRelPath);
	hs.UpdateStr(e.entryPoint);
	hs.UpdateStr(e.target);
	hs.UpdateU32(e.compileFlags);
	hs.UpdateU64(e.settingsSig);
	hs.UpdateU32(u32(e.defines.size()));
	for (const auto& m : e.defines)
	{
		hs.UpdateStr(m.name);
		hs.UpdateStr(m.value);
	}
	return hs.Finalize().h1;
}

void CDX11ShaderCache::RecordManifestEntry(
	LPCSTR shaderName,
	const void* pSrcData,
	UINT srcDataLen,
	LPCSTR pFunctionName,
	LPCSTR pTarget,
	const D3D_SHADER_MACRO* pDefines,
	DWORD compileFlags,
	u64 settingsSig)
{
	if (!ps_r4_shader_prewarm || !shaderName || !shaderName[0] || !pTarget || strlen(pTarget) < 2)
		return;

	// Strip optional "(...)" specialization suffix
	std::string base(shaderName);
	const size_t parenPos = base.find('(');
	if (parenPos != std::string::npos)
		base.resize(parenPos);

	char ext[3] = { pTarget[0], pTarget[1], 0 };
	std::string baseNoSuffix = base;
	if (baseNoSuffix.size() >= 2 &&
		baseNoSuffix[baseNoSuffix.size() - 2] == '_' &&
		std::isdigit(static_cast<unsigned char>(baseNoSuffix.back())))
	{
		baseNoSuffix.resize(baseNoSuffix.size() - 2);
	}

	SHashState srcHs;
	srcHs.Update(pSrcData, srcDataLen);
	const SKey expectedHash = srcHs.Finalize();

	std::string prefix = NormalizeRelPath(m_shaderPathPrefix);
	if (!prefix.empty() && prefix.back() != '\\')
		prefix.push_back('\\');

	const std::string candidates[4] = {
		NormalizeRelPath((prefix + base + "." + ext).c_str()),
		NormalizeRelPath((prefix + baseNoSuffix + "." + ext).c_str()),
		NormalizeRelPath((base + "." + ext).c_str()),
		NormalizeRelPath((prefix + "stub_default." + ext).c_str())
	};

	std::string matchedRelPath;
	for (const std::string& cand : candidates)
	{
		if (cand.empty())
			continue;
		auto f = GetOrLoadSourceFile(cand);
		if (f && f->exists && f->dataSize == srcDataLen && f->directHash == expectedHash)
		{
			matchedRelPath = f->normRelPath;
			break;
		}
	}

	if (matchedRelPath.empty())
		return;

	SManifestEntry entry;
	entry.sourceRelPath = std::move(matchedRelPath);
	entry.entryPoint = pFunctionName ? pFunctionName : "main";
	entry.target = pTarget;
	entry.compileFlags = u32(compileFlags);
	entry.settingsSig = settingsSig;
	if (pDefines)
	{
		for (const D3D_SHADER_MACRO* m = pDefines; m->Name != nullptr; ++m)
		{
			SManifestMacro mm;
			mm.name = m->Name;
			mm.value = m->Definition ? m->Definition : "";
			entry.defines.push_back(std::move(mm));
		}
	}

	const u64 id = ComputeManifestEntryId(entry);
	std::lock_guard<std::mutex> lock(m_manifestMutex);
	if (m_manifestIds.find(id) != m_manifestIds.end())
		return;
	if (m_manifest.size() >= kMaxManifestEntries)
		return;

	m_manifestIds.insert(id);
	m_manifest.push_back(std::move(entry));
	m_manifestDirty.store(true, std::memory_order_release);
}

// Compiles one legacy X-Ray shader, retrying with the options some mod shaders and old compilers need
static HRESULT CompileLegacy(LPCSTR shaderName, const void* pSrcData, size_t srcDataLen, const D3D_SHADER_MACRO* pDefines,
	ID3DInclude& includer, LPCSTR pFunctionName, LPCSTR pTarget, DWORD compileFlags, ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs)
{
	ID3DBlob*& pShaderBuf = *ppCode;
	HRESULT hr = D3DCompile(
		pSrcData,
		srcDataLen,
		"", // NVPerfHUD workaround preserved from original r4.cpp
		pDefines,
		&includer,
		pFunctionName,
		pTarget,
		compileFlags,
		0,
		&pShaderBuf,
		ppErrorMsgs);

	// Older d3dcompiler_47.dll builds (e.g., Wine/Proton/Win7) can hit error X4580 on [branch] early-returns
	// in SV_Position vertex shaders (such as Atmos 2.69 atmos_light_volume.h). Retry once with flow control flattened.
	if (FAILED(hr) && !(compileFlags & D3DCOMPILE_AVOID_FLOW_CONTROL) &&
		ppErrorMsgs && *ppErrorMsgs && (*ppErrorMsgs)->GetBufferPointer() &&
		strstr(static_cast<const char*>((*ppErrorMsgs)->GetBufferPointer()), "X4580") != nullptr)
	{
		ID3DBlob* retryBuf = nullptr;
		ID3DBlob* retryErr = nullptr;
		const HRESULT retryHr = D3DCompile(
			pSrcData,
			srcDataLen,
			"",
			pDefines,
			&includer,
			pFunctionName,
			pTarget,
			compileFlags | D3DCOMPILE_AVOID_FLOW_CONTROL,
			0,
			&retryBuf,
			&retryErr);
		if (SUCCEEDED(retryHr) && retryBuf)
		{
			Msg("~ [ShaderCache] Shader '%s' hit X4580 on older d3dcompiler_47; compiled via D3DCOMPILE_AVOID_FLOW_CONTROL fallback.",
				shaderName ? shaderName : "");
			_RELEASE(*ppErrorMsgs);
			*ppErrorMsgs = retryErr;
			_RELEASE(pShaderBuf);
			pShaderBuf = retryBuf;
			hr = retryHr;
		}
		else
		{
			_RELEASE(retryBuf);
			_RELEASE(retryErr);
		}
	}

#if defined(USE_DX12)
	if ((FAILED(hr) || !pShaderBuf) && !(compileFlags & D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY))
	{
		ID3DBlob* compatBuf = nullptr;
		ID3DBlob* compatErr = nullptr;
		const HRESULT hrCompat = D3DCompile(
			pSrcData,
			srcDataLen,
			"",
			pDefines,
			&includer,
			pFunctionName,
			pTarget,
			compileFlags | D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY,
			0,
			&compatBuf,
			&compatErr);
		if (SUCCEEDED(hrCompat) && compatBuf)
		{
			_RELEASE(pShaderBuf);
			if (ppErrorMsgs && *ppErrorMsgs) { (*ppErrorMsgs)->Release(); *ppErrorMsgs = nullptr; }
			pShaderBuf = compatBuf;
			if (ppErrorMsgs) *ppErrorMsgs = compatErr; else _RELEASE(compatErr);
			hr = hrCompat;
		}
		else
		{
			_RELEASE(compatBuf);
			_RELEASE(compatErr);
		}
	}
#endif
	return hr;
}

// -----------------------------------------------------------------------------
// CompileOrLoadFromSource (legacy X-Ray shaders via CRender::shader_compile)
// -----------------------------------------------------------------------------
HRESULT CDX11ShaderCache::CompileOrLoadFromSource(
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
	ID3DBlob** ppErrorMsgs)
{
	if (!m_initialized)
		Initialize();

	if (m_collecting)
	{
		RecordManifestEntry(shaderName, pSrcData, srcDataLen, pFunctionName, pTarget, pDefines, compileFlags, settingsSig);
		return S_OK;
	}

	std::vector<std::string> topIncludes;
	ParseIncludesFromSource(static_cast<const char*>(pSrcData), srcDataLen, topIncludes);

	const std::string rootDir = NormalizeRelPath(m_shaderPathPrefix);
	const SKey key = ComputeShaderKey(pSrcData, srcDataLen, topIncludes, rootDir, pFunctionName, pTarget, pDefines, compileFlags);

	if (ps_r4_shader_cache && LookupBytecode(key, outBytecode))
	{
		m_statsHits.fetch_add(1, std::memory_order_relaxed);
		if (recordManifest)
			RecordManifestEntry(shaderName, pSrcData, srcDataLen, pFunctionName, pTarget, pDefines, compileFlags, settingsSig);
		return S_OK;
	}

	m_statsMisses.fetch_add(1, std::memory_order_relaxed);
	if (g_pGameLevel && g_pGameLevel->bReady && !Device.dwPrecacheFrame)
		Msg("~ [ShaderCache] Compiled while playing: %s (%s)", shaderName, pTarget);

	CCachedShaderInclude includer(*this, rootDir);
	ID3DBlob* pShaderBuf = nullptr;
	const HRESULT hr = CompileLegacy(shaderName, pSrcData, srcDataLen, pDefines, includer,
		pFunctionName, pTarget, compileFlags, &pShaderBuf, ppErrorMsgs);

	if (SUCCEEDED(hr) && pShaderBuf)
	{
		const u8* ptr = static_cast<const u8*>(pShaderBuf->GetBufferPointer());
		const size_t sz = pShaderBuf->GetBufferSize();
		outBytecode.assign(ptr, ptr + sz);
		if (ps_r4_shader_cache)
		{
			StoreBytecode(key, ptr, sz);
			if (recordManifest)
				RecordManifestEntry(shaderName, pSrcData, srcDataLen, pFunctionName, pTarget, pDefines, compileFlags, settingsSig);
		}
	}

	_RELEASE(pShaderBuf);
	return hr;
}

// -----------------------------------------------------------------------------
// CompileOrLoadFromFile (native DX11 shaders)
// -----------------------------------------------------------------------------
bool CDX11ShaderCache::CompileOrLoadFromFile(
	LPCSTR relPathOrName,
	LPCSTR pEntryPoint,
	LPCSTR pTarget,
	const D3D_SHADER_MACRO* pDefines,
	UINT compileFlags,
	ID3DBlob** ppOutBlob,
	LPCSTR logTag)
{
	if (!ppOutBlob)
		return false;
	*ppOutBlob = nullptr;

	if (!m_initialized)
		Initialize();

	const std::string normPath = ResolveNativeRelPath(relPathOrName);
	auto file = GetOrLoadSourceFile(normPath);
	if (!file || !file->exists)
	{
		Msg("! [%s] Missing shader file: %s", logTag ? logTag : "ShaderCache", normPath.c_str());
		return false;
	}

	const std::string parentDir = GetDirPrefix(file->normRelPath);
	const bool useCache = (ps_r4_shader_cache != 0 && !r__shader_debug);
	const DWORD effectiveFlags = r__shader_debug
		? (compileFlags | D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION)
		: compileFlags;

	std::vector<D3D_SHADER_MACRO> mergedMacros;
	BuildNativeMacros(pDefines, mergedMacros);
	const D3D_SHADER_MACRO* effectiveDefines = (mergedMacros.size() > 1) ? mergedMacros.data() : nullptr;

	SKey key{};
	if (useCache)
	{
		key = ComputeShaderKey(
			file->bytes.data(), file->dataSize, file->includes, parentDir,
			pEntryPoint, pTarget, effectiveDefines, effectiveFlags);

		std::vector<u8> cached;
		if (LookupBytecode(key, cached))
		{
			m_statsHits.fetch_add(1, std::memory_order_relaxed);
			ID3DBlob* blob = nullptr;
			if (SUCCEEDED(D3DCreateBlob(cached.size(), &blob)) && blob)
			{
				CopyMemory(blob->GetBufferPointer(), cached.data(), cached.size());
				*ppOutBlob = blob;
				return true;
			}
		}
	}

	m_statsMisses.fetch_add(1, std::memory_order_relaxed);

	CCachedShaderInclude includer(*this, parentDir);
	ID3DBlob* errBlob = nullptr;
	ID3DBlob* shaderBlob = nullptr;
	HRESULT hr = D3DCompile(
		file->bytes.data(),
		file->dataSize,
		relPathOrName,
		effectiveDefines,
		&includer,
		pEntryPoint,
		pTarget,
		effectiveFlags,
		0,
		&shaderBlob,
		&errBlob);

	if (FAILED(hr) || !shaderBlob)
	{
		Msg("! [%s] Failed to compile %s (%s): hr=0x%08X %s",
			logTag ? logTag : "ShaderCache",
			relPathOrName,
			pTarget ? pTarget : "",
			u32(hr),
			errBlob ? static_cast<LPCSTR>(errBlob->GetBufferPointer()) : "unknown error");
		_RELEASE(errBlob);
		_RELEASE(shaderBlob);
		return false;
	}
	_RELEASE(errBlob);

	if (useCache)
		StoreBytecode(key, shaderBlob->GetBufferPointer(), shaderBlob->GetBufferSize());

	*ppOutBlob = shaderBlob;
	return true;
}

// -----------------------------------------------------------------------------
// Parallel TBB Pre-Warm: All Built-In Native DX11 Shaders
// -----------------------------------------------------------------------------
void CDX11ShaderCache::PrewarmNativeShaders()
{
	if (!m_initialized || !ps_r4_shader_cache || !ps_r4_shader_prewarm || r__shader_debug)
		return;

	const auto t0 = std::chrono::steady_clock::now();

	struct SNativeJobDesc
	{
		LPCSTR file;
		LPCSTR target;
		LPCSTR macroName;
		LPCSTR macroVal;
		UINT flags;
		bool useGBufMacros;
	};

	auto buildJobMacros = [&](const SNativeJobDesc& d, D3D_SHADER_MACRO outMacros[4]) -> const D3D_SHADER_MACRO*
	{
		u32 idx = 0;
		if (d.macroName)
			outMacros[idx++] = { d.macroName, d.macroVal };
		if (d.useGBufMacros)
		{
			if (m_gbufStereographic) outMacros[idx++] = { "GBUF_NORMAL_STEREOGRAPHIC", "1" };
			if (m_gbufHemiSq)        outMacros[idx++] = { "GBUF_HEMI_SQRT", "1" };
		}
		outMacros[idx] = { nullptr, nullptr };
		return idx > 0 ? outMacros : nullptr;
	};

	static const SNativeJobDesc kNativeList[] = {
		// CNativeGraphics CS (23)
		{ "native_hiz_build.cs",               "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_hiz_build.cs",               "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_hiz_reduce.cs",              "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_gtao.cs",                    "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_gtao.cs",                    "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_gtao_denoise.cs",            "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_gtao_denoise.cs",            "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_contact_shadows.cs",         "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_contact_shadows.cs",         "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_contact_shadows_denoise.cs", "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_contact_shadows_denoise.cs", "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_ssr_trace.cs",               "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_ssr_trace.cs",               "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_ssr_resolve.cs",             "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_ssr_resolve.cs",             "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_taa.cs",                     "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_taa.cs",                     "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_mv_prepare.cs",              "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_mv_prepare.cs",              "cs_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, true  },
		{ "native_bloom_down.cs",              "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_bloom_up.cs",                "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_histogram_build.cs",         "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },
		{ "native_histogram_adapt.cs",         "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, true  },

		// CNativeGraphics VS (1)
		{ "native_apply.vs",                   "vs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },

		// CNativeGraphics PS (10)
		{ "native_apply.ps",                   "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "native_apply.ps",                   "ps_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, false },
		{ "native_ssr_apply.ps",               "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "native_rcas_apply.ps",              "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "native_rcas_apply.ps",              "ps_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, false },
		{ "native_pos_heat_upscale.ps",        "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "native_pos_heat_upscale.ps",        "ps_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, false },
		{ "native_pos_heat_upscale.ps",        "ps_5_0", "DEPTH_ONLY",     "1",     kNativeStrictFlags, false },
		{ "native_bloom_export.ps",            "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "native_exposure_export.ps",         "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },

		// CNativeLighting (3)
		{ "native_apply.vs",                   "vs_5_0", nullptr,          nullptr, kNativeFastFlags,   false },
		{ "native_light_cull.cs",              "cs_5_0", nullptr,          nullptr, kNativeFastFlags,   false },
		{ "native_forward_lights.ps",          "ps_5_0", nullptr,          nullptr, kNativeFastFlags,   false },

		// CNativeWorldGI (4)
		{ "native_gi_decay.cs",                "cs_5_0", nullptr,          nullptr, kNativeFastFlags,   true  },
		{ "native_gi_inject.cs",               "cs_5_0", nullptr,          nullptr, kNativeFastFlags,   true  },
		{ "native_gi_inject.cs",               "cs_5_0", "MSAA_SAMPLES",   "1",     kNativeFastFlags,   true  },
		{ "native_gi_propagate.cs",            "cs_5_0", nullptr,          nullptr, kNativeFastFlags,   true  },

		// CNativeWindField (1)
		{ "native_wind_field.cs",              "cs_5_0", nullptr,          nullptr, kNativeFastFlags,   false },

		// CVolumetricFroxels (8)
		{ "froxel_sun_shadow.cs",              "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_spot_shadow.cs",             "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_inject.cs",                  "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_light.cs",                   "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_integrate.cs",               "cs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_apply.vs",                   "vs_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_apply.ps",                   "ps_5_0", nullptr,          nullptr, kNativeStrictFlags, false },
		{ "froxel_apply.ps",                   "ps_5_0", "USE_MSAA",       "1",     kNativeStrictFlags, false },
	};

	struct SCompiledJob
	{
		SNativeJobDesc desc;
		std::shared_ptr<const SCachedSourceFile> file;
		std::string parentDir;
		SKey key;
	};

	std::unordered_set<std::string> visitedFiles;
	std::unordered_set<SKey, SKeyHash> queuedKeys;
	std::vector<SCompiledJob> jobs;
	u32 totalExisting = 0;
	u32 alreadyCached = 0;

	// Preload all source files + #include trees on main thread to avoid USVFS thread contention
	for (const SNativeJobDesc& d : kNativeList)
	{
#if defined(USE_DX12)
		if (d.macroName && (strcmp(d.macroName, "USE_MSAA") == 0 || strcmp(d.macroName, "MSAA_SAMPLES") == 0))
			continue;
#endif
		const std::string normPath = ResolveNativeRelPath(d.file);
		PreloadFileTree(normPath, visitedFiles);
		auto f = GetOrLoadSourceFile(normPath);
		if (!f || !f->exists)
			continue;

		++totalExisting;
		D3D_SHADER_MACRO baseMacros[2] = { { d.macroName, d.macroVal }, { nullptr, nullptr } };
		std::vector<D3D_SHADER_MACRO> mergedMacros;
		BuildNativeMacros(d.macroName ? baseMacros : nullptr, mergedMacros);
		const D3D_SHADER_MACRO* pDefs = (mergedMacros.size() > 1) ? mergedMacros.data() : nullptr;
		(void)buildJobMacros;
		const std::string parentDir = GetDirPrefix(f->normRelPath);
		const SKey key = ComputeShaderKey(
			f->bytes.data(), f->dataSize, f->includes, parentDir,
			"main", d.target, pDefs, d.flags);

		{
			std::shared_lock<std::shared_mutex> lock(m_cacheMutex);
			if (m_entries.find(key) != m_entries.end())
			{
				++alreadyCached;
				continue;
			}
		}

		if (queuedKeys.insert(key).second)
		{
			jobs.push_back({ d, std::move(f), parentDir, key });
		}
	}

	if (jobs.empty())
	{
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		Msg("* [ShaderCache] Native shaders ready: %u/%u cached (0 compiled, %.1f ms)",
			alreadyCached, totalExisting, ms);
		return;
	}

	std::atomic<u32> compiledOk{ 0 };
	std::atomic<u32> compiledFail{ 0 };

	tbb::parallel_for(tbb::blocked_range<size_t>(0, jobs.size(), 1),
		[&](const tbb::blocked_range<size_t>& r)
		{
			for (size_t i = r.begin(); i != r.end(); ++i)
			{
				const SCompiledJob& job = jobs[i];
				D3D_SHADER_MACRO baseMacros[2] = { { job.desc.macroName, job.desc.macroVal }, { nullptr, nullptr } };
				std::vector<D3D_SHADER_MACRO> mergedMacros;
				BuildNativeMacros(job.desc.macroName ? baseMacros : nullptr, mergedMacros);
				const D3D_SHADER_MACRO* pDefs = (mergedMacros.size() > 1) ? mergedMacros.data() : nullptr;

				CCachedShaderInclude includer(*this, job.parentDir);
				ID3DBlob* blob = nullptr;
				ID3DBlob* err = nullptr;
				HRESULT hr = D3DCompile(
					job.file->bytes.data(),
					job.file->dataSize,
					job.desc.file,
					pDefs,
					&includer,
					"main",
					job.desc.target,
					job.desc.flags,
					0,
					&blob,
					&err);

				if (SUCCEEDED(hr) && blob)
				{
					StoreBytecode(job.key, blob->GetBufferPointer(), blob->GetBufferSize());
					compiledOk.fetch_add(1, std::memory_order_relaxed);
				}
				else
				{
					compiledFail.fetch_add(1, std::memory_order_relaxed);
				}
				_RELEASE(blob);
				_RELEASE(err);
			}
		});

	FlushIfDirty();

	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	Msg("* [ShaderCache] Native shader pre-warm: compiled %u/%u (%u failed, %u already cached) in %.1f ms",
		compiledOk.load(), u32(jobs.size()), compiledFail.load(), alreadyCached, ms);
}

// -----------------------------------------------------------------------------
// Parallel TBB Pre-Warm: Legacy X-Ray Shader Manifest with Live Loading Screen
// -----------------------------------------------------------------------------
// Shader, texture and skinning type of every part of every model, "type|shader|textures". Reading them all takes
// a while, so the list is kept on disk until the model files change.
std::vector<std::string> CDX11ShaderCache::ScanModels()
{
	FS_FileSet files;
	FS.file_list(files, "$game_meshes$", FS_ListFiles, "*.ogf");
	SHashState hs;
	for (const FS_File& f : files)
	{
		hs.UpdateStr(f.name.c_str());
		hs.UpdateU64(u64(f.time_write));
		hs.UpdateU32(u32(f.size));
	}
	const SKey hash = hs.Finalize();
	string128 stamp;
	xr_sprintf(stamp, "models 1 %016llx%016llx", hash.h1, hash.h2);

	string_path listPath;
	FS.update_path(listPath, "$app_data_root$", "shaders_cache\\model_shaders.txt");
	std::vector<std::string> parts;
	{
		std::ifstream in(listPath);
		std::string line;
		if (std::getline(in, line) && line == stamp)
		{
			while (std::getline(in, line))
				parts.push_back(line);
			return parts;
		}
	}

	if (!g_dedicated_server && pApp)
	{
		pApp->LoadTitleInt("Reading models...", "", pApp->ls_tip);
		pApp->LoadDraw();
	}

	// The file system stops the game on a file it cannot open. Loose files with a name in another alphabet are listed
	// as "????.ogf" and never open, so leave out what is not really there.
	std::vector<FS_File> list;
	list.reserve(files.size());
	for (const FS_File& f : files)
	{
		string_path fn;
		FS.update_path(fn, "$game_meshes$", f.name.c_str());
		if (f.size > 0 && ((f.attrib & FS_File::flVFS) || GetFileAttributesA(fn) != INVALID_FILE_ATTRIBUTES))
			list.push_back(f);
	}
	Msg("* [ShaderCache] Reading %u models, %u skipped", u32(list.size()), u32(files.size() - list.size()));
	std::set<std::string> found;
	std::mutex foundMutex;
	const std::function<void(IReader&, std::vector<std::string>&)> readPart = [&](IReader& ogf, std::vector<std::string>& out)
	{
		if (ogf.find_chunk(OGF_TEXTURE))
		{
			string256 textures, shader;
			ogf.r_stringZ(textures, sizeof(textures));
			ogf.r_stringZ(shader, sizeof(shader));
			const u32 type = ogf.find_chunk(OGF_VERTICES) >= 4 ? ogf.r_u32() : 0;
			string1024 line;
			xr_sprintf(line, "%u|%s|%s", type, shader, textures);
			out.push_back(line);
		}
		if (IReader* children = ogf.open_chunk(OGF_CHILDREN))
		{
			for (int i = 0; IReader* child = children->open_chunk(i); ++i)
			{
				readPart(*child, out);
				child->close();
			}
			children->close();
		}
	};
	tbb::task_arena(8).execute([&] // more readers only fight over MO2's file hooks
	{
		tbb::parallel_for(size_t(0), list.size(), [&](size_t i)
		{
			IReader* ogf = FS.r_open("$game_meshes$", list[i].name.c_str());
			if (!ogf)
				return;
			std::vector<std::string> out;
			readPart(*ogf, out);
			FS.r_close(ogf);
			std::lock_guard<std::mutex> lock(foundMutex);
			found.insert(out.begin(), out.end());
		});
	});

	parts.assign(found.begin(), found.end());
	EnsureParentDirs(listPath);
	std::ofstream out(listPath, std::ios::trunc);
	out << stamp << '\n';
	for (const std::string& p : parts)
		out << p << '\n';
	return parts;
}

// Puts the shaders of every model in the manifest without compiling them, so the pre-warm that follows
// builds them all at once and none is left to compile when a new weapon or character shows up in game.
void CDX11ShaderCache::CollectModelShaders(u64 settingsSig)
{
	if (m_collected || g_dedicated_server)
		return;
	m_collected = true;

	const auto t0 = std::chrono::steady_clock::now();
	{
		// Make room by dropping what other graphics settings used
		std::lock_guard<std::mutex> lock(m_manifestMutex);
		if (m_manifest.size() > kMaxManifestEntries / 2)
		{
			m_manifest.erase(std::remove_if(m_manifest.begin(), m_manifest.end(),
				[&](const SManifestEntry& e) { return e.settingsSig != settingsSig; }), m_manifest.end());
			m_manifestIds.clear();
			for (const SManifestEntry& e : m_manifest)
				m_manifestIds.insert(ComputeManifestEntryId(e));
			m_manifestDirty.store(true, std::memory_order_release);
		}
	}

	const std::vector<std::string> parts = ScanModels();
	CResourceManager& res = *dxRenderDeviceRender::Instance().Resources;
	const bool prevHud = ::Render->hud_loading;
	const int prevSkinning = Engine.External.GetSkinningMode();
	const size_t before = m_manifest.size();
	std::unordered_set<std::string> seen;
	std::vector<ref_shader> keep; // held to the end so each shader file is read once
	m_collecting = true;
	for (const std::string& part : parts)
	{
		const size_t p1 = part.find('|'), p2 = part.find('|', p1 + 1);
		if (p2 == std::string::npos || p2 == p1 + 1 || p2 + 1 == part.size())
			continue;
		const u32 type = u32(strtoul(part.c_str(), nullptr, 10));
		const std::string shader = part.substr(p1 + 1, p2 - p1 - 1), textures = part.substr(p2 + 1);

		// Of the texture, only these properties pick the shader
		string256 tex;
		strncpy_s(tex, textures.substr(0, textures.find(',')).c_str(), _TRUNCATE);
		fix_texture_name(tex);
		const auto& descr = res.m_textures_description;
		LPCSTR detail = nullptr;
		R_constant_setup* scaler = nullptr;
		BOOL diffuse = FALSE, bump = FALSE;
		const BOOL hasDetail = descr.GetDetailTexture(tex, detail, scaler);
		descr.GetTextureUsage(tex, diffuse, bump);

		int modes[2] = { -1, -1 };
		switch (type)
		{
		case 1: case OGF_VERTEXFORMAT_FVF_1L: modes[0] = 0; modes[1] = 1; break; // one bone, or one weight
		case 2: case OGF_VERTEXFORMAT_FVF_2L: modes[0] = modes[1] = 2; break;
		case 3: case OGF_VERTEXFORMAT_FVF_3L: modes[0] = modes[1] = 3; break;
		case 4: case OGF_VERTEXFORMAT_FVF_4L: modes[0] = modes[1] = 4; break;
		}
		string512 kind;
		xr_sprintf(kind, "%s|%d|%d%d%d%d%d%d|%d", shader.c_str(), modes[0],
			descr.GetBumpName(tex).size() != 0, descr.UseSteepParallax(tex), hasDetail, diffuse, bump,
			detail && descr.GetBumpName(detail).size() != 0, int(std::count(textures.begin(), textures.end(), ',')));
		if (!seen.insert(kind).second)
			continue;

		for (int m = 0; m < (modes[0] == modes[1] ? 1 : 2); ++m)
		{
			Engine.External.SetSkinningMode(modes[m]);
			for (const bool hud : { false, true })
			{
				::Render->hud_loading = hud;
				keep.emplace_back();
				keep.back().create(shader.c_str(), textures.c_str());
			}
		}
	}
	keep.clear();
	m_collecting = false;
	::Render->hud_loading = prevHud;
	Engine.External.SetSkinningMode(prevSkinning);

	Msg("* [ShaderCache] Models: %u parts, %u kinds, %u new shaders to build (%.0f ms)", u32(parts.size()), u32(seen.size()),
		u32(m_manifest.size() - before),
		std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

void CDX11ShaderCache::PrewarmManifest(u64 settingsSig)
{
	if (!m_initialized || !ps_r4_shader_cache || !ps_r4_shader_prewarm || r__shader_debug)
		return;

	const auto t0 = std::chrono::steady_clock::now();
	CollectModelShaders(settingsSig);

	std::vector<SManifestEntry> matching;
	{
		std::lock_guard<std::mutex> lock(m_manifestMutex);
		matching.reserve(m_manifest.size());
		for (const auto& e : m_manifest)
		{
			if (e.settingsSig == settingsSig)
				matching.push_back(e);
		}
	}

	if (matching.empty())
		return;

	struct SManifestJob
	{
		SManifestEntry entry;
		std::shared_ptr<const SCachedSourceFile> file;
		std::string parentDir;
		SKey key;
	};

	std::unordered_set<std::string> visitedFiles;
	std::unordered_set<SKey, SKeyHash> queuedKeys;
	std::vector<SManifestJob> jobs;
	u32 existingCount = 0;
	u32 alreadyCached = 0;

	// Preload all needed source + include files on main thread (safe under MO2 USVFS)
	for (auto& e : matching)
	{
		PreloadFileTree(e.sourceRelPath, visitedFiles);
		auto f = GetOrLoadSourceFile(e.sourceRelPath);
		if (!f || !f->exists)
			continue;

		++existingCount;

		std::vector<D3D_SHADER_MACRO> macros;
		macros.reserve(e.defines.size() + 1);
		for (const auto& m : e.defines)
			macros.push_back({ m.name.c_str(), m.value.c_str() });
		macros.push_back({ nullptr, nullptr });

		const std::string parentDir = GetDirPrefix(f->normRelPath);
		const SKey key = ComputeShaderKey(
			f->bytes.data(), f->dataSize, f->includes, parentDir,
			e.entryPoint.c_str(), e.target.c_str(), macros.data(), e.compileFlags);

		{
			std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
			const auto it = m_entries.find(key);
			if (it != m_entries.end())
			{
				it->second.lastSession = m_sessionCounter; // still wanted, keep it when old entries are pruned
				++alreadyCached;
				continue;
			}
			if (m_failedKeys.count(key))
				continue;
		}

		if (queuedKeys.insert(key).second)
		{
			jobs.push_back({ std::move(e), std::move(f), parentDir, key });
		}
	}

	if (jobs.empty())
	{
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		Msg("* [ShaderCache] Manifest pre-warm: %u/%u shaders ready in cache (0 compiled, %.1f ms)",
			alreadyCached, existingCount, ms);
		return;
	}

	const u32 totalJobs = u32(jobs.size());
	Msg("* [ShaderCache] Pre-warming %u shader permutations across CPU cores (%u already cached)...",
		totalJobs, alreadyCached);

	// Preserve existing loading-screen header & tip so we restore them seamlessly afterwards
#if defined(USE_DX12)
	const bool canDrawUI = (!g_dedicated_server && pApp != nullptr && xrDX12::CDx12Device::Instance().IsCreated());
#else
	const bool canDrawUI = (!g_dedicated_server && pApp != nullptr && HW.pDevice != nullptr);
#endif
	string2048 savedHeader{}, savedTipNum{}, savedTip{};
	if (canDrawUI)
	{
		xr_strcpy(savedHeader, pApp->ls_header);
		xr_strcpy(savedTipNum, pApp->ls_tip_number);
		xr_strcpy(savedTip, pApp->ls_tip);

		string128 sub;
		xr_sprintf(sub, "0 / %u (0%%)", totalJobs);
		pApp->LoadTitleInt("Compiling shaders...", sub, savedTip);
		pApp->LoadDraw();
	}

	std::atomic<u32> completed{ 0 };
	std::atomic<u32> compiledOk{ 0 };
	std::atomic<u32> compiledFail{ 0 };
	std::atomic<bool> workerDone{ false };

	std::thread worker([&]()
	{
		struct SDoneGuard
		{
			std::atomic<bool>& flag;
			~SDoneGuard() { flag.store(true, std::memory_order_release); }
		} doneGuard{ workerDone };

		tbb::parallel_for(tbb::blocked_range<size_t>(0, jobs.size(), 1),
			[&](const tbb::blocked_range<size_t>& r)
			{
				for (size_t i = r.begin(); i != r.end(); ++i)
				{
					const SManifestJob& job = jobs[i];
					std::vector<D3D_SHADER_MACRO> macros;
					macros.reserve(job.entry.defines.size() + 1);
					for (const auto& m : job.entry.defines)
						macros.push_back({ m.name.c_str(), m.value.c_str() });
					macros.push_back({ nullptr, nullptr });

					CCachedShaderInclude includer(*this, job.parentDir);
					ID3DBlob* blob = nullptr;
					ID3DBlob* err = nullptr;
					const HRESULT hr = CompileLegacy(job.entry.sourceRelPath.c_str(), job.file->bytes.data(), job.file->dataSize,
						macros.data(), includer, job.entry.entryPoint.c_str(), job.entry.target.c_str(),
						job.entry.compileFlags, &blob, &err);

					if (SUCCEEDED(hr) && blob)
					{
						StoreBytecode(job.key, blob->GetBufferPointer(), blob->GetBufferSize());
						compiledOk.fetch_add(1, std::memory_order_relaxed);
					}
					else
					{
						compiledFail.fetch_add(1, std::memory_order_relaxed);
						std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
						m_failedKeys.insert(job.key);
					}
					_RELEASE(blob);
					_RELEASE(err);
					completed.fetch_add(1, std::memory_order_relaxed);
				}
			});
		workerDone.store(true, std::memory_order_release);
	});

	auto lastDraw = std::chrono::steady_clock::now();
	u32 lastDrawnDone = 0;

	while (!workerDone.load(std::memory_order_acquire))
	{
		if (canDrawUI)
		{
			// Keep OS window responsive without swallowing WM_QUIT
			MSG msg;
			while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
			{
				if (msg.message == WM_QUIT)
				{
					PostQuitMessage(int(msg.wParam));
					break;
				}
				TranslateMessage(&msg);
				DispatchMessage(&msg);
			}

			const auto now = std::chrono::steady_clock::now();
			const u32 done = completed.load(std::memory_order_relaxed);
			const double sinceDrawMs = std::chrono::duration<double, std::milli>(now - lastDraw).count();
			if (sinceDrawMs >= 60.0 || (done >= lastDrawnDone + 4u && sinceDrawMs >= 25.0))
			{
				const u32 pct = totalJobs > 0 ? (done * 100u) / totalJobs : 100u;
				string128 sub;
				xr_sprintf(sub, "%u / %u (%u%%)", done, totalJobs, pct);
				pApp->LoadTitleInt("Compiling shaders...", sub, savedTip);
				pApp->LoadDraw();
				lastDraw = now;
				lastDrawnDone = done;
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
	}

	worker.join();

	if (canDrawUI)
	{
		pApp->LoadTitleInt(savedHeader, savedTipNum, savedTip);
		pApp->LoadDraw();
	}

	FlushIfDirty();

	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	Msg("* [ShaderCache] Manifest pre-warm complete: compiled %u/%u (%u failed, %u already cached) in %.1f ms",
		compiledOk.load(), totalJobs, compiledFail.load(), alreadyCached, ms);
}

// -----------------------------------------------------------------------------
// Binary Persistence & Legacy Cleanup
// -----------------------------------------------------------------------------
void CDX11ShaderCache::CleanupLegacyCacheDir()
{
#if defined(USE_DX12)
	// Clean up legacy loose per-shader fxbc_*.bin and native_*.bin files and the old PSO library in shaders_cache_dx12
	string_path dx12Dir;
	FS.update_path(dx12Dir, "$app_data_root$", "shaders_cache_dx12");
	u32 removed = 0;
	const char* patterns[] = { "\\fxbc_*.bin", "\\native_*.bin", "\\pso_lib_v5.bin" };
	for (const char* pat : patterns)
	{
		std::string pattern = std::string(dx12Dir) + pat;
		WIN32_FIND_DATAA ffd{};
		HANDLE hFind = FindFirstFileA(pattern.c_str(), &ffd);
		if (hFind != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				{
					std::string file = std::string(dx12Dir) + "\\" + ffd.cFileName;
					if (DeleteFileA(file.c_str()))
						++removed;
				}
			} while (FindNextFileA(hFind, &ffd));
			FindClose(hFind);
		}
	}
	if (removed > 0)
		Msg("* [ShaderCache] Migrated & removed %u legacy loose DX12 shader cache files.", removed);
#else
	string_path legacyDir;
	FS.update_path(legacyDir, "$app_data_root$", "shaders_cache\\r4");

	const DWORD attrs = GetFileAttributesA(legacyDir);
	if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
		return;

	// Sanity check: only ever remove the expected shaders_cache\r4 directory
	std::string lower = NormalizeRelPath(legacyDir);
	const std::string suffix = "\\shaders_cache\\r4";
	if (lower.size() < suffix.size() || lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) != 0)
		return;

	DeleteDirectoryRecursive(legacyDir);
	Msg("* [ShaderCache] Migrated & removed legacy loose shader cache directory: %s", legacyDir);
#endif
}

bool CDX11ShaderCache::AtomicWriteFile(LPCSTR finalPath, const std::vector<u8>& bytes)
{
	if (!finalPath || !finalPath[0])
		return false;

	EnsureParentDirs(finalPath);

	std::string tmpPath = std::string(finalPath) + ".tmp";
	HANDLE hFile = CreateFileA(
		tmpPath.c_str(),
		GENERIC_WRITE,
		0,
		nullptr,
		CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL,
		nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		Msg("! [ShaderCache] AtomicWriteFile CreateFileA failed (%s, err=%lu)", tmpPath.c_str(), GetLastError());
		return false;
	}

	size_t writtenTotal = 0;
	bool ok = true;
	while (writtenTotal < bytes.size())
	{
		const DWORD chunk = DWORD(std::min<size_t>(bytes.size() - writtenTotal, 64ull * 1024ull * 1024ull));
		DWORD written = 0;
		if (!WriteFile(hFile, bytes.data() + writtenTotal, chunk, &written, nullptr) || written != chunk)
		{
			Msg("! [ShaderCache] AtomicWriteFile WriteFile failed (%s, err=%lu)", tmpPath.c_str(), GetLastError());
			ok = false;
			break;
		}
		writtenTotal += written;
	}
	CloseHandle(hFile);

	if (!ok)
	{
		DeleteFileA(tmpPath.c_str());
		return false;
	}

	if (!MoveFileExA(tmpPath.c_str(), finalPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		Msg("! [ShaderCache] AtomicWriteFile MoveFileExA failed (%s -> %s, err=%lu)", tmpPath.c_str(), finalPath, GetLastError());
		DeleteFileA(tmpPath.c_str());
		return false;
	}
	return true;
}

void CDX11ShaderCache::LoadCacheFromDisk()
{
	HANDLE hFile = CreateFileA(
		m_cacheFilePath,
		GENERIC_READ,
		FILE_SHARE_READ,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL,
		nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		Msg("* [ShaderCache] No existing DX11 binary cache found; will build automatically.");
		return;
	}

	LARGE_INTEGER fileSize{};
	if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 512ll * 1024ll * 1024ll)
	{
		CloseHandle(hFile);
		return;
	}

	std::vector<u8> buf(size_t(fileSize.QuadPart));
	size_t readTotal = 0;
	bool readOk = true;
	while (readTotal < buf.size())
	{
		const DWORD chunk = DWORD(std::min<size_t>(buf.size() - readTotal, 64ull * 1024ull * 1024ull));
		DWORD got = 0;
		if (!ReadFile(hFile, buf.data() + readTotal, chunk, &got, nullptr) || got == 0)
		{
			readOk = false;
			break;
		}
		readTotal += got;
	}
	CloseHandle(hFile);
	if (!readOk || readTotal != buf.size())
		return;

	const u8* cur = buf.data();
	const u8* end = buf.data() + buf.size();

	u32 magic = 0, version = 0, busVer = 0;
	u32 vendor = 0, device = 0, revision = 0;
	u64 driverVer = 0;
	u32 lastSession = 0, count = 0;

	if (!ReadPod(cur, end, magic) || magic != kCacheMagic ||
		!ReadPod(cur, end, version) || version != kCacheVersion ||
		!ReadPod(cur, end, busVer) ||
		!ReadPod(cur, end, vendor) ||
		!ReadPod(cur, end, device) ||
		!ReadPod(cur, end, revision) ||
		!ReadPod(cur, end, driverVer) ||
		!ReadPod(cur, end, lastSession) ||
		!ReadPod(cur, end, count))
	{
		Msg("! [ShaderCache] Corrupt or outdated dx11_cache.bin header; resetting cache cleanly.");
		m_cacheDirty.store(true, std::memory_order_relaxed);
		return;
	}

	if (busVer != m_shaderBusVer ||
		vendor != m_gpuVendorId ||
		device != m_gpuDeviceId ||
		revision != m_gpuRevision ||
		driverVer != m_gpuDriverVer)
	{
		Msg("* [ShaderCache] GPU/driver or engine shader ABI changed (vendor=0x%04X dev=0x%04X drv=%llu bus=%u) - rebuilding cache automatically (manifest preserved).",
			m_gpuVendorId, m_gpuDeviceId, m_gpuDriverVer, m_shaderBusVer);
		m_cacheDirty.store(true, std::memory_order_relaxed);
		return;
	}

	m_sessionCounter = lastSession + 1u;

	std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
	m_entries.reserve(count);
	u32 loaded = 0;
	for (u32 i = 0; i < count; ++i)
	{
		SKey key{};
		u32 entrySession = 0, entryCrc = 0, byteSize = 0;
		if (!ReadPod(cur, end, key.h1) ||
			!ReadPod(cur, end, key.h2) ||
			!ReadPod(cur, end, entrySession) ||
			!ReadPod(cur, end, entryCrc) ||
			!ReadPod(cur, end, byteSize) ||
			byteSize == 0 ||
			size_t(end - cur) < byteSize)
		{
			Msg("! [ShaderCache] Truncated dx11_cache.bin at entry %u/%u; keeping %u valid entries.", i, count, loaded);
			m_cacheDirty.store(true, std::memory_order_relaxed);
			break;
		}

		if (crc32(cur, byteSize) == entryCrc)
		{
			SCacheEntry e;
			e.bytecode.assign(cur, cur + byteSize);
			e.crc = entryCrc;
			e.lastSession = entrySession;
			m_entries[key] = std::move(e);
			++loaded;
		}
		cur += byteSize;
	}

	Msg("* [ShaderCache] Loaded %u compiled DX11 shaders from %s (%.1f MB)",
		loaded, m_cacheFilePath, double(buf.size()) / (1024.0 * 1024.0));
}

#if defined(USE_DX12)
std::vector<std::vector<u8>> CDX11ShaderCache::CopyBytecodes()
{
	std::shared_lock<std::shared_mutex> lock(m_cacheMutex);
	std::vector<std::vector<u8>> out;
	out.reserve(m_entries.size());
	for (const auto& kv : m_entries)
		out.push_back(kv.second.bytecode);
	return out;
}
#endif

void CDX11ShaderCache::PruneCacheLocked()
{
	// First drop entries untouched for more than kKeepRecentSessions runs
	if (m_sessionCounter > kKeepRecentSessions)
	{
		const u32 minSession = m_sessionCounter - kKeepRecentSessions;
		for (auto it = m_entries.begin(); it != m_entries.end(); )
		{
			if (it->second.lastSession < minSession)
				it = m_entries.erase(it);
			else
				++it;
		}
	}

	// Enforce soft size cap (192 MB -> prune down to 160 MB oldest-session first)
	size_t totalBytes = 0;
	for (const auto& kv : m_entries)
		totalBytes += kv.second.bytecode.size();

	if (totalBytes > kMaxCacheBytes)
	{
		struct SOrder { SKey key; u32 session; size_t size; };
		std::vector<SOrder> order;
		order.reserve(m_entries.size());
		for (const auto& kv : m_entries)
			order.push_back({ kv.first, kv.second.lastSession, kv.second.bytecode.size() });

		std::sort(order.begin(), order.end(), [](const SOrder& a, const SOrder& b)
		{
			return a.session < b.session;
		});

		for (const SOrder& o : order)
		{
			if (totalBytes <= kPruneTargetBytes)
				break;
			m_entries.erase(o.key);
			totalBytes = (totalBytes > o.size) ? (totalBytes - o.size) : 0;
		}
	}
}

void CDX11ShaderCache::SaveCacheToDisk()
{
	std::vector<u8> out;
	u32 count = 0;

	{
		std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
		PruneCacheLocked();
		count = u32(m_entries.size());

		size_t estSize = 64u;
		for (const auto& kv : m_entries)
			estSize += 28u + kv.second.bytecode.size();
		out.reserve(estSize);

		AppendPod(out, kCacheMagic);
		AppendPod(out, kCacheVersion);
		AppendPod(out, m_shaderBusVer);
		AppendPod(out, m_gpuVendorId);
		AppendPod(out, m_gpuDeviceId);
		AppendPod(out, m_gpuRevision);
		AppendPod(out, m_gpuDriverVer);
		AppendPod(out, m_sessionCounter);
		AppendPod(out, count);

		for (const auto& kv : m_entries)
		{
			AppendPod(out, kv.first.h1);
			AppendPod(out, kv.first.h2);
			AppendPod(out, kv.second.lastSession);
			AppendPod(out, kv.second.crc);
			const u32 sz = u32(kv.second.bytecode.size());
			AppendPod(out, sz);
			out.insert(out.end(), kv.second.bytecode.begin(), kv.second.bytecode.end());
		}
	}

	if (AtomicWriteFile(m_cacheFilePath, out))
	{
		Msg("* [ShaderCache] Saved %u DX11 shaders to %s (%.1f MB)",
			count, m_cacheFilePath, double(out.size()) / (1024.0 * 1024.0));
	}
	else
	{
		Msg("! [ShaderCache] Failed to write %s", m_cacheFilePath);
	}
}

void CDX11ShaderCache::LoadManifestFromDisk()
{
	HANDLE hFile = CreateFileA(
		m_manifestFilePath,
		GENERIC_READ,
		FILE_SHARE_READ,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL,
		nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
		return;

	LARGE_INTEGER fileSize{};
	if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 32ll * 1024ll * 1024ll)
	{
		CloseHandle(hFile);
		return;
	}

	std::vector<u8> buf(size_t(fileSize.QuadPart));
	DWORD got = 0;
	const BOOL ok = ReadFile(hFile, buf.data(), DWORD(buf.size()), &got, nullptr);
	CloseHandle(hFile);
	if (!ok || got != buf.size())
		return;

	const u8* cur = buf.data();
	const u8* end = buf.data() + buf.size();

	u32 magic = 0, version = 0, count = 0;
	if (!ReadPod(cur, end, magic) || magic != kManifestMagic ||
		!ReadPod(cur, end, version) || version != kManifestVersion ||
		!ReadPod(cur, end, count) || count > kMaxManifestEntries)
	{
		return;
	}

	std::lock_guard<std::mutex> lock(m_manifestMutex);
	m_manifest.reserve(count);
	for (u32 i = 0; i < count; ++i)
	{
		SManifestEntry e;
		u32 macroCount = 0;
		if (!ReadString(cur, end, e.sourceRelPath) ||
			!ReadString(cur, end, e.entryPoint) ||
			!ReadString(cur, end, e.target) ||
			!ReadPod(cur, end, e.compileFlags) ||
			!ReadPod(cur, end, e.settingsSig) ||
			!ReadPod(cur, end, macroCount) ||
			macroCount > 256u)
		{
			break;
		}
		e.defines.reserve(macroCount);
		bool macroOk = true;
		for (u32 m = 0; m < macroCount; ++m)
		{
			SManifestMacro mm;
			if (!ReadString(cur, end, mm.name) || !ReadString(cur, end, mm.value))
			{
				macroOk = false;
				break;
			}
			e.defines.push_back(std::move(mm));
		}
		if (!macroOk)
			break;

		const u64 id = ComputeManifestEntryId(e);
		if (m_manifestIds.insert(id).second)
			m_manifest.push_back(std::move(e));
	}

	Msg("* [ShaderCache] Loaded %u shader permutations from manifest %s",
		u32(m_manifest.size()), m_manifestFilePath);
}

void CDX11ShaderCache::SaveManifestToDisk()
{
	std::vector<u8> out;
	u32 count = 0;

	{
		std::lock_guard<std::mutex> lock(m_manifestMutex);
		count = u32(m_manifest.size());
		out.reserve(64u + size_t(count) * 192u);

		AppendPod(out, kManifestMagic);
		AppendPod(out, kManifestVersion);
		AppendPod(out, count);

		for (const auto& e : m_manifest)
		{
			AppendString(out, e.sourceRelPath);
			AppendString(out, e.entryPoint);
			AppendString(out, e.target);
			AppendPod(out, e.compileFlags);
			AppendPod(out, e.settingsSig);
			AppendPod(out, u32(e.defines.size()));
			for (const auto& m : e.defines)
			{
				AppendString(out, m.name);
				AppendString(out, m.value);
			}
		}
	}

	if (AtomicWriteFile(m_manifestFilePath, out))
	{
		Msg("* [ShaderCache] Saved %u shader permutations to %s", count, m_manifestFilePath);
	}
	else
	{
		Msg("! [ShaderCache] Failed to write %s", m_manifestFilePath);
	}
}
