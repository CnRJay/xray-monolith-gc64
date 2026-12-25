#include "stdafx.h"

#if defined(USE_DX11) || defined(USE_DX12)

#include "r4_texture_compressor.h"
#if defined(USE_DX11)
#include "r4_texture_streamer.h"
#include "r4_image_io.h"
#else
#include "../xrRenderPC_R5/r5_texture_streamer.h"
#endif
#include "bc7_encoder.h"
#include "../xrRender/xrRender_console.h"

namespace
{
	constexpr u32 kEncoderVersion = 1; // raise to rebuild every cached texture
	constexpr u64 kMaxCacheBytes = 8ull << 30;
	constexpr u64 kMinFreeDisk = 10ull << 30;
	// Quality gate on the top mip: at least 40 dB overall, and hardly any block with a visible error
	constexpr double kMaxMeanError = 6.5;
	constexpr int kBadBlockError = 25 * 64;
	constexpr double kMaxBadBlocks = 0.05;

	constexpr u32 kHeaderSize = 4 + 124, kDx10Size = 20;

	u64 Fnv(const void* data, size_t size, u64 h = 14695981039346656037ull)
	{
		for (size_t i = 0; i < size; ++i)
			h = (h ^ static_cast<const u8*>(data)[i]) * 1099511628211ull;
		return h;
	}

	struct SSource
	{
		u32 width, height, mips, dataOffset;
		bool bgr, noAlpha;
	};

	// Only plain 32-bit 2D textures
	bool ParseHeader(const void* dds, size_t size, SSource& s)
	{
		u32 h[37]{};
		if (size < kHeaderSize)
			return false;
		std::memcpy(h, dds, std::min<size_t>(size, sizeof(h)));
		if (h[0] != 0x20534444u || h[1] != 124 || (h[28] & 0x00200200u)) // cube, volume
			return false;
		s.height = h[3];
		s.width = h[4];
		s.mips = std::max(1u, h[7]);
		s.dataOffset = kHeaderSize;
		s.noAlpha = false;
		if ((h[20] & 4u) && h[21] == 0x30315844u) // DX10
		{
			if (size < sizeof(h) || h[33] != 3 || (h[34] & 4u) || h[35] != 1)
				return false;
			s.dataOffset += kDx10Size;
			s.bgr = h[32] == DXGI_FORMAT_B8G8R8A8_UNORM || h[32] == DXGI_FORMAT_B8G8R8X8_UNORM;
			s.noAlpha = h[32] == DXGI_FORMAT_B8G8R8X8_UNORM;
			if (!s.bgr && h[32] != DXGI_FORMAT_R8G8B8A8_UNORM)
				return false;
		}
		else
		{
			if ((h[20] & 4u) || !(h[20] & 0x40u) || h[22] != 32 || h[24] != 0xff00u)
				return false;
			s.bgr = h[23] == 0xff0000u && h[25] == 0xffu;
			if (!s.bgr && !(h[23] == 0xffu && h[25] == 0xff0000u))
				return false;
			s.noAlpha = h[26] == 0;
		}
		return s.mips <= 16 && std::max(s.width, s.height) >= 512 && std::max(s.width, s.height) <= 8192 &&
			std::min(s.width, s.height) >= 4 && ((s.width | s.height) & 3u) == 0;
	}

