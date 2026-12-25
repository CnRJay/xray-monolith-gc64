#include "stdafx.h"

#include "ResourceManager.h"
#include "../../xrEngine/shader_bus.h"
#if defined(USE_DX12)
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_buffer.h"
#include "../xrRenderDX12/dx12_rt.h"
#endif

void bus_alias(LPSTR out, u32 size, LPCSTR id, bool buffer, bool uint_rows);

#if defined(USE_DX11) || defined(USE_DX12)
CRT* bus_target_rt(const shared_str& id, bool prev);

#if defined(USE_DX12)
static float bus_half_to_float(u16 h)
{
	const u32 sign = (u32(h & 0x8000u)) << 16;
	const u32 exp = (h >> 10) & 0x1Fu;
	const u32 mant = h & 0x03FFu;
	u32 bits = 0;
	if (exp == 0)
	{
		if (mant == 0)
		{
			bits = sign;
		}
		else
		{
			u32 m = mant;
			int e = -14;
			while ((m & 0x0400u) == 0) { m <<= 1; --e; }
			m &= 0x03FFu;
			bits = sign | (u32(e + 127) << 23) | (m << 13);
		}
	}
	else if (exp == 31)
	{
		bits = sign | 0x7F800000u | (mant << 13);
	}
	else
	{
		bits = sign | ((exp + 112u) << 23) | (mant << 13);
	}
	float out = 0.f;
	CopyMemory(&out, &bits, sizeof(out));
	return out;
}

static void bus_transition_buffer(ID3D12GraphicsCommandList* cmd, xrDX12::CDx12Buffer* buf, D3D12_RESOURCE_STATES after)
{
	if (!cmd || !buf || !buf->GetResource())
		return;
	const D3D12_RESOURCE_STATES before = buf->GetState();
	if (before == after)
		return;
	D3D12_RESOURCE_BARRIER b{};
	b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b.Transition.pResource = buf->GetResource();
	b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	b.Transition.StateBefore = before;
	b.Transition.StateAfter = after;
	cmd->ResourceBarrier(1, &b);
	buf->SetState(after);
}
#endif

// one staging copy of a readback block and the frame, level and request it was taken for
struct bus_readback_slot
{
#if defined(USE_DX12)
	xrDX12::SGpuAllocation staging;
	u32 row_pitch = 0;
	u64 fence = 0;
#else
	ID3D11Resource* staging;
#endif
	u32 frame;
	u32 epoch;
	u32 generation;
	bool busy;
};

// the copies in flight for one readback lane, all in the format and size of the last copy
struct bus_readback_ring
{
	ShaderBus::lane* lane;
	bus_readback_slot slots[ShaderBus::readback_ring];
	DXGI_FORMAT format;
	u32 w;
	u32 h;
	bool warned;
};

static xr_vector<bus_readback_ring> bus_readback_rings;

static void bus_readback_free(bus_readback_ring& ring)
{
	for (u32 k = 0; k < ShaderBus::readback_ring; ++k)
	{
#if defined(USE_DX12)
		if (ring.slots[k].staging.IsValid())
		{
			const u64 retireFence = xrDX12::CDx12Device::Instance().IsCreated()
				? xrDX12::CDx12Device::Instance().GetCurrentFrameFenceTarget()
				: 0ull;
			if (retireFence > 0)
				xrDX12::CDx12Allocator::Instance().DeferRelease(ring.slots[k].staging, retireFence);
			else
				ring.slots[k].staging.Reset();
		}
		ring.slots[k].row_pitch = 0;
		ring.slots[k].fence = 0;
#else
		_RELEASE(ring.slots[k].staging);
#endif
		ring.slots[k].busy = false;
	}
}

static void bus_readback_land(ShaderBus::lane* l, u8 state, u32 frame)
{
	ShaderBus::lane_readback& r = *l->readback;
	if (state != ShaderBus::readback_ok)
		r.landed.clear();
	r.landed_state = state;
	r.landed_frame = frame;
	r.landed_new = true;
}

// the lane's ring, added on its first copy
static bus_readback_ring* bus_readback_ring_of(ShaderBus::lane* l)
{
	for (u32 k = 0; k < bus_readback_rings.size(); ++k)
		if (bus_readback_rings[k].lane == l)
			return &bus_readback_rings[k];
	bus_readback_rings.push_back(bus_readback_ring());
	bus_readback_ring* ring = &bus_readback_rings.back();
	ring->lane = l;
	return ring;
}

// a slot of the ring with no copy in flight, null while every slot holds one
static bus_readback_slot* bus_readback_take(bus_readback_ring& ring)
{
	for (u32 k = 0; k < ShaderBus::readback_ring; ++k)
		if (!ring.slots[k].busy)
			return &ring.slots[k];
	return nullptr;
}

// marks the slot in flight for this frame, level and request
static void bus_readback_sent(bus_readback_slot& slot, const ShaderBus::lane_readback& r)
{
	slot.frame = Device.GetRenderFrame();
	slot.epoch = ShaderBus::level_epoch();
	slot.generation = r.generation;
	slot.busy = true;
}

