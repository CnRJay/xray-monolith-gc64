#pragma once

#if defined(USE_DX11)

#include <d3d11_4.h>
#include <vector>

// ============================================================================
// D3DX11-Free Native Image & DDS Codec Utilities (DX11 + DX12 Shared Core)
// ============================================================================
// Replaces legacy D3DX11CreateTextureFromMemory, D3DX11LoadTextureFromTexture,
// and D3DX11SaveTextureToMemory with zero-dependency native DDS parsing,
// native BC1/RGBA8 DDS encoding, and Windows WIC (JPG/PNG/BMP) encoding.

namespace xrImageIO
{
	enum class EImageFormat : u8
	{
		DDS_BC1 = 0,
		DDS_RGBA8,
		JPG,
		PNG,
		BMP
	};

	// Load any standard 2D or Cubemap DDS directly from memory into a DX11 texture
	// without calling D3DX11CreateTextureFromMemory.
	// Returns nullptr if the DDS uses an unsupported legacy format (caller may fallback).
	ID3D11Texture2D* CreateDdsTextureFromMemory(
		ID3D11Device* device,
		const void* ddsBytes,
		size_t ddsSize,
		int skipTopMips,
		bool bStaging,
		u32& outMipCount,
		u32& outBytesUsed);

	// Read back a DX11 backbuffer / texture (RGBA8, BGRA8, or HDR10 R10G10B10A2) to RGBA8 CPU pixels.
	bool ReadbackTextureToRGBA8(
		ID3D11Device* device,
		ID3D11DeviceContext* ctx,
		ID3D11Resource* srcRes,
		u32& outW,
		u32& outH,
		std::vector<u8>& outRGBA);

	// High-quality area-average box resize (RGBA8 -> RGBA8).
	void ResizeRGBA8(
		const u8* src, u32 srcW, u32 srcH,
		u8* dst, u32 dstW, u32 dstH);

	// Encode RGBA8 pixels to DDS (BC1 or RGBA8) or WIC (JPG / PNG / BMP) in memory.
	// API-agnostic: works identically for DX11 staging readbacks and DX12 readback heaps.
	bool EncodeRGBA8ToMemory(
		const u8* rgba,
		u32 width,
		u32 height,
		EImageFormat fmt,
		std::vector<u8>& outBytes);
}

#endif // USE_DX11
