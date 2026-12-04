#include "stdafx.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_rt.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

// ============================================================================
// xrRenderPC_R5 — Native DX12 F12 Screenshots & Savegame Thumbnails
// ============================================================================

namespace
{
	using Microsoft::WRL::ComPtr;

	constexpr u32 kGamesaveSize = 128;

	void BoxResizeRGBA8(const u8* src, u32 srcW, u32 srcH, u8* dst, u32 dstW, u32 dstH)
	{
		if (!src || !dst || srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
			return;
		for (u32 y = 0; y < dstH; ++y)
		{
			const u32 sy0 = (y * srcH) / dstH;
			const u32 sy1 = std::max(sy0 + 1u, ((y + 1u) * srcH) / dstH);
			for (u32 x = 0; x < dstW; ++x)
			{
				const u32 sx0 = (x * srcW) / dstW;
				const u32 sx1 = std::max(sx0 + 1u, ((x + 1u) * srcW) / dstW);
				u32 r = 0, g = 0, b = 0, a = 0, cnt = 0;
				for (u32 sy = sy0; sy < sy1 && sy < srcH; ++sy)
				{
					for (u32 sx = sx0; sx < sx1 && sx < srcW; ++sx)
					{
						const u8* p = src + (size_t(sy) * srcW + sx) * 4u;
						r += p[0]; g += p[1]; b += p[2]; a += p[3];
						++cnt;
					}
				}
				if (cnt == 0) cnt = 1;
				u8* o = dst + (size_t(y) * dstW + x) * 4u;
				o[0] = static_cast<u8>(r / cnt);
				o[1] = static_cast<u8>(g / cnt);
				o[2] = static_cast<u8>(b / cnt);
				o[3] = static_cast<u8>(a / cnt);
			}
		}
	}

	bool EncodeWIC(const u8* rgba, u32 width, u32 height, REFGUID containerFormat, std::vector<u8>& outBytes)
	{
		outBytes.clear();
		ComPtr<IWICImagingFactory> factory;
		if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
			return false;

		ComPtr<IStream> stream;
		if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)))
			return false;

		ComPtr<IWICBitmapEncoder> encoder;
		if (FAILED(factory->CreateEncoder(containerFormat, nullptr, &encoder)))
			return false;
		if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
			return false;

		ComPtr<IWICBitmapFrameEncode> frame;
		ComPtr<IPropertyBag2> props;
		if (FAILED(encoder->CreateNewFrame(&frame, &props)))
			return false;
		if (containerFormat == GUID_ContainerFormatJpeg && props)
		{
			PROPBAG2 opt{};
			opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
			VARIANT val{};
			val.vt = VT_R4;
			val.fltVal = 0.92f;
			props->Write(1, &opt, &val);
		}
		if (FAILED(frame->Initialize(props.Get())))
			return false;
		if (FAILED(frame->SetSize(width, height)))
			return false;

		const bool isJpeg = (containerFormat == GUID_ContainerFormatJpeg) != 0;
		WICPixelFormatGUID pixFmt = isJpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
		if (FAILED(frame->SetPixelFormat(&pixFmt)))
			return false;

		if (IsEqualGUID(pixFmt, GUID_WICPixelFormat24bppBGR))
		{
			// Tight 24-bit BGR rows (required by WIC JPEG encoder; avoids 32->24bpp stride corruption)
			const UINT stride = width * 3u;
			std::vector<u8> bgr(size_t(stride) * height);
			for (size_t i = 0; i < size_t(width) * height; ++i)
			{
				bgr[i * 3 + 0] = rgba[i * 4 + 2];
				bgr[i * 3 + 1] = rgba[i * 4 + 1];
				bgr[i * 3 + 2] = rgba[i * 4 + 0];
			}
			if (FAILED(frame->WritePixels(height, stride, static_cast<UINT>(bgr.size()), bgr.data())))
				return false;
		}
		else if (IsEqualGUID(pixFmt, GUID_WICPixelFormat32bppBGRA) || IsEqualGUID(pixFmt, GUID_WICPixelFormat32bppBGR))
		{
			const UINT stride = width * 4u;
			std::vector<u8> bgra(size_t(stride) * height);
			for (size_t i = 0; i < size_t(width) * height; ++i)
			{
				bgra[i * 4 + 0] = rgba[i * 4 + 2];
				bgra[i * 4 + 1] = rgba[i * 4 + 1];
				bgra[i * 4 + 2] = rgba[i * 4 + 0];
				bgra[i * 4 + 3] = 255u;
			}
			if (FAILED(frame->WritePixels(height, stride, static_cast<UINT>(bgra.size()), bgra.data())))
				return false;
		}
		else
		{
			return false;
		}
		if (FAILED(frame->Commit()) || FAILED(encoder->Commit()))
			return false;

		STATSTG st{};
		if (FAILED(stream->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0)
			return false;
		LARGE_INTEGER zero{};
		stream->Seek(zero, STREAM_SEEK_SET, nullptr);
		outBytes.resize(static_cast<size_t>(st.cbSize.QuadPart));
		ULONG readBytes = 0;
		return SUCCEEDED(stream->Read(outBytes.data(), static_cast<ULONG>(outBytes.size()), &readBytes));
	}

	bool EncodeDdsRGBA8(const u8* rgba, u32 width, u32 height, std::vector<u8>& outBytes)
	{
		// Minimal valid uncompressed 32-bit BGRA DDS header (128 bytes) + pixel payload
		outBytes.clear();
		outBytes.resize(128 + size_t(width) * height * 4u, 0);
		u8* h = outBytes.data();
		h[0] = 'D'; h[1] = 'D'; h[2] = 'S'; h[3] = ' ';
		auto put32 = [&](size_t off, u32 v) { memcpy(h + off, &v, 4); };
		put32(4, 124);                    // dwSize
		put32(8, 0x0002100Fu);            // DDSD_CAPS|HEIGHT|WIDTH|PIXELFORMAT|PITCH
		put32(12, height);
		put32(16, width);
		put32(20, width * 4u);            // pitch
		put32(28, 1);                     // mipCount
		put32(76, 32);                    // ddspf.dwSize
		put32(80, 0x41u);                 // DDPF_RGB | DDPF_ALPHAPIXELS
		put32(88, 32);                    // dwRGBBitCount
		put32(92, 0x00FF0000u);           // R mask (BGRA)
		put32(96, 0x0000FF00u);           // G mask
		put32(100, 0x000000FFu);          // B mask
		put32(104, 0xFF000000u);          // A mask
		put32(108, 0x1000u);              // DDSCAPS_TEXTURE

		u8* dst = h + 128;
		for (size_t i = 0; i < size_t(width) * height; ++i)
		{
			dst[i * 4 + 0] = rgba[i * 4 + 2];
			dst[i * 4 + 1] = rgba[i * 4 + 1];
			dst[i * 4 + 2] = rgba[i * 4 + 0];
			dst[i * 4 + 3] = 255u;
		}
		return true;
	}
}