// copies one lane's block of res into a free staging slot of its ring
#if defined(USE_DX12)
static void bus_readback_copy(ShaderBus::lane* l, ID3D12Resource* res, xrDX12::CDx12RenderTarget* srcRt, bool isBackBuffer)
{
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	ID3D12Device* d3d = dev.GetDevice();
	if (!dev.IsFrameActive() || !cmd || !d3d || !res)
		return;

	const ShaderBus::lane_readback& r = *l->readback;
	const D3D12_RESOURCE_DESC desc = res->GetDesc();
	const bool readable = desc.SampleDesc.Count == 1 && (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
		desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
		desc.Format == DXGI_FORMAT_R16G16_FLOAT || desc.Format == DXGI_FORMAT_R16_FLOAT || desc.Format == DXGI_FORMAT_R32_FLOAT ||
		desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT || desc.Format == DXGI_FORMAT_R11G11B10_FLOAT);

	bus_readback_ring* ring = bus_readback_ring_of(l);

	if (!readable)
	{
		if (!ring->warned)
			Msg("! [SHADER-BUS] lane '%s' readback refused, the source is multisampled or in format %u",
			    l->id.c_str(), u32(desc.Format));
		ring->warned = true;
		bus_readback_land(l, ShaderBus::readback_refused, Device.GetRenderFrame());
		return;
	}

	const u32 descW = u32(desc.Width);
	const u32 descH = desc.Height;
	const u32 w = _min(u32(r.w), descW);
	const u32 h = _min(u32(r.h), descH);
	const u32 left = u32(clampr(int(r.x * float(descW)) - int(w / 2), 0, int(descW - w)));
	const u32 top = u32(clampr(int(r.y * float(descH)) - int(h / 2), 0, int(descH - h)));

	if (ring->format != desc.Format || ring->w != w || ring->h != h)
	{
		bus_readback_free(*ring);
		ring->format = desc.Format;
		ring->w = w;
		ring->h = h;
	}

	bus_readback_slot* slot = bus_readback_take(*ring);
	if (!slot)
		return;

	D3D12_RESOURCE_DESC regionDesc{};
	regionDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	regionDesc.Width = w;
	regionDesc.Height = h;
	regionDesc.DepthOrArraySize = 1;
	regionDesc.MipLevels = 1;
	regionDesc.Format = desc.Format;
	regionDesc.SampleDesc.Count = 1;
	regionDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
	UINT numRows = 0;
	UINT64 rowSizeInBytes = 0, totalBytes = 0;
	d3d->GetCopyableFootprints(&regionDesc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &totalBytes);

	if (!slot->staging.IsValid() || slot->staging.sizeBytes < totalBytes)
	{
		if (slot->staging.IsValid())
			xrDX12::CDx12Allocator::Instance().DeferRelease(slot->staging, dev.GetCurrentFrameFenceTarget());
		D3D12_RESOURCE_DESC bufDesc{};
		bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		bufDesc.Width = totalBytes;
		bufDesc.Height = 1;
		bufDesc.DepthOrArraySize = 1;
		bufDesc.MipLevels = 1;
		bufDesc.Format = DXGI_FORMAT_UNKNOWN;
		bufDesc.SampleDesc.Count = 1;
		bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (!xrDX12::CDx12Allocator::Instance().CreateResource(
			bufDesc, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, slot->staging, L"BusReadbackTex"))
			return;
	}

	const xrDX12::EResourceState prevState = srcRt ? srcRt->GetState() : xrDX12::EResourceState::RenderTarget;
	if (srcRt)
		srcRt->TransitionTo(cmd, xrDX12::EResourceState::CopySrc);
	else if (isBackBuffer)
		dev.TransitionTexture(cmd, res, xrDX12::EResourceState::RenderTarget, xrDX12::EResourceState::CopySrc);

	D3D12_TEXTURE_COPY_LOCATION dstLoc{};
	dstLoc.pResource = slot->staging.resource;
	dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	dstLoc.PlacedFootprint = footprint;

	D3D12_TEXTURE_COPY_LOCATION srcLoc{};
	srcLoc.pResource = res;
	srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	srcLoc.SubresourceIndex = 0;

	D3D12_BOX box = { left, top, 0, left + w, top + h, 1 };
	cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &box);

	if (srcRt)
		srcRt->TransitionTo(cmd, prevState == xrDX12::EResourceState::Undefined ? xrDX12::EResourceState::ShaderResourcePS : prevState);
	else if (isBackBuffer)
		dev.TransitionTexture(cmd, res, xrDX12::EResourceState::CopySrc, xrDX12::EResourceState::RenderTarget);

	slot->row_pitch = footprint.Footprint.RowPitch;
	slot->fence = dev.GetCurrentFrameFenceTarget();
	bus_readback_sent(*slot, r);
}
#else
static void bus_readback_copy(ShaderBus::lane* l, ID3D11Resource* res)
{
	const ShaderBus::lane_readback& r = *l->readback;
	D3D_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D*>(res)->GetDesc(&desc);
	const bool readable = desc.SampleDesc.Count == 1 && (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
		desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
		desc.Format == DXGI_FORMAT_R16G16_FLOAT || desc.Format == DXGI_FORMAT_R16_FLOAT || desc.Format == DXGI_FORMAT_R32_FLOAT ||
		desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT || desc.Format == DXGI_FORMAT_R11G11B10_FLOAT);

	bus_readback_ring* ring = bus_readback_ring_of(l);

	if (!readable)
	{
		if (!ring->warned)
			Msg("! [SHADER-BUS] lane '%s' readback refused, the source is multisampled or in format %u",
			    l->id.c_str(), u32(desc.Format));
		ring->warned = true;
		bus_readback_land(l, ShaderBus::readback_refused, Device.GetRenderFrame());
		return;
	}

	// the block stays inside the target, centred on the texel under x, y
	const u32 w = _min(u32(r.w), desc.Width);
	const u32 h = _min(u32(r.h), desc.Height);
	const u32 left = u32(clampr(int(r.x * float(desc.Width)) - int(w / 2), 0, int(desc.Width - w)));
	const u32 top = u32(clampr(int(r.y * float(desc.Height)) - int(h / 2), 0, int(desc.Height - h)));

	if (ring->format != desc.Format || ring->w != w || ring->h != h)
	{
		bus_readback_free(*ring);
		ring->format = desc.Format;
		ring->w = w;
		ring->h = h;
	}

	bus_readback_slot* slot = bus_readback_take(*ring);
	if (!slot)
		return;

	if (!slot->staging)
	{
		D3D_TEXTURE2D_DESC sd;
		sd.Width = w;
		sd.Height = h;
		sd.MipLevels = 1;
		sd.ArraySize = 1;
		sd.SampleDesc.Count = 1;
		sd.SampleDesc.Quality = 0;
		sd.Format = desc.Format;
		sd.Usage = D3D_USAGE_STAGING;
		sd.BindFlags = 0;
		sd.CPUAccessFlags = D3D_CPU_ACCESS_READ;
		sd.MiscFlags = 0;
		ID3D11Texture2D* staging = nullptr;
		if (FAILED(HW.pDevice->CreateTexture2D(&sd, 0, &staging)))
			return;
		slot->staging = staging;
	}

	D3D11_BOX box = { left, top, 0, left + w, top + h, 1 };
	HW.pContext->CopySubresourceRegion(slot->staging, 0, 0, 0, 0, res, 0, &box);
	bus_readback_sent(*slot, r);
}
#endif

