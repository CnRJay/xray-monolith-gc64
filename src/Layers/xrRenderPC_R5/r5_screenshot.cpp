#include "stdafx.h"
#include "r5.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_rt.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

// ============================================================================
// xrRenderPC_R5 — Native DX12 F12 Screenshots & Savegame Thumbnails
// ============================================================================

extern u32 ps_r_screenshot_token;

namespace
{
	using Microsoft::WRL::ComPtr;

	constexpr u32 kGamesaveSize = 128;
	constexpr u32 kMpSendWidth = 640;
	constexpr u32 kMpSendHeight = 480;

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

		const bool is24Bit = (containerFormat == GUID_ContainerFormatJpeg || containerFormat == GUID_ContainerFormatBmp) != 0;
		WICPixelFormatGUID pixFmt = is24Bit ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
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

void DX12_DiagDumpPosition(xrDX12::CDx12RenderTarget* rt)
{
	if (!rt || !rt->GetResource())
		return;
	uint32_t w = 0, h = 0;
	std::vector<float> f32;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToFloatRGBA(rt->GetResource(), rt->GetState(), w, h, f32))
		return;

	const size_t pxCount = size_t(w) * h;
	std::vector<u8> normImg(pxCount * 4u, 0);
	std::vector<u8> hwImg(pxCount * 4u, 0);

	u32 geomPx = 0, nanPx = 0, oobNormPx = 0, zeroHemiPx = 0;
	auto toU8 = [](float v) -> u8
	{
		if (!(v > 0.0f)) return 0;
		if (v >= 1.0f) return 255;
		return static_cast<u8>(v * 255.0f + 0.5f);
	};

	for (size_t i = 0; i < pxCount; ++i)
	{
		const float nx = f32[i * 4 + 0];
		const float ny = f32[i * 4 + 1];
		const float pz = f32[i * 4 + 2];
		const float pw = f32[i * 4 + 3];

		const bool hasNan = !std::isfinite(nx) || !std::isfinite(ny) || !std::isfinite(pz) || !std::isfinite(pw);
		if (hasNan)
		{
			++nanPx;
			normImg[i * 4 + 0] = 255; normImg[i * 4 + 1] = 0; normImg[i * 4 + 2] = 255; normImg[i * 4 + 3] = 255;
			hwImg[i * 4 + 0]   = 255; hwImg[i * 4 + 1]   = 0; hwImg[i * 4 + 2]   = 255; hwImg[i * 4 + 3]   = 255;
			continue;
		}

		if (pz > 0.01f)
		{
			++geomPx;
			if (std::fabs(ny) > 1.001f)
				++oobNormPx;
		}

		// Unpack hemi/mtl matching gbuffer_stage.h
		u32 packed = 0;
		memcpy(&packed, &pw, sizeof(packed));
		const float hemi = float((packed >> 13) & 255u) * (1.0f / 254.8f);
		const u32 packedMtl = ((packed >> 21) & 15u) + ((packed & 0x80000000u) ? 16u : 0u);
		const float mtl = float(packedMtl) * (1.0f / 31.0f);
		if (pz > 0.01f && hemi < 0.005f)
			++zeroHemiPx;

		normImg[i * 4 + 0] = toU8(nx * 0.5f + 0.5f);
		normImg[i * 4 + 1] = toU8(ny * 0.5f + 0.5f);
		normImg[i * 4 + 2] = toU8(pz * 0.02f);
		normImg[i * 4 + 3] = 255;

		hwImg[i * 4 + 0] = toU8(pz * 0.02f);
		hwImg[i * 4 + 1] = toU8(hemi);
		hwImg[i * 4 + 2] = toU8(mtl);
		hwImg[i * 4 + 3] = 255;
	}

	Msg("* [DX12 DIAG] rt_Position stats: geomPx=%u nanPx=%u oobNormPx=%u zeroHemiPx=%u",
		geomPx, nanPx, oobNormPx, zeroHemiPx);

	auto writePng = [&](const std::vector<u8>& img, LPCSTR fileName)
	{
		std::vector<u8> encoded;
		if (EncodeWIC(img.data(), w, h, GUID_ContainerFormatPng, encoded))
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
	};
	writePng(normImg, "dx12_diag_pos_n.png");
	writePng(hwImg, "dx12_diag_pos_hw.png");
}

void DX12_DiagDumpAlpha(xrDX12::CDx12RenderTarget* rt, LPCSTR fileName)
{
	if (!rt || !rt->GetResource() || !fileName)
		return;
	uint32_t w = 0, h = 0;
	std::vector<float> f32;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToFloatRGBA(rt->GetResource(), rt->GetState(), w, h, f32))
		return;
	const size_t pxCount = size_t(w) * h;
	std::vector<u8> img(pxCount * 4u, 255);
	for (size_t i = 0; i < pxCount; ++i)
	{
		float a = f32[i * 4 + 3];
		if (!(a > 0.0f)) a = 0.0f;
		if (a > 1.0f) a = 1.0f;
		const u8 v = static_cast<u8>(a * 255.0f + 0.5f);
		img[i * 4 + 0] = v; img[i * 4 + 1] = v; img[i * 4 + 2] = v; img[i * 4 + 3] = 255;
	}
	std::vector<u8> encoded;
	if (EncodeWIC(img.data(), w, h, GUID_ContainerFormatPng, encoded))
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

