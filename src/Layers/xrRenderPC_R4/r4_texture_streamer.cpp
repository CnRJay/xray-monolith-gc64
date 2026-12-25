#include "stdafx.h"

#if defined(USE_DX11)

#include "r4_texture_streamer.h"
#include "r4_texture_compressor.h"
#include "../xrRender/SH_Texture.h"
#include "../xrRender/xrRender_console.h"
#include "../xrRenderDX10/StateManager/dx10ShaderResourceStateCache.h"
#include <algorithm>
#include <cstring>
#include <memory>

void fix_texture_name(LPSTR fn);
int get_texture_load_lod(LPCSTR fn);

// ============================================================================
// Minimal Self-Contained DDS Header Definitions (DirectX 10/11 Standard)
// ============================================================================
namespace
{
	constexpr u32 kDdsMagic = 0x20534444u; // "DDS "
	constexpr u32 kDdpfFourCC = 0x00000004u;
	constexpr u32 kDdpfRgb = 0x00000040u;
	constexpr u32 kDdpfAlphaPixels = 0x00000001u;
	constexpr u32 kDdsCaps2Cubemap = 0x00000200u;
	constexpr u32 kDdsCaps2Volume = 0x00200000u;

	constexpr u32 MakeFourCC(char a, char b, char c, char d)
	{
		return u32(u8(a)) | (u32(u8(b)) << 8u) | (u32(u8(c)) << 16u) | (u32(u8(d)) << 24u);
	}

#pragma pack(push, 1)
	struct DDS_PIXELFORMAT_LOCAL
	{
		u32 dwSize;
		u32 dwFlags;
		u32 dwFourCC;
		u32 dwRGBBitCount;
		u32 dwRBitMask;
		u32 dwGBitMask;
		u32 dwBBitMask;
		u32 dwABitMask;
	};

	struct DDS_HEADER_LOCAL
	{
		u32 dwSize;
		u32 dwFlags;
		u32 dwHeight;
		u32 dwWidth;
		u32 dwPitchOrLinearSize;
		u32 dwDepth;
		u32 dwMipMapCount;
		u32 dwReserved1[11];
		DDS_PIXELFORMAT_LOCAL ddspf;
		u32 dwCaps;
		u32 dwCaps2;
		u32 dwCaps3;
		u32 dwCaps4;
		u32 dwReserved2;
	};

	struct DDS_HEADER_DXT10_LOCAL
	{
		DXGI_FORMAT dxgiFormat;
		u32 resourceDimension;
		u32 miscFlag;
		u32 arraySize;
		u32 miscFlags2;
	};
#pragma pack(pop)

	static_assert(sizeof(DDS_PIXELFORMAT_LOCAL) == 32, "DDS_PIXELFORMAT size mismatch");
	static_assert(sizeof(DDS_HEADER_LOCAL) == 124, "DDS_HEADER size mismatch");
	static_assert(sizeof(DDS_HEADER_DXT10_LOCAL) == 20, "DDS_HEADER_DXT10 size mismatch");

	bool GetFormatMetrics(DXGI_FORMAT fmt, bool& isBlockCompressed, u32& bytesPerBlockOrPixel)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_BC1_TYPELESS:
		case DXGI_FORMAT_BC1_UNORM:
		case DXGI_FORMAT_BC1_UNORM_SRGB:
		case DXGI_FORMAT_BC4_TYPELESS:
		case DXGI_FORMAT_BC4_UNORM:
		case DXGI_FORMAT_BC4_SNORM:
			isBlockCompressed = true;
			bytesPerBlockOrPixel = 8;
			return true;

		case DXGI_FORMAT_BC2_TYPELESS:
		case DXGI_FORMAT_BC2_UNORM:
		case DXGI_FORMAT_BC2_UNORM_SRGB:
		case DXGI_FORMAT_BC3_TYPELESS:
		case DXGI_FORMAT_BC3_UNORM:
		case DXGI_FORMAT_BC3_UNORM_SRGB:
		case DXGI_FORMAT_BC5_TYPELESS:
		case DXGI_FORMAT_BC5_UNORM:
		case DXGI_FORMAT_BC5_SNORM:
		case DXGI_FORMAT_BC6H_TYPELESS:
		case DXGI_FORMAT_BC6H_UF16:
		case DXGI_FORMAT_BC6H_SF16:
		case DXGI_FORMAT_BC7_TYPELESS:
		case DXGI_FORMAT_BC7_UNORM:
		case DXGI_FORMAT_BC7_UNORM_SRGB:
			isBlockCompressed = true;
			bytesPerBlockOrPixel = 16;
			return true;

		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R8_SNORM:
			isBlockCompressed = false;
			bytesPerBlockOrPixel = 1;
			return true;

		case DXGI_FORMAT_R8G8_UNORM:
		case DXGI_FORMAT_R8G8_SNORM:
			isBlockCompressed = false;
			bytesPerBlockOrPixel = 2;
			return true;

		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8X8_UNORM:
		case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			isBlockCompressed = false;
			bytesPerBlockOrPixel = 4;
			return true;

		case DXGI_FORMAT_R16G16B16A16_FLOAT:
			isBlockCompressed = false;
			bytesPerBlockOrPixel = 8;
			return true;

		default:
			return false;
		}
	}

	DXGI_FORMAT LegacyPfToDxgi(const DDS_PIXELFORMAT_LOCAL& pf)
	{
		if (pf.dwFlags & kDdpfFourCC)
		{
			switch (pf.dwFourCC)
			{
			case MakeFourCC('D', 'X', 'T', '1'): return DXGI_FORMAT_BC1_UNORM;
			case MakeFourCC('D', 'X', 'T', '3'): return DXGI_FORMAT_BC2_UNORM;
			case MakeFourCC('D', 'X', 'T', '5'): return DXGI_FORMAT_BC3_UNORM;
			case MakeFourCC('A', 'T', 'I', '1'):
			case MakeFourCC('B', 'C', '4', 'U'): return DXGI_FORMAT_BC4_UNORM;
			case MakeFourCC('B', 'C', '4', 'S'): return DXGI_FORMAT_BC4_SNORM;
			case MakeFourCC('A', 'T', 'I', '2'):
			case MakeFourCC('B', 'C', '5', 'U'): return DXGI_FORMAT_BC5_UNORM;
			case MakeFourCC('B', 'C', '5', 'S'): return DXGI_FORMAT_BC5_SNORM;
			default: return DXGI_FORMAT_UNKNOWN;
			}
		}

		if ((pf.dwFlags & kDdpfRgb) && pf.dwRGBBitCount == 32)
		{
			if (pf.dwRBitMask == 0x000000FFu && pf.dwGBitMask == 0x0000FF00u &&
				pf.dwBBitMask == 0x00FF0000u && pf.dwABitMask == 0xFF000000u)
				return DXGI_FORMAT_R8G8B8A8_UNORM;

			if (pf.dwRBitMask == 0x00FF0000u && pf.dwGBitMask == 0x0000FF00u &&
				pf.dwBBitMask == 0x000000FFu && pf.dwABitMask == 0xFF000000u)
				return DXGI_FORMAT_B8G8R8A8_UNORM;

			if (pf.dwRBitMask == 0x00FF0000u && pf.dwGBitMask == 0x0000FF00u &&
				pf.dwBBitMask == 0x000000FFu && pf.dwABitMask == 0x00000000u)
				return DXGI_FORMAT_B8G8R8X8_UNORM;
		}

		return DXGI_FORMAT_UNKNOWN;
	}
}