static void bus_readback_copy_rows(ShaderBus::lane* l);

// copies the block of every armed lane reading this source, null reads the back buffer
#if defined(USE_DX12)
void bus_readback_capture(u32 source, ID3DBaseTexture* res)
{
	const xr_vector<ShaderBus::lane*>& lanes = ShaderBus::readbacks();
	if (lanes.empty())
		return;
	if (Device.m_SecondViewport.IsSVPFrame() || Device.m_SecondViewport.isCamReady)
		return;

	u32 first = 0;
	while (first < lanes.size() && lanes[first]->readback->source != source)
		++first;

	ID3D12Resource* srcRes = nullptr;
	xrDX12::CDx12RenderTarget* srcRt = nullptr;
	bool isBackBuffer = false;
	if (first < lanes.size())
	{
		if (!res)
		{
			srcRes = xrDX12::CDx12Device::Instance().GetCurrentBackBuffer();
			isBackBuffer = (srcRes != nullptr);
		}
		else
		{
			srcRt = res->renderTarget;
			srcRes = res->GetD3D12Resource();
		}
	}

	for (u32 i = first; srcRes && i < lanes.size(); ++i)
		if (lanes[i]->readback->source == source)
			bus_readback_copy(lanes[i], srcRes, srcRt, isBackBuffer);

	if (source != ShaderBus::readback_backbuffer)
		return;

	// targets copy after the frame's last pass, with the back buffer
	for (u32 i = 0; i < lanes.size(); ++i)
	{
		const ShaderBus::lane_readback& r = *lanes[i]->readback;
		if (r.source == ShaderBus::readback_buffer)
			bus_readback_copy_rows(lanes[i]);
		if (r.source != ShaderBus::readback_target && r.source != ShaderBus::readback_history)
			continue;
		CRT* rt = bus_target_rt(r.source_id, r.source == ShaderBus::readback_history);
		if (rt && rt->pSurface && rt->pSurface->renderTarget && rt->pSurface->renderTarget->GetResource())
			bus_readback_copy(lanes[i], rt->pSurface->renderTarget->GetResource(), rt->pSurface->renderTarget, false);
	}
}
#else
void bus_readback_capture(u32 source, ID3D11Resource* res)
{
	const xr_vector<ShaderBus::lane*>& lanes = ShaderBus::readbacks();
	if (lanes.empty())
		return;
	if (Device.m_SecondViewport.IsSVPFrame() || Device.m_SecondViewport.isCamReady)
		return;

	u32 first = 0;
	while (first < lanes.size() && lanes[first]->readback->source != source)
		++first;

	ID3DTexture2D* buffer = nullptr;
	if (first < lanes.size() && !res && SUCCEEDED(HW.m_pSwapChain->GetBuffer(0, __uuidof(ID3DTexture2D), (LPVOID*)&buffer)))
		res = buffer;

	for (u32 i = first; res && i < lanes.size(); ++i)
		if (lanes[i]->readback->source == source)
			bus_readback_copy(lanes[i], res);

	_RELEASE(buffer);

	if (source != ShaderBus::readback_backbuffer)
		return;

	// targets copy after the frame's last pass, with the back buffer
	for (u32 i = 0; i < lanes.size(); ++i)
	{
		const ShaderBus::lane_readback& r = *lanes[i]->readback;
		if (r.source == ShaderBus::readback_buffer)
			bus_readback_copy_rows(lanes[i]);
		if (r.source != ShaderBus::readback_target && r.source != ShaderBus::readback_history)
			continue;
		CRT* rt = bus_target_rt(r.source_id, r.source == ShaderBus::readback_history);
		if (rt && rt->pSurface)
			bus_readback_copy(lanes[i], rt->pSurface);
	}
}
#endif

// an unsigned float of five exponent bits and m mantissa bits
static float bus_small_float(u32 v, u32 m)
{
	const u32 e = v >> m;
	const u32 f = v & ((1u << m) - 1);
	if (e == 0)
		return float(f) / float(1u << (14 + m));
	const u32 bits = (e == 31 ? 255u << 23 : (e + 112) << 23) | (f << (23 - m));
	float out;
	CopyMemory(&out, &bits, sizeof(out));
	return out;
}

