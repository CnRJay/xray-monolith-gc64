#include "stdafx.h"

#if defined(USE_DX11)

#include "r4_image_io.h"
#include <wincodec.h>
#include <objbase.h>
#include <algorithm>
#include <cmath>
#include <cstring>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace
{
	constexpr u32 kDdsMagic = 0x20534444u; // "DDS "
	constexpr u32 kDdpfAlphaPixels = 0x00000001u;
	constexpr u32 kDdpfFourCC = 0x00000004u;
	constexpr u32 kDdpfRgb = 0x00000040u;
	constexpr u32 kDdpfLuminance = 0x00020000u;
	constexpr u32 kDdsCapsTexture = 0x00001000u;
	constexpr u32 kDdsCaps2Cubemap = 0x00000200u;
	constexpr u32 kDdsCaps2CubemapAllFaces = 0x0000FE00u;
	constexpr u32 kDdsCaps2Volume = 0x00200000u;
	constexpr u32 kDdsdCaps = 0x00000001u;
	constexpr u32 kDdsdHeight = 0x00000002u;
	constexpr u32 kDdsdWidth = 0x00000004u;
	constexpr u32 kDdsdPitch = 0x00000008u;
	constexpr u32 kDdsdPixelFormat = 0x00001000u;
	constexpr u32 kDdsdLinearSize = 0x00080000u;

	constexpr u32 Make4CC(char a, char b, char c, char d)
	{
		return u32(u8(a)) | (u32(u8(b)) << 8u) | (u32(u8(c)) << 16u) | (u32(u8(d)) << 24u);
	}

#pragma pack(push, 1)
	struct DDS_PF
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

	struct DDS_HDR
	{
		u32 dwSize;
		u32 dwFlags;
		u32 dwHeight;
		u32 dwWidth;
		u32 dwPitchOrLinearSize;
		u32 dwDepth;
		u32 dwMipMapCount;
		u32 dwReserved1[11];
		DDS_PF ddspf;
		u32 dwCaps;
		u32 dwCaps2;
		u32 dwCaps3;
		u32 dwCaps4;
		u32 dwReserved2;
	};

	struct DDS_DXT10
	{
		DXGI_FORMAT dxgiFormat;
		u32 resourceDimension;
		u32 miscFlag;
		u32 arraySize;
		u32 miscFlags2;
	};
#pragma pack(pop)

	bool GetDxgiFormatMetrics(DXGI_FORMAT fmt, bool& isBC, u32& bpb)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_BC1_TYPELESS:
		case DXGI_FORMAT_BC1_UNORM:
		case DXGI_FORMAT_BC1_UNORM_SRGB:
		case DXGI_FORMAT_BC4_TYPELESS:
		case DXGI_FORMAT_BC4_UNORM:
		case DXGI_FORMAT_BC4_SNORM:
			isBC = true; bpb = 8; return true;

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
			isBC = true; bpb = 16; return true;

		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R8_SNORM:
		case DXGI_FORMAT_A8_UNORM:
			isBC = false; bpb = 1; return true;

		case DXGI_FORMAT_R8G8_UNORM:
		case DXGI_FORMAT_R8G8_SNORM:
		case DXGI_FORMAT_R16_FLOAT:
		case DXGI_FORMAT_R16_UNORM:
			isBC = false; bpb = 2; return true;

		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8X8_UNORM:
		case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
		case DXGI_FORMAT_R10G10B10A2_UNORM:
		case DXGI_FORMAT_R11G11B10_FLOAT:
		case DXGI_FORMAT_R16G16_FLOAT:
		case DXGI_FORMAT_R32_FLOAT:
			isBC = false; bpb = 4; return true;

		case DXGI_FORMAT_R16G16B16A16_FLOAT:
		case DXGI_FORMAT_R16G16B16A16_UNORM:
		case DXGI_FORMAT_R32G32_FLOAT:
			isBC = false; bpb = 8; return true;

		case DXGI_FORMAT_R32G32B32A32_FLOAT:
			isBC = false; bpb = 16; return true;

		default:
			return false;
		}
	}

	DXGI_FORMAT LegacyPfToFormat(const DDS_PF& pf, bool& outExpandBgr24)
	{
		outExpandBgr24 = false;
		if (pf.dwFlags & kDdpfFourCC)
		{
			switch (pf.dwFourCC)
			{
			case Make4CC('D', 'X', 'T', '1'): return DXGI_FORMAT_BC1_UNORM;
			case Make4CC('D', 'X', 'T', '3'): return DXGI_FORMAT_BC2_UNORM;
			case Make4CC('D', 'X', 'T', '5'): return DXGI_FORMAT_BC3_UNORM;
			case Make4CC('A', 'T', 'I', '1'):
			case Make4CC('B', 'C', '4', 'U'): return DXGI_FORMAT_BC4_UNORM;
			case Make4CC('B', 'C', '4', 'S'): return DXGI_FORMAT_BC4_SNORM;
			case Make4CC('A', 'T', 'I', '2'):
			case Make4CC('B', 'C', '5', 'U'): return DXGI_FORMAT_BC5_UNORM;
			case Make4CC('B', 'C', '5', 'S'): return DXGI_FORMAT_BC5_SNORM;
			case 111u: return DXGI_FORMAT_R16_FLOAT;
			case 112u: return DXGI_FORMAT_R16G16_FLOAT;
			case 113u: return DXGI_FORMAT_R16G16B16A16_FLOAT;
			case 114u: return DXGI_FORMAT_R32_FLOAT;
			case 115u: return DXGI_FORMAT_R32G32_FLOAT;
			case 116u: return DXGI_FORMAT_R32G32B32A32_FLOAT;
			default: return DXGI_FORMAT_UNKNOWN;
			}
		}

		if (pf.dwFlags & kDdpfRgb)
		{
			if (pf.dwRGBBitCount == 32)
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
			else if (pf.dwRGBBitCount == 24 &&
				pf.dwRBitMask == 0x00FF0000u && pf.dwGBitMask == 0x0000FF00u && pf.dwBBitMask == 0x000000FFu)
			{
				outExpandBgr24 = true;
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			}
		}

		if ((pf.dwFlags & kDdpfLuminance) && pf.dwRGBBitCount == 8 && pf.dwRBitMask == 0xFFu)
			return DXGI_FORMAT_R8_UNORM;

		return DXGI_FORMAT_UNKNOWN;
	}

	inline u16 PackRGB565(u8 r, u8 g, u8 b)
	{
		return u16(((u32(r) >> 3u) << 11u) | ((u32(g) >> 2u) << 5u) | (u32(b) >> 3u));
	}

	inline void UnpackRGB565(u16 c, int& r, int& g, int& b)
	{
		r = ((c >> 11u) & 31u) * 255 / 31;
		g = ((c >> 5u) & 63u) * 255 / 63;
		b = (c & 31u) * 255 / 31;
	}

	// Fast, clean 4x4 RGBA8 -> BC1 (DXT1) block encoder for savegame thumbnails
	void EncodeBC1Block(const u8 block[16][4], u8 outBlock[8])
	{
		u8 minR = 255, minG = 255, minB = 255;
		u8 maxR = 0, maxG = 0, maxB = 0;
		for (int i = 0; i < 16; ++i)
		{
			minR = std::min(minR, block[i][0]); maxR = std::max(maxR, block[i][0]);
			minG = std::min(minG, block[i][1]); maxG = std::max(maxG, block[i][1]);
			minB = std::min(minB, block[i][2]); maxB = std::max(maxB, block[i][2]);
		}

		// Slight inset reduces outlier distortion
		const int insR = (maxR - minR) >> 4;
		const int insG = (maxG - minG) >> 4;
		const int insB = (maxB - minB) >> 4;
		u16 c0 = PackRGB565(u8(maxR - insR), u8(maxG - insG), u8(maxB - insB));
		u16 c1 = PackRGB565(u8(minR + insR), u8(minG + insG), u8(minB + insB));
		if (c0 < c1)
			std::swap(c0, c1);

		int pal[4][3]{};
		UnpackRGB565(c0, pal[0][0], pal[0][1], pal[0][2]);
		UnpackRGB565(c1, pal[1][0], pal[1][1], pal[1][2]);
		if (c0 == c1)
		{
			pal[2][0] = pal[3][0] = pal[0][0];
			pal[2][1] = pal[3][1] = pal[0][1];
			pal[2][2] = pal[3][2] = pal[0][2];
		}
		else
		{
			for (int ch = 0; ch < 3; ++ch)
			{
				pal[2][ch] = (2 * pal[0][ch] + pal[1][ch] + 1) / 3;
				pal[3][ch] = (pal[0][ch] + 2 * pal[1][ch] + 1) / 3;
			}
		}

		u32 indices = 0;
		for (int i = 0; i < 16; ++i)
		{
			int bestIdx = 0;
			int bestErr = 0x7FFFFFFF;
			for (int p = 0; p < 4; ++p)
			{
				const int dr = int(block[i][0]) - pal[p][0];
				const int dg = int(block[i][1]) - pal[p][1];
				const int db = int(block[i][2]) - pal[p][2];
				const int err = dr * dr + dg * dg + db * db;
				if (err < bestErr)
				{
					bestErr = err;
					bestIdx = p;
				}
			}
			indices |= (u32(bestIdx) << (u32(i) * 2u));
		}

		std::memcpy(outBlock + 0, &c0, 2);
		std::memcpy(outBlock + 2, &c1, 2);
		std::memcpy(outBlock + 4, &indices, 4);
	}
}