// One open DDS file, loose (or MO2-virtualized) or packed in a .db archive.
// A packed one is decompressed whole on open, so the header and the mips must share one source.
struct SDdsSource
{
	HANDLE file = INVALID_HANDLE_VALUE;
	IReader* packed = nullptr;
	u64 size = 0;

	explicit SDdsSource(LPCSTR path)
	{
		file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE)
		{
			LARGE_INTEGER sz{};
			if (GetFileSizeEx(file, &sz))
				size = u64(sz.QuadPart);
		}
		else if ((packed = FS.r_open(path)) != nullptr)
			size = u64(packed->length());
	}

	~SDdsSource()
	{
		if (file != INVALID_HANDLE_VALUE)
			CloseHandle(file);
		if (packed)
			FS.r_close(packed);
	}

	SDdsSource(const SDdsSource&) = delete;
	SDdsSource& operator=(const SDdsSource&) = delete;

	bool Read(u64 offset, u32 bytes, u8* dst)
	{
		if (offset + bytes > size)
			return false;
		if (packed)
		{
			std::memcpy(dst, static_cast<const u8*>(packed->pointer()) + offset, bytes);
			return true;
		}
		LARGE_INTEGER pos{};
		pos.QuadPart = LONGLONG(offset);
		if (!SetFilePointerEx(file, pos, nullptr, FILE_BEGIN))
			return false;
		while (bytes > 0)
		{
			DWORD got = 0;
			if (!ReadFile(file, dst, bytes, &got, nullptr) || got == 0)
				return false;
			dst += got;
			bytes -= got;
		}
		return true;
	}
};

// ============================================================================
// CTextureStreamer Implementation
// ============================================================================
CTextureStreamer& CTextureStreamer::Instance()
{
	static CTextureStreamer s_instance;
	return s_instance;
}

CTextureStreamer::~CTextureStreamer()
{
	DrainAndShutdown();
}

void CTextureStreamer::EnsureWorkerStarted()
{
	if (m_workerRunning.load(std::memory_order_acquire))
		return;

	std::lock_guard<std::mutex> qlock(m_queueMutex);
	if (m_workerRunning.load(std::memory_order_relaxed))
		return;

	m_workerStop.store(false, std::memory_order_release);
	m_workerRunning.store(true, std::memory_order_release);
	for (std::thread& worker : m_workers)
		worker = std::thread([this]() { WorkerLoop(); });
}

void CTextureStreamer::DrainAndShutdown()
{
	CTextureCompressor::Instance().Shutdown();
	if (m_workerRunning.load(std::memory_order_acquire))
	{
		{
			std::lock_guard<std::mutex> qlock(m_queueMutex);
			m_workerStop.store(true, std::memory_order_release);
			m_pendingJobs.clear();
		}
		m_queueCv.notify_all();
		for (std::thread& worker : m_workers)
			if (worker.joinable())
				worker.join();
		m_workerRunning.store(false, std::memory_order_release);
	}

	{
		std::lock_guard<std::mutex> qlock(m_queueMutex);
		for (auto& res : m_completedJobs)
		{
			_RELEASE(res.newSrv);
			_RELEASE(res.newTex);
		}
		m_completedJobs.clear();
		m_pendingJobs.clear();
		m_inFlightCount = 0;
		m_inFlightBytes = 0;
	}

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (auto& kv : m_entries)
		{
			SStreamEntry* e = kv.second;
			if (!e)
				continue;
			_RELEASE(e->tailSrv);
			_RELEASE(e->tailTex);
			_RELEASE(e->hiSrv);
			_RELEASE(e->hiTex);
			xr_delete(e);
		}
		m_entries.clear();
		m_entryList.clear();
		m_rampingEntries.clear();
		m_totalTailBytes = 0;
		m_totalHiBytes = 0;
	}

	for (IUnknown* obj : m_deferredRelease)
		_RELEASE(obj);
	m_deferredRelease.clear();
}

bool CTextureStreamer::IsStreamableName(LPCSTR lowerName, int& outPriorityBoost)
{
	outPriorityBoost = 0;
	if (!lowerName || !lowerName[0])
		return false;

	// Never stream special, UI, HUD reticle, skybox, lightmap, LUT, splat mask, or FX textures
	if (strncmp(lowerName, "ui\\", 3) == 0 || strncmp(lowerName, "ui/", 3) == 0 ||
		strncmp(lowerName, "intro\\", 6) == 0 || strncmp(lowerName, "intro/", 6) == 0 ||
		strncmp(lowerName, "sky\\", 4) == 0 || strncmp(lowerName, "sky/", 4) == 0 ||
		strncmp(lowerName, "fx\\", 3) == 0 || strncmp(lowerName, "fx/", 3) == 0 ||
		strncmp(lowerName, "pfx\\", 4) == 0 || strncmp(lowerName, "pfx/", 4) == 0 ||
		strncmp(lowerName, "ed\\", 3) == 0 || strncmp(lowerName, "ed/", 3) == 0 ||
		strncmp(lowerName, "glow\\", 5) == 0 || strncmp(lowerName, "glow/", 5) == 0 ||
		strncmp(lowerName, "water\\", 6) == 0 || strncmp(lowerName, "water/", 6) == 0 ||
		strncmp(lowerName, "map\\", 4) == 0 || strncmp(lowerName, "map/", 4) == 0 ||
		strncmp(lowerName, "detail\\", 7) == 0 || strncmp(lowerName, "detail/", 7) == 0 ||
		strncmp(lowerName, "internal\\", 9) == 0 || strncmp(lowerName, "internal/", 9) == 0)
		return false;

	if (strstr(lowerName, "$user$") || strstr(lowerName, "$null") ||
		strstr(lowerName, "lmap") || strstr(lowerName, "_mask") ||
		strstr(lowerName, "_lut") || strstr(lowerName, "lut_") ||
		strstr(lowerName, "font") || strstr(lowerName, "crosshair") ||
		strstr(lowerName, "reticle") || strstr(lowerName, "gasmask") ||
		strstr(lowerName, "nvg") || strstr(lowerName, "pda") ||
		strstr(lowerName, "lens") || strstr(lowerName, "noise"))
		return false;

	// Weather names, but not a "sunrise" suit, a holosun sight or a train
	if (strncmp(lowerName, "act\\", 4) != 0 && strncmp(lowerName, "wpn\\", 4) != 0 &&
		strncmp(lowerName, "item\\", 5) != 0 && strncmp(lowerName, "grnd\\", 5) != 0 &&
		(strstr(lowerName, "rain") || strstr(lowerName, "sun") ||
		strstr(lowerName, "moon") || strstr(lowerName, "flare") ||
		strstr(lowerName, "cloud")))
		return false;

	// Give first-person weapons, hands, and NPC actors highest promotion priority
	if (strncmp(lowerName, "wpn\\", 4) == 0 || strncmp(lowerName, "wpn/", 4) == 0 ||
		strstr(lowerName, "hands") || strstr(lowerName, "act_arm"))
	{
		outPriorityBoost = 10000;
	}
	else if (strncmp(lowerName, "act\\", 4) == 0 || strncmp(lowerName, "act/", 4) == 0 ||
		strncmp(lowerName, "item\\", 5) == 0 || strncmp(lowerName, "item/", 5) == 0)
	{
		outPriorityBoost = 4000;
	}

	return true;
}