void DX12_DiagDumpRT(xrDX12::CDx12RenderTarget* rt, LPCSTR fileName)
{
	if (!rt || !rt->GetResource() || !fileName)
		return;
	uint32_t w = 0, h = 0;
	std::vector<uint8_t> rgba;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToRGBA8(rt->GetResource(), rt->GetState(), w, h, rgba))
		return;
	std::vector<u8> encoded;
	if (EncodeWIC(rgba.data(), w, h, GUID_ContainerFormatPng, encoded))
	{
		string_path fullPath;
		FS.update_path(fullPath, "$screenshots$", fileName);
		IWriter* fs = FS.w_open(fullPath);
		if (fs)
		{
			fs->w(encoded.data(), static_cast<u32>(encoded.size()));
			FS.w_close(fs);
			Msg("* [DX12 DIAG] Dumped RT %s (%ux%u)", fullPath, w, h);
		}
	}
}

void CRender::Screenshot(ScreenshotMode mode, LPCSTR name)
{
	ScreenshotImpl(mode, name, nullptr);
}

void CRender::Screenshot(ScreenshotMode mode, CMemoryWriter& memory_writer)
{
	ScreenshotImpl(mode, nullptr, &memory_writer);
}

void CRender::ScreenshotAsyncBegin()
{
	m_bMakeAsyncSS = true;
}