namespace xrImageIO
{
	ID3D11Texture2D* CreateDdsTextureFromMemory(
		ID3D11Device* device,
		const void* ddsBytes,
		size_t ddsSize,
		int skipTopMips,
		bool bStaging,
		u32& outMipCount,
		u32& outBytesUsed)
	{
		outMipCount = 0;
		outBytesUsed = 0;

		if (!device || !ddsBytes || ddsSize < (4u + sizeof(DDS_HDR)))
			return nullptr;

		const u8* base = static_cast<const u8*>(ddsBytes);
		u32 magic = 0;
		std::memcpy(&magic, base, 4);
		if (magic != kDdsMagic)
			return nullptr;

		DDS_HDR hdr{};
		std::memcpy(&hdr, base + 4, sizeof(DDS_HDR));
		if (hdr.dwSize != sizeof(DDS_HDR) || hdr.ddspf.dwSize != sizeof(DDS_PF))
			return nullptr;
		if (hdr.dwWidth == 0 || hdr.dwHeight == 0 || (hdr.dwCaps2 & kDdsCaps2Volume))
			return nullptr;

		bool isCube = (hdr.dwCaps2 & kDdsCaps2Cubemap) != 0;
		if (isCube && (hdr.dwCaps2 & kDdsCaps2CubemapAllFaces) != kDdsCaps2CubemapAllFaces)
			return nullptr;

		u32 mipCount = std::max(1u, hdr.dwMipMapCount);
		if (mipCount > 16u)
			return nullptr;

		u32 arraySize = isCube ? 6u : 1u;
		DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
		bool expandBgr24 = false;
		size_t dataOffset = 4u + sizeof(DDS_HDR);

		if ((hdr.ddspf.dwFlags & kDdpfFourCC) && hdr.ddspf.dwFourCC == Make4CC('D', 'X', '1', '0'))
		{
			if (ddsSize < dataOffset + sizeof(DDS_DXT10))
				return nullptr;
			DDS_DXT10 dxt10{};
			std::memcpy(&dxt10, base + dataOffset, sizeof(DDS_DXT10));
			if (dxt10.resourceDimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
				return nullptr;
			fmt = dxt10.dxgiFormat;
			isCube = (dxt10.miscFlag & D3D11_RESOURCE_MISC_TEXTURECUBE) != 0;
			arraySize = isCube ? (dxt10.arraySize * 6u) : dxt10.arraySize;
			if (arraySize == 0 || arraySize > 64u)
				return nullptr;
			dataOffset += sizeof(DDS_DXT10);
		}
		else
		{
			fmt = LegacyPfToFormat(hdr.ddspf, expandBgr24);
		}

		bool isBC = false;
		u32 bpb = 0;
		if (!GetDxgiFormatMetrics(fmt, isBC, bpb))
			return nullptr;

		// Clamp mip skip cleanly (cubemaps never skip mips)
		u32 firstMip = (!isCube && skipTopMips > 0) ? u32(skipTopMips) : 0u;
		if (firstMip >= mipCount)
			firstMip = mipCount - 1u;

		// Block-compressed D3D11 textures require top mip dimensions >= 4 and 4-aligned
		const u32 topW = std::max(1u, hdr.dwWidth >> firstMip);
		const u32 topH = std::max(1u, hdr.dwHeight >> firstMip);
		if (isBC && ((topW & 3u) != 0 || (topH & 3u) != 0))
			return nullptr;

		const u32 outMips = mipCount - firstMip;
		std::vector<D3D11_SUBRESOURCE_DATA> subData(size_t(arraySize) * outMips);
		std::vector<std::vector<u8>> expandedSlices;

		size_t cursor = dataOffset;
		u64 totalUploaded = 0;

		for (u32 slice = 0; slice < arraySize; ++slice)
		{
			for (u32 m = 0; m < mipCount; ++m)
			{
				const u32 mw = std::max(1u, hdr.dwWidth >> m);
				const u32 mh = std::max(1u, hdr.dwHeight >> m);
				u32 srcRowPitch = 0;
				u32 srcSlicePitch = 0;

				if (expandBgr24)
				{
					srcRowPitch = mw * 3u;
					srcSlicePitch = srcRowPitch * mh;
				}
				else if (isBC)
				{
					const u32 bx = std::max(1u, (mw + 3u) / 4u);
					const u32 by = std::max(1u, (mh + 3u) / 4u);
					srcRowPitch = bx * bpb;
					srcSlicePitch = srcRowPitch * by;
				}
				else
				{
					srcRowPitch = mw * bpb;
					srcSlicePitch = srcRowPitch * mh;
				}

				if (cursor + srcSlicePitch > ddsSize)
					return nullptr;

				if (m >= firstMip)
				{
					const size_t subIdx = size_t(slice) * outMips + (m - firstMip);
					if (expandBgr24)
					{
						expandedSlices.emplace_back(size_t(mw) * mh * 4u);
						u8* dst = expandedSlices.back().data();
						const u8* src = base + cursor;
						for (u32 p = 0; p < mw * mh; ++p)
						{
							dst[p * 4u + 0u] = src[p * 3u + 2u];
							dst[p * 4u + 1u] = src[p * 3u + 1u];
							dst[p * 4u + 2u] = src[p * 3u + 0u];
							dst[p * 4u + 3u] = 255u;
						}
						subData[subIdx].pSysMem = dst;
						subData[subIdx].SysMemPitch = mw * 4u;
						subData[subIdx].SysMemSlicePitch = mw * mh * 4u;
						totalUploaded += subData[subIdx].SysMemSlicePitch;
					}
					else
					{
						subData[subIdx].pSysMem = base + cursor;
						subData[subIdx].SysMemPitch = srcRowPitch;
						subData[subIdx].SysMemSlicePitch = srcSlicePitch;
						totalUploaded += srcSlicePitch;
					}
				}
				cursor += srcSlicePitch;
			}
		}

		D3D11_TEXTURE2D_DESC td{};
		td.Width = topW;
		td.Height = topH;
		td.MipLevels = outMips;
		td.ArraySize = arraySize;
		td.Format = fmt;
		td.SampleDesc.Count = 1;
		td.SampleDesc.Quality = 0;
		if (bStaging)
		{
			td.Usage = D3D11_USAGE_STAGING;
			td.BindFlags = 0;
			td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		}
		else
		{
			td.Usage = D3D11_USAGE_IMMUTABLE;
			td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			td.CPUAccessFlags = 0;
		}
		td.MiscFlags = isCube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;

		ID3D11Texture2D* tex = nullptr;
		if (FAILED(device->CreateTexture2D(&td, subData.data(), &tex)) || !tex)
			return nullptr;

		outMipCount = mipCount;
		outBytesUsed = u32(std::min<u64>(totalUploaded, 0x07FFFFFFull));
		return tex;
	}

	bool ReadbackTextureToRGBA8(
		ID3D11Device* device,
		ID3D11DeviceContext* ctx,
		ID3D11Resource* srcRes,
		u32& outW,
		u32& outH,
		std::vector<u8>& outRGBA)
	{
		outW = 0;
		outH = 0;
		outRGBA.clear();
		if (!device || !ctx || !srcRes)
			return false;

		ID3D11Texture2D* srcTex = nullptr;
		if (FAILED(srcRes->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&srcTex))) || !srcTex)
			return false;

