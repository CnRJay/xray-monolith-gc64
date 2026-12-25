#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_texture_streamer.h"
#include "r5_console.h"
#include "../xrRenderPC_R4/r4_texture_compressor.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_directstorage.h"
#include "../xrRender/SH_Texture.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrCore/profiler.h"

#include <algorithm>
#include <cstring>
#include <memory>

void fix_texture_name(LPSTR fn);

namespace
{
	constexpr u32 kDdsMagic = 0x20534444u; // "DDS "
	constexpr u32 kDdpfFourCC = 0x00000004u;
	constexpr u32 kDdpfRgb = 0x00000040u;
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
} // namespace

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

CTextureStreamerDX12& CTextureStreamerDX12::Instance()
{
	static CTextureStreamerDX12 s_instance;
	return s_instance;
}

CTextureStreamerDX12::~CTextureStreamerDX12()
{
	DrainAndShutdown();
}

void CTextureStreamerDX12::EnsureWorkerStarted()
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

void CTextureStreamerDX12::DrainAndShutdown()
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

	auto& dev = xrDX12::CDx12Device::Instance();
	xrDX12::CDx12DirectStorage::Instance().FlushAll();
	if (dev.IsCreated())
		dev.FlushAllQueues();

	{
		std::lock_guard<std::mutex> qlock(m_queueMutex);
		for (auto& st : m_stagedJobs)
		{
			st.stagingAlloc.Reset();
			st.dstAlloc.Reset();
			st.dsFile.Reset();
		}
		m_stagedJobs.clear();
		for (auto& batch : m_inFlightCopies)
		{
			for (auto& item : batch.items)
			{
				item.stagingAlloc.Reset();
				item.dstAlloc.Reset();
			}
		}
		m_inFlightCopies.clear();
		for (auto& batch : m_inFlightDs)
		{
			for (auto& item : batch.items)
			{
				item.dstAlloc.Reset();
				item.dsFile.Reset();
			}
		}
		m_inFlightDs.clear();
		m_pendingJobs.clear();
		m_inFlightCount = 0;
		m_inFlightBytes = 0;
	}

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (auto& kv : m_entries)
		{
			SStreamEntry* e = kv.second;
			if (!e) continue;
			if (e->tailTex) e->tailTex->SetStreamedOverride(nullptr);
			e->hiTex.reset();
			e->tailTex.reset();
			xr_delete(e);
		}
		m_entries.clear();
		m_entryList.clear();
		m_totalTailBytes = 0;
		m_totalHiBytes = 0;
		m_srvVersion.fetch_add(1, std::memory_order_release);
	}
}

bool CTextureStreamerDX12::IsStreamableName(LPCSTR lowerName, int& outPriorityBoost)
{
	outPriorityBoost = 0;
	if (!lowerName || !lowerName[0])
		return false;

	if (strncmp(lowerName, "ui\\", 3) == 0 || strncmp(lowerName, "ui/", 3) == 0 ||
		strncmp(lowerName, "intro\\", 6) == 0 || strncmp(lowerName, "intro/", 6) == 0 ||
		strncmp(lowerName, "sky\\", 4) == 0 || strncmp(lowerName, "sky/", 4) == 0 ||
		strncmp(lowerName, "fx\\", 3) == 0 || strncmp(lowerName, "fx/", 3) == 0 ||
		strncmp(lowerName, "pfx\\", 4) == 0 || strncmp(lowerName, "pfx/", 4) == 0 ||
		strncmp(lowerName, "ed\\", 3) == 0 || strncmp(lowerName, "ed/", 3) == 0 ||
		strncmp(lowerName, "glow\\", 5) == 0 || strncmp(lowerName, "glow/", 5) == 0 ||
		strncmp(lowerName, "water\\", 6) == 0 || strncmp(lowerName, "water/", 6) == 0 ||
		strncmp(lowerName, "map\\", 4) == 0 || strncmp(lowerName, "map/", 4) == 0 ||
		strncmp(lowerName, "terrain\\", 8) == 0 || strncmp(lowerName, "terrain/", 8) == 0 ||
		strncmp(lowerName, "grnd\\", 5) == 0 || strncmp(lowerName, "grnd/", 5) == 0 ||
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
	else if (strncmp(lowerName, "crete\\", 6) == 0 || strncmp(lowerName, "crete/", 6) == 0 ||
		strncmp(lowerName, "brk\\", 4) == 0 || strncmp(lowerName, "brk/", 4) == 0 ||
		strncmp(lowerName, "ston\\", 5) == 0 || strncmp(lowerName, "ston/", 5) == 0 ||
		strncmp(lowerName, "wood\\", 5) == 0 || strncmp(lowerName, "wood/", 5) == 0 ||
		strncmp(lowerName, "mtl\\", 4) == 0 || strncmp(lowerName, "mtl/", 4) == 0 ||
		strncmp(lowerName, "wall\\", 5) == 0 || strncmp(lowerName, "wall/", 5) == 0)
	{
		outPriorityBoost = 2000;
	}

	return true;
}

bool CTextureStreamerDX12::ResolveDdsPath(LPCSTR rawName, string_path& outResolved)
{
	if (!rawName || !rawName[0])
		return false;

	string_path fname;
	xr_strcpy(fname, rawName);
	fix_texture_name(fname);

	if (strstr(fname, "_bump"))
	{
		if (!FS.exist(outResolved, "$game_textures$", fname, ".dds"))
			return false;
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

bool CTextureStreamerDX12::ParseDdsHeader(SDdsSource& src, SDdsInfo& outInfo)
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
		if (dxt10.resourceDimension != 3u /* TEXTURE2D */ || dxt10.arraySize != 1 || (dxt10.miscFlag & 0x4u /* TEXTURECUBE */))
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
		info.mips[m] = { mw, mh, rowPitch, slicePitch, cursor };
		cursor += slicePitch;
	}
	if (cursor > fileSize)
		return false;

	outInfo = info;
	return true;
}

bool CTextureStreamerDX12::ReadAndStageMipSlice(SDdsSource& src, const SDdsInfo& info, u32 firstMip, SStagedPromotion& outStaged)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Device* d3d = dev.GetDevice();
	if (!d3d || firstMip >= info.mipCount)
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

	D3D12_RESOURCE_DESC texDesc{};
	texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	texDesc.Width = info.mips[firstMip].width;
	texDesc.Height = info.mips[firstMip].height;
	texDesc.DepthOrArraySize = 1;
	texDesc.MipLevels = static_cast<UINT16>(subMipCount);
	texDesc.Format = info.format;
	texDesc.SampleDesc.Count = 1;
	texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	// Create destination resource in COMMON state (required for Copy Queue implicit promotion/decay)
	if (!xrDX12::CDx12Allocator::Instance().CreateResource(
		texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, outStaged.dstAlloc, L"xrDX12_StreamedTex"))
	{
		return false;
	}

	UINT numRows[16]{};
	UINT64 rowSizeBytes[16]{};
	UINT64 stagingTotalBytes = 0;
	d3d->GetCopyableFootprints(&texDesc, 0, subMipCount, 0, outStaged.footprints, numRows, rowSizeBytes, &stagingTotalBytes);

	void* mapped = nullptr;
	if (!xrDX12::CDx12Allocator::Instance().CreateStagingBuffer(stagingTotalBytes, outStaged.stagingAlloc, &mapped) || !mapped)
	{
		outStaged.dstAlloc.Reset();
		return false;
	}

	uint8_t* dstBase = static_cast<uint8_t*>(mapped);
	for (u32 i = 0; i < subMipCount; ++i)
	{
		const SMipLayout& ml = info.mips[firstMip + i];
		const uint8_t* mipData = rawData.get() + (ml.fileOffset - sliceStart);
		uint8_t* dst = dstBase + outStaged.footprints[i].Offset;
		const size_t copyRow = static_cast<size_t>(std::min<UINT64>(ml.rowPitch, rowSizeBytes[i]));
		for (UINT y = 0; y < numRows[i]; ++y)
			memcpy(dst + size_t(y) * outStaged.footprints[i].Footprint.RowPitch, mipData + size_t(y) * ml.rowPitch, copyRow);
	}
	outStaged.stagingAlloc.resource->Unmap(0, nullptr);

	outStaged.width = info.mips[firstMip].width;
	outStaged.height = info.mips[firstMip].height;
	outStaged.subMipCount = subMipCount;
	outStaged.format = info.format;
	outStaged.bytes = totalBytes;
	outStaged.ok = true;
	return true;
}