bool CTextureStreamer::ResolveDdsPath(LPCSTR rawName, string_path& outResolved)
{
	if (!rawName || !rawName[0])
		return false;

	string_path fname;
	xr_strcpy(fname, rawName);
	fix_texture_name(fname);

	// Respect no_bump_mode command-line flags identically to dx10Texture.cpp
	if (strstr(fname, "_bump"))
	{
		if (!FS.exist(outResolved, "$game_textures$", fname, ".dds"))
			return false; // Let dx10Texture handle _BUMP_from_base dummy fallback
		if (Core.ParamsData.test(ECoreParams::no_bump_mode2) ||
			(Core.ParamsData.test(ECoreParams::no_bump_mode1) && strstr(fname, "_bump#")))
			return false;
		return true;
	}

	if (FS.exist(outResolved, "$level$", fname, ".dds")) return true;
	if (FS.exist(outResolved, "$game_saves$", fname, ".dds")) return true;
	if (FS.exist(outResolved, "$game_textures$", fname, ".dds")) return true;
	return false;
}

bool CTextureStreamer::ParseDdsHeader(SDdsSource& src, SDdsInfo& outInfo)
{
	u8 hdrBuf[4 + sizeof(DDS_HEADER_LOCAL) + sizeof(DDS_HEADER_DXT10_LOCAL)]{};
	const u64 fileSize = src.size;
	const u32 bytesRead = u32(std::min<u64>(sizeof(hdrBuf), fileSize));
	if (bytesRead < 4 + sizeof(DDS_HEADER_LOCAL) || !src.Read(0, bytesRead, hdrBuf))
		return false;

	u32 magic = 0;
	std::memcpy(&magic, hdrBuf, sizeof(u32));
	if (magic != kDdsMagic)
		return false;

	DDS_HEADER_LOCAL hdr{};
	std::memcpy(&hdr, hdrBuf + 4, sizeof(DDS_HEADER_LOCAL));
	if (hdr.dwSize != sizeof(DDS_HEADER_LOCAL) || hdr.ddspf.dwSize != sizeof(DDS_PIXELFORMAT_LOCAL))
		return false;

	// Reject cubemaps, 3D volume textures, or non-mipmapped textures
	if (hdr.dwCaps2 & (kDdsCaps2Cubemap | kDdsCaps2Volume))
		return false;
	if (hdr.dwWidth == 0 || hdr.dwHeight == 0 || hdr.dwMipMapCount < 5 || hdr.dwMipMapCount > 16)
		return false;
	if (std::max(hdr.dwWidth, hdr.dwHeight) < 512u)
		return false;

	DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
	u64 dataOffset = 4 + sizeof(DDS_HEADER_LOCAL);

	if ((hdr.ddspf.dwFlags & kDdpfFourCC) && hdr.ddspf.dwFourCC == MakeFourCC('D', 'X', '1', '0'))
	{
		if (bytesRead < 4 + sizeof(DDS_HEADER_LOCAL) + sizeof(DDS_HEADER_DXT10_LOCAL))
			return false;
		DDS_HEADER_DXT10_LOCAL dxt10{};
		std::memcpy(&dxt10, hdrBuf + 4 + sizeof(DDS_HEADER_LOCAL), sizeof(DDS_HEADER_DXT10_LOCAL));
		if (dxt10.resourceDimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D ||
			dxt10.arraySize != 1 ||
			(dxt10.miscFlag & D3D11_RESOURCE_MISC_TEXTURECUBE))
			return false;
		fmt = dxt10.dxgiFormat;
		dataOffset += sizeof(DDS_HEADER_DXT10_LOCAL);
	}
	else
	{
		fmt = LegacyPfToDxgi(hdr.ddspf);
	}

	bool isBC = false;
	u32 bpb = 0;
	if (!GetFormatMetrics(fmt, isBC, bpb))
		return false;

	// Block-compressed streaming textures must have 4-aligned top dimensions
	if (isBC && ((hdr.dwWidth & 3u) != 0 || (hdr.dwHeight & 3u) != 0))
		return false;

	SDdsInfo info{};
	info.width = hdr.dwWidth;
	info.height = hdr.dwHeight;
	info.mipCount = hdr.dwMipMapCount;
	info.format = fmt;
	info.dataOffset = dataOffset;
	info.fileSize = fileSize;

	u64 cursor = dataOffset;
	for (u32 m = 0; m < info.mipCount; ++m)
	{
		const u32 mw = std::max(1u, info.width >> m);
		const u32 mh = std::max(1u, info.height >> m);
		u32 rowPitch = 0;
		u32 slicePitch = 0;
		if (isBC)
		{
			const u32 bx = std::max(1u, (mw + 3u) / 4u);
			const u32 by = std::max(1u, (mh + 3u) / 4u);
			rowPitch = bx * bpb;
			slicePitch = rowPitch * by;
		}
		else
		{
			rowPitch = mw * bpb;
			slicePitch = rowPitch * mh;
		}

		info.mips[m].width = mw;
		info.mips[m].height = mh;
		info.mips[m].rowPitch = rowPitch;
		info.mips[m].slicePitch = slicePitch;
		info.mips[m].fileOffset = cursor;
		cursor += slicePitch;
	}

	// Verify file actually contains the complete declared mip chain
	if (cursor > fileSize)
		return false;

	outInfo = info;
	return true;
}

