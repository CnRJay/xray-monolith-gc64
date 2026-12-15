#include "stdafx.h"
#include "dx12_device.h"
#include "dx12_buffer.h"
#include "dx12_backend.h"
#include "../xrRender/R_DStreams.h"
#include "../xrRender/R_Backend.h"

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
	u32 frameBaseBytes = frameSlot * mSize;

	// Flush() at OnFrameBegin() sets mPosition = mSize; reset cleanly without shared statics.
	if (mPosition >= mSize)
	{
		mPosition = 0;
		++mDiscardID;
	}

	// Align mPosition up to a multiple of Stride inside the current frame slice
	const u32 absOffsetBase = frameBaseBytes + mPosition;
	const u32 rem = absOffsetBase % Stride;
	const u32 pad = (rem == 0) ? 0u : (Stride - rem);
	const u32 bytesNeeded = vl_Count * Stride;

	if (mPosition + pad + bytesNeeded > mSize)
	{
		// Grow the dynamic upload buffer in-place while fence-deferring the old backing
		// allocation so already-recorded draws in the current frame stay intact.
		const u32 minSlice = (bytesNeeded + 4095u) & ~4095u;
		const u32 newSliceBytes = std::max<u32>(mSize * 2u, minSlice);
		auto& dev = xrDX12::CDx12Device::Instance();
		const uint64_t retireFence = dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0;
		if (pVB->GrowDynamic(static_cast<uint64_t>(newSliceBytes) * kFramesInFlight, retireFence, L"xrDX12_DynVertexStream"))
		{
			Msg("* [DX12] Dynamic VB grew %u MB -> %u MB per frame (req=%u B)",
				mSize / (1024 * 1024), newSliceBytes / (1024 * 1024), bytesNeeded);
			mSize = newSliceBytes;
			frameBaseBytes = frameSlot * mSize;
			mPosition = 0;
			++mDiscardID;
			// Refresh cached IA binding if RCache currently points at this dynamic VB
			RCache.InvalidateDynamicVB(pVB, Stride);
		}
		else
		{
			Msg("! [DX12] Dynamic VB GrowDynamic failed (%u MB per frame)!", newSliceBytes / (1024 * 1024));
			vOffset = 0;
			return nullptr;
		}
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
	u32 frameBaseIndices = frameSlot * mSize;

	if (mPosition >= mSize)
	{
		mPosition = 0;
		++mDiscardID;
	}

	if (mPosition + Count > mSize)
	{
		// Grow the dynamic IB in-place while fence-deferring the previous backing buffer
		const u32 minIndices = (Count + 2047u) & ~2047u;
		const u32 newSliceIndices = std::max<u32>(mSize * 2u, minIndices);
		const uint64_t newTotalBytes = static_cast<uint64_t>(newSliceIndices) * sizeof(u16) * kFramesInFlight;
		auto& dev = xrDX12::CDx12Device::Instance();
		const uint64_t retireFence = dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0;
		if (pIB->GrowDynamic(newTotalBytes, retireFence, L"xrDX12_DynIndexStream"))
		{
			Msg("* [DX12] Dynamic IB grew %u MB -> %u MB per frame (req=%u indices)",
				(mSize * sizeof(u16)) / (1024 * 1024), (newSliceIndices * sizeof(u16)) / (1024 * 1024), Count);
			mSize = newSliceIndices;
			frameBaseIndices = frameSlot * mSize;
			mPosition = 0;
			++mDiscardID;
			RCache.InvalidateDynamicIB(pIB);
		}
		else
		{
			Msg("! [DX12] Dynamic IB GrowDynamic failed (%u indices per frame)!", newSliceIndices);
			vOffset = 0;
			return nullptr;
		}
	}

	vOffset = frameBaseIndices + mPosition;
	return reinterpret_cast<u16*>(pIB->GetMappedPtr()) + vOffset;
}

void _IndexStream::Unlock(u32 RealCount)
{
	mPosition += RealCount;
}