bool CTextureStreamerDX12::PrepareDirectStorageMipSlice(LPCSTR resolvedPath, SDdsSource& src, const SDdsInfo& info, u32 firstMip, SStagedPromotion& outStaged)
{
	auto& ds = xrDX12::CDx12DirectStorage::Instance();
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Device* d3d = dev.GetDevice();
	if (!d3d || !ds.IsAvailable() || firstMip >= info.mipCount)
		return false;

	const u32 subMipCount = info.mipCount - firstMip;
	const u64 sliceStart = info.mips[firstMip].fileOffset;
	const u64 sliceEnd = info.mips[info.mipCount - 1].fileOffset + info.mips[info.mipCount - 1].slicePitch;
	if (sliceEnd <= sliceStart || sliceEnd > info.fileSize)
		return false;
	const u64 totalBytes64 = sliceEnd - sliceStart;
	if (totalBytes64 > 60ull * 1024ull * 1024ull) // stay within 64 MB DirectStorage staging buffer
		return false;

	D3D12_RESOURCE_DESC texDesc{};
	texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	texDesc.Width = info.mips[firstMip].width;
	texDesc.Height = info.mips[firstMip].height;
	texDesc.DepthOrArraySize = 1;
	texDesc.MipLevels = static_cast<UINT16>(subMipCount);
	texDesc.Format = info.format;
	texDesc.SampleDesc.Count = 1;
	texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	UINT numRows[16]{};
	UINT64 rowSizeBytes[16]{};
	UINT64 stagingTotalBytes = 0;
	d3d->GetCopyableFootprints(&texDesc, 0, subMipCount, 0, outStaged.footprints, numRows, rowSizeBytes, &stagingTotalBytes);

	// DirectStorage requires destination texture to be in D3D12_RESOURCE_STATE_COMMON
	if (!xrDX12::CDx12Allocator::Instance().CreateResource(
		texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, outStaged.dstAlloc, L"xrDX12_DS_StreamedTex"))
	{
		return false;
	}

	bool isBC = false;
	u32 bpb = 0;
	GetFormatMetrics(info.format, isBC, bpb);

	Microsoft::WRL::ComPtr<IDStorageFile> dsFile;
	const bool canUseFileQueue = !src.packed && ds.OpenFile(resolvedPath, dsFile);

	outStaged.dsFileMips.clear();
	outStaged.dsMemMips.clear();
	outStaged.dsMemBuffer.clear();

	// Classify each mip: mips whose DDS rowPitch matches D3D12's 256-byte aligned RowPitch
	// can be streamed DIRECTLY from NVMe -> GPU VRAM via DirectStorage File Queue (zero CPU read/copy!).
	u32 firstMemMip = subMipCount;
	for (u32 i = 0; i < subMipCount; ++i)
	{
		const SMipLayout& ml = info.mips[firstMip + i];
		const UINT fpRowPitch = outStaged.footprints[i].Footprint.RowPitch;
		const u32 fpMipBytes = fpRowPitch * numRows[i];
		const u32 regW = isBC ? std::max(4u, (ml.width + 3u) & ~3u) : ml.width;
		const u32 regH = isBC ? std::max(4u, (ml.height + 3u) & ~3u) : ml.height;

		if (canUseFileQueue && ml.rowPitch == fpRowPitch && ml.slicePitch == fpMipBytes &&
			(!isBC || (ml.width >= 4u && ml.height >= 4u)))
		{
			SDsFileMipReq fr{};
			fr.subresource = i;
			fr.fileOffset = ml.fileOffset;
			fr.byteSize = ml.slicePitch;
			fr.width = regW;
			fr.height = regH;
			outStaged.dsFileMips.push_back(fr);
		}
		else
		{
			if (firstMemMip == subMipCount)
				firstMemMip = i;
		}
	}

	// Read only the tiny unaligned tail mips (or full archive slice for .db* files) into a 256-byte row-aligned memory buffer
	if (firstMemMip < subMipCount)
	{
		const u64 memSliceStart = info.mips[firstMip + firstMemMip].fileOffset;
		const u64 memSliceEnd = sliceEnd;
		const u32 rawMemBytes = u32(memSliceEnd - memSliceStart);
		const std::unique_ptr<u8[]> rawTail(new u8[rawMemBytes]);
		if (!src.Read(memSliceStart, rawMemBytes, rawTail.get()))
		{
			outStaged.dstAlloc.Reset();
			return false;
		}

		// Compute total footprint-aligned memory buffer size for non-file mips
		u32 totalMemBuf = 0;
		for (u32 i = 0; i < subMipCount; ++i)
		{
			// Skip mips already scheduled on File Queue
			bool onFileQ = false;
			for (const auto& fr : outStaged.dsFileMips)
				if (fr.subresource == i) { onFileQ = true; break; }
			if (onFileQ) continue;

			const UINT fpRowPitch = outStaged.footprints[i].Footprint.RowPitch;
			// Exact GetCopyableFootprints subresource size: last row is NOT padded to RowPitch
			const u32 mipBytes = (numRows[i] > 0)
				? ((numRows[i] - 1u) * fpRowPitch + u32(rowSizeBytes[i]))
				: 0u;
			const u32 paddedBytes = (mipBytes + 255u) & ~255u;
			totalMemBuf += paddedBytes;
		}

		outStaged.dsMemBuffer.assign(totalMemBuf, 0u);
		u32 cursor = 0;
		for (u32 i = 0; i < subMipCount; ++i)
		{
			bool onFileQ = false;
			for (const auto& fr : outStaged.dsFileMips)
				if (fr.subresource == i) { onFileQ = true; break; }
			if (onFileQ) continue;

			const SMipLayout& ml = info.mips[firstMip + i];
			const UINT fpRowPitch = outStaged.footprints[i].Footprint.RowPitch;
			const u32 mipBytes = (numRows[i] > 0)
				? ((numRows[i] - 1u) * fpRowPitch + u32(rowSizeBytes[i]))
				: 0u;
			if (cursor + mipBytes > outStaged.dsMemBuffer.size())
				outStaged.dsMemBuffer.resize(cursor + mipBytes, 0u);

			const u8* mipData = rawTail.get() + (ml.fileOffset - memSliceStart);
			u8* dst = outStaged.dsMemBuffer.data() + cursor;
			const size_t copyRow = static_cast<size_t>(std::min<UINT64>(ml.rowPitch, rowSizeBytes[i]));
			for (UINT y = 0; y < numRows[i]; ++y)
				std::memcpy(dst + size_t(y) * fpRowPitch, mipData + size_t(y) * ml.rowPitch, copyRow);

			const u32 regW = isBC ? std::max(4u, (ml.width + 3u) & ~3u) : ml.width;
			const u32 regH = isBC ? std::max(4u, (ml.height + 3u) & ~3u) : ml.height;

			SDsMemMipReq mr{};
			mr.subresource = i;
			mr.memOffset = cursor;
			mr.byteSize = mipBytes;
			mr.width = regW;
			mr.height = regH;
			outStaged.dsMemMips.push_back(mr);
			cursor += (mipBytes + 255u) & ~255u;
		}
	}

	outStaged.dsFile = std::move(dsFile);
	outStaged.useDirectStorage = true;
	outStaged.width = info.mips[firstMip].width;
	outStaged.height = info.mips[firstMip].height;
	outStaged.subMipCount = subMipCount;
	outStaged.format = info.format;
	outStaged.bytes = u32(totalBytes64);
	outStaged.ok = true;
	return true;
}