bool CTextureStreamer::ReadMipSliceAndCreate(
	SDdsSource& src,
	const SDdsInfo& info,
	u32 firstMip,
	bool allowResourceClamp,
	ID3D11Texture2D*& outTex,
	ID3D11ShaderResourceView*& outSrv,
	u32& outBytes)
{
	outTex = nullptr;
	outSrv = nullptr;
	outBytes = 0;

	if (!HW.pDevice || firstMip >= info.mipCount)
		return false;

	const u32 subMipCount = info.mipCount - firstMip;
	const u64 sliceStart = info.mips[firstMip].fileOffset;
	const u64 sliceEnd = info.mips[info.mipCount - 1].fileOffset + info.mips[info.mipCount - 1].slicePitch;
	if (sliceEnd <= sliceStart || sliceEnd > info.fileSize)
		return false;

	const u64 totalBytes64 = sliceEnd - sliceStart;
	if (totalBytes64 > 128ull * 1024ull * 1024ull)
		return false;

	const u32 totalBytes = u32(totalBytes64);
	const std::unique_ptr<u8[]> rawData(new u8[totalBytes]); // not zeroed, the read fills all of it
	if (!src.Read(sliceStart, totalBytes, rawData.get()))
		return false;

	D3D11_SUBRESOURCE_DATA initData[16]{};
	for (u32 i = 0; i < subMipCount; ++i)
	{
		const SMipLayout& ml = info.mips[firstMip + i];
		initData[i].pSysMem = rawData.get() + (ml.fileOffset - sliceStart);
		initData[i].SysMemPitch = ml.rowPitch;
		initData[i].SysMemSlicePitch = ml.slicePitch;
	}

	D3D11_TEXTURE2D_DESC td{};
	td.Width = info.mips[firstMip].width;
	td.Height = info.mips[firstMip].height;
	td.MipLevels = subMipCount;
	td.ArraySize = 1;
	td.Format = info.format;
	td.SampleDesc.Count = 1;
	td.SampleDesc.Quality = 0;
	// D3D11_USAGE_DEFAULT + RESOURCE_CLAMP allows smooth SetResourceMinLOD fade-in while still
	// supporting thread-safe pInitialData creation on ID3D11Device!
	td.Usage = allowResourceClamp ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	td.CPUAccessFlags = 0;
	td.MiscFlags = allowResourceClamp ? D3D11_RESOURCE_MISC_RESOURCE_CLAMP : 0;

	ID3D11Texture2D* tex2d = nullptr;
	HRESULT hr = HW.pDevice->CreateTexture2D(&td, initData, &tex2d);
	if (FAILED(hr) && allowResourceClamp)
	{
		// Graceful fallback if driver rejects RESOURCE_CLAMP for any specific format
		td.Usage = D3D11_USAGE_IMMUTABLE;
		td.MiscFlags = 0;
		hr = HW.pDevice->CreateTexture2D(&td, initData, &tex2d);
	}
	if (FAILED(hr) || !tex2d)
		return false;

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = info.format;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Texture2D.MostDetailedMip = 0;
	srvDesc.Texture2D.MipLevels = subMipCount;

	ID3D11ShaderResourceView* srv = nullptr;
	hr = HW.pDevice->CreateShaderResourceView(tex2d, &srvDesc, &srv);
	if (FAILED(hr) || !srv)
	{
		tex2d->Release();
		return false;
	}

	outTex = tex2d;
	outSrv = srv;
	outBytes = totalBytes;
	return true;
}

// VRAM bytes of a texture that holds firstMip and everything below it
u32 CTextureStreamer::MipBytes(const SStreamEntry& e, u32 firstMip)
{
	const SMipLayout& last = e.dds.mips[e.dds.mipCount - 1];
	return u32(last.fileOffset + last.slicePitch - e.dds.mips[firstMip].fileOffset);
}

// Sharpens at once, blurs only when nothing needed the sharper mips for 10 s at 60 fps
void CTextureStreamer::UpdateNeed(SStreamEntry& e, u32 curFrame)
{
	const u16 need = e.tex->TakeNeed();
	e.needPeak = std::max(e.needPeak, need);
	if (need >= e.need || (e.needPeak && curFrame - e.needFrame > 600u))
	{
		e.need = e.needPeak;
		e.needPeak = 0;
		e.needFrame = curFrame;
	}
}

// A block-compressed texture needs a 4-aligned top mip
u32 CTextureStreamer::AlignedMip(const SStreamEntry& e, u32 mip)
{
	while (mip > e.minAllowedMip && ((e.dds.mips[mip].width | e.dds.mips[mip].height) & 3u))
		--mip;
	return mip;
}

// The mip that is sharp enough for the size on screen, with one to spare. One above the top mip means
// that there is nothing to spare, so the first step of m_mipBias never shows on a measured texture.
int CTextureStreamer::NeedMip(const SStreamEntry& e)
{
	if (e.pinned || e.need == 0xffff)
		return int(e.minAllowedMip);
	const float mip = e.log2MinDim - float(e.need) / 1024.f;
	return clampr(int(floorf(mip)), int(e.minAllowedMip) - 1, int(e.tailMip));
}

u32 CTextureStreamer::TargetMipFromNeed(const SStreamEntry& e, int needMip, u32 bias)
{
	if (e.pinned)
		return e.minAllowedMip;
	if (e.priorityBoost >= 4000 && bias > 0) // weapons, hands and actors stay one step sharper
		--bias;
	return AlignedMip(e, u32(clampr(needMip + int(bias), int(e.minAllowedMip), std::max(int(e.floorMip), needMip))));
}

// The mip this texture should be at when every texture gives up `bias` top mips
u32 CTextureStreamer::TargetMip(const SStreamEntry& e, u32 bias)
{
	return TargetMipFromNeed(e, NeedMip(e), bias);
}

// Frees the top mips of a promoted texture by copying the rest on the GPU, no disk read
bool CTextureStreamer::DropTopMips(ID3D11DeviceContext* ctx, SStreamEntry& e, u32 newMip)
{
	D3D11_TEXTURE2D_DESC td{};
	e.hiTex->GetDesc(&td);
	const u32 drop = newMip - e.currentMip;
	td.Width = e.dds.mips[newMip].width;
	td.Height = e.dds.mips[newMip].height;
	td.MipLevels -= drop;
	td.Usage = D3D11_USAGE_DEFAULT;

	ID3D11Texture2D* tex = nullptr;
	ID3D11ShaderResourceView* srv = nullptr;
	if (FAILED(HW.pDevice->CreateTexture2D(&td, nullptr, &tex)))
		return false;
	if (FAILED(HW.pDevice->CreateShaderResourceView(tex, nullptr, &srv)))
	{
		tex->Release();
		return false;
	}
	for (u32 m = 0; m < td.MipLevels; ++m)
		ctx->CopySubresourceRegion(tex, m, 0, 0, 0, e.hiTex, m + drop, nullptr);

	m_deferredRelease.push_back(e.hiSrv);
	m_deferredRelease.push_back(e.hiTex);
	m_totalHiBytes -= std::min<u64>(m_totalHiBytes, e.hiBytes);
	e.hiTex = tex;
	e.hiSrv = srv;
	e.hiBytes = MipBytes(e, newMip);
	e.currentMip = newMip;
	m_totalHiBytes += e.hiBytes;

	e.hiTex->AddRef();
	e.hiSrv->AddRef();
	e.tex->SwapStreamedSurface(e.hiTex, e.hiSrv, e.hiBytes);
	return true;
}