	// 3D materials get full mips, so that they can be streamed too. Interface art keeps the ones it has.
	bool Eligible(LPCSTR name, bool& addMips)
	{
		string_path lower;
		xr_strcpy(lower, name);
		xr_strlwr(lower);
		int boost;
#if defined(USE_DX12)
		addMips = CTextureStreamerDX12::IsStreamableName(lower, boost);
#else
		addMips = CTextureStreamer::IsStreamableName(lower, boost);
#endif
		return addMips || (strncmp(lower, "ui\\", 3) == 0 && !strstr(lower, "font"));
	}

#if defined(USE_DX12)
	void ResizeRGBA8Box(const u8* src, u32 srcW, u32 srcH, u8* dst, u32 dstW, u32 dstH)
	{
		if (!src || !dst || srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
			return;
		const float scaleX = float(srcW) / float(dstW);
		const float scaleY = float(srcH) / float(dstH);
		for (u32 dy = 0; dy < dstH; ++dy)
		{
			const u32 y0 = u32(dy * scaleY);
			const u32 y1 = std::min(srcH, std::max(y0 + 1u, u32((dy + 1u) * scaleY)));
			for (u32 dx = 0; dx < dstW; ++dx)
			{
				const u32 x0 = u32(dx * scaleX);
				const u32 x1 = std::min(srcW, std::max(x0 + 1u, u32((dx + 1u) * scaleX)));
				u32 sumR = 0, sumG = 0, sumB = 0, sumA = 0, count = 0;
				for (u32 sy = y0; sy < y1; ++sy)
				{
					const u8* row = src + size_t(sy) * srcW * 4u;
					for (u32 sx = x0; sx < x1; ++sx)
					{
						sumR += row[sx * 4u + 0u];
						sumG += row[sx * 4u + 1u];
						sumB += row[sx * 4u + 2u];
						sumA += row[sx * 4u + 3u];
						++count;
					}
				}
				u8* out = dst + (size_t(dy) * dstW + dx) * 4u;
				const u32 denom = std::max(1u, count);
				out[0] = u8(sumR / denom);
				out[1] = u8(sumG / denom);
				out[2] = u8(sumB / denom);
				out[3] = u8(sumA / denom);
			}
		}
	}
#endif
}

CTextureCompressor& CTextureCompressor::Instance()
{
	static CTextureCompressor s_instance;
	return s_instance;
}

bool CTextureCompressor::Key(LPCSTR path, u64& pathKey, u64& version)
{
	const CLocatorAPI::file* f = FS.exist(path);
	if (!f)
		return false;
	string_path lower;
	xr_strcpy(lower, path);
	xr_strlwr(lower);
	pathKey = Fnv(lower, xr_strlen(lower));
	const u32 v[]{ f->size_real, f->modif, f->crc, kEncoderVersion };
	version = Fnv(v, sizeof(v));
	return true;
}

xr_string CTextureCompressor::FileName(u64 pathKey, u64 version) const
{
	string_path fn;
	xr_sprintf(fn, "%s%016llx_%016llx.dds", m_dir, pathKey, version);
	return fn;
}

void CTextureCompressor::EnsureIndex()
{
	if (m_dir[0])
		return;
	FS.update_path(m_dir, "$app_data_root$", "textures_cache\\");
	CreateDirectoryA(m_dir, nullptr);

	WIN32_FIND_DATAA fd;
	const HANDLE find = FindFirstFileA((xr_string(m_dir) + "*.dds").c_str(), &fd);
	if (find == INVALID_HANDLE_VALUE)
		return;
	do
	{
		u64 pathKey, version;
		if (sscanf(fd.cFileName, "%16llx_%16llx.dds", &pathKey, &version) != 2)
			continue;
		const u64 size = (u64(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
		m_index[pathKey] = { version, size };
		m_cacheBytes += size;
	}
	while (FindNextFileA(find, &fd));
	FindClose(find);
}

bool CTextureCompressor::Redirect(string_path& path)
{
	u64 pathKey, version;
	if (!ps_r4_tex_compress || !Key(path, pathKey, version))
		return false;
	std::lock_guard<std::mutex> lock(m_mutex);
	EnsureIndex();
	const auto it = m_index.find(pathKey);
	if (it == m_index.end() || it->second.version != version || !it->second.size)
		return false;
	xr_strcpy(path, FileName(pathKey, version).c_str());
	return true;
}

#if defined(USE_DX11)
ID3D11Texture2D* CTextureCompressor::Load(LPCSTR path, int skipTopMips, bool staging, u32& outBytes)
{
	string_path cached;
	xr_strcpy(cached, path);
	if (!Redirect(cached))
		return nullptr;

	const HANDLE file = CreateFileA(cached, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return nullptr;
	const DWORD size = GetFileSize(file, nullptr);
	constexpr DWORD kMaxReasonableDdsSize = 512u * 1024u * 1024u;
	if (size == INVALID_FILE_SIZE || size == 0 || size > kMaxReasonableDdsSize)
	{
		CloseHandle(file);
		return nullptr;
	}
	const std::unique_ptr<u8[]> data(new (std::nothrow) u8[size]);
	if (!data)
	{
		CloseHandle(file);
		return nullptr;
	}
	DWORD got = 0;
	const bool ok = ReadFile(file, data.get(), size, &got, nullptr) && got == size;
	CloseHandle(file);
	u32 mips = 0;
	return ok ? xrImageIO::CreateDdsTextureFromMemory(HW.pDevice, data.get(), size, skipTopMips, staging, mips, outBytes) : nullptr;
}
#endif

#if defined(USE_DX12)
bool CTextureCompressor::LoadBytes(LPCSTR path, std::vector<u8>& outBytes)
{
	outBytes.clear();
	string_path cached;
	xr_strcpy(cached, path);
	if (!Redirect(cached))
		return false;

	const HANDLE file = CreateFileA(cached, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return false;
	const DWORD size = GetFileSize(file, nullptr);
	if (size == INVALID_FILE_SIZE || size == 0)
	{
		CloseHandle(file);
		return false;
	}
	outBytes.resize(size);
	DWORD got = 0;
	const bool ok = ReadFile(file, outBytes.data(), size, &got, nullptr) && got == size;
	CloseHandle(file);
	if (!ok)
		outBytes.clear();
	return ok;
}
#endif

void CTextureCompressor::Consider(LPCSTR path, LPCSTR name, const void* dds, size_t size)
{
	SSource s;
	SJob job;
	if (!ps_r4_tex_compress || !ParseHeader(dds, size, s) || !Eligible(name, job.addMips) || !Key(path, job.pathKey, job.version))
		return;
	job.path = path;

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		EnsureIndex();
		const auto it = m_index.find(job.pathKey);
		if (it != m_index.end() && it->second.version == job.version)
			return; // rejected before, or unreadable
		if (!m_queued.insert(job.pathKey).second)
			return;
		m_jobs.push_back(std::move(job));
		if (!m_worker.joinable())
		{
			m_stop = false;
			m_worker = std::thread([this] { WorkerLoop(); });
		}
	}
	m_cv.notify_one();
}

void CTextureCompressor::Shutdown()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = true;
		m_jobs.clear();
		m_queued.clear();
	}
	m_cv.notify_all();
	if (m_worker.joinable())
		m_worker.join();
}

void CTextureCompressor::WorkerLoop()
{
	thread_name("X-Ray Texture Compressor");
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
	SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); // low disk priority as well

	u32 done = 0, kept = 0;
	u64 before = 0, after = 0;
	for (;;)
	{
		SJob job;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			if (m_jobs.empty() && done + kept)
			{
				Msg("* [TexCompress] %u textures compressed, %llu MB -> %llu MB, %u kept as they are. Used from the next load on.",
					done, before >> 20, after >> 20, kept);
				done = kept = 0;
				before = after = 0;
			}
			m_cv.wait(lock, [this] { return m_stop || !m_jobs.empty(); });
			if (m_stop)
				return;
			job = std::move(m_jobs.front());
			m_jobs.pop_front();

			ULARGE_INTEGER freeDisk{};
			if (m_cacheBytes >= kMaxCacheBytes || !GetDiskFreeSpaceExA(m_dir, &freeDisk, nullptr, nullptr) || freeDisk.QuadPart < kMinFreeDisk)
				continue;
		}

		std::vector<u8> data;
		u64 sourceBytes = 0;
		const bool ok = Compress(job, data, sourceBytes);
		if (m_stop)
			return;
		if (!ok)
			data.clear(); // an empty file remembers the refusal
		Store(job, data);
		ok ? ++done : ++kept;
		if (ok)
			before += sourceBytes, after += data.size();
	}
}