// VRAM bytes of a texture that holds firstMip and everything below it
u32 CTextureStreamerDX12::MipBytes(const SStreamEntry& e, u32 firstMip)
{
	const SMipLayout& last = e.dds.mips[e.dds.mipCount - 1];
	return u32(last.fileOffset + last.slicePitch - e.dds.mips[firstMip].fileOffset);
}

// Sharpens at once, blurs only when nothing needed the sharper mips for 10 s at 60 fps
void CTextureStreamerDX12::UpdateNeed(SStreamEntry& e, u32 curFrame)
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
u32 CTextureStreamerDX12::AlignedMip(const SStreamEntry& e, u32 mip)
{
	while (mip > e.minAllowedMip && ((e.dds.mips[mip].width | e.dds.mips[mip].height) & 3u))
		--mip;
	return mip;
}

// The mip that is sharp enough for the size on screen, with one to spare. One above the top mip means
// that there is nothing to spare, so the first step of m_mipBias never shows on a measured texture.
int CTextureStreamerDX12::NeedMip(const SStreamEntry& e)
{
	if (e.pinned || e.need == 0xffff)
		return int(e.minAllowedMip);
	const float mip = e.log2MinDim - float(e.need) / 1024.f;
	return clampr(int(floorf(mip)), int(e.minAllowedMip) - 1, int(e.tailMip));
}