bool CTextureStreamer::TryLoadTexture(
	CTexture* tex,
	LPCSTR rawName,
	ID3DBaseTexture*& outSurf,
	ID3D11ShaderResourceView*& outSrv,
	u32& outMemBytes)
{
	if (!ps_r4_tex_stream || !tex || !rawName || !rawName[0] || tex->bNoEvict || tex->flags.bUser)
		return false;

	string_path lowerName;
	xr_strcpy(lowerName, rawName);
	fix_texture_name(lowerName);
	xr_strlwr(lowerName);

	int priorityBoost = 0;
	if (!IsStreamableName(lowerName, priorityBoost))
		return false;

	string_path resolvedPath{};
	if (!ResolveDdsPath(rawName, resolvedPath))
		return false;

	string_path lodPath;
	xr_strcpy(lodPath, resolvedPath);
	xr_strlwr(lodPath);

	const bool compressed = CTextureCompressor::Instance().Redirect(resolvedPath);
	SDdsSource src(resolvedPath);
	SDdsInfo info{};
	if (!ParseDdsHeader(src, info))
		return false;
	if (!compressed && info.mips[0].rowPitch == info.width * 4)
	{
		u8 header[148];
		if (src.Read(0, sizeof(header), header))
			CTextureCompressor::Instance().Consider(resolvedPath, lowerName, header, sizeof(header));
	}

	const u32 minAllowedMip = u32(clampr(get_texture_load_lod(lodPath), 0, int(info.mipCount) - 1));

	const u32 targetTailRes = u32(clampr(ps_r4_tex_stream_tail_res, 64, 256));
	u32 tailMip = minAllowedMip;
	while (tailMip + 1 < info.mipCount &&
		std::max(info.mips[tailMip].width, info.mips[tailMip].height) > targetTailRes)
	{
		++tailMip;
	}

	// Only stream if there is at least 1 higher-resolution mip above the tail
	if (tailMip <= minAllowedMip)
		return false;

	ID3D11Texture2D* tailTex = nullptr;
	ID3D11ShaderResourceView* tailSrv = nullptr;
	u32 tailBytes = 0;
	if (!ReadMipSliceAndCreate(src, info, tailMip, false, tailTex, tailSrv, tailBytes))
		return false;

	EnsureWorkerStarted();

	SStreamEntry* entry = xr_new<SStreamEntry>();
	entry->tex = tex;
	entry->resolvedPath = resolvedPath;
	entry->dds = info;
	entry->minAllowedMip = minAllowedMip;
	entry->tailMip = tailMip;
	entry->floorMip = minAllowedMip;
	while (entry->floorMip < tailMip && std::max(info.mips[entry->floorMip].width, info.mips[entry->floorMip].height) > 512u)
		++entry->floorMip;
	entry->currentMip = tailMip;
	entry->tailBytes = tailBytes;
	entry->hiBytes = 0;
	entry->tailTex = tailTex;
	entry->tailSrv = tailSrv;
	entry->tailTex->AddRef();
	entry->tailSrv->AddRef();
	entry->priorityBoost = priorityBoost;
	entry->log2MinDim = log2f(float(std::min(info.width, info.height)));
	entry->lastUsedFrame = 0;
	entry->alive = true;

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_entries.find(tex);
		if (it != m_entries.end() && it->second)
		{
			SStreamEntry* old = it->second;
			m_totalTailBytes = (m_totalTailBytes >= old->tailBytes) ? (m_totalTailBytes - old->tailBytes) : 0;
			m_totalHiBytes = (m_totalHiBytes >= old->hiBytes) ? (m_totalHiBytes - old->hiBytes) : 0;
			old->alive = false;
			if (old->ramping)
			{
				auto rit = std::find(m_rampingEntries.begin(), m_rampingEntries.end(), old);
				if (rit != m_rampingEntries.end())
				{
					*rit = m_rampingEntries.back();
					m_rampingEntries.pop_back();
				}
				old->ramping = false;
			}
			const u32 oldIdx = old->listIdx;
			entry->generation = m_nextGeneration++;
			entry->listIdx = oldIdx;
			if (oldIdx < m_entryList.size())
				m_entryList[oldIdx] = entry;
			else
			{
				entry->listIdx = static_cast<u32>(m_entryList.size());
				m_entryList.push_back(entry);
			}
			it->second = entry;
			_RELEASE(old->tailSrv);
			_RELEASE(old->tailTex);
			_RELEASE(old->hiSrv);
			_RELEASE(old->hiTex);
			xr_delete(old);
		}
		else
		{
			entry->generation = m_nextGeneration++;
			entry->listIdx = static_cast<u32>(m_entryList.size());
			m_entryList.push_back(entry);
			m_entries[tex] = entry;
		}
		m_totalTailBytes += tailBytes;
	}

	outSurf = tailTex;
	outSrv = tailSrv;
	outMemBytes = tailBytes;
	return true;
}

void CTextureStreamer::UnregisterTexture(CTexture* tex)
{
	if (!tex)
		return;

	std::lock_guard<std::mutex> lock(m_mutex);
	auto it = m_entries.find(tex);
	if (it == m_entries.end())
		return;

	SStreamEntry* e = it->second;
	m_entries.erase(it);
	if (e)
	{
		if (e->listIdx < m_entryList.size() && m_entryList[e->listIdx] == e)
		{
			SStreamEntry* back = m_entryList.back();
			m_entryList[e->listIdx] = back;
			back->listIdx = e->listIdx;
			m_entryList.pop_back();
		}
		if (e->ramping)
		{
			auto rit = std::find(m_rampingEntries.begin(), m_rampingEntries.end(), e);
			if (rit != m_rampingEntries.end())
			{
				*rit = m_rampingEntries.back();
				m_rampingEntries.pop_back();
			}
			e->ramping = false;
		}
		m_totalTailBytes = (m_totalTailBytes >= e->tailBytes) ? (m_totalTailBytes - e->tailBytes) : 0;
		m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
		e->alive = false;
		_RELEASE(e->tailSrv);
		_RELEASE(e->tailTex);
		_RELEASE(e->hiSrv);
		_RELEASE(e->hiTex);
		xr_delete(e);
	}
}

void CTextureStreamer::PinTexture(CTexture* tex)
{
	if (!tex)
		return;
	std::lock_guard<std::mutex> lock(m_mutex);
	auto it = m_entries.find(tex);
	if (it != m_entries.end() && it->second)
	{
		it->second->pinned = true;
		it->second->priorityBoost = std::max(it->second->priorityBoost, 20000);
	}
}