bool CTextureCompressor::Compress(const SJob& job, std::vector<u8>& out, u64& sourceBytes)
{
	IReader* file = FS.r_open(job.path.c_str());
	if (!file)
		return false;
	sourceBytes = u64(file->length());

	SSource s{};
	const u8* bytes = static_cast<const u8*>(file->pointer());
	if (!ParseHeader(bytes, size_t(sourceBytes), s))
	{
		FS.r_close(file);
		return false;
	}
	u32 mips = s.mips;
	const bool ownMips = !job.addMips || s.mips >= 5;
	if (!ownMips)
		for (mips = 1; (std::max(s.width, s.height) >> mips) > 0;)
			++mips;

	u32 header[37]{ 0x20534444u, 124, 0x000A1007u, s.height, s.width, s.width * s.height, 0, mips };
	header[19] = 32;
	header[20] = 4;
	header[21] = 0x30315844u; // DX10
	header[27] = mips > 1 ? 0x00401008u : 0x1000u;
	header[32] = DXGI_FORMAT_BC7_UNORM;
	header[33] = 3;
	header[35] = 1;
	out.assign(reinterpret_cast<const u8*>(header), reinterpret_cast<const u8*>(header + 37));

	std::vector<u8> level, next;
	u64 offset = s.dataOffset;
	bool ok = true;
	for (u32 m = 0; m < mips && ok; ++m)
	{
		const u32 w = std::max(1u, s.width >> m), h = std::max(1u, s.height >> m);
		const size_t pixels = size_t(w) * h;
		if (m == 0 || ownMips)
		{
			if (offset + pixels * 4 > sourceBytes)
			{
				ok = false;
				break;
			}
			level.assign(bytes + offset, bytes + offset + pixels * 4);
			offset += pixels * 4;
			for (size_t i = 0; i < pixels; ++i)
			{
				if (s.bgr)
					std::swap(level[i * 4], level[i * 4 + 2]);
				if (s.noAlpha)
					level[i * 4 + 3] = 255;
			}
		}
		else
		{
			next.resize(pixels * 4);
#if defined(USE_DX12)
			ResizeRGBA8Box(level.data(), std::max(1u, s.width >> (m - 1)), std::max(1u, s.height >> (m - 1)), next.data(), w, h);
#else
			xrImageIO::ResizeRGBA8(level.data(), std::max(1u, s.width >> (m - 1)), std::max(1u, s.height >> (m - 1)), next.data(), w, h);
#endif
			level.swap(next);
		}

		const u32 bw = (w + 3) / 4, bh = (h + 3) / 4;
		size_t dst = out.size();
		out.resize(dst + size_t(bw) * bh * 16);
		double error = 0.0;
		u32 bad = 0;
		for (u32 by = 0; by < bh; ++by)
		{
			if (m_stop)
			{
				FS.r_close(file);
				return false;
			}
			for (u32 bx = 0; bx < bw; ++bx, dst += 16)
			{
				u8 block[64];
				for (u32 i = 0; i < 16; ++i)
				{
					const u32 x = std::min(bx * 4 + (i & 3), w - 1), y = std::min(by * 4 + (i >> 2), h - 1);
					std::memcpy(block + i * 4, &level[(size_t(y) * w + x) * 4], 4);
				}
				const int e = bc7::EncodeBlock(block, &out[dst]);
				error += e;
				bad += e > kBadBlockError;
			}
		}
		if (m == 0)
			ok = error <= kMaxMeanError * 64.0 * bw * bh && bad <= kMaxBadBlocks * bw * bh;
	}
	FS.r_close(file);
	return ok;
}

void CTextureCompressor::Store(const SJob& job, const std::vector<u8>& data)
{
	const xr_string name = FileName(job.pathKey, job.version), temp = name + ".tmp";
	const HANDLE file = CreateFileA(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return;
	DWORD written = 0;
	const bool ok = WriteFile(file, data.data(), DWORD(data.size()), &written, nullptr) && written == data.size();
	CloseHandle(file);
	if (!ok || !MoveFileExA(temp.c_str(), name.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		DeleteFileA(temp.c_str());
		return;
	}

	std::lock_guard<std::mutex> lock(m_mutex);
	const auto old = m_index.find(job.pathKey);
	if (old != m_index.end() && old->second.version != job.version) // the mod changed its texture
	{
		DeleteFileA(FileName(job.pathKey, old->second.version).c_str());
		m_cacheBytes -= old->second.size;
	}
	m_index[job.pathKey] = { job.version, data.size() };
	m_cacheBytes += data.size();
}

#endif // USE_DX11 || USE_DX12