u32 CTextureStreamerDX12::TargetMipFromNeed(const SStreamEntry& e, int needMip, u32 bias)
{
	if (e.pinned)
		return e.minAllowedMip;
	if (e.priorityBoost >= 4000 && bias > 0) // weapons, hands and actors stay one step sharper
		--bias;
	return AlignedMip(e, u32(clampr(needMip + int(bias), int(e.minAllowedMip), std::max(int(e.floorMip), needMip))));
}

// The mip this texture should be at when every texture gives up `bias` top mips
u32 CTextureStreamerDX12::TargetMip(const SStreamEntry& e, u32 bias)
{
	return TargetMipFromNeed(e, NeedMip(e), bias);
}

// Frees the top mips of a promoted texture by copying the rest on the GPU, no disk read
bool CTextureStreamerDX12::DropTopMips(SStreamEntry& e, u32 newMip)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	const SMipLayout& top = e.dds.mips[newMip];
	const u32 drop = newMip - e.currentMip;

	D3D12_RESOURCE_DESC desc = e.hiTex->GetResource()->GetDesc();
	desc.Width = top.width;
	desc.Height = top.height;
	desc.MipLevels = static_cast<UINT16>(desc.MipLevels - drop);

	xrDX12::SGpuAllocation alloc;
	auto tex = std::make_shared<xrDX12::CDx12Texture>();
	if (!xrDX12::CDx12Allocator::Instance().CreateResource(
			desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, alloc, L"xrDX12_StreamedTex") ||
		!tex->InitFromUploadedResource(alloc, top.width, top.height, desc.MipLevels, desc.Format))
		return false;

	bool inlineOnFrame = false;
	ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
	if (!cmd)
		return false;
	// Streamed textures rest in COMMON, so the source needs no barrier and the copy goes back to it
	dev.QueueTransition(cmd, tex->GetResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
	dev.FlushBarriers(cmd);
	for (u32 m = 0; m < desc.MipLevels; ++m)
	{
		D3D12_TEXTURE_COPY_LOCATION dst{ tex->GetResource(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
		D3D12_TEXTURE_COPY_LOCATION src{ e.hiTex->GetResource(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
		dst.SubresourceIndex = m;
		src.SubresourceIndex = m + drop;
		cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
	}
	dev.QueueTransition(cmd, tex->GetResource(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
	dev.FlushBarriers(cmd);
	xrDX12::SGpuAllocation noStaging;
	dev.EndUploadCommands(inlineOnFrame, noStaging, 0);

	m_totalHiBytes -= std::min<u64>(m_totalHiBytes, e.hiBytes);
	e.hiTex = std::move(tex); // the old one is released once the GPU is done with it
	e.hiBytes = MipBytes(e, newMip);
	e.currentMip = newMip;
	m_totalHiBytes += e.hiBytes;
	e.tailTex->SetStreamedOverride(e.hiTex);
	e.tex->flags.MemoryUsage = static_cast<u32>(std::min<u64>(e.hiBytes, (1ull << 27) - 1ull));
	return true;
}

bool CTextureStreamerDX12::TryLoadTexture(CTexture* tex, LPCSTR rawName, std::shared_ptr<xrDX12::CDx12Texture>& outTex, u32& outMemBytes)
{
	outTex.reset();
	outMemBytes = 0;
	if (!ps_r4_tex_stream || !tex || !rawName || !rawName[0] || tex->bNoEvict || tex->flags.bUser)
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated())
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

	const u32 minAllowedMip = u32(clampr(psTextureLOD, 0, int(info.mipCount) - 1));
	const u32 targetTailRes = u32(clampr(ps_r4_tex_stream_tail_res, 64, 256));
	u32 tailMip = minAllowedMip;
	while (tailMip + 1 < info.mipCount &&
		std::max(info.mips[tailMip].width, info.mips[tailMip].height) > targetTailRes)
	{
		++tailMip;
	}

	if (tailMip <= minAllowedMip)
		return false;

	// Upload tiny resident mip-tail synchronously on load (typically 8-24 KB -> instantaneous)
	SStagedPromotion tailStaged{};
	if (!ReadAndStageMipSlice(src, info, tailMip, tailStaged))
		return false;

	bool inlineOnFrame = false;
	ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
	if (!cmd)
	{
		tailStaged.stagingAlloc.Reset();
		tailStaged.dstAlloc.Reset();
		return false;
	}

	dev.QueueTransition(cmd, tailStaged.dstAlloc.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
	dev.FlushBarriers(cmd);
	for (u32 m = 0; m < tailStaged.subMipCount; ++m)
	{
		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = tailStaged.dstAlloc.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = m;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = tailStaged.stagingAlloc.resource;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		srcLoc.PlacedFootprint = tailStaged.footprints[m];

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
	}
	dev.TransitionTexture(cmd, tailStaged.dstAlloc.resource, xrDX12::EResourceState::CopyDst, xrDX12::EResourceState::ShaderResourceAll);
	dev.FlushBarriers(cmd);
	dev.EndUploadCommands(inlineOnFrame, tailStaged.stagingAlloc, tailStaged.bytes);

	auto tailTex = std::make_shared<xrDX12::CDx12Texture>();
	if (!tailTex->InitFromUploadedResource(tailStaged.dstAlloc, tailStaged.width, tailStaged.height, tailStaged.subMipCount, tailStaged.format))
	{
		tailStaged.dstAlloc.Reset();
		return false;
	}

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
	entry->tailBytes = tailStaged.bytes;
	entry->hiBytes = 0;
	entry->tailTex = tailTex;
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
			if (old->tailTex) old->tailTex->SetStreamedOverride(nullptr);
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
			xr_delete(old);
			m_srvVersion.fetch_add(1, std::memory_order_release);
		}
		else
		{
			entry->generation = m_nextGeneration++;
			entry->listIdx = static_cast<u32>(m_entryList.size());
			m_entryList.push_back(entry);
			m_entries[tex] = entry;
		}
		m_totalTailBytes += entry->tailBytes;
	}

	outTex = tailTex;
	outMemBytes = entry->tailBytes;
	return true;
}

void CTextureStreamerDX12::UnregisterTexture(CTexture* tex)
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
		m_totalTailBytes = (m_totalTailBytes >= e->tailBytes) ? (m_totalTailBytes - e->tailBytes) : 0;
		m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
		e->alive = false;
		if (e->tailTex) e->tailTex->SetStreamedOverride(nullptr);
		e->hiTex.reset();
		e->tailTex.reset();
		xr_delete(e);
		m_srvVersion.fetch_add(1, std::memory_order_release);
	}
}

void CTextureStreamerDX12::WorkerLoop()
{
	thread_name("X-Ray DX12 Texture Streamer IO");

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

		SStagedPromotion staged{};
		staged.tex = req.tex;
		staged.generation = req.generation;
		staged.targetMip = req.targetMip;
		staged.requestedBytes = req.bytes;

		bool stillAlive = false;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_entries.find(req.tex);
			stillAlive = (it != m_entries.end() && it->second && it->second->alive && it->second->generation == req.generation);
		}

		if (stillAlive)
		{
			SDdsSource src(req.resolvedPath.c_str());
			const bool tryDS = !req.forceCopyQueue && (ps_r5_directstorage != 0) && xrDX12::CDx12DirectStorage::Instance().IsAvailable();
			if (!tryDS || !PrepareDirectStorageMipSlice(req.resolvedPath.c_str(), src, req.dds, req.targetMip, staged))
				ReadAndStageMipSlice(src, req.dds, req.targetMip, staged);
		}

		{
			std::lock_guard<std::mutex> qlock(m_queueMutex);
			m_stagedJobs.push_back(std::move(staged));
		}
	}
}