void CTextureStreamer::WorkerLoop()
{
	thread_name("X-Ray Texture Streamer IO");

	for (;;)
	{
		SPromoteRequest req{};
		{
			std::unique_lock<std::mutex> qlock(m_queueMutex);
			m_queueCv.wait(qlock, [this]()
			{
				return m_workerStop.load(std::memory_order_acquire) || !m_pendingJobs.empty();
			});

			if (m_workerStop.load(std::memory_order_acquire))
				break;

			req = std::move(m_pendingJobs.front());
			m_pendingJobs.pop_front();
		}

		SPromoteResult res{};
		res.tex = req.tex;
		res.generation = req.generation;
		res.targetMip = req.targetMip;
		res.requestedBytes = req.bytes;

		// Quick pre-check before hitting disk in case texture was unloaded while queued
		bool stillAlive = false;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_entries.find(req.tex);
			stillAlive = (it != m_entries.end() && it->second && it->second->alive && it->second->generation == req.generation);
		}

		if (stillAlive)
		{
			SDdsSource src(req.resolvedPath.c_str());
			res.ok = ReadMipSliceAndCreate(
				src,
				req.dds,
				req.targetMip,
				true, // D3D11_USAGE_DEFAULT + RESOURCE_CLAMP for smooth MinLOD fade-in
				res.newTex,
				res.newSrv,
				res.bytes);
		}

		{
			std::lock_guard<std::mutex> qlock(m_queueMutex);
			m_completedJobs.push_back(res);
		}
	}
}

void CTextureStreamer::NotifyCameraTeleport(u32 curFrame)
{
	m_teleportCleanupUntilFrame = curFrame + 90u;
	m_lastVramPollFrame = 0;
}

void CTextureStreamer::PollDxgiVramBudget(u32 curFrame)
{
	const u32 pollCadence = (m_teleportCleanupUntilFrame > 0 && curFrame <= m_teleportCleanupUntilFrame) ? 8u : 30u;
	if (m_lastVramPollFrame != 0 && curFrame >= m_lastVramPollFrame && (curFrame - m_lastVramPollFrame) < pollCadence && m_dxgiBudgetBytes > 0)
		return;
	m_lastVramPollFrame = curFrame;

	if (HW.m_pAdapter)
	{
		IDXGIAdapter3* adapter3 = nullptr;
		if (SUCCEEDED(HW.m_pAdapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3)
		{
			DXGI_QUERY_VIDEO_MEMORY_INFO info{};
			if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.Budget > 0)
			{
				m_dxgiBudgetBytes = info.Budget;
				m_dxgiUsageBytes = info.CurrentUsage;
			}
			adapter3->Release();
		}
	}

	if (ps_r4_tex_stream_budget_mb > 0)
	{
		m_effectivePoolBudgetBytes = u64(ps_r4_tex_stream_budget_mb) * 1024ull * 1024ull;
	}
	else if (m_dxgiBudgetBytes > 0)
	{
		// Account for live non-streamed VRAM (render targets, DLSS/FSR, World GI, Froxels, shadow caches,
		// meshlets, grass buffers, and pinned textures) so 8 GB cards never spill into WDDM PCIe paging
		// when fast traveling across large maps.
		u64 streamedBytes = 0;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			streamedBytes = m_totalHiBytes + m_totalTailBytes;
		}
		const u64 nonStreamedBytes = (m_dxgiUsageBytes > streamedBytes) ? (m_dxgiUsageBytes - streamedBytes) : 0ull;
		const u64 safeTotalTarget = (m_dxgiBudgetBytes * 84ull) / 100ull;
		const u64 dynamicCap = (safeTotalTarget > nonStreamedBytes)
			? (safeTotalTarget - nonStreamedBytes)
			: (512ull * 1024ull * 1024ull);

		const u64 sixtyPct = (m_dxgiBudgetBytes * 60ull) / 100ull;
		const u64 reserve = 1280ull * 1024ull * 1024ull;
		const u64 headroomBudget = (m_dxgiBudgetBytes > reserve) ? (m_dxgiBudgetBytes - reserve) : (512ull * 1024ull * 1024ull);
		m_effectivePoolBudgetBytes = std::max<u64>(512ull * 1024ull * 1024ull, std::min(dynamicCap, std::min(sixtyPct, headroomBudget)));
	}

	m_vramEmergency = (m_dxgiBudgetBytes > 0 && m_dxgiUsageBytes > (m_dxgiBudgetBytes * 88ull) / 100ull);
}