void DX12_DiagLogExposureAndSmap(xrDX12::CDx12RenderTarget* lumRt, xrDX12::CDx12RenderTarget* smapRt)
{
	if (lumRt && lumRt->GetResource())
	{
		uint32_t w = 0, h = 0;
		std::vector<float> f32;
		if (xrDX12::CDx12RenderTarget::ReadbackResourceToFloatRGBA(lumRt->GetResource(), lumRt->GetState(), w, h, f32) && !f32.empty())
			Msg("* [DX12 DIAG] rt_LUM_pool[1] (%ux%u) tonemapScale=%.4f", w, h, f32[0]);
	}
	if (smapRt && smapRt->GetResource())
	{
		uint32_t w = 0, h = 0;
		std::vector<float> f32;
		if (xrDX12::CDx12RenderTarget::ReadbackResourceToFloatRGBA(smapRt->GetResource(), smapRt->GetState(), w, h, f32) && !f32.empty())
		{
			const size_t n = size_t(w) * h;
			float minD = 1.0f, maxNonOne = 0.0f;
			size_t litPx = 0;
			for (size_t i = 0; i < n; ++i)
			{
				const float d = f32[i * 4 + 0];
				if (d < 0.9999f)
				{
					++litPx;
					if (d < minD) minD = d;
					if (d > maxNonOne) maxNonOne = d;
				}
			}
			Msg("* [DX12 DIAG] rt_smap_depth (%ux%u) casterPx=%u/%u (%.1f%%) depthRange=[%.4f..%.4f]",
				w, h, u32(litPx), u32(n), n ? (100.0 * double(litPx) / double(n)) : 0.0, minD, maxNonOne);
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
	if (!CRenderThread::IsOnRenderThread())
		Device.FlushRenderThread();
	m_bMakeAsyncSS = false;
	ScreenshotImpl(SM_FOR_GAMESAVE, nullptr, &memory_writer);
}

void CRender::TakeScreenshot(LPCSTR path, Fvector2 dimensions, DxEncoding /*encoding*/)
{
	if (!Device.b_is_Ready || !path || !path[0])
		return;
	if (!CRenderThread::IsOnRenderThread())
		Device.FlushRenderThread();

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated() || dev.IsFrameActive())
		return;
	ID3D12Resource* bb = dev.GetLastPresentedBackBuffer();
	if (!bb)
		bb = dev.GetCurrentBackBuffer();
	if (!bb)
		return;

	uint32_t w = 0, h = 0;
	std::vector<uint8_t> rgba;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToRGBA8(bb, xrDX12::EResourceState::Present, w, h, rgba))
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
	if (!Device.b_is_Ready)
		return;

	// Drain any in-flight decoupled Render Thread frame before touching DX12 queues or swapchain backbuffer
	// (prevents concurrent Direct queue / fence event deadlocks on F12 screenshots).
	if (!CRenderThread::IsOnRenderThread())
		Device.FlushRenderThread();

	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated() || dev.IsFrameActive())
		return;
	ID3D12Resource* bb = dev.GetLastPresentedBackBuffer();
	if (!bb)
		bb = dev.GetCurrentBackBuffer();
	if (!bb)
		return;

	uint32_t w = 0, h = 0;
	std::vector<uint8_t> rgba;
	if (!xrDX12::CDx12RenderTarget::ReadbackResourceToRGBA8(bb, xrDX12::EResourceState::Present, w, h, rgba))
		return;

	if (mode == SM_FOR_GAMESAVE || mode == SM_FOR_MPSENDING)
	{
		const u32 dstW = (mode == SM_FOR_GAMESAVE) ? kGamesaveSize : kMpSendWidth;
		const u32 dstH = (mode == SM_FOR_GAMESAVE) ? kGamesaveSize : kMpSendHeight;
		std::vector<u8> thumb(size_t(dstW) * dstH * 4u);
		BoxResizeRGBA8(rgba.data(), w, h, thumb.data(), dstW, dstH);
		std::vector<u8> dds;
		if (EncodeDdsRGBA8(thumb.data(), dstW, dstH, dds))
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

	// Normal F12 screenshot -> $screenshots$/*.jpg / .png / .bmp (matching DX11 ps_r_screenshot_token)
	string_path buf;
	const char* ext = (ps_r_screenshot_token == 0) ? "jpg" : ((ps_r_screenshot_token == 1) ? "png" : "bmp");
	if (name && name[0])
	{
		xr_strcpy(buf, name);
	}
	else
	{
		string64 t_stemp;
		xr_sprintf(buf, sizeof(buf), "ss_%s_%s_(%s).%s",
			Core.UserName, timestamp(t_stemp),
			(g_pGameLevel) ? g_pGameLevel->name().c_str() : "mainmenu", ext);
	}

	const bool wantPng = (strstr(buf, ".png") != nullptr) || (mode == SM_FOR_LEVELMAP) || (mode == SM_FOR_CUBEMAP);
	const bool wantBmp = (strstr(buf, ".bmp") != nullptr);
	const GUID containerFmt = wantPng ? GUID_ContainerFormatPng
		: (wantBmp ? GUID_ContainerFormatBmp : GUID_ContainerFormatJpeg);

	std::vector<u8> encoded;
	if (EncodeWIC(rgba.data(), w, h, containerFmt, encoded))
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