		D3D11_TEXTURE2D_DESC sd{};
		srcTex->GetDesc(&sd);

		ID3D11Texture2D* resolvedTex = nullptr;
		ID3D11Texture2D* copySrc = srcTex;

		if (sd.SampleDesc.Count > 1)
		{
			D3D11_TEXTURE2D_DESC rd = sd;
			rd.SampleDesc.Count = 1;
			rd.SampleDesc.Quality = 0;
			rd.Usage = D3D11_USAGE_DEFAULT;
			rd.BindFlags = 0;
			rd.CPUAccessFlags = 0;
			rd.MiscFlags = 0;
			if (SUCCEEDED(device->CreateTexture2D(&rd, nullptr, &resolvedTex)) && resolvedTex)
			{
				ctx->ResolveSubresource(resolvedTex, 0, srcTex, 0, sd.Format);
				copySrc = resolvedTex;
			}
		}

		D3D11_TEXTURE2D_DESC stDesc{};
		stDesc.Width = sd.Width;
		stDesc.Height = sd.Height;
		stDesc.MipLevels = 1;
		stDesc.ArraySize = 1;
		stDesc.Format = sd.Format;
		stDesc.SampleDesc.Count = 1;
		stDesc.Usage = D3D11_USAGE_STAGING;
		stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