void CTextureStreamer::Update(ID3D11DeviceContext* ctx, u32 curFrame)
{
	if (!ctx || !ps_r4_tex_stream)
		return;

	PROF_EVENT("CTextureStreamer::Update", PROF_CAT(Streaming));

	// Drain COM references deferred from the previous frame's SRV/surface swaps
	if (!m_deferredRelease.empty())
	{
		for (IUnknown* obj : m_deferredRelease)
			_RELEASE(obj);
		m_deferredRelease.clear();
	}

	PollDxgiVramBudget(curFrame);

	// the loading screen still covers the precache frames, sharpen as much as possible there
	const u64 uploadBudgetBytes = u64(clampr(ps_r4_tex_stream_upload_mb, 1, 64)) * 1024ull * 1024ull * (Device.dwPrecacheFrame ? 8ull : 1ull);
	u64 committedBytesThisFrame = 0;
	u32 swappedCount = 0;

	// 1. Commit completed background promotions (budget-capped per frame, always >= 1 so 4K textures never starve)
	std::vector<SPromoteResult> deferredResults;
	{
		std::lock_guard<std::mutex> qlock(m_queueMutex);
		while (!m_completedJobs.empty())
		{
			SPromoteResult res = m_completedJobs.front();
			if (swappedCount > 0 && (committedBytesThisFrame + res.bytes) > uploadBudgetBytes)
				break;

			m_completedJobs.pop_front();
			if (m_inFlightCount > 0)
				--m_inFlightCount;
			m_inFlightBytes -= std::min<u64>(m_inFlightBytes, res.requestedBytes);
			deferredResults.push_back(res);
			if (res.ok)
			{
				committedBytesThisFrame += res.bytes;
				++swappedCount;
			}
		}
	}

	u32 actualSwaps = 0;
	const bool doFullScan = m_vramEmergency || (curFrame < m_lastScanFrame) || ((curFrame - m_lastScanFrame) >= 4u);
	if (!deferredResults.empty() || !m_rampingEntries.empty() || doFullScan)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (auto& res : deferredResults)
		{
			auto it = m_entries.find(res.tex);
			if (it == m_entries.end() || !it->second || !it->second->alive || it->second->generation != res.generation)
			{
				_RELEASE(res.newSrv);
				_RELEASE(res.newTex);
				continue;
			}

			SStreamEntry* e = it->second;
			e->inFlight = false;

			if (!e->tex || !e->tex->IsLoaded() || !res.ok || !res.newTex || !res.newSrv)
			{
				_RELEASE(res.newSrv);
				_RELEASE(res.newTex);
				if (!res.ok || !res.newTex || !res.newSrv)
					e->minAllowedMip = std::min(res.targetMip + 1u, e->tailMip);
				continue;
			}

			// Swap in promoted surface & start smooth MinLOD fade from previous sharpness
			const float initialMinLod = std::max(0.0f, float(e->currentMip) + e->currentMinLod - float(res.targetMip));
			e->currentMinLod = initialMinLod;
			if (initialMinLod > 0.0f)
			{
				ctx->SetResourceMinLOD(res.newTex, initialMinLod);
				if (!e->ramping)
				{
					e->ramping = true;
					m_rampingEntries.push_back(e);
				}
			}

			m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
			if (e->hiSrv) { m_deferredRelease.push_back(e->hiSrv); e->hiSrv = nullptr; }
			if (e->hiTex) { m_deferredRelease.push_back(e->hiTex); e->hiTex = nullptr; }

			e->hiTex = res.newTex;
			e->hiSrv = res.newSrv;
			e->hiBytes = res.bytes;
			e->currentMip = res.targetMip;
			e->lastPromotedFrame = curFrame;
			m_totalHiBytes += e->hiBytes;
			++m_totalPromotions;

			// Hand AddRef'd surface + SRV to CTexture
			e->hiTex->AddRef();
			e->hiSrv->AddRef();
			e->tex->SwapStreamedSurface(e->hiTex, e->hiSrv, e->hiBytes);
			++actualSwaps;
		}

		// 2a. Smoothly ramp ONLY active MinLOD transitions down to 0.0 (zero pop-in, O(active_ramps))
		for (size_t i = 0; i < m_rampingEntries.size(); )
		{
			SStreamEntry* e = m_rampingEntries[i];
			if (!e || !e->alive || !e->hiTex || e->currentMinLod <= 0.0f)
			{
				if (e) e->ramping = false;
				m_rampingEntries[i] = m_rampingEntries.back();
				m_rampingEntries.pop_back();
				continue;
			}
			e->currentMinLod = std::max(0.0f, e->currentMinLod - 0.5f);
			ctx->SetResourceMinLOD(e->hiTex, e->currentMinLod);
			if (e->currentMinLod <= 0.0f)
			{
				e->ramping = false;
				m_rampingEntries[i] = m_rampingEntries.back();
				m_rampingEntries.pop_back();
			}
			else
			{
				++i;
			}
		}

		// 2b. Collect promotion & demotion candidates over contiguous flat vector (4-frame cadence)
		if (doFullScan || actualSwaps > 0)
		{
			m_lastScanFrame = curFrame;

			struct SCandidate
			{
				SStreamEntry* entry;
				int score;
				u32 age;
				u32 targetMip;
			};
			static std::vector<SCandidate> promoCandidates;
			static std::vector<SCandidate> demoCandidates;
			static std::vector<SCandidate> dropCandidates;
			promoCandidates.clear();
			demoCandidates.clear();
			dropCandidates.clear();
			constexpr u32 kMaxMipBias = 3;
			u64 wantedBytes[kMaxMipBias + 1]{}; // VRAM the textures in recent use need at each bias

			const bool teleportTrim = (m_teleportCleanupUntilFrame > 0 && curFrame <= m_teleportCleanupUntilFrame &&
				m_dxgiBudgetBytes > 0 && m_dxgiUsageBytes > (m_dxgiBudgetBytes * 75ull) / 100ull);
			const bool overBudget = (m_totalHiBytes + m_totalTailBytes) > m_effectivePoolBudgetBytes || m_vramEmergency || m_starved;
			m_starved = false;
			const bool softTrim = (m_totalHiBytes + m_totalTailBytes) > ((m_effectivePoolBudgetBytes * 85ull) / 100ull) || teleportTrim;
			const bool checkDemo = overBudget || softTrim;
			const u32 minStaleFrames = m_vramEmergency ? 45u : (teleportTrim ? 8u : (overBudget ? 120u : 1800u));
			const u32 minPromoAge = teleportTrim ? 12u : 90u;

			SStreamEntry* const* const entriesData = m_entryList.data();
			const size_t entriesCount = m_entryList.size();
			for (size_t i = 0; i < entriesCount; ++i)
			{
				SStreamEntry* e = entriesData[i];
				if (!e || !e->alive || !e->tex || !e->tex->IsLoaded()) // a loader thread may still be filling the CTexture
					continue;

				const u32 usedFrame = e->tex->dwLastUsedFrame;
				if (usedFrame > e->lastUsedFrame)
					e->lastUsedFrame = usedFrame;

				const u32 age = (curFrame >= e->lastUsedFrame) ? (curFrame - e->lastUsedFrame) : 0u;
				UpdateNeed(*e, curFrame);
				const int needMip = NeedMip(*e);

				if (e->pinned || (e->lastUsedFrame > 0 && age <= 600u))
				{
					for (u32 b = 0; b <= kMaxMipBias; ++b)
						if (const u32 mip = TargetMipFromNeed(*e, needMip, b); mip < e->tailMip)
							wantedBytes[b] += MipBytes(*e, mip);
				}
				const u32 targetMip = TargetMipFromNeed(*e, needMip, m_mipBias);

				// Promotion candidate: recently bound (or pinned) and currently below desired resolution
				if (!e->inFlight && e->currentMip > targetMip && (e->pinned || (e->lastUsedFrame > 0 && age <= 24u)))
				{
					const int score = e->priorityBoost + (24 - int(std::min(age, 24u))) * 32 + int(e->currentMip - targetMip) * 16;
					promoCandidates.push_back({ e, score, age, targetMip });
				}

				// Demotion candidate: currently promoted, not pinned, and stale
				if (checkDemo && !e->inFlight && !e->pinned && e->hiTex && e->currentMip < e->tailMip)
				{
					if (age >= minStaleFrames && (curFrame >= e->lastPromotedFrame) && (curFrame - e->lastPromotedFrame) >= minPromoAge)
					{
						demoCandidates.push_back({ e, 0, age, e->tailMip });
					}
					// Still in use but sharper than what it needs or what fits now
					else if (const u32 dropMip = AlignedMip(*e, std::min(targetMip, e->tailMip - 1)); e->currentMip < dropMip && !e->ramping)
						dropCandidates.push_back({ e, int((e->hiBytes - MipBytes(*e, dropMip)) >> 10), age, dropMip });
				}
			}

			// Smallest bias that fits every texture in recent use, the gap between the limits stops it flipping back and forth
			while (m_mipBias < kMaxMipBias && m_totalTailBytes + wantedBytes[m_mipBias] > (m_effectivePoolBudgetBytes * 95ull) / 100ull)
				++m_mipBias;
			while (m_mipBias > 0 && m_totalTailBytes + wantedBytes[m_mipBias - 1] < (m_effectivePoolBudgetBytes * 80ull) / 100ull)
				--m_mipBias;

			// 3. Instant zero-IO LRU demotion back to resident mip tail under VRAM pressure
			if (!demoCandidates.empty())
			{
				std::sort(demoCandidates.begin(), demoCandidates.end(), [](const SCandidate& a, const SCandidate& b)
				{
					return a.age > b.age; // Oldest unused first
				});

				u32 demotedThisFrame = 0;
				const u32 maxDemotesPerFrame = m_vramEmergency ? 32u : (teleportTrim ? 24u : 8u);
				const u64 targetPoolBytes = (m_effectivePoolBudgetBytes * 85ull) / 100ull;

				for (const auto& c : demoCandidates)
				{
					if (demotedThisFrame >= maxDemotesPerFrame)
						break;
					if (!m_vramEmergency && !teleportTrim && (m_totalHiBytes + m_totalTailBytes) <= targetPoolBytes)
						break;

					SStreamEntry* e = c.entry;
					if (!e->tex || !e->tex->IsLoaded() || !e->tailTex || !e->tailSrv)
						continue;

					m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
					if (e->hiSrv) { m_deferredRelease.push_back(e->hiSrv); e->hiSrv = nullptr; }
					if (e->hiTex) { m_deferredRelease.push_back(e->hiTex); e->hiTex = nullptr; }
					e->hiBytes = 0;
					e->currentMip = e->tailMip;
					e->currentMinLod = 0.0f;

					e->tailTex->AddRef();
					e->tailSrv->AddRef();
					e->tex->SwapStreamedSurface(e->tailTex, e->tailSrv, e->tailBytes);

					++m_totalDemotions;
					++demotedThisFrame;
					++actualSwaps;
				}
			}

			// 3b. Nothing stale left to free, take the top mips off the textures in use only when over budget
			if (overBudget && demoCandidates.empty() && !dropCandidates.empty())
			{
				constexpr size_t kMaxDropsPerFrame = 2;
				const size_t drops = std::min(kMaxDropsPerFrame, dropCandidates.size());
				std::partial_sort(dropCandidates.begin(), dropCandidates.begin() + drops, dropCandidates.end(),
					[](const SCandidate& a, const SCandidate& b) { return a.score > b.score; });
				for (size_t i = 0; i < drops; ++i)
				{
					if (DropTopMips(ctx, *dropCandidates[i].entry, dropCandidates[i].targetMip))
					{
						++m_totalDemotions;
						++actualSwaps;
					}
				}
			}

			// 4. Enqueue highest-priority promotions for background IO worker
			constexpr u32 kMaxInFlight = 32;
			const u64 maxInFlightBytes = std::max<u64>(uploadBudgetBytes * 4ull, 64ull * 1024ull * 1024ull);
			if (!promoCandidates.empty())
			{
				// a few more than fit, some can be skipped below
				const size_t considered = std::min<size_t>(kMaxInFlight * 2, promoCandidates.size());
				std::partial_sort(promoCandidates.begin(), promoCandidates.begin() + considered, promoCandidates.end(),
					[](const SCandidate& a, const SCandidate& b) { return a.score > b.score; });

				bool pushedAny = false;
				{
					std::lock_guard<std::mutex> qlock(m_queueMutex);
					for (size_t i = 0; i < considered && m_inFlightCount < kMaxInFlight && m_inFlightBytes < maxInFlightBytes; ++i)
					{
						SStreamEntry* e = promoCandidates[i].entry;
						u32 targetMip = promoCandidates[i].targetMip;

						// Does not fit: weapons, actors and pinned textures go ahead anyway, the rest get a
						// small sharper version so that nothing in view is left at the tail
						const bool fits = !m_vramEmergency &&
							(m_totalHiBytes + m_totalTailBytes + m_inFlightBytes + MipBytes(*e, targetMip)) <= m_effectivePoolBudgetBytes + e->hiBytes;
						m_starved |= !fits;
						if (!fits && !e->pinned && e->priorityBoost < 4000)
							targetMip = std::max(targetMip, TargetMip(*e, 16u));
						if (targetMip >= e->currentMip)
							continue;

						SPromoteRequest req{};
						req.tex = e->tex;
						req.generation = e->generation;
						req.resolvedPath = e->resolvedPath;
						req.dds = e->dds;
						req.targetMip = targetMip;
						req.bytes = MipBytes(*e, targetMip);

						e->inFlight = true;
						++m_inFlightCount;
						m_inFlightBytes += req.bytes;
						m_pendingJobs.push_back(std::move(req));
						pushedAny = true;
					}
				}
				if (pushedAny)
					m_queueCv.notify_all();
			}
		}
	}

	// Clear DX11 SRV state cache if any CTexture SRV pointer changed this frame
	if (actualSwaps > 0)
		SRVSManager.ResetDeviceState();

	if (ps_r4_tex_stream_stats && (curFrame - m_lastStatsLogFrame) >= 300u)
	{
		m_lastStatsLogFrame = curFrame;
		DumpStats();
	}
}