void CTextureStreamerDX12::NotifyCameraTeleport(u32 curFrame)
{
	m_teleportCleanupUntilFrame = curFrame + 90u;
	m_lastVramPollFrame = 0;
}

void CTextureStreamerDX12::PollDxgiVramBudget(u32 curFrame)
{
	const u32 pollCadence = (m_teleportCleanupUntilFrame > 0 && curFrame <= m_teleportCleanupUntilFrame) ? 8u : 30u;
	if (m_lastVramPollFrame != 0 && curFrame >= m_lastVramPollFrame && (curFrame - m_lastVramPollFrame) < pollCadence && m_dxgiBudgetBytes > 0)
		return;
	m_lastVramPollFrame = curFrame;

	xrDX12::CDx12Device::Instance().QueryVramPressure(m_dxgiUsageBytes, m_dxgiBudgetBytes);

	if (ps_r4_tex_stream_budget_mb > 0)
	{
		m_effectivePoolBudgetBytes = u64(ps_r4_tex_stream_budget_mb) * 1024ull * 1024ull;
	}
	else if (m_dxgiBudgetBytes > 0)
	{
		// Account for live non-streamed VRAM (RTs, DLSS/FSR, DXR BVHs, World GI, Froxels, shadow caches,
		// meshlets, grass buffers, and pinned textures) so 8 GB cards never spill into WDDM PCIe paging.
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

void CTextureStreamerDX12::Update(u32 curFrame)
{
	if (!ps_r4_tex_stream)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated() || !dev.IsFrameActive())
		return;

	PROF_EVENT("CTextureStreamerDX12::Update", PROF_CAT(Streaming));

	PollDxgiVramBudget(curFrame);

	// 1. Harvest completed Copy Queue DMA batches (zero CPU wait!) and atomically activate bindless SRVs
	const uint64_t completedCopyFence = dev.GetCompletedFence(xrDX12::EQueueType::Copy);
	u32 promotedThisFrame = 0;
	if (!m_inFlightCopies.empty())
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		size_t writeIdx = 0;
		for (size_t bi = 0; bi < m_inFlightCopies.size(); ++bi)
		{
			auto& batch = m_inFlightCopies[bi];
			if (batch.copyFence <= completedCopyFence)
			{
				for (auto& item : batch.items)
				{
					m_inFlightBytes -= std::min<u64>(m_inFlightBytes, item.requestedBytes);
					// Copy Queue DMA is finished — safe to free staging immediately
					item.stagingAlloc.Reset();

					auto it = m_entries.find(item.tex);
					if (it == m_entries.end() || !it->second || !it->second->alive || it->second->generation != item.generation)
					{
						item.dstAlloc.Reset();
						continue;
					}

					SStreamEntry* e = it->second;
					e->inFlight = false;

					if (!item.ok || !item.dstAlloc.IsValid())
					{
						item.dstAlloc.Reset();
						// this mip cannot be loaded, do not ask for it again
						e->minAllowedMip = std::min(item.targetMip + 1u, e->tailMip);
						continue;
					}

					auto newHiTex = std::make_shared<xrDX12::CDx12Texture>();
					if (!newHiTex->InitFromUploadedResource(item.dstAlloc, item.width, item.height, item.subMipCount, item.format))
					{
						item.dstAlloc.Reset();
						continue;
					}

					m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
					e->hiTex = std::move(newHiTex);
					e->hiBytes = item.bytes;
					e->currentMip = item.targetMip;
					e->lastPromotedFrame = curFrame;
					m_totalHiBytes += e->hiBytes;
					++m_totalPromotions;
					++promotedThisFrame;

					if (e->tailTex)
						e->tailTex->SetStreamedOverride(e->hiTex);
					if (e->tex)
						e->tex->flags.MemoryUsage = static_cast<u32>(std::min<u64>(e->hiBytes, (1ull << 27) - 1ull));
					m_srvVersion.fetch_add(1, std::memory_order_release);
				}
			}
			else
			{
				if (writeIdx != bi)
					m_inFlightCopies[writeIdx] = std::move(batch);
				++writeIdx;
			}
		}
		m_inFlightCopies.resize(writeIdx);
	}

	// 1b. Harvest completed DirectStorage batches (zero CPU wait!) and promote bindless SRVs
	auto& ds = xrDX12::CDx12DirectStorage::Instance();
	if (!m_inFlightDs.empty())
	{
		ds.PollErrors();
		const uint64_t compFile = ds.GetCompletedFileFence();
		const uint64_t compMem = ds.GetCompletedMemoryFence();
		std::lock_guard<std::mutex> lock(m_mutex);
		size_t writeIdx = 0;
		for (size_t bi = 0; bi < m_inFlightDs.size(); ++bi)
		{
			auto& batch = m_inFlightDs[bi];
			if (batch.fileFence <= compFile && batch.memFence <= compMem)
			{
				const bool fileOk = !batch.hasFileReqs || ds.DidFileBatchSucceed(batch.fileStatusSlot);
				const bool memOk = !batch.hasMemReqs || ds.DidMemoryBatchSucceed(batch.memStatusSlot);
				const bool batchOk = fileOk && memOk;
				if (!batchOk)
				{
					Msg("! [DX12 TexStream] DirectStorage batch failed (fileOk=%d memOk=%d); discarding %zu textures & falling back to Copy Queue.",
						int(fileOk), int(memOk), batch.items.size());
				}
				for (auto& item : batch.items)
				{
					m_inFlightBytes -= std::min<u64>(m_inFlightBytes, item.requestedBytes);
					item.dsFile.Reset();
					item.dsMemBuffer.clear();

					auto it = m_entries.find(item.tex);
					if (it == m_entries.end() || !it->second || !it->second->alive || it->second->generation != item.generation)
					{
						item.dstAlloc.Reset();
						continue;
					}

					SStreamEntry* e = it->second;
					e->inFlight = false;

					if (!batchOk)
					{
						// Never promote uninitialized VRAM after a DirectStorage queue failure; retry via Copy Queue
						item.dstAlloc.Reset();
						e->forceCopyQueue = true;
						continue;
					}

					if (!item.ok || !item.dstAlloc.IsValid())
					{
						item.dstAlloc.Reset();
						// this mip cannot be loaded, do not ask for it again
						e->minAllowedMip = std::min(item.targetMip + 1u, e->tailMip);
						continue;
					}

					auto newHiTex = std::make_shared<xrDX12::CDx12Texture>();
					if (!newHiTex->InitFromUploadedResource(item.dstAlloc, item.width, item.height, item.subMipCount, item.format))
					{
						item.dstAlloc.Reset();
						continue;
					}

					m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
					e->hiTex = std::move(newHiTex);
					e->hiBytes = item.bytes;
					e->currentMip = item.targetMip;
					e->lastPromotedFrame = curFrame;
					m_totalHiBytes += e->hiBytes;
					++m_totalPromotions;
					++promotedThisFrame;

					if (e->tailTex)
						e->tailTex->SetStreamedOverride(e->hiTex);
					if (e->tex)
						e->tex->flags.MemoryUsage = static_cast<u32>(std::min<u64>(e->hiBytes, (1ull << 27) - 1ull));
					m_srvVersion.fetch_add(1, std::memory_order_release);
				}
			}
			else
			{
				if (writeIdx != bi)
					m_inFlightDs[writeIdx] = std::move(batch);
				++writeIdx;
			}
		}
		m_inFlightDs.resize(writeIdx);
	}

	// the loading screen still covers the precache frames, sharpen as much as possible there
	const u64 uploadBudgetBytes = std::max<u64>(
		u64(clampr(ps_r4_tex_stream_upload_mb, 1, 64)) * 1024ull * 1024ull,
		32ull * 1024ull * 1024ull) * (Device.dwPrecacheFrame ? 8ull : 1ull);

	// 2. Submit staged promotions onto DirectStorage or dedicated Copy Queue (EQueueType::Copy)
	{
		std::vector<SStagedPromotion> toCopy;
		std::vector<SStagedPromotion> toDs;
		u64 batchBytes = 0;
		{
			std::lock_guard<std::mutex> qlock(m_queueMutex);
			while (!m_stagedJobs.empty())
			{
				auto& front = m_stagedJobs.front();
				if ((!toCopy.empty() || !toDs.empty()) && (batchBytes + front.bytes) > uploadBudgetBytes)
					break;
				if (m_inFlightCount > 0)
					--m_inFlightCount;
				batchBytes += front.bytes;
				if (front.useDirectStorage)
					toDs.push_back(std::move(front));
				else
					toCopy.push_back(std::move(front));
				m_stagedJobs.pop_front();
			}
		}

		// 2a. Submit DirectStorage NVMe/Memory DMA batch
		if (!toDs.empty() && ds.IsAvailable())
		{
			SInFlightDsBatch dsBatch{};
			dsBatch.items.reserve(toDs.size());
			bool hasFileReqs = false;
			bool hasMemReqs = false;
			for (auto& item : toDs)
			{
				if (item.ok && item.dstAlloc.IsValid())
				{
					ID3D12Resource* dstRes = item.dstAlloc.resource;
					if (item.dsFile)
					{
						for (const auto& fr : item.dsFileMips)
						{
							ds.EnqueueFileTextureRegion(item.dsFile.Get(), fr.fileOffset, fr.byteSize, dstRes, fr.subresource, fr.width, fr.height);
							hasFileReqs = true;
						}
					}
					if (!item.dsMemBuffer.empty())
					{
						for (const auto& mr : item.dsMemMips)
						{
							ds.EnqueueMemoryTextureRegion(item.dsMemBuffer.data() + mr.memOffset, mr.byteSize, dstRes, mr.subresource, mr.width, mr.height);
							hasMemReqs = true;
						}
					}
					++m_totalDsUploads;
					++m_totalCopyUploads;
				}
				dsBatch.items.push_back(std::move(item));
			}
			dsBatch.hasFileReqs = hasFileReqs;
			dsBatch.hasMemReqs = hasMemReqs;
			dsBatch.fileFence = hasFileReqs ? ds.SubmitFileQueue(&dsBatch.fileStatusSlot) : 0;
			dsBatch.memFence = hasMemReqs ? ds.SubmitMemoryQueue(&dsBatch.memStatusSlot) : 0;
			m_inFlightDs.push_back(std::move(dsBatch));
		}

		if (!toCopy.empty())
		{
			uint32_t copySlot = 0;
			ID3D12GraphicsCommandList* copyCmd = dev.BeginAsyncCopyBatch(copySlot);
			if (copyCmd)
			{
				SInFlightCopyBatch batch{};
				batch.items.reserve(toCopy.size());
				for (auto& item : toCopy)
				{
					if (item.ok && item.dstAlloc.IsValid() && item.stagingAlloc.IsValid())
					{
						// Destination resource starts in COMMON -> implicitly promoted to COPY_DEST on Copy Queue
						// and implicitly decayed back to COMMON when ExecuteCommandLists completes.
						for (u32 m = 0; m < item.subMipCount; ++m)
						{
							D3D12_TEXTURE_COPY_LOCATION dstLoc{};
							dstLoc.pResource = item.dstAlloc.resource;
							dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
							dstLoc.SubresourceIndex = m;

							D3D12_TEXTURE_COPY_LOCATION srcLoc{};
							srcLoc.pResource = item.stagingAlloc.resource;
							srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
							srcLoc.PlacedFootprint = item.footprints[m];

							copyCmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
						}
						++m_totalCopyUploads;
					}
					batch.items.push_back(std::move(item));
				}
				batch.copyFence = dev.EndAsyncCopyBatch(copySlot);
				m_inFlightCopies.push_back(std::move(batch));
			}
			else
			{
				// All 4 Copy Queue slots currently busy — push back to front for next frame (zero CPU wait!)
				std::lock_guard<std::mutex> qlock(m_queueMutex);
				for (auto it = toCopy.rbegin(); it != toCopy.rend(); ++it)
				{
					m_stagedJobs.push_front(std::move(*it));
					++m_inFlightCount;
				}
			}
		}
	}

	// 3. Periodic LRU scan for promotion & demotion candidates (1-frame cadence during active warm-up, 4-frame steady state)
	const bool doFullScan = m_vramEmergency || m_hasMorePromos || (curFrame < m_lastScanFrame) || ((curFrame - m_lastScanFrame) >= 4u);
	if (doFullScan || promotedThisFrame > 0)
	{
		m_lastScanFrame = curFrame;
		std::lock_guard<std::mutex> lock(m_mutex);

		struct SCandidate { SStreamEntry* entry; int score; u32 age; u32 targetMip; };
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

		for (SStreamEntry* e : m_entryList)
		{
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
			if (!e->inFlight && e->currentMip > targetMip && (e->pinned || (e->lastUsedFrame > 0 && age <= 24u)))
			{
				const int score = e->priorityBoost + (24 - int(std::min(age, 24u))) * 32 + int(e->currentMip - targetMip) * 16;
				promoCandidates.push_back({ e, score, age, targetMip });
			}

			if (checkDemo && !e->inFlight && !e->pinned && e->hiTex && e->currentMip < e->tailMip)
			{
				if (age >= minStaleFrames && (curFrame >= e->lastPromotedFrame) && (curFrame - e->lastPromotedFrame) >= minPromoAge)
					demoCandidates.push_back({ e, 0, age, e->tailMip });
				// Still in use but sharper than what fits now
				else if (e->currentMip < targetMip)
					dropCandidates.push_back({ e, int(e->hiBytes >> 10), age, targetMip });
			}
		}

		// Smallest bias that fits every texture in recent use, the gap between the limits stops it flipping back and forth
		while (m_mipBias < kMaxMipBias && m_totalTailBytes + wantedBytes[m_mipBias] > (m_effectivePoolBudgetBytes * 95ull) / 100ull)
			++m_mipBias;
		while (m_mipBias > 0 && m_totalTailBytes + wantedBytes[m_mipBias - 1] < (m_effectivePoolBudgetBytes * 80ull) / 100ull)
			--m_mipBias;

		// Instant zero-IO LRU demotion back to resident mip tail
		if (!demoCandidates.empty())
		{
			std::sort(demoCandidates.begin(), demoCandidates.end(),
				[](const SCandidate& a, const SCandidate& b) { return a.age > b.age; });

			u32 demoted = 0;
			const u32 maxDemotes = m_vramEmergency ? 32u : (teleportTrim ? 24u : 8u);
			const u64 targetPool = (m_effectivePoolBudgetBytes * 85ull) / 100ull;

			for (const auto& c : demoCandidates)
			{
				if (demoted >= maxDemotes) break;
				if (!m_vramEmergency && !teleportTrim && (m_totalHiBytes + m_totalTailBytes) <= targetPool) break;

				SStreamEntry* e = c.entry;
				m_totalHiBytes = (m_totalHiBytes >= e->hiBytes) ? (m_totalHiBytes - e->hiBytes) : 0;
				if (e->tailTex) e->tailTex->SetStreamedOverride(nullptr);
				e->hiTex.reset();
				e->hiBytes = 0;
				e->currentMip = e->tailMip;
				if (e->tex)
					e->tex->flags.MemoryUsage = static_cast<u32>(std::min<u64>(e->tailBytes, (1ull << 27) - 1ull));
				++m_totalDemotions;
				++demoted;
			}
			if (demoted > 0)
				m_srvVersion.fetch_add(1, std::memory_order_release);
		}

		// Nothing stale left to free, take the top mips off the biggest textures in use
		if (overBudget && demoCandidates.empty() && !dropCandidates.empty())
		{
			constexpr size_t kMaxDropsPerFrame = 2;
			const size_t drops = std::min(kMaxDropsPerFrame, dropCandidates.size());
			std::partial_sort(dropCandidates.begin(), dropCandidates.begin() + drops, dropCandidates.end(),
				[](const SCandidate& a, const SCandidate& b) { return a.score > b.score; });
			for (size_t i = 0; i < drops; ++i)
			{
				if (DropTopMips(*dropCandidates[i].entry, dropCandidates[i].targetMip))
					++m_totalDemotions;
			}
			m_srvVersion.fetch_add(1, std::memory_order_release);
		}

		// Enqueue highest-priority promotions for background IO + DirectStorage / Copy Queue DMA
		constexpr u32 kMaxInFlight = 32;
		const u64 maxInFlightBytes = std::max<u64>(uploadBudgetBytes * 4ull, 64ull * 1024ull * 1024ull);
		m_hasMorePromos = false;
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
					req.forceCopyQueue = e->forceCopyQueue;

					e->inFlight = true;
					++m_inFlightCount;
					m_inFlightBytes += req.bytes;
					m_pendingJobs.push_back(std::move(req));
					pushedAny = true;
				}
				m_hasMorePromos = m_inFlightCount >= kMaxInFlight || m_inFlightBytes >= maxInFlightBytes;
			}
			if (pushedAny)
				m_queueCv.notify_all();
		}
	}

	if (ps_r4_tex_stream_stats && (curFrame - m_lastStatsLogFrame) >= 300u)
	{
		m_lastStatsLogFrame = curFrame;
		DumpStats();
	}
}

