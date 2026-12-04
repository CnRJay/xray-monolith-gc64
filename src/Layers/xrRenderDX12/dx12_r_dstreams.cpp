#include "stdafx.h"
#include "dx12_device.h"
#include "dx12_buffer.h"
#include "../xrRender/R_DStreams.h"

// ============================================================================
// xrRenderDX12 — Lock-Free Persistent Upload Ring for _VertexStream / _IndexStream
// ============================================================================
// Instead of DX11's Map(WRITE_DISCARD), we allocate a single persistently mapped
// D3D12_HEAP_TYPE_UPLOAD buffer partitioned cleanly across kMaxFramesInFlight
// (3 frames x 4 MB VB = 12 MB, 3 frames x 1 MB IB = 3 MB). Zero GPU stalls!

namespace
{
	constexpr u32 kVbPerFrameBytes = 16 * 1024 * 1024; // 16 MB per frame in flight (48 MB total)
	constexpr u32 kIbPerFrameBytes = 4 * 1024 * 1024;  // 4 MB per frame in flight (12 MB total)
	constexpr u32 kFramesInFlight  = xrDX12::kMaxFramesInFlight;
}

_VertexStream::_VertexStream()
{
	_clear();
}

void _VertexStream::_clear()
{
	pVB = nullptr;
	old_pVB = nullptr;
	mSize = 0;
	mPosition = 0;
	mDiscardID = 0;
#ifdef DEBUG
	dbg_lock = 0;
#endif
}

void _VertexStream::Create()
{
	if (pVB)
		return;

	mSize = kVbPerFrameBytes;
	auto* buf = new xrDX12::CDx12Buffer();
	if (buf->CreateDynamic(static_cast<size_t>(kVbPerFrameBytes) * kFramesInFlight, L"xrDX12_DynVertexStream"))
	{
		pVB = buf;
	}
	else
	{
		buf->Release();
		pVB = nullptr;
	}
	mPosition = 0;
	mDiscardID = 0;
}

void _VertexStream::Destroy()
{
	if (pVB)
	{
		pVB->Release();
		pVB = nullptr;
	}
	_clear();
}

void _VertexStream::reset_begin()
{
	old_pVB = pVB;
	Destroy();
}

void _VertexStream::reset_end()
{
	Create();
}

void* _VertexStream::Lock(u32 vl_Count, u32 Stride, u32& vOffset)
{
	if (!pVB)
		Create();
	if (!pVB || !pVB->GetMappedPtr() || Stride == 0)
	{
		vOffset = 0;
		return nullptr;
	}

	const u32 frameSlot = xrDX12::CDx12Device::Instance().GetFrameIndex() % kFramesInFlight;
	const u32 frameBaseBytes = frameSlot * kVbPerFrameBytes;

	// Flush() at OnFrameBegin() sets mPosition = mSize; reset cleanly without shared statics.
	if (mPosition >= kVbPerFrameBytes)
	{
		mPosition = 0;
		++mDiscardID;
	}

	// Align mPosition up to a multiple of Stride inside the current frame slice
	const u32 absOffsetBase = frameBaseBytes + mPosition;
	const u32 rem = absOffsetBase % Stride;
	const u32 pad = (rem == 0) ? 0u : (Stride - rem);
	const u32 bytesNeeded = vl_Count * Stride;

	if (mPosition + pad + bytesNeeded > kVbPerFrameBytes)
	{
		static uint32_t s_vbWrapWarn = 0;
		if (s_vbWrapWarn < 4)
		{
			++s_vbWrapWarn;
			Msg("~ [DX12] Dynamic VB slice exceeded %u MB in a single frame (req=%u B)",
				kVbPerFrameBytes / (1024 * 1024), bytesNeeded);
		}
		mPosition = 0;
		++mDiscardID;
	}

	const u32 finalAbsOffset = frameBaseBytes + mPosition +
		(((frameBaseBytes + mPosition) % Stride == 0) ? 0u : (Stride - ((frameBaseBytes + mPosition) % Stride)));

	vOffset = finalAbsOffset / Stride;
	mPosition = (finalAbsOffset - frameBaseBytes);

	return static_cast<uint8_t*>(pVB->GetMappedPtr()) + finalAbsOffset;
}

void _VertexStream::Unlock(u32 Count, u32 Stride)
{
	mPosition += Count * Stride;
}

// ============================================================================
// _IndexStream
// ============================================================================

void _IndexStream::Create()
{
	if (pIB)
		return;

	mSize = kIbPerFrameBytes / sizeof(u16);
	auto* buf = new xrDX12::CDx12Buffer();
	if (buf->CreateDynamic(static_cast<size_t>(kIbPerFrameBytes) * kFramesInFlight, L"xrDX12_DynIndexStream"))
	{
		pIB = buf;
	}
	else
	{
		buf->Release();
		pIB = nullptr;
	}
	mPosition = 0;
	mDiscardID = 0;
}

void _IndexStream::Destroy()
{
	if (pIB)
	{
		pIB->Release();
		pIB = nullptr;
	}
	_clear();
}

void _IndexStream::reset_begin()
{
	old_pIB = pIB;
	Destroy();
}

void _IndexStream::reset_end()
{
	Create();
}

u16* _IndexStream::Lock(u32 Count, u32& vOffset)
{
	if (!pIB)
		Create();
	if (!pIB || !pIB->GetMappedPtr())
	{
		vOffset = 0;
		return nullptr;
	}

	const u32 frameSlot = xrDX12::CDx12Device::Instance().GetFrameIndex() % kFramesInFlight;
	const u32 frameBaseIndices = frameSlot * mSize;

	if (mPosition >= mSize)
	{
		mPosition = 0;
		++mDiscardID;
	}

	if (mPosition + Count > mSize)
	{
		static uint32_t s_ibWrapWarn = 0;
		if (s_ibWrapWarn < 4)
		{
			++s_ibWrapWarn;
			Msg("~ [DX12] Dynamic IB slice exceeded %u MB in a single frame (req=%u indices)",
				kIbPerFrameBytes / (1024 * 1024), Count);
		}
		mPosition = 0;
		++mDiscardID;
	}

	vOffset = frameBaseIndices + mPosition;
	return reinterpret_cast<u16*>(pIB->GetMappedPtr()) + vOffset;
}

void _IndexStream::Unlock(u32 RealCount)
{
	mPosition += RealCount;
}