void CTextureStreamer::DumpStats()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	u32 promotedCount = 0;
	u32 tailOnlyCount = 0;
	u32 fullNeedCount = 0;
	u64 fullEquivalentBytes = 0;

	for (const auto& kv : m_entries)
	{
		const SStreamEntry* e = kv.second;
		if (!e || !e->alive)
			continue;
		if (e->currentMip < e->tailMip)
			++promotedCount;
		else
			++tailOnlyCount;
		if (NeedMip(*e) <= int(e->minAllowedMip))
			++fullNeedCount;

		const u64 minStart = e->dds.mips[e->minAllowedMip].fileOffset;
		const u64 end = e->dds.mips[e->dds.mipCount - 1].fileOffset + e->dds.mips[e->dds.mipCount - 1].slicePitch;
		if (end > minStart)
			fullEquivalentBytes += (end - minStart);
	}

	const double tailMB = double(m_totalTailBytes) / (1024.0 * 1024.0);
	const double hiMB = double(m_totalHiBytes) / (1024.0 * 1024.0);
	const double fullMB = double(fullEquivalentBytes) / (1024.0 * 1024.0);
	const double savedMB = (fullMB > (tailMB + hiMB)) ? (fullMB - (tailMB + hiMB)) : 0.0;
	const double budgetMB = double(m_effectivePoolBudgetBytes) / (1024.0 * 1024.0);
	const double dxgiUseMB = double(m_dxgiUsageBytes) / (1024.0 * 1024.0);
	const double dxgiBudMB = double(m_dxgiBudgetBytes) / (1024.0 * 1024.0);

	Msg("* [TexStream] tracked=%u (sharp=%u, tail=%u, need full size=%u) | resident=%.1f MB (tail=%.1f + hi=%.1f) / budget=%.0f MB | saved=%.1f MB | DXGI=%.0f/%.0f MB | promos=%u demos=%u | mip bias=%u",
		(u32)m_entries.size(), promotedCount, tailOnlyCount, fullNeedCount,
		tailMB + hiMB, tailMB, hiMB, budgetMB, savedMB,
		dxgiUseMB, dxgiBudMB, m_totalPromotions, m_totalDemotions, m_mipBias);
}

#endif // USE_DX11