		ID3D11Texture2D* staging = nullptr;
		if (FAILED(device->CreateTexture2D(&stDesc, nullptr, &staging)) || !staging)
		{
			if (resolvedTex) resolvedTex->Release();
			srcTex->Release();
			return false;
		}

		ctx->CopyResource(staging, copySrc);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		const HRESULT hrMap = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
		if (SUCCEEDED(hrMap))
		{
			outW = sd.Width;
			outH = sd.Height;
			outRGBA.resize(size_t(outW) * outH * 4u);

			const bool isBgra = (sd.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
				sd.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
				sd.Format == DXGI_FORMAT_B8G8R8X8_UNORM ||
				sd.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
			const bool isRgb10A2 = (sd.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
			const bool isRgba16f = (sd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);

			for (u32 y = 0; y < outH; ++y)
			{
				const u8* row = static_cast<const u8*>(mapped.pData) + size_t(y) * mapped.RowPitch;
				u8* dst = outRGBA.data() + size_t(y) * outW * 4u;

				if (isRgb10A2)
				{
					const u32* p32 = reinterpret_cast<const u32*>(row);
					for (u32 x = 0; x < outW; ++x)
					{
						const u32 v = p32[x];
						dst[x * 4u + 0u] = u8(((v >> 0u) & 0x3FFu) >> 2u);
						dst[x * 4u + 1u] = u8(((v >> 10u) & 0x3FFu) >> 2u);
						dst[x * 4u + 2u] = u8(((v >> 20u) & 0x3FFu) >> 2u);
						dst[x * 4u + 3u] = 255u;
					}
				}
				else if (isBgra)
				{
					for (u32 x = 0; x < outW; ++x)
					{
						dst[x * 4u + 0u] = row[x * 4u + 2u];
						dst[x * 4u + 1u] = row[x * 4u + 1u];
						dst[x * 4u + 2u] = row[x * 4u + 0u];
						dst[x * 4u + 3u] = 255u;
					}
				}
				else if (isRgba16f)
				{
					// Fallback unpack for FP16 swapchains (clamp [0..1] -> 8-bit)
					const u16* p16 = reinterpret_cast<const u16*>(row);
					auto halfToU8 = [](u16 h) -> u8
					{
						const u32 sign = (h & 0x8000u) << 16u;
						const u32 exp = (h >> 10u) & 0x1Fu;
						const u32 mant = h & 0x3FFu;
						if (sign || exp == 0) return 0u;
						if (exp == 31u) return 255u;
						u32 fbits = ((exp + 112u) << 23u) | (mant << 13u);
						float f = 0.0f;
						std::memcpy(&f, &fbits, 4);
						f = clampr(f, 0.0f, 1.0f);
						return u8(f * 255.0f + 0.5f);
					};
					for (u32 x = 0; x < outW; ++x)
					{
						dst[x * 4u + 0u] = halfToU8(p16[x * 4u + 0u]);
						dst[x * 4u + 1u] = halfToU8(p16[x * 4u + 1u]);
						dst[x * 4u + 2u] = halfToU8(p16[x * 4u + 2u]);
						dst[x * 4u + 3u] = 255u;
					}
				}
				else
				{
					std::memcpy(dst, row, size_t(outW) * 4u);
					for (u32 x = 0; x < outW; ++x)
						dst[x * 4u + 3u] = 255u;
				}
			}
			ctx->Unmap(staging, 0);
		}

		staging->Release();
		if (resolvedTex) resolvedTex->Release();
		srcTex->Release();
		return SUCCEEDED(hrMap);
	}

	void ResizeRGBA8(const u8* src, u32 srcW, u32 srcH, u8* dst, u32 dstW, u32 dstH)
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

	bool EncodeRGBA8ToMemory(
		const u8* rgba,
		u32 width,
		u32 height,
		EImageFormat fmt,
		std::vector<u8>& outBytes)
	{
		outBytes.clear();
		if (!rgba || width == 0 || height == 0)
			return false;

		if (fmt == EImageFormat::DDS_BC1)
		{
			const u32 bx = std::max(1u, (width + 3u) / 4u);
			const u32 by = std::max(1u, (height + 3u) / 4u);
			const u32 payloadSize = bx * by * 8u;

			outBytes.resize(4u + sizeof(DDS_HDR) + payloadSize);
			std::memcpy(outBytes.data(), &kDdsMagic, 4u);

			DDS_HDR hdr{};
			hdr.dwSize = sizeof(DDS_HDR);
			hdr.dwFlags = kDdsdCaps | kDdsdHeight | kDdsdWidth | kDdsdPixelFormat | kDdsdLinearSize;
			hdr.dwHeight = height;
			hdr.dwWidth = width;
			hdr.dwPitchOrLinearSize = payloadSize;
			hdr.dwMipMapCount = 1;
			hdr.ddspf.dwSize = sizeof(DDS_PF);
			hdr.ddspf.dwFlags = kDdpfFourCC;
			hdr.ddspf.dwFourCC = Make4CC('D', 'X', 'T', '1');
			hdr.dwCaps = kDdsCapsTexture;
			std::memcpy(outBytes.data() + 4u, &hdr, sizeof(DDS_HDR));

			u8* dst = outBytes.data() + 4u + sizeof(DDS_HDR);
			for (u32 gy = 0; gy < by; ++gy)
			{
				for (u32 gx = 0; gx < bx; ++gx)
				{
					u8 blk[16][4]{};
					for (u32 py = 0; py < 4u; ++py)
					{
						const u32 sy = std::min(height - 1u, gy * 4u + py);
						for (u32 px = 0; px < 4u; ++px)
						{
							const u32 sx = std::min(width - 1u, gx * 4u + px);
							const u8* s = rgba + (size_t(sy) * width + sx) * 4u;
							blk[py * 4u + px][0] = s[0];
							blk[py * 4u + px][1] = s[1];
							blk[py * 4u + px][2] = s[2];
							blk[py * 4u + px][3] = s[3];
						}
					}
					EncodeBC1Block(blk, dst + (size_t(gy) * bx + gx) * 8u);
				}
			}
			return true;
		}

		if (fmt == EImageFormat::DDS_RGBA8)
		{
			const u32 payloadSize = width * height * 4u;
			outBytes.resize(4u + sizeof(DDS_HDR) + payloadSize);
			std::memcpy(outBytes.data(), &kDdsMagic, 4u);

			DDS_HDR hdr{};
			hdr.dwSize = sizeof(DDS_HDR);
			hdr.dwFlags = kDdsdCaps | kDdsdHeight | kDdsdWidth | kDdsdPixelFormat | kDdsdPitch;
			hdr.dwHeight = height;
			hdr.dwWidth = width;
			hdr.dwPitchOrLinearSize = width * 4u;
			hdr.dwMipMapCount = 1;
			hdr.ddspf.dwSize = sizeof(DDS_PF);
			hdr.ddspf.dwFlags = kDdpfRgb | kDdpfAlphaPixels;
			hdr.ddspf.dwRGBBitCount = 32;
			hdr.ddspf.dwRBitMask = 0x000000FFu;
			hdr.ddspf.dwGBitMask = 0x0000FF00u;
			hdr.ddspf.dwBBitMask = 0x00FF0000u;
			hdr.ddspf.dwABitMask = 0xFF000000u;
			hdr.dwCaps = kDdsCapsTexture;
			std::memcpy(outBytes.data() + 4u, &hdr, sizeof(DDS_HDR));
			std::memcpy(outBytes.data() + 4u + sizeof(DDS_HDR), rgba, payloadSize);
			return true;
		}

		// JPG / PNG / BMP via standard Windows WIC (zero D3DX dependency)
		const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool needUninit = SUCCEEDED(hrCom);

		IWICImagingFactory* factory = nullptr;
		IWICBitmapEncoder* encoder = nullptr;
		IWICBitmapFrameEncode* frame = nullptr;
		IPropertyBag2* props = nullptr;
		IStream* memStream = nullptr;
		bool ok = false;

		if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(&factory))) && factory)
		{
			if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &memStream)) && memStream)
			{
				const GUID containerGuid =
					(fmt == EImageFormat::JPG) ? GUID_ContainerFormatJpeg :
					(fmt == EImageFormat::PNG) ? GUID_ContainerFormatPng :
					GUID_ContainerFormatBmp;

				if (SUCCEEDED(factory->CreateEncoder(containerGuid, nullptr, &encoder)) && encoder &&
					SUCCEEDED(encoder->Initialize(memStream, WICBitmapEncoderNoCache)) &&
					SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) && frame)
				{
					if (fmt == EImageFormat::JPG && props)
					{
						PROPBAG2 opt{};
						opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
						VARIANT val{};
						val.vt = VT_R4;
						val.fltVal = 0.92f;
						props->Write(1, &opt, &val);
					}

					WICPixelFormatGUID pixFmt = GUID_WICPixelFormat24bppBGR;
					if (SUCCEEDED(frame->Initialize(props)) &&
						SUCCEEDED(frame->SetSize(width, height)) &&
						SUCCEEDED(frame->SetPixelFormat(&pixFmt)))
					{
						// Convert RGBA8 -> 24bpp BGR for broad JPG/PNG/BMP compatibility
						const u32 stride = width * 3u;
						std::vector<u8> bgr(size_t(stride) * height);
						for (u32 y = 0; y < height; ++y)
						{
							const u8* s = rgba + size_t(y) * width * 4u;
							u8* d = bgr.data() + size_t(y) * stride;
							for (u32 x = 0; x < width; ++x)
							{
								d[x * 3u + 0u] = s[x * 4u + 2u];
								d[x * 3u + 1u] = s[x * 4u + 1u];
								d[x * 3u + 2u] = s[x * 4u + 0u];
							}
						}

						if (SUCCEEDED(frame->WritePixels(height, stride, u32(bgr.size()), bgr.data())) &&
							SUCCEEDED(frame->Commit()) &&
							SUCCEEDED(encoder->Commit()))
						{
							HGLOBAL hMem = nullptr;
							if (SUCCEEDED(GetHGlobalFromStream(memStream, &hMem)) && hMem)
							{
								const SIZE_T sz = GlobalSize(hMem);
								const void* ptr = GlobalLock(hMem);
								if (ptr && sz > 0)
								{
									outBytes.resize(sz);
									std::memcpy(outBytes.data(), ptr, sz);
									ok = true;
								}
								if (ptr)
									GlobalUnlock(hMem);
							}
						}
					}
				}
			}
		}

		if (props) props->Release();
		if (frame) frame->Release();
		if (encoder) encoder->Release();
		if (memStream) memStream->Release();
		if (factory) factory->Release();
		if (needUninit) CoUninitialize();
		return ok;
	}
}

#endif // USE_DX11