void CTextureStreamerDX12::GetTelemetry(u32& outTracked, u32& outPromoted, u32& outCopyUploads, u64& outResidentBytes, u64& outSavedBytes)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	outTracked = u32(m_entries.size());
	outPromoted = 0;
	outCopyUploads = m_totalCopyUploads;
	outResidentBytes = m_totalTailBytes + m_totalHiBytes;
	u64 fullEquiv = 0;
	for (const auto& kv : m_entries)
	{
		const SStreamEntry* e = kv.second;
		if (!e || !e->alive) continue;
		if (e->currentMip < e->tailMip) ++outPromoted;
		const u64 minStart = e->dds.mips[e->minAllowedMip].fileOffset;
		const u64 end = e->dds.mips[e->dds.mipCount - 1].fileOffset + e->dds.mips[e->dds.mipCount - 1].slicePitch;
		if (end > minStart) fullEquiv += (end - minStart);
	}
	outSavedBytes = (fullEquiv > outResidentBytes) ? (fullEquiv - outResidentBytes) : 0;
}

void CTextureStreamerDX12::DumpStats()
{
	u32 tracked = 0, promoted = 0, copyUploads = 0;
	u64 residentBytes = 0, savedBytes = 0;
	GetTelemetry(tracked, promoted, copyUploads, residentBytes, savedBytes);

	bool dsAvail = false;
	uint32_t dsFileReqs = 0, dsMemReqs = 0;
	uint64_t dsFileBytes = 0, dsMemBytes = 0;
	xrDX12::CDx12DirectStorage::Instance().GetTelemetry(dsAvail, dsFileReqs, dsMemReqs, dsFileBytes, dsMemBytes);

	const double resMB = double(residentBytes) / (1024.0 * 1024.0);
	const double tailMB = double(m_totalTailBytes) / (1024.0 * 1024.0);
	const double hiMB = double(m_totalHiBytes) / (1024.0 * 1024.0);
	const double savedMB = double(savedBytes) / (1024.0 * 1024.0);
	const double budgetMB = double(m_effectivePoolBudgetBytes) / (1024.0 * 1024.0);
	const double dxgiUseMB = double(m_dxgiUsageBytes) / (1024.0 * 1024.0);
	const double dxgiBudMB = double(m_dxgiBudgetBytes) / (1024.0 * 1024.0);

	Msg("* [DX12 TexStream] tracked=%u (full=%u, tail=%u) | resident=%.1f MB (tail=%.1f + hi=%.1f) / budget=%.0f MB | saved=%.1f MB | DXGI=%.0f/%.0f MB | uploads=%u (DirectStorage=%s: %u file %.1fMB, %u mem %.1fMB) promos=%u demos=%u | mip bias=%u",
		tracked, promoted, (tracked >= promoted) ? (tracked - promoted) : 0u,
		resMB, tailMB, hiMB, budgetMB, savedMB,
		dxgiUseMB, dxgiBudMB, copyUploads,
		(dsAvail && ps_r5_directstorage) ? "ON" : "OFF",
		dsFileReqs, double(dsFileBytes) / (1024.0 * 1024.0),
		dsMemReqs, double(dsMemBytes) / (1024.0 * 1024.0),
		m_totalPromotions, m_totalDemotions, m_mipBias);
}

#endif // USE_DX12