void CRender::ScreenshotAsyncEnd(CMemoryWriter& memory_writer)
{
	m_bMakeAsyncSS = false;
	ScreenshotImpl(SM_FOR_GAMESAVE, nullptr, &memory_writer);
}

void CRender::TakeScreenshot(LPCSTR path, Fvector2 dimensions, DxEncoding /*encoding*/)
{
	if (!path || !path[0])
		return;
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Resource* bb = dev.GetCurrentBackBuffer();
	if (!bb)
		return;

	uint32_t w = 0, h = 0;
	std::vector<uint8_t> rgba;
	const auto curState = dev.IsFrameActive() ? xrDX12::EResourceState::RenderTarget : xrDX12::EResourceState::Present;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToRGBA8(bb, curState, w, h, rgba))
		return;

	const u32 outW = (dimensions.x > 1.0f) ? static_cast<u32>(dimensions.x) : w;
	const u32 outH = (dimensions.y > 1.0f) ? static_cast<u32>(dimensions.y) : h;
	std::vector<u8> resized;
	const u8* srcPtr = rgba.data();
	if (outW != w || outH != h)
	{
		resized.resize(size_t(outW) * outH * 4u);
		BoxResizeRGBA8(rgba.data(), w, h, resized.data(), outW, outH);
		srcPtr = resized.data();
	}

	std::vector<u8> encoded;
	if (EncodeDdsRGBA8(srcPtr, outW, outH, encoded))
	{
		IWriter* fs = FS.w_open(path);
		if (fs)
		{
			fs->w(encoded.data(), static_cast<u32>(encoded.size()));
			FS.w_close(fs);
		}
	}
}

void CRender::ScreenshotImpl(ScreenshotMode mode, LPCSTR name, CMemoryWriter* memory_writer)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Resource* bb = dev.GetCurrentBackBuffer();
	if (!bb)
		return;

	uint32_t w = 0, h = 0;
	std::vector<uint8_t> rgba;
	const auto curState = dev.IsFrameActive() ? xrDX12::EResourceState::RenderTarget : xrDX12::EResourceState::Present;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToRGBA8(bb, curState, w, h, rgba))
		return;

	if (mode == SM_FOR_GAMESAVE)
	{
		std::vector<u8> thumb(size_t(kGamesaveSize) * kGamesaveSize * 4u);
		BoxResizeRGBA8(rgba.data(), w, h, thumb.data(), kGamesaveSize, kGamesaveSize);
		std::vector<u8> dds;
		if (EncodeDdsRGBA8(thumb.data(), kGamesaveSize, kGamesaveSize, dds))
		{
			if (memory_writer)
			{
				memory_writer->w(dds.data(), static_cast<u32>(dds.size()));
			}
			else if (name && name[0])
			{
				IWriter* fs = FS.w_open(name);
				if (fs)
				{
					fs->w(dds.data(), static_cast<u32>(dds.size()));
					FS.w_close(fs);
				}
			}
		}
		return;
	}

	// Normal F12 screenshot -> $screenshots$/*.jpg or .png
	string_path buf;
	if (name && name[0])
		xr_strcpy(buf, name);
	else
	{
		SYSTEMTIME st{};
		GetLocalTime(&st);
		xr_sprintf(buf, "ss_dx12_%04u-%02u-%02u_%02u-%02u-%02u.jpg",
			st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
	}

	const bool usePng = (strstr(buf, ".png") != nullptr) || (mode == SM_FOR_LEVELMAP);
	std::vector<u8> encoded;
	if (EncodeWIC(rgba.data(), w, h, usePng ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, encoded))
	{
		if (memory_writer)
		{
			memory_writer->w(encoded.data(), static_cast<u32>(encoded.size()));
		}
		else
		{
			string_path fullPath;
			FS.update_path(fullPath, "$screenshots$", buf);
			IWriter* fs = FS.w_open(fullPath);
			if (fs)
			{
				fs->w(encoded.data(), static_cast<u32>(encoded.size()));
				FS.w_close(fs);
				Msg("* [DX12 R5] Saved screenshot: %s (%ux%u)", fullPath, w, h);
			}
		}
	}
}