// decodes the copies the GPU has finished, oldest first, without waiting on one
void bus_readback_poll()
{
	if (bus_readback_rings.empty())
		return;

	for (u32 i = 0; i < bus_readback_rings.size();)
	{
		bus_readback_ring& ring = bus_readback_rings[i];
		ShaderBus::lane_readback& r = *ring.lane->readback;
		if (r.source == ShaderBus::readback_off)
		{
			r.landed_inflight = 0;
			bus_readback_free(ring);
			bus_readback_rings.erase(bus_readback_rings.begin() + i);
			continue;
		}
		++i;

		for (;;)
		{
			bus_readback_slot* slot = nullptr;
			for (u32 k = 0; k < ShaderBus::readback_ring; ++k)
				if (ring.slots[k].busy && (!slot || ring.slots[k].frame < slot->frame))
					slot = &ring.slots[k];
			if (!slot)
				break;

			if (slot->epoch != ShaderBus::level_epoch() || slot->generation != r.generation)
			{
				slot->busy = false;
				continue;
			}

#if defined(USE_DX12)
			auto& dev = xrDX12::CDx12Device::Instance();
			if (!dev.IsCreated() || dev.GetCompletedFence(xrDX12::EQueueType::Direct) < slot->fence)
				break;
			slot->busy = false;
			if (!slot->staging.IsValid())
			{
				bus_readback_land(ring.lane, ShaderBus::readback_lost, slot->frame);
				continue;
			}
			void* mappedData = nullptr;
			D3D12_RANGE readRange{ 0, static_cast<SIZE_T>(slot->staging.sizeBytes) };
			if (FAILED(slot->staging.resource->Map(0, &readRange, &mappedData)) || !mappedData)
			{
				bus_readback_land(ring.lane, ShaderBus::readback_lost, slot->frame);
				continue;
			}
			const u8* mappedBase = static_cast<const u8*>(mappedData);
			const u32 rowPitch = slot->row_pitch;
#else
			D3D11_MAPPED_SUBRESOURCE m;
			const HRESULT hr = HW.pContext->Map(slot->staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
			if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
				break;
			slot->busy = false;
			if (FAILED(hr))
			{
				bus_readback_land(ring.lane, ShaderBus::readback_lost, slot->frame);
				continue;
			}
			const u8* mappedBase = static_cast<const u8*>(m.pData);
			const u32 rowPitch = m.RowPitch;
#endif

			xr_vector<Fvector4>& out = r.landed;
			out.resize(ring.w * ring.h);
			for (u32 y = 0; y < ring.h; ++y)
			{
				const u8* src = mappedBase + y * rowPitch;
				Fvector4* dst = &out[y * ring.w];
				switch (ring.format)
				{
				case DXGI_FORMAT_R8G8B8A8_UNORM:
					for (u32 x = 0; x < ring.w; ++x)
						dst[x].set(src[x * 4] / 255.f, src[x * 4 + 1] / 255.f, src[x * 4 + 2] / 255.f, src[x * 4 + 3] / 255.f);
					break;
				case DXGI_FORMAT_R10G10B10A2_UNORM:
					for (u32 x = 0; x < ring.w; ++x)
					{
						const u32 v = ((const u32*)src)[x];
						dst[x].set(float(v & 1023) / 1023.f, float((v >> 10) & 1023) / 1023.f,
						           float((v >> 20) & 1023) / 1023.f, float(v >> 30) / 3.f);
					}
					break;
				case DXGI_FORMAT_R32G32B32A32_FLOAT:
				case DXGI_FORMAT_UNKNOWN:
					CopyMemory(dst, src, ring.w * 16);
					break;
				case DXGI_FORMAT_R32_FLOAT:
					for (u32 x = 0; x < ring.w; ++x)
						dst[x].set(((const float*)src)[x], 0.f, 0.f, 1.f);
					break;
				case DXGI_FORMAT_R16_FLOAT:
				case DXGI_FORMAT_R16G16_FLOAT:
				{
					const u32 n = ring.format == DXGI_FORMAT_R16G16_FLOAT ? 2 : 1;
					for (u32 x = 0; x < ring.w; ++x)
					{
						float v[2] = { 0.f, 0.f };
#if defined(USE_DX12)
						const u16* hsrc = reinterpret_cast<const u16*>(src) + x * n;
						for (u32 c = 0; c < n; ++c)
							v[c] = bus_half_to_float(hsrc[c]);
#else
						D3DXFloat16To32Array(v, (const D3DXFLOAT16*)src + x * n, n);
#endif
						dst[x].set(v[0], v[1], 0.f, 1.f);
					}
					break;
				}
				case DXGI_FORMAT_R11G11B10_FLOAT:
					for (u32 x = 0; x < ring.w; ++x)
					{
						const u32 v = ((const u32*)src)[x];
						dst[x].set(bus_small_float(v & 2047, 6), bus_small_float((v >> 11) & 2047, 6),
						           bus_small_float(v >> 22, 5), 1.f);
					}
					break;
				default:
#if defined(USE_DX12)
				{
					const u16* hsrc = reinterpret_cast<const u16*>(src);
					for (u32 x = 0; x < ring.w; ++x)
						dst[x].set(bus_half_to_float(hsrc[x * 4 + 0]), bus_half_to_float(hsrc[x * 4 + 1]),
						           bus_half_to_float(hsrc[x * 4 + 2]), bus_half_to_float(hsrc[x * 4 + 3]));
					break;
				}
#else
					D3DXFloat16To32Array(&dst->x, (const D3DXFLOAT16*)src, ring.w * 4);
					break;
#endif
				}
			}
#if defined(USE_DX12)
			D3D12_RANGE writeRange{ 0, 0 };
			slot->staging.resource->Unmap(0, &writeRange);
#else
			HW.pContext->Unmap(slot->staging, 0);
#endif

			if (r.reduce != ShaderBus::reduce_none)
			{
				Fvector4 acc = out[0];
				for (u32 t = 1; t < out.size(); ++t)
					for (u32 c = 0; c < 4; ++c)
					{
						float& a = (&acc.x)[c];
						const float v = (&out[t].x)[c];
						switch (r.reduce)
						{
						case ShaderBus::reduce_mean: a += v; break;
						case ShaderBus::reduce_min: a = _min(a, v); break;
						case ShaderBus::reduce_max: a = _max(a, v); break;
						}
					}
				if (r.reduce == ShaderBus::reduce_mean)
					acc.div(float(out.size()));
				out.resize(1);
				out[0] = acc;
			}
			bus_readback_land(ring.lane, ShaderBus::readback_ok, slot->frame);
		}

		u8 busy = 0;
		for (u32 k = 0; k < ShaderBus::readback_ring; ++k)
			busy += ring.slots[k].busy ? 1 : 0;
		r.landed_inflight = busy;
	}
}

// drops every copy in flight so no staging outlives a reset or the device
static void bus_readback_release()
{
	for (u32 i = 0; i < bus_readback_rings.size(); ++i)
	{
		bus_readback_free(bus_readback_rings[i]);
		bus_readback_land(bus_readback_rings[i].lane, ShaderBus::readback_none, 0);
		bus_readback_rings[i].lane->readback->landed_inflight = 0;
	}
}
#endif

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
// a buffer lane's GPU copy, its view behind $user$busbuf_<id> or $user$busbufu_<id> and the change it holds
struct bus_buffer_slot
{
	ShaderBus::lane* lane;
	ref_texture alias;
	ID3DBuffer* buffer;
	ID3DShaderResourceView* view;
#if defined(USE_DX11) || defined(USE_DX12)
	// the compute view of a buffer a compute pass writes, null for one the rows upload into
	ID3D11UnorderedAccessView* uav;
	// a uint buffer as one uint an element, four a row, for atomics
	ID3D11UnorderedAccessView* uav_scalar;
#endif
	bool gpu;
	bool args;
	u32 rows;
	u8 kind;
	u32 uploaded;
	u32 creates;
};

static xr_vector<bus_buffer_slot> bus_buffer_slots;

// recreates a buffer whose size or kind moved and uploads the rows of a lane that changed
static void bus_buffers_update()
{
	const xr_vector<ShaderBus::lane*>& lanes = ShaderBus::buffers();
	if (lanes.empty())
		return;

	for (u32 i = 0; i < lanes.size(); ++i)
	{
		ShaderBus::lane* l = lanes[i];
		bus_buffer_slot* slot = nullptr;
		for (u32 k = 0; k < bus_buffer_slots.size() && !slot; ++k)
			if (bus_buffer_slots[k].lane == l)
				slot = &bus_buffer_slots[k];
		if (!slot)
		{
			bus_buffer_slots.push_back(bus_buffer_slot());
			slot = &bus_buffer_slots.back();
			slot->lane = l;
		}

		if (slot->rows != l->buffer_bound || slot->kind != l->buffer_kind || slot->gpu != l->buffer_gpu || slot->args != l->buffer_args)
		{
			if (slot->alias)
				slot->alias->surface_set(nullptr);
#if defined(USE_DX11) || defined(USE_DX12)
			_RELEASE(slot->uav);
			_RELEASE(slot->uav_scalar);
#endif
			_RELEASE(slot->view);
			_RELEASE(slot->buffer);
			slot->rows = l->buffer_bound;
			slot->kind = l->buffer_kind;
			slot->gpu = l->buffer_gpu;
			slot->args = l->buffer_args;
			slot->uploaded = l->changes - 1;
			++slot->creates;

			const bool uint_rows = l->buffer_kind == ShaderBus::kind_uint;
			string_path alias;
			bus_alias(alias, sizeof(alias), l->id.c_str(), true, uint_rows);
			slot->alias.create(alias);

#if defined(USE_DX12)
			const DXGI_FORMAT fmt = uint_rows ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
			auto* buf = new xrDX12::CDx12Buffer();
			const bool made = buf->CreateTyped(l->buffer_bound, fmt, slot->gpu, slot->gpu && uint_rows, L"BusTypedBuffer");
			if (!made)
			{
				buf->Release();
				Msg("! [SHADER-BUS] lane '%s' buffer of %u rows could not be created", l->id.c_str(), l->buffer_bound);
				continue;
			}
			slot->buffer = buf;
			slot->view = xrDX12::SDx12SrvView::FromPersistentSrv(buf->GetSrvIndex());
			if (slot->gpu)
				slot->uav = xrDX12::SDx12UavView::FromPersistentUav(buf->GetUavIndex());
			if (slot->gpu && uint_rows)
				slot->uav_scalar = xrDX12::SDx12UavView::FromPersistentUav(buf->GetScalarUavIndex());
			slot->alias->view_set(nullptr, slot->view);

			// a buffer a compute pass writes starts at zero bits on every create, in either format
			if (slot->gpu)
			{
				auto& dev = xrDX12::CDx12Device::Instance();
				ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
				const u64 byteSize = u64(l->buffer_bound) * 16ull;
				if (dev.IsFrameActive() && cmd && byteSize > 0)
				{
					xrDX12::SUploadSlice slice = xrDX12::CDx12Allocator::Instance().AllocateUpload(dev.GetFrameIndex(), byteSize, 16);
					if (slice.IsValid())
					{
						ZeroMemory(slice.cpuPtr, static_cast<size_t>(byteSize));
						bus_transition_buffer(cmd, buf, D3D12_RESOURCE_STATE_COPY_DEST);
						cmd->CopyBufferRegion(buf->GetResource(), 0, slice.resource, slice.offset, byteSize);
						bus_transition_buffer(cmd, buf, D3D12_RESOURCE_STATE_GENERIC_READ);
					}
				}
			}
#else
			D3D_BUFFER_DESC bd = {};
			bd.ByteWidth = l->buffer_bound * 16;
			bd.Usage = D3D_USAGE_DEFAULT;
			bd.BindFlags = D3D_BIND_SHADER_RESOURCE;
			D3D_SHADER_RESOURCE_VIEW_DESC vd = {};
			vd.Format = uint_rows ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
			vd.ViewDimension = D3D_SRV_DIMENSION_BUFFER;
			vd.Buffer.NumElements = l->buffer_bound;
#if defined(USE_DX11)
			if (slot->gpu)
				bd.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
			if (slot->args)
				bd.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
			ud.Format = vd.Format;
			ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ud.Buffer.NumElements = l->buffer_bound;
			D3D11_UNORDERED_ACCESS_VIEW_DESC us = ud;
			us.Format = DXGI_FORMAT_R32_UINT;
			us.Buffer.NumElements = l->buffer_bound * 4;
			const bool made = SUCCEEDED(HW.pDevice->CreateBuffer(&bd, nullptr, &slot->buffer)) &&
				SUCCEEDED(HW.pDevice->CreateShaderResourceView(slot->buffer, &vd, &slot->view)) &&
				(!slot->gpu || SUCCEEDED(HW.pDevice->CreateUnorderedAccessView(slot->buffer, &ud, &slot->uav))) &&
				(!slot->gpu || !uint_rows || SUCCEEDED(HW.pDevice->CreateUnorderedAccessView(slot->buffer, &us, &slot->uav_scalar)));
#else
			const bool made = SUCCEEDED(HW.pDevice->CreateBuffer(&bd, nullptr, &slot->buffer)) &&
				SUCCEEDED(HW.pDevice->CreateShaderResourceView(slot->buffer, &vd, &slot->view));
#endif
			if (!made)
			{
				Msg("! [SHADER-BUS] lane '%s' buffer of %u rows could not be created", l->id.c_str(), l->buffer_bound);
#if defined(USE_DX11)
				_RELEASE(slot->uav);
				_RELEASE(slot->uav_scalar);
#endif
				_RELEASE(slot->view);
				_RELEASE(slot->buffer);
				continue;
			}
			slot->alias->view_set(slot->buffer, slot->view);
#if defined(USE_DX11)
			// a buffer a compute pass writes starts at zero bits on every create, in either format
			static const UINT zero[4] = {};
			if (slot->uav)
				HW.pContext->ClearUnorderedAccessViewUint(slot->uav, zero);
#endif
#endif
		}

		if (slot->buffer && !slot->gpu && slot->uploaded != l->changes && !l->rows_bound.empty())
		{
			const u32 uploadBytes = _min(u32(l->rows_bound.size()), l->buffer_bound) * 16;
#if defined(USE_DX12)
			auto& dev = xrDX12::CDx12Device::Instance();
			ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
			if (dev.IsFrameActive() && cmd && uploadBytes > 0)
			{
				xrDX12::SUploadSlice slice = xrDX12::CDx12Allocator::Instance().AllocateUpload(dev.GetFrameIndex(), uploadBytes, 16);
				if (slice.IsValid())
				{
					CopyMemory(slice.cpuPtr, &l->rows_bound[0], uploadBytes);
					bus_transition_buffer(cmd, slot->buffer, D3D12_RESOURCE_STATE_COPY_DEST);
					cmd->CopyBufferRegion(slot->buffer->GetResource(), 0, slice.resource, slice.offset, uploadBytes);
					bus_transition_buffer(cmd, slot->buffer, D3D12_RESOURCE_STATE_GENERIC_READ);
					slot->uploaded = l->changes;
				}
			}
#else
			D3D_BOX box = { 0, 0, 0, uploadBytes, 1, 1 };
			HW.pContext->UpdateSubresource(slot->buffer, 0, &box, &l->rows_bound[0], 0, 0);
			slot->uploaded = l->changes;
#endif
		}
	}
}

// drops every GPU copy so none outlives a reset or the device, the next Begin recreates them
static void bus_buffers_release()
{
	for (u32 i = 0; i < bus_buffer_slots.size(); ++i)
	{
		bus_buffer_slot& slot = bus_buffer_slots[i];
		if (slot.alias)
			slot.alias->surface_set(nullptr);
#if defined(USE_DX11) || defined(USE_DX12)
		_RELEASE(slot.uav);
		_RELEASE(slot.uav_scalar);
#endif
		_RELEASE(slot.view);
		_RELEASE(slot.buffer);
		slot.rows = 0;
	}
}

#if defined(USE_DX11) || defined(USE_DX12)
// the slot of a lane id, one per lane, null for a lane that never had a buffer
static const bus_buffer_slot* bus_buffer_find(const shared_str& id)
{
	for (u32 i = 0; i < bus_buffer_slots.size(); ++i)
		if (bus_buffer_slots[i].lane->id.equal(id))
			return &bus_buffer_slots[i];
	return nullptr;
}

// the UAV, rows and alias of a buffer lane, false for a lane with no buffer
bool bus_buffer_uav(const shared_str& id, bool scalar, ID3D11UnorderedAccessView*& uav, u32& rows, CTexture*& alias)
{
	const bus_buffer_slot* slot = bus_buffer_find(id);
	if (!slot || !slot->rows)
		return false;
	uav = scalar ? slot->uav_scalar : slot->uav;
	rows = slot->rows;
	alias = slot->alias._get();
	return true;
}

#if defined(USE_DX12)
xrDX12::CDx12Buffer* bus_buffer_dx12(const shared_str& id)
{
	const bus_buffer_slot* slot = bus_buffer_find(id);
	return (slot && slot->rows) ? slot->buffer : nullptr;
}
#endif

// the buffer a compute pass of the owner dispatches from, null until it holds the row
ID3DBuffer* bus_buffer_args(const shared_str& id, const shared_str& owner, u32 row)
{
	const bus_buffer_slot* slot = bus_buffer_find(id);
	if (!slot || !slot->rows)
		return nullptr;
	return slot->args && row < slot->rows && slot->kind == ShaderBus::kind_uint && slot->lane->owner.equal(owner) ? slot->buffer : nullptr;
}

// copies the rows a lane reads from a buffer lane into a free staging slot of its ring
static void bus_readback_copy_rows(ShaderBus::lane* l)
{
	const ShaderBus::lane_readback& r = *l->readback;
	const bus_buffer_slot* buffer = bus_buffer_find(r.source_id);
	if (!buffer || !buffer->buffer || r.first >= buffer->rows)
		return;
	const u32 count = _min(u32(r.count), buffer->rows - r.first);

	bus_readback_ring* ring = bus_readback_ring_of(l);
	if (buffer->kind == ShaderBus::kind_uint && r.reduce != ShaderBus::reduce_none)
	{
		if (!ring->warned)
			Msg("! [SHADER-BUS] lane '%s' readback refused, a reduce of uint rows", l->id.c_str());
		ring->warned = true;
		bus_readback_land(l, ShaderBus::readback_refused, Device.GetRenderFrame());
		return;
	}

	if (ring->format != DXGI_FORMAT_UNKNOWN || ring->w != count)
	{
		bus_readback_free(*ring);
		ring->format = DXGI_FORMAT_UNKNOWN;
		ring->w = count;
		ring->h = 1;
	}

	bus_readback_slot* slot = bus_readback_take(*ring);
	if (!slot)
		return;

#if defined(USE_DX12)
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!dev.IsFrameActive() || !cmd)
		return;
	const u64 byteSize = u64(count) * 16ull;
	if (!slot->staging.IsValid() || slot->staging.sizeBytes < byteSize)
	{
		if (slot->staging.IsValid())
			xrDX12::CDx12Allocator::Instance().DeferRelease(slot->staging, dev.GetCurrentFrameFenceTarget());
		D3D12_RESOURCE_DESC bd{};
		bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		bd.Width = byteSize;
		bd.Height = 1;
		bd.DepthOrArraySize = 1;
		bd.MipLevels = 1;
		bd.Format = DXGI_FORMAT_UNKNOWN;
		bd.SampleDesc.Count = 1;
		bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (!xrDX12::CDx12Allocator::Instance().CreateResource(
			bd, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, slot->staging, L"BusReadbackBuf"))
			return;
	}
	const D3D12_RESOURCE_STATES prevState = buffer->buffer->GetState();
	bus_transition_buffer(cmd, buffer->buffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
	cmd->CopyBufferRegion(slot->staging.resource, 0, buffer->buffer->GetResource(), u64(r.first) * 16ull, byteSize);
	bus_transition_buffer(cmd, buffer->buffer, prevState == D3D12_RESOURCE_STATE_COMMON ? D3D12_RESOURCE_STATE_GENERIC_READ : prevState);
	slot->row_pitch = u32(byteSize);
	slot->fence = dev.GetCurrentFrameFenceTarget();
#else
	if (!slot->staging)
	{
		const D3D11_BUFFER_DESC sd = { count * 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
		ID3D11Buffer* staging = nullptr;
		if (FAILED(HW.pDevice->CreateBuffer(&sd, 0, &staging)))
			return;
		slot->staging = staging;
	}

	D3D11_BOX box = { r.first * 16, 0, 0, (r.first + count) * 16, 1, 1 };
	HW.pContext->CopySubresourceRegion(slot->staging, 0, 0, 0, 0, buffer->buffer, 0, &box);
#endif
	bus_readback_sent(*slot, r);
}
#endif

// a script render target and its history copy
struct bus_target_slot
{
	ShaderBus::target_spec spec;
	ref_rt cur;
	ref_rt prev;
	bool uav;
	u32 clears;
	u32 copied_frame;
};

static xr_vector<bus_target_slot> bus_target_slots;
static u32 bus_targets_serial = u32(-1);
static u32 bus_targets_epoch = u32(-1);
static u32 bus_target_clear_serial = 0;

// the target formats in the order of ShaderBus::target_format_name and their texel bytes
static const struct
{
	D3DFORMAT format;
	u32 bytes;
} bus_target_formats[ShaderBus::target_format_count] =
{
	{ D3DFMT_A8R8G8B8, 4 },
	{ D3DFMT_A2R10G10B10, 4 },
	{ D3DFMT_V16U16, 4 },
	{ D3DFMT_G16R16F, 4 },
	{ D3DFMT_R16F, 2 },
	{ D3DFMT_R32F, 4 },
	{ D3DFMT_A16B16G16R16F, 8 },
	{ D3DFMT_A32B32G32R32F, 16 },
};

static D3DFORMAT bus_target_format(u8 format)
{
	return bus_target_formats[format].format;
}

static u32 bus_target_texel_bytes(u8 format)
{
	return bus_target_formats[format].bytes;
}

// fills the target and its history with the clear value and moves its clear count
static void bus_target_clear(bus_target_slot& s)
{
#if defined(USE_DX12)
	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (dev.IsFrameActive() && cmd)
	{
		if (s.cur && s.cur->pSurface && s.cur->pSurface->renderTarget)
			s.cur->pSurface->renderTarget->ClearColor(cmd, &s.spec.clear.x);
		if (s.prev && s.prev->pSurface && s.prev->pSurface->renderTarget)
			s.prev->pSurface->renderTarget->ClearColor(cmd, &s.spec.clear.x);
		if (s.spec.mips)
		{
			if (s.cur && s.cur->pSurface && s.cur->pSurface->renderTarget)
			{
				RCache.unbind_texture(&*s.cur->pTexture);
				s.cur->pSurface->renderTarget->GenerateMips(cmd);
			}
			if (s.prev && s.prev->pSurface && s.prev->pSurface->renderTarget)
			{
				RCache.unbind_texture(&*s.prev->pTexture);
				s.prev->pSurface->renderTarget->GenerateMips(cmd);
			}
		}
	}
#else
	if (s.cur && s.cur->pRT)
		HW.pContext->ClearRenderTargetView(s.cur->pRT, &s.spec.clear.x);
	if (s.prev && s.prev->pRT)
		HW.pContext->ClearRenderTargetView(s.prev->pRT, &s.spec.clear.x);
	// every level holds the clear until the first write
	if (s.spec.mips)
	{
		if (s.cur && s.cur->pTexture && s.cur->pTexture->get_SRView())
		{
			RCache.unbind_texture(&*s.cur->pTexture);
			HW.pContext->GenerateMips(s.cur->pTexture->get_SRView());
		}
		if (s.prev && s.prev->pTexture && s.prev->pTexture->get_SRView())
		{
			RCache.unbind_texture(&*s.prev->pTexture);
			HW.pContext->GenerateMips(s.prev->pTexture->get_SRView());
		}
	}
#endif
	s.clears = ++bus_target_clear_serial;
}

// drops every target so none outlives a reset or the device, the next Begin recreates them
static void bus_targets_release()
{
	bus_target_slots.clear();
	bus_targets_serial = u32(-1);
	bus_targets_epoch = u32(-1);
}

// creates, keeps or drops a target per live spec and clears every target on a level change
static void bus_targets_update()
{
	const u32 serial = ShaderBus::targets_serial();
	const u32 epoch = ShaderBus::level_epoch();
	if (serial == bus_targets_serial && epoch == bus_targets_epoch)
		return;

	const bool level_changed = epoch != bus_targets_epoch;
	bus_targets_serial = serial;
	bus_targets_epoch = epoch;

	xr_vector<ShaderBus::target_spec> specs;
	xr_vector<ShaderBus::pass_spec> passes;
	ShaderBus::targets_copy(specs, passes);

	// slots left in the old list when it goes out of scope are destroyed
	xr_vector<bus_target_slot> old_slots;
	old_slots.swap(bus_target_slots);

	for (u32 i = 0; i < specs.size(); ++i)
	{
		const ShaderBus::target_spec& t = specs[i];
		ShaderBus::gpu_status status = {};
		if (t.released)
		{
			status.state = ShaderBus::gpu_released;
			ShaderBus::set_gpu_status(t.id, status);
			continue;
		}

		u32 w = t.width, h = t.height;
		ShaderBus::target_extent(t.size, w, h);

		bus_target_slot* old = nullptr;
		for (u32 k = 0; k < old_slots.size() && !old; ++k)
			if (old_slots[k].spec.id == t.id)
				old = &old_slots[k];

		// a compute writer of the same owner needs the target as a UAV, a disabled one still counts
		bool uav = false;
		for (u32 k = 0; k < passes.size() && !uav; ++k)
			if (!passes[k].released && passes[k].cs.size() && passes[k].owner == t.owner)
				for (u32 o = 0; o < passes[k].output_count; ++o)
					uav = uav || passes[k].outputs[o] == t.id;

		if (old && old->spec.generation == t.generation && old->cur->dwWidth == w && old->cur->dwHeight == h &&
			old->uav == uav)
		{
			bus_target_slots.push_back(*old);
			if (level_changed)
				bus_target_clear(bus_target_slots.back());
		}
		else
		{
			// the old surfaces go first so the names are free for the new size
			if (old)
			{
				old->cur.destroy();
				old->prev.destroy();
			}

			bus_target_slot s = {};
			s.spec = t;
			string_path name;
			bus_alias(name, sizeof(name), t.id.c_str(), false, false);
			s.uav = uav;
#if defined(USE_DX11) || defined(USE_DX12)
			s.cur.create(name, w, h, bus_target_format(t.format), 1, uav, t.mips);
#else
			s.cur.create(name, w, h, bus_target_format(t.format), 1, t.mips);
#endif
			if (t.history)
			{
				xr_strcat(name, ShaderBus::history_suffix);
#if defined(USE_DX11) || defined(USE_DX12)
				s.prev.create(name, w, h, bus_target_format(t.format), 1, false, t.mips);
#else
				s.prev.create(name, w, h, bus_target_format(t.format), 1, t.mips);
#endif
			}
			bus_target_clear(s);
			bus_target_slots.push_back(s);
		}

		status.state = ShaderBus::gpu_ready;
		status.width = w;
		status.height = h;
		status.bytes = ShaderBus::target_texels(w, h, t.mips) * bus_target_texel_bytes(t.format) * (t.history ? 2 : 1);
		ShaderBus::set_gpu_status(t.id, status);
	}
}

static bus_target_slot* bus_target_find(const shared_str& id)
{
	for (u32 i = 0; i < bus_target_slots.size(); ++i)
		if (bus_target_slots[i].spec.id == id)
			return &bus_target_slots[i];
	return nullptr;
}

// the target of a lane id, prev for its history copy, null for none
CRT* bus_target_rt(const shared_str& id, bool prev)
{
	bus_target_slot* s = bus_target_find(id);
	return s ? (prev ? s->prev._get() : s->cur._get()) : nullptr;
}

// copies the target into its history once per main frame, before its first writer
void bus_target_rotate(const shared_str& id)
{
	bus_target_slot* s = bus_target_find(id);
	if (!s || !s->cur || !s->prev || !s->cur->pSurface || !s->prev->pSurface)
		return;
	const u32 curFrame = Device.GetRenderFrame();
	if (s->copied_frame == curFrame || Device.m_SecondViewport.IsSVPFrame())
		return;

	RCache.set_RT(nullptr);
	RCache.unbind_texture(&*s->prev->pTexture);
#if defined(USE_DX12)
	auto& dev = xrDX12::CDx12Device::Instance();
	if (dev.IsFrameActive() && dev.GetCommandList() && s->prev->pSurface->renderTarget && s->cur->pSurface->renderTarget)
		s->prev->pSurface->renderTarget->CopyFrom(dev.GetCommandList(), *s->cur->pSurface->renderTarget);
#else
	HW.pContext->CopyResource(s->prev->pSurface, s->cur->pSurface);
#endif
	s->copied_frame = curFrame;
}

// moves on every clear of the target or create of the buffer, 0 for none
u32 bus_target_clears(const shared_str& id)
{
	bus_target_slot* s = bus_target_find(id);
#if defined(USE_DX11) || defined(USE_DX12)
	const bus_buffer_slot* buffer = s ? nullptr : bus_buffer_find(id);
	if (buffer)
		return buffer->creates;
#endif
	return s ? s->clears : 0;
}

void bus_passes_update();
void bus_passes_release();

// frees every bus resource and forgets the slots before the device goes
void bus_device_destroy()
{
	bus_buffers_release();
	bus_buffer_slots.clear();
#if defined(USE_DX11) || defined(USE_DX12)
	bus_readback_release();
	bus_readback_rings.clear();
#endif
	bus_targets_release();
	bus_passes_release();
}

// frees every bus resource and keeps the slots, so the next frame recreates them
void bus_device_reset()
{
	bus_buffers_release();
#if defined(USE_DX11) || defined(USE_DX12)
	bus_readback_release();
#endif
	bus_targets_release();
	bus_passes_release();
}

void bus_frame_begin()
{
	bus_buffers_update();
	bus_targets_update();
	bus_passes_update();
}
#endif

