// Clean DirectX 12 Backend for AMD FidelityFX SDK 1.1.0 (FSR 3.1.2 Upscaler)
// Matches the SDK 1.1.0 FfxInterface / FfxTypes / SM 5.0 DXBC shader blobs in ffx_fsr3_dx11.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <FidelityFX/host/ffx_interface.h>
#include <FidelityFX/host/ffx_util.h>
#include <FidelityFX/host/ffx_assert.h>
#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#include <ffx_shader_blobs.h>

#include <d3d12.h>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <vector>

namespace
{
	constexpr uint32_t kMaxResourcesPerContext = FFX_MAX_RESOURCE_COUNT;
	constexpr uint32_t kGpuRingDescriptors     = 8192u;
	constexpr uint32_t kCbUploadRingBytes      = 2u * 1024u * 1024u; // 2 MB per-frame ring
	constexpr uint32_t kMaxBarriers            = 64u;

	struct SBackendResourceDX12
	{
		ID3D12Resource*        resourcePtr = nullptr;
		FfxResourceDescription desc{};
		FfxResourceStates      initialState = FFX_RESOURCE_STATE_COMMON;
		FfxResourceStates      currentState = FFX_RESOURCE_STATE_COMMON;
		uint32_t               srvDescIndex = 0;
		uint32_t               uavDescIndex = 0;
		uint32_t               uavDescCount = 0;
		bool                   owned = false;
	};

	struct SPendingUploadDX12
	{
		ID3D12Resource* dstRes = nullptr;
		ID3D12Resource* uploadBuf = nullptr;
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		D3D12_RESOURCE_STATES targetState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	};

	struct SEffectContextDX12
	{
		uint32_t nextStaticResource = 0;
		uint32_t nextDynamicResource = 0;
		uint32_t nextStaticUav = 0;
		uint32_t nextDynamicUav = 0;
		bool     active = false;
	};

	struct SBackendContextDX12
	{
		uint32_t refCount = 0;
		uint32_t maxEffectContexts = 0;
		ID3D12Device* device = nullptr;
		uint32_t cbvSrvUavInc = 0;

		ID3D12DescriptorHeap* descHeapSrvCpu = nullptr;
		ID3D12DescriptorHeap* descHeapUavCpu = nullptr;
		ID3D12DescriptorHeap* descRingGpu = nullptr;
		uint32_t              ringCursor = 0;
		uint32_t              nullSrvIndex = 0;
		uint32_t              nullUavIndex = 0;

		ID3D12Resource* cbUploadBuf = nullptr;
		uint8_t*        cbUploadPtr = nullptr;
		uint32_t        cbUploadCursor = 0;

		FfxGpuJobDescription* pGpuJobs = nullptr;
		uint32_t              gpuJobCount = 0;

		D3D12_RESOURCE_BARRIER barriers[kMaxBarriers]{};
		uint32_t               barrierCount = 0;

		SBackendResourceDX12* pResources = nullptr;
		SEffectContextDX12*   pEffectContexts = nullptr;
		std::vector<SPendingUploadDX12>* pendingUploads = nullptr;
		std::vector<ID3D12Resource*>*    retiredUploads = nullptr;
	};

	D3D12_RESOURCE_STATES ToDx12State(FfxResourceStates state)
	{
		switch (state)
		{
		case FFX_RESOURCE_STATE_GENERIC_READ:       return D3D12_RESOURCE_STATE_GENERIC_READ;
		case FFX_RESOURCE_STATE_UNORDERED_ACCESS:   return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
		case FFX_RESOURCE_STATE_PIXEL_COMPUTE_READ: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		case FFX_RESOURCE_STATE_COMPUTE_READ:       return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
		case FFX_RESOURCE_STATE_PIXEL_READ:         return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		case FFX_RESOURCE_STATE_COPY_SRC:           return D3D12_RESOURCE_STATE_COPY_SOURCE;
		case FFX_RESOURCE_STATE_COPY_DEST:          return D3D12_RESOURCE_STATE_COPY_DEST;
		case FFX_RESOURCE_STATE_INDIRECT_ARGUMENT:  return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
		case FFX_RESOURCE_STATE_RENDER_TARGET:      return D3D12_RESOURCE_STATE_RENDER_TARGET;
		case FFX_RESOURCE_STATE_COMMON:
		default:                                    return D3D12_RESOURCE_STATE_COMMON;
		}
	}

	D3D12_TEXTURE_ADDRESS_MODE ToDx12Address(FfxAddressMode m)
	{
		switch (m)
		{
		case FFX_ADDRESS_MODE_WRAP:        return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		case FFX_ADDRESS_MODE_MIRROR:      return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
		case FFX_ADDRESS_MODE_CLAMP:       return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		case FFX_ADDRESS_MODE_BORDER:      return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
		case FFX_ADDRESS_MODE_MIRROR_ONCE: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
		default:                           return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		}
	}

	DXGI_FORMAT ConvertFormatSrv(DXGI_FORMAT fmt)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
		case DXGI_FORMAT_R32G32_TYPELESS:       return DXGI_FORMAT_R32G32_FLOAT;
		case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
		case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
		case DXGI_FORMAT_R32_TYPELESS:
		case DXGI_FORMAT_D32_FLOAT:             return DXGI_FORMAT_R32_FLOAT;
		case DXGI_FORMAT_R24G8_TYPELESS:
		case DXGI_FORMAT_D24_UNORM_S8_UINT:     return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		case DXGI_FORMAT_R32G8X24_TYPELESS:
		case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:  return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		case DXGI_FORMAT_R16_TYPELESS:
		case DXGI_FORMAT_D16_UNORM:             return DXGI_FORMAT_R16_UNORM;
		case DXGI_FORMAT_R8G8_TYPELESS:         return DXGI_FORMAT_R8G8_UNORM;
		case DXGI_FORMAT_R8_TYPELESS:           return DXGI_FORMAT_R8_UNORM;
		default:                                return fmt;
		}
	}

	DXGI_FORMAT ConvertFormatUav(DXGI_FORMAT fmt)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
		case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
		case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
		case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_R32_FLOAT;
		case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_FLOAT;
		case DXGI_FORMAT_R8G8_TYPELESS:         return DXGI_FORMAT_R8G8_UNORM;
		case DXGI_FORMAT_R8_TYPELESS:           return DXGI_FORMAT_R8_UNORM;
		default:                                return fmt;
		}
	}

	DXGI_FORMAT PatchFormat(DXGI_FORMAT nativeFmt, FfxSurfaceFormat ffxFmt)
	{
		if (nativeFmt == DXGI_FORMAT_R24G8_TYPELESS || nativeFmt == DXGI_FORMAT_D24_UNORM_S8_UINT)
			return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		if (nativeFmt == DXGI_FORMAT_R32G8X24_TYPELESS || nativeFmt == DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
			return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		if (nativeFmt == DXGI_FORMAT_R32_TYPELESS || nativeFmt == DXGI_FORMAT_D32_FLOAT)
			return DXGI_FORMAT_R32_FLOAT;
		if (nativeFmt == DXGI_FORMAT_R16_TYPELESS || nativeFmt == DXGI_FORMAT_D16_UNORM)
			return DXGI_FORMAT_R16_UNORM;
		if (ffxFmt != FFX_SURFACE_FORMAT_UNKNOWN)
		{
			const DXGI_FORMAT fromFfx = ffxGetDX12FormatFromSurfaceFormat(ffxFmt);
			if (fromFfx != DXGI_FORMAT_UNKNOWN)
				return fromFfx;
		}
		return nativeFmt;
	}

	void FlushBarriers(SBackendContextDX12* ctx, ID3D12GraphicsCommandList* cmd)
	{
		if (ctx->barrierCount > 0)
		{
			cmd->ResourceBarrier(ctx->barrierCount, ctx->barriers);
			ctx->barrierCount = 0;
		}
	}

	void AddBarrier(SBackendContextDX12* ctx, ID3D12GraphicsCommandList* cmd, int32_t resIdx, FfxResourceStates newState)
	{
		if (resIdx < 0)
			return;
		SBackendResourceDX12& r = ctx->pResources[resIdx];
		if (!r.resourcePtr)
			return;

		const D3D12_RESOURCE_STATES cur = ToDx12State(r.currentState);
		const D3D12_RESOURCE_STATES dst = ToDx12State(newState);

		if (cur == dst)
		{
			if (dst == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
			{
				if (ctx->barrierCount >= kMaxBarriers)
					FlushBarriers(ctx, cmd);
				D3D12_RESOURCE_BARRIER& b = ctx->barriers[ctx->barrierCount++];
				b = {};
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
				b.UAV.pResource = r.resourcePtr;
			}
			return;
		}

		if (ctx->barrierCount >= kMaxBarriers)
			FlushBarriers(ctx, cmd);
		D3D12_RESOURCE_BARRIER& b = ctx->barriers[ctx->barrierCount++];
		b = {};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = r.resourcePtr;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = cur;
		b.Transition.StateAfter = dst;
		r.currentState = newState;
	}

	uint32_t AllocRingSlots(SBackendContextDX12* ctx, uint32_t count)
	{
		if (ctx->ringCursor + count > kGpuRingDescriptors)
			ctx->ringCursor = 0;
		const uint32_t base = ctx->ringCursor;
		ctx->ringCursor += count;
		return base;
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(ID3D12DescriptorHeap* heap, uint32_t inc, uint32_t idx)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
		h.ptr += SIZE_T(idx) * SIZE_T(inc);
		return h;
	}

	D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(ID3D12DescriptorHeap* heap, uint32_t inc, uint32_t idx)
	{
		D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
		h.ptr += UINT64(idx) * UINT64(inc);
		return h;
	}

	FfxUInt32 GetSDKVersionDX12(FfxInterface*)
	{
		return FFX_SDK_MAKE_VERSION(FFX_SDK_VERSION_MAJOR, FFX_SDK_VERSION_MINOR, FFX_SDK_VERSION_PATCH);
	}

	FfxErrorCode GetDeviceCapabilitiesDX12(FfxInterface* backendInterface, FfxDeviceCapabilities* caps)
	{
		if (!backendInterface || !caps)
			return FFX_ERROR_INVALID_POINTER;
		// Our shared FSR 3.1.2 blobs are compiled for SM 5.0 Wave32 FP32 — report capabilities matching the blobs.
		caps->minimumSupportedShaderModel = FFX_SHADER_MODEL_5_1;
		caps->waveLaneCountMin = 32;
		caps->waveLaneCountMax = 32;
		caps->fp16Supported = false;
		caps->raytracingSupported = false;
		return FFX_OK;
	}

	FfxErrorCode CreateBackendContextDX12(FfxInterface* backendInterface, FfxUInt32* effectContextId)
	{
		if (!backendInterface || !effectContextId)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		ID3D12Device* dev = reinterpret_cast<ID3D12Device*>(backendInterface->device);
		if (!ctx || !dev)
			return FFX_ERROR_INVALID_POINTER;

		if (ctx->refCount == 0)
		{
			ctx->device = dev;
			ctx->cbvSrvUavInc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

			const uint32_t totalResSlots = ctx->maxEffectContexts * kMaxResourcesPerContext + 2u;

			D3D12_DESCRIPTOR_HEAP_DESC hd{};
			hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
			hd.NumDescriptors = totalResSlots;
			if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&ctx->descHeapSrvCpu))))
				return FFX_ERROR_BACKEND_API_ERROR;

			hd.NumDescriptors = totalResSlots * 16u;
			if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&ctx->descHeapUavCpu))))
				return FFX_ERROR_BACKEND_API_ERROR;

			hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			hd.NumDescriptors = kGpuRingDescriptors;
			if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&ctx->descRingGpu))))
				return FFX_ERROR_BACKEND_API_ERROR;

			// Populate dedicated null SRV and null UAV descriptors
			ctx->nullSrvIndex = totalResSlots - 1u;
			ctx->nullUavIndex = totalResSlots * 16u - 1u;
			{
				D3D12_SHADER_RESOURCE_VIEW_DESC ns{};
				ns.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
				ns.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
				ns.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
				ns.Texture2D.MipLevels = 1;
				dev->CreateShaderResourceView(nullptr, &ns, CpuHandle(ctx->descHeapSrvCpu, ctx->cbvSrvUavInc, ctx->nullSrvIndex));

				D3D12_UNORDERED_ACCESS_VIEW_DESC nu{};
				nu.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
				nu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
				dev->CreateUnorderedAccessView(nullptr, nullptr, &nu, CpuHandle(ctx->descHeapUavCpu, ctx->cbvSrvUavInc, ctx->nullUavIndex));
			}

			// Constant buffer upload ring
			D3D12_HEAP_PROPERTIES hp{};
			hp.Type = D3D12_HEAP_TYPE_UPLOAD;
			D3D12_RESOURCE_DESC bd{};
			bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			bd.Width = kCbUploadRingBytes;
			bd.Height = 1;
			bd.DepthOrArraySize = 1;
			bd.MipLevels = 1;
			bd.SampleDesc.Count = 1;
			bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd,
				D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&ctx->cbUploadBuf))))
				return FFX_ERROR_BACKEND_API_ERROR;

			D3D12_RANGE r{ 0, 0 };
			if (FAILED(ctx->cbUploadBuf->Map(0, &r, reinterpret_cast<void**>(&ctx->cbUploadPtr))))
				return FFX_ERROR_BACKEND_API_ERROR;

			ctx->pendingUploads = new std::vector<SPendingUploadDX12>();
			ctx->retiredUploads = new std::vector<ID3D12Resource*>();
		}

		for (uint32_t i = 0; i < ctx->maxEffectContexts; ++i)
		{
			if (!ctx->pEffectContexts[i].active)
			{
				ctx->pEffectContexts[i].active = true;
				// Reserve slot 0 as the NULL resource sentinel so internalIndex > 0 is valid for every resource
				ctx->pEffectContexts[i].nextStaticResource = i * kMaxResourcesPerContext + 1u;
				ctx->pEffectContexts[i].nextDynamicResource = (i + 1u) * kMaxResourcesPerContext - 1u;
				ctx->pEffectContexts[i].nextStaticUav = i * kMaxResourcesPerContext * 16u;
				ctx->pEffectContexts[i].nextDynamicUav = (i + 1u) * kMaxResourcesPerContext * 16u - 1u;
				*effectContextId = i;
				++ctx->refCount;
				return FFX_OK;
			}
		}
		return FFX_ERROR_OUT_OF_MEMORY;
	}

	FfxErrorCode DestroyBackendContextDX12(FfxInterface* backendInterface, FfxUInt32 effectContextId)
	{
		if (!backendInterface)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		if (!ctx || effectContextId >= ctx->maxEffectContexts)
			return FFX_ERROR_INVALID_ARGUMENT;

		ctx->pEffectContexts[effectContextId].active = false;
		if (ctx->refCount > 0)
			--ctx->refCount;

		if (ctx->refCount == 0)
		{
			if (ctx->pendingUploads)
			{
				for (auto& u : *ctx->pendingUploads)
					if (u.uploadBuf) u.uploadBuf->Release();
				delete ctx->pendingUploads;
				ctx->pendingUploads = nullptr;
			}
			if (ctx->retiredUploads)
			{
				for (auto* r : *ctx->retiredUploads)
					if (r) r->Release();
				delete ctx->retiredUploads;
				ctx->retiredUploads = nullptr;
			}
			if (ctx->cbUploadBuf)
			{
				ctx->cbUploadBuf->Unmap(0, nullptr);
				ctx->cbUploadBuf->Release();
				ctx->cbUploadBuf = nullptr;
				ctx->cbUploadPtr = nullptr;
			}
			if (ctx->descRingGpu)    { ctx->descRingGpu->Release(); ctx->descRingGpu = nullptr; }
			if (ctx->descHeapUavCpu) { ctx->descHeapUavCpu->Release(); ctx->descHeapUavCpu = nullptr; }
			if (ctx->descHeapSrvCpu) { ctx->descHeapSrvCpu->Release(); ctx->descHeapSrvCpu = nullptr; }
		}
		return FFX_OK;
	}

	void PopulateDescriptors(SBackendContextDX12* ctx, SBackendResourceDX12& r, uint32_t resIdx,
		uint32_t uavBaseIdx, uint32_t uavCount, const FfxResourceDescription& ffxDesc)
	{
		ID3D12Device* dev = ctx->device;
		const D3D12_RESOURCE_DESC rd = r.resourcePtr->GetDesc();
		const DXGI_FORMAT baseFmt = PatchFormat(rd.Format, ffxDesc.format);

		// SRV
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Format = ConvertFormatSrv(baseFmt);
		if (rd.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
		{
			srv.Format = DXGI_FORMAT_UNKNOWN;
			srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			srv.Buffer.FirstElement = 0;
			srv.Buffer.StructureByteStride = ffxDesc.stride ? ffxDesc.stride : 4u;
			srv.Buffer.NumElements = ffxDesc.size / srv.Buffer.StructureByteStride;
		}
		else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D)
		{
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
			srv.Texture1D.MipLevels = rd.MipLevels;
		}
		else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
		{
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
			srv.Texture3D.MipLevels = rd.MipLevels;
		}
		else
		{
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srv.Texture2D.MipLevels = rd.MipLevels;
		}
		dev->CreateShaderResourceView(r.resourcePtr, &srv, CpuHandle(ctx->descHeapSrvCpu, ctx->cbvSrvUavInc, resIdx));
		r.srvDescIndex = resIdx;

		// UAVs (one per mip if ALLOW_UNORDERED_ACCESS)
		r.uavDescIndex = uavBaseIdx;
		r.uavDescCount = uavCount;
		if ((rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) && uavCount > 0)
		{
			for (uint32_t m = 0; m < uavCount; ++m)
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
				uav.Format = ConvertFormatUav(baseFmt);
				if (rd.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
				{
					uav.Format = DXGI_FORMAT_UNKNOWN;
					uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
					uav.Buffer.FirstElement = 0;
					uav.Buffer.StructureByteStride = ffxDesc.stride ? ffxDesc.stride : 4u;
					uav.Buffer.NumElements = ffxDesc.size / uav.Buffer.StructureByteStride;
				}
				else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D)
				{
					uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D;
					uav.Texture1D.MipSlice = m;
				}
				else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
				{
					uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
					uav.Texture3D.MipSlice = m;
					uav.Texture3D.WSize = UINT(-1);
				}
				else
				{
					uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
					uav.Texture2D.MipSlice = m;
				}
				dev->CreateUnorderedAccessView(r.resourcePtr, nullptr, &uav,
					CpuHandle(ctx->descHeapUavCpu, ctx->cbvSrvUavInc, uavBaseIdx + m));
			}
		}
	}

	FfxErrorCode CreateResourceDX12(FfxInterface* backendInterface, const FfxCreateResourceDescription* createDesc,
		FfxUInt32 effectContextId, FfxResourceInternal* outResource)
	{
		if (!backendInterface || !createDesc || !outResource)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		auto& ec = ctx->pEffectContexts[effectContextId];
		if (ec.nextStaticResource >= ec.nextDynamicResource)
			return FFX_ERROR_OUT_OF_MEMORY;

		const uint32_t idx = ec.nextStaticResource++;
		outResource->internalIndex = int32_t(idx);

		D3D12_HEAP_PROPERTIES hp{};
		hp.Type = (createDesc->heapType == FFX_HEAP_TYPE_UPLOAD) ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_DEFAULT;

		D3D12_RESOURCE_DESC rd{};
		const auto& fdesc = createDesc->resourceDescription;
		rd.Format = ffxGetDX12FormatFromSurfaceFormat(fdesc.format);
		rd.SampleDesc.Count = 1;
		rd.MipLevels = (fdesc.mipCount > 0) ? uint16_t(fdesc.mipCount) : 1u;
		if (fdesc.type == FFX_RESOURCE_TYPE_TEXTURE2D && fdesc.mipCount == 0)
		{
			uint32_t m = 1, d = std::max(fdesc.width, fdesc.height);
			while (d > 1) { d >>= 1; ++m; }
			rd.MipLevels = uint16_t(m);
		}
		if (fdesc.usage & FFX_RESOURCE_USAGE_UAV)
			rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		if (fdesc.usage & FFX_RESOURCE_USAGE_RENDERTARGET)
			rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

		switch (fdesc.type)
		{
		case FFX_RESOURCE_TYPE_BUFFER:
			rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			rd.Width = fdesc.size;
			rd.Height = 1;
			rd.DepthOrArraySize = 1;
			rd.Format = DXGI_FORMAT_UNKNOWN;
			rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			rd.MipLevels = 1;
			break;
		case FFX_RESOURCE_TYPE_TEXTURE1D:
			rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
			rd.Width = fdesc.width;
			rd.Height = 1;
			rd.DepthOrArraySize = 1;
			break;
		case FFX_RESOURCE_TYPE_TEXTURE3D:
			rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
			rd.Width = fdesc.width;
			rd.Height = fdesc.height;
			rd.DepthOrArraySize = uint16_t(std::max(fdesc.depth, 1u));
			break;
		case FFX_RESOURCE_TYPE_TEXTURE2D:
		default:
			rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			rd.Width = fdesc.width;
			rd.Height = fdesc.height;
			rd.DepthOrArraySize = uint16_t(std::max(fdesc.depth, 1u));
			break;
		}

		const bool hasInitData = (createDesc->initData != nullptr && createDesc->initDataSize > 0);
		const D3D12_RESOURCE_STATES createState = hasInitData
			? D3D12_RESOURCE_STATE_COPY_DEST
			: ((hp.Type == D3D12_HEAP_TYPE_UPLOAD) ? D3D12_RESOURCE_STATE_GENERIC_READ : ToDx12State(createDesc->initalState));

		ID3D12Resource* res = nullptr;
		if (FAILED(ctx->device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, createState, nullptr, IID_PPV_ARGS(&res))))
			return FFX_ERROR_BACKEND_API_ERROR;

		if (createDesc->name)
			res->SetName(createDesc->name);

		SBackendResourceDX12& slot = ctx->pResources[idx];
		slot = {};
		slot.resourcePtr = res;
		slot.desc = fdesc;
		slot.desc.mipCount = rd.MipLevels;
		slot.initialState = createDesc->initalState;
		slot.currentState = createDesc->initalState;
		slot.owned = true;

		const uint32_t uavCount = (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ? rd.MipLevels : 0u;
		const uint32_t uavBase = ec.nextStaticUav;
		ec.nextStaticUav += uavCount;
		PopulateDescriptors(ctx, slot, idx, uavBase, uavCount, slot.desc);

		if (hasInitData)
		{
			D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
			UINT numRows = 0;
			UINT64 rowBytes = 0, totalBytes = 0;
			ctx->device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &numRows, &rowBytes, &totalBytes);

			D3D12_HEAP_PROPERTIES upHp{};
			upHp.Type = D3D12_HEAP_TYPE_UPLOAD;
			D3D12_RESOURCE_DESC upRd{};
			upRd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			upRd.Width = std::max<UINT64>(totalBytes, createDesc->initDataSize);
			upRd.Height = 1;
			upRd.DepthOrArraySize = 1;
			upRd.MipLevels = 1;
			upRd.SampleDesc.Count = 1;
			upRd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

			ID3D12Resource* upBuf = nullptr;
			if (SUCCEEDED(ctx->device->CreateCommittedResource(&upHp, D3D12_HEAP_FLAG_NONE, &upRd,
				D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upBuf))))
			{
				uint8_t* mapped = nullptr;
				D3D12_RANGE r{ 0, 0 };
				if (SUCCEEDED(upBuf->Map(0, &r, reinterpret_cast<void**>(&mapped))))
				{
					const uint8_t* src = static_cast<const uint8_t*>(createDesc->initData);
					const uint32_t srcRowPitch = (numRows > 0) ? (createDesc->initDataSize / numRows) : createDesc->initDataSize;
					const uint32_t copyRow = std::min<uint32_t>(srcRowPitch, uint32_t(fp.Footprint.RowPitch));
					for (UINT y = 0; y < numRows; ++y)
						std::memcpy(mapped + fp.Offset + SIZE_T(y) * fp.Footprint.RowPitch, src + SIZE_T(y) * srcRowPitch, copyRow);
					upBuf->Unmap(0, nullptr);
				}
				SPendingUploadDX12 pu{};
				pu.dstRes = res;
				pu.uploadBuf = upBuf;
				pu.footprint = fp;
				pu.targetState = ToDx12State(createDesc->initalState);
				ctx->pendingUploads->push_back(pu);
			}
		}

		return FFX_OK;
	}

	FfxErrorCode DestroyResourceDX12(FfxInterface* backendInterface, FfxResourceInternal resource, FfxUInt32)
	{
		if (!backendInterface || resource.internalIndex < 0)
			return FFX_OK;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		SBackendResourceDX12& slot = ctx->pResources[resource.internalIndex];
		if (slot.owned && slot.resourcePtr)
		{
			slot.resourcePtr->Release();
			slot.resourcePtr = nullptr;
			slot.owned = false;
		}
		return FFX_OK;
	}

	FfxErrorCode RegisterResourceDX12(FfxInterface* backendInterface, const FfxResource* inRes,
		FfxUInt32 effectContextId, FfxResourceInternal* outRes)
	{
		if (!backendInterface || !inRes || !outRes)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		auto& ec = ctx->pEffectContexts[effectContextId];
		if (!inRes->resource)
		{
			outRes->internalIndex = 0;
			return FFX_OK;
		}
		if (ec.nextDynamicResource <= ec.nextStaticResource)
			return FFX_ERROR_OUT_OF_MEMORY;

		const uint32_t idx = ec.nextDynamicResource--;
		outRes->internalIndex = int32_t(idx);

		SBackendResourceDX12& slot = ctx->pResources[idx];
		slot = {};
		slot.resourcePtr = reinterpret_cast<ID3D12Resource*>(inRes->resource);
		slot.desc = inRes->description;
		slot.initialState = inRes->state;
		slot.currentState = inRes->state;
		slot.owned = false;

		const D3D12_RESOURCE_DESC rd = slot.resourcePtr->GetDesc();
		const uint32_t uavCount = (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ? rd.MipLevels : 0u;
		uint32_t uavBase = 0;
		if (uavCount > 0)
		{
			uavBase = ec.nextDynamicUav - uavCount + 1u;
			ec.nextDynamicUav -= uavCount;
		}
		PopulateDescriptors(ctx, slot, idx, uavBase, uavCount, slot.desc);
		return FFX_OK;
	}

	FfxResource GetResourceDX12(FfxInterface* backendInterface, FfxResourceInternal res)
	{
		FfxResource out{};
		if (!backendInterface || res.internalIndex < 0)
			return out;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		const auto& slot = ctx->pResources[res.internalIndex];
		out.resource = slot.resourcePtr;
		out.description = slot.desc;
		out.state = slot.currentState;
		return out;
	}

	FfxResourceDescription GetResourceDescriptorDX12(FfxInterface* backendInterface, FfxResourceInternal res)
	{
		if (!backendInterface || res.internalIndex < 0)
			return FfxResourceDescription{};
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		return ctx->pResources[res.internalIndex].desc;
	}

	FfxErrorCode UnregisterResourcesDX12(FfxInterface* backendInterface, FfxCommandList commandList, FfxUInt32 effectContextId)
	{
		if (!backendInterface || !commandList)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		auto& ec = ctx->pEffectContexts[effectContextId];
		auto* cmd = reinterpret_cast<ID3D12GraphicsCommandList*>(commandList);

		const uint32_t endIdx = (effectContextId + 1u) * kMaxResourcesPerContext;
		for (uint32_t i = ec.nextDynamicResource + 1u; i < endIdx; ++i)
			AddBarrier(ctx, cmd, int32_t(i), ctx->pResources[i].initialState);
		FlushBarriers(ctx, cmd);

		ec.nextDynamicResource = (effectContextId + 1u) * kMaxResourcesPerContext - 1u;
		ec.nextDynamicUav = (effectContextId + 1u) * kMaxResourcesPerContext * 16u - 1u;
		return FFX_OK;
	}

	FfxErrorCode CreatePipelineDX12(FfxInterface* backendInterface, FfxEffect effect, FfxPass pass,
		uint32_t permutationOptions, const FfxPipelineDescription* desc, FfxUInt32, FfxPipelineState* outPipe)
	{
		if (!backendInterface || !desc || !outPipe)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);

		FfxShaderBlob blob{};
		if (backendInterface->fpGetPermutationBlobByIndex(effect, pass, FFX_BIND_COMPUTE_SHADER_STAGE, permutationOptions, &blob) != FFX_OK ||
			!blob.data || !blob.size)
			return FFX_ERROR_BACKEND_API_ERROR;

		// Build static samplers (space0, s0..sN-1)
		D3D12_STATIC_SAMPLER_DESC samplers[FFX_MAX_SAMPLERS]{};
		const uint32_t smpCount = uint32_t(std::min<size_t>(desc->samplerCount, FFX_MAX_SAMPLERS));
		for (uint32_t i = 0; i < smpCount; ++i)
		{
			auto& s = samplers[i];
			s.AddressU = ToDx12Address(desc->samplers[i].addressModeU);
			s.AddressV = ToDx12Address(desc->samplers[i].addressModeV);
			s.AddressW = ToDx12Address(desc->samplers[i].addressModeW);
			s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
			s.MaxAnisotropy = 16;
			s.MaxLOD = D3D12_FLOAT32_MAX;
			s.ShaderRegister = i;
			s.RegisterSpace = 0;
			s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
			switch (desc->samplers[i].filter)
			{
			case FFX_FILTER_TYPE_MINMAGMIP_POINT:       s.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT; break;
			case FFX_FILTER_TYPE_MINMAGLINEARMIP_POINT: s.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT; break;
			case FFX_FILTER_TYPE_MINMAGMIP_LINEAR:
			default:                                    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; break;
			}
		}

		// Compute contiguous space0 UAV & SRV slot spans (SM 5.0 DXBC always uses space0)
		uint32_t maxUavSlot = 0, uavTotal = 0;
		for (uint32_t i = 0; i < blob.uavTextureCount; ++i)
		{
			uavTotal += blob.boundUAVTextureCounts[i];
			maxUavSlot = std::max(maxUavSlot, blob.boundUAVTextures[i] + blob.boundUAVTextureCounts[i]);
		}
		for (uint32_t i = 0; i < blob.uavBufferCount; ++i)
		{
			uavTotal += blob.boundUAVBufferCounts[i];
			maxUavSlot = std::max(maxUavSlot, blob.boundUAVBuffers[i] + blob.boundUAVBufferCounts[i]);
		}
		const uint32_t uavSpan = uavTotal ? std::max(maxUavSlot, uavTotal) : 0u;

		uint32_t maxSrvSlot = 0, srvTotal = 0;
		for (uint32_t i = 0; i < blob.srvTextureCount; ++i)
		{
			srvTotal += blob.boundSRVTextureCounts[i];
			maxSrvSlot = std::max(maxSrvSlot, blob.boundSRVTextures[i] + blob.boundSRVTextureCounts[i]);
		}
		for (uint32_t i = 0; i < blob.srvBufferCount; ++i)
		{
			srvTotal += blob.boundSRVBufferCounts[i];
			maxSrvSlot = std::max(maxSrvSlot, blob.boundSRVBuffers[i] + blob.boundSRVBufferCounts[i]);
		}
		const uint32_t srvSpan = srvTotal ? std::max(maxSrvSlot, srvTotal) : 0u;

		D3D12_DESCRIPTOR_RANGE ranges[2]{};
		D3D12_ROOT_PARAMETER params[16]{};
		uint32_t rangeCount = 0;
		uint32_t paramCount = 0;

		if (uavSpan > 0)
		{
			auto& r = ranges[rangeCount];
			r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
			r.NumDescriptors = uavSpan;
			r.BaseShaderRegister = 0;
			r.RegisterSpace = 0;
			r.OffsetInDescriptorsFromTableStart = 0;

			auto& p = params[paramCount++];
			p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			p.DescriptorTable.NumDescriptorRanges = 1;
			p.DescriptorTable.pDescriptorRanges = &ranges[rangeCount++];
			p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		}
		if (srvSpan > 0)
		{
			auto& r = ranges[rangeCount];
			r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			r.NumDescriptors = srvSpan;
			r.BaseShaderRegister = 0;
			r.RegisterSpace = 0;
			r.OffsetInDescriptorsFromTableStart = 0;

			auto& p = params[paramCount++];
			p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			p.DescriptorTable.NumDescriptorRanges = 1;
			p.DescriptorTable.pDescriptorRanges = &ranges[rangeCount++];
			p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		}
		for (uint32_t i = 0; i < blob.cbvCount && paramCount < 16u; ++i)
		{
			auto& p = params[paramCount++];
			p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			p.Descriptor.ShaderRegister = blob.boundConstantBuffers[i];
			p.Descriptor.RegisterSpace = 0;
			p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
		}

		D3D12_ROOT_SIGNATURE_DESC rsDesc{};
		rsDesc.NumParameters = paramCount;
		rsDesc.pParameters = params;
		rsDesc.NumStaticSamplers = smpCount;
		rsDesc.pStaticSamplers = samplers;

		ID3DBlob* rsBlob = nullptr;
		ID3DBlob* errBlob = nullptr;
		HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob);
		if (errBlob) errBlob->Release();
		if (FAILED(hr) || !rsBlob)
		{
			if (rsBlob) rsBlob->Release();
			return FFX_ERROR_BACKEND_API_ERROR;
		}

		ID3D12RootSignature* rootSig = nullptr;
		hr = ctx->device->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig));
		rsBlob->Release();
		if (FAILED(hr))
			return FFX_ERROR_BACKEND_API_ERROR;

		D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
		psoDesc.pRootSignature = rootSig;
		psoDesc.CS.pShaderBytecode = blob.data;
		psoDesc.CS.BytecodeLength = blob.size;

		ID3D12PipelineState* pso = nullptr;
		hr = ctx->device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso));
		if (FAILED(hr))
		{
			rootSig->Release();
			return FFX_ERROR_BACKEND_API_ERROR;
		}

		*outPipe = {};
		outPipe->rootSignature = rootSig;
		outPipe->pipeline = pso;

		// Populate resource bindings for FidelityFX host name-matching
		outPipe->srvTextureCount = blob.srvTextureCount;
		for (uint32_t i = 0; i < blob.srvTextureCount; ++i)
		{
			outPipe->srvTextureBindings[i].slotIndex = blob.boundSRVTextures[i];
			outPipe->srvTextureBindings[i].bindCount = blob.boundSRVTextureCounts[i];
			MultiByteToWideChar(CP_UTF8, 0, blob.boundSRVTextureNames[i], -1, outPipe->srvTextureBindings[i].name, 64);
		}
		outPipe->uavTextureCount = blob.uavTextureCount;
		for (uint32_t i = 0; i < blob.uavTextureCount; ++i)
		{
			outPipe->uavTextureBindings[i].slotIndex = blob.boundUAVTextures[i];
			outPipe->uavTextureBindings[i].bindCount = blob.boundUAVTextureCounts[i];
			MultiByteToWideChar(CP_UTF8, 0, blob.boundUAVTextureNames[i], -1, outPipe->uavTextureBindings[i].name, 64);
		}
		outPipe->srvBufferCount = blob.srvBufferCount;
		for (uint32_t i = 0; i < blob.srvBufferCount; ++i)
		{
			outPipe->srvBufferBindings[i].slotIndex = blob.boundSRVBuffers[i];
			outPipe->srvBufferBindings[i].bindCount = blob.boundSRVBufferCounts[i];
			MultiByteToWideChar(CP_UTF8, 0, blob.boundSRVBufferNames[i], -1, outPipe->srvBufferBindings[i].name, 64);
		}
		outPipe->uavBufferCount = blob.uavBufferCount;
		for (uint32_t i = 0; i < blob.uavBufferCount; ++i)
		{
			outPipe->uavBufferBindings[i].slotIndex = blob.boundUAVBuffers[i];
			outPipe->uavBufferBindings[i].bindCount = blob.boundUAVBufferCounts[i];
			MultiByteToWideChar(CP_UTF8, 0, blob.boundUAVBufferNames[i], -1, outPipe->uavBufferBindings[i].name, 64);
		}
		outPipe->constCount = blob.cbvCount;
		for (uint32_t i = 0; i < blob.cbvCount; ++i)
		{
			outPipe->constantBufferBindings[i].slotIndex = blob.boundConstantBuffers[i];
			outPipe->constantBufferBindings[i].bindCount = blob.boundConstantBufferCounts[i];
			MultiByteToWideChar(CP_UTF8, 0, blob.boundConstantBufferNames[i], -1, outPipe->constantBufferBindings[i].name, 64);
		}
		return FFX_OK;
	}

	FfxErrorCode DestroyPipelineDX12(FfxInterface*, FfxPipelineState* pipe, FfxUInt32)
	{
		if (!pipe)
			return FFX_OK;
		if (pipe->pipeline)      { reinterpret_cast<ID3D12PipelineState*>(pipe->pipeline)->Release(); pipe->pipeline = nullptr; }
		if (pipe->rootSignature) { reinterpret_cast<ID3D12RootSignature*>(pipe->rootSignature)->Release(); pipe->rootSignature = nullptr; }
		if (pipe->cmdSignature)  { reinterpret_cast<ID3D12CommandSignature*>(pipe->cmdSignature)->Release(); pipe->cmdSignature = nullptr; }
		return FFX_OK;
	}

	FfxErrorCode ScheduleGpuJobDX12(FfxInterface* backendInterface, const FfxGpuJobDescription* job)
	{
		if (!backendInterface || !job)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		if (ctx->gpuJobCount >= ctx->maxEffectContexts * FFX_MAX_GPU_JOBS)
			return FFX_ERROR_OUT_OF_MEMORY;
		ctx->pGpuJobs[ctx->gpuJobCount++] = *job;
		return FFX_OK;
	}

	FfxErrorCode ExecuteGpuJobsDX12(FfxInterface* backendInterface, FfxCommandList commandList)
	{
		if (!backendInterface || !commandList)
			return FFX_ERROR_INVALID_POINTER;
		auto* ctx = static_cast<SBackendContextDX12*>(backendInterface->scratchBuffer);
		auto* cmd = reinterpret_cast<ID3D12GraphicsCommandList*>(commandList);
		ID3D12Device* dev = ctx->device;

		// Flush any one-shot initData uploads (e.g., Lanczos LUT) on the first active command list
		if (ctx->pendingUploads && !ctx->pendingUploads->empty())
		{
			for (auto& pu : *ctx->pendingUploads)
			{
				D3D12_TEXTURE_COPY_LOCATION dst{};
				dst.pResource = pu.dstRes;
				dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				dst.SubresourceIndex = 0;

				D3D12_TEXTURE_COPY_LOCATION src{};
				src.pResource = pu.uploadBuf;
				src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
				src.PlacedFootprint = pu.footprint;

				cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

				if (pu.targetState != D3D12_RESOURCE_STATE_COPY_DEST)
				{
					D3D12_RESOURCE_BARRIER b{};
					b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
					b.Transition.pResource = pu.dstRes;
					b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
					b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
					b.Transition.StateAfter = pu.targetState;
					cmd->ResourceBarrier(1, &b);
				}
				ctx->retiredUploads->push_back(pu.uploadBuf);
			}
			ctx->pendingUploads->clear();
		}

		ID3D12DescriptorHeap* heaps[1] = { ctx->descRingGpu };
		cmd->SetDescriptorHeaps(1, heaps);

		for (uint32_t j = 0; j < ctx->gpuJobCount; ++j)
		{
			const FfxGpuJobDescription& job = ctx->pGpuJobs[j];
			if (job.jobType == FFX_GPU_JOB_CLEAR_FLOAT)
			{
				const int32_t idx = job.clearJobDescriptor.target.internalIndex;
				AddBarrier(ctx, cmd, idx, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
				FlushBarriers(ctx, cmd);

				const auto& r = ctx->pResources[idx];
				if (r.resourcePtr && r.uavDescCount > 0)
				{
					const uint32_t gpuSlot = AllocRingSlots(ctx, 1u);
					const auto cpuSrc = CpuHandle(ctx->descHeapUavCpu, ctx->cbvSrvUavInc, r.uavDescIndex);
					dev->CopyDescriptorsSimple(1, CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, gpuSlot),
						cpuSrc, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
					cmd->ClearUnorderedAccessViewFloat(GpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, gpuSlot),
						cpuSrc, r.resourcePtr, job.clearJobDescriptor.color, 0, nullptr);
				}
			}
			else if (job.jobType == FFX_GPU_JOB_COPY)
			{
				const int32_t sIdx = job.copyJobDescriptor.src.internalIndex;
				const int32_t dIdx = job.copyJobDescriptor.dst.internalIndex;
				AddBarrier(ctx, cmd, sIdx, FFX_RESOURCE_STATE_COPY_SRC);
				AddBarrier(ctx, cmd, dIdx, FFX_RESOURCE_STATE_COPY_DEST);
				FlushBarriers(ctx, cmd);
				if (ctx->pResources[sIdx].resourcePtr && ctx->pResources[dIdx].resourcePtr)
					cmd->CopyResource(ctx->pResources[dIdx].resourcePtr, ctx->pResources[sIdx].resourcePtr);
			}
			else if (job.jobType == FFX_GPU_JOB_COMPUTE)
			{
				const auto& cj = job.computeJobDescriptor;
				const auto& pipe = cj.pipeline;

				// Transition all UAVs & SRVs first
				uint32_t uavSpan = 0;
				uint32_t uavFlatIdx = 0;
				for (uint32_t i = 0; i < pipe.uavTextureCount; ++i)
				{
					const uint32_t cnt = std::max(pipe.uavTextureBindings[i].bindCount, 1u);
					uavSpan = std::max(uavSpan, pipe.uavTextureBindings[i].slotIndex + cnt);
					for (uint32_t a = 0; a < cnt; ++a, ++uavFlatIdx)
					{
						if (cj.uavTextures[uavFlatIdx].internalIndex > 0)
							AddBarrier(ctx, cmd, cj.uavTextures[uavFlatIdx].internalIndex, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
					}
				}
				for (uint32_t i = 0; i < pipe.uavBufferCount; ++i)
				{
					uavSpan = std::max(uavSpan, pipe.uavBufferBindings[i].slotIndex + pipe.uavBufferBindings[i].bindCount);
					if (cj.uavBuffers[i].internalIndex > 0)
						AddBarrier(ctx, cmd, cj.uavBuffers[i].internalIndex, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
				}

				uint32_t srvSpan = 0;
				for (uint32_t i = 0; i < pipe.srvTextureCount; ++i)
				{
					srvSpan = std::max(srvSpan, pipe.srvTextureBindings[i].slotIndex + pipe.srvTextureBindings[i].bindCount);
					if (cj.srvTextures[i].internalIndex > 0)
						AddBarrier(ctx, cmd, cj.srvTextures[i].internalIndex, FFX_RESOURCE_STATE_COMPUTE_READ);
				}
				for (uint32_t i = 0; i < pipe.srvBufferCount; ++i)
				{
					srvSpan = std::max(srvSpan, pipe.srvBufferBindings[i].slotIndex + pipe.srvBufferBindings[i].bindCount);
					if (cj.srvBuffers[i].internalIndex > 0)
						AddBarrier(ctx, cmd, cj.srvBuffers[i].internalIndex, FFX_RESOURCE_STATE_COMPUTE_READ);
				}
				FlushBarriers(ctx, cmd);

				cmd->SetComputeRootSignature(reinterpret_cast<ID3D12RootSignature*>(pipe.rootSignature));
				cmd->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pipe.pipeline));

				uint32_t rootParam = 0;
				if (uavSpan > 0)
				{
					const uint32_t base = AllocRingSlots(ctx, uavSpan);
					const auto nullUav = CpuHandle(ctx->descHeapUavCpu, ctx->cbvSrvUavInc, ctx->nullUavIndex);
					for (uint32_t s = 0; s < uavSpan; ++s)
						dev->CopyDescriptorsSimple(1, CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base + s),
							nullUav, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

					uint32_t flatIdx = 0;
					for (uint32_t i = 0; i < pipe.uavTextureCount; ++i)
					{
						const uint32_t cnt = std::max(pipe.uavTextureBindings[i].bindCount, 1u);
						for (uint32_t a = 0; a < cnt; ++a, ++flatIdx)
						{
							const int32_t rIdx = cj.uavTextures[flatIdx].internalIndex;
							if (rIdx <= 0) continue;
							const auto& r = ctx->pResources[rIdx];
							const uint32_t mip = std::min(cj.uavTextureMips[flatIdx], r.uavDescCount ? (r.uavDescCount - 1u) : 0u);
							dev->CopyDescriptorsSimple(1,
								CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base + pipe.uavTextureBindings[i].slotIndex + a),
								CpuHandle(ctx->descHeapUavCpu, ctx->cbvSrvUavInc, r.uavDescIndex + mip),
								D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
						}
					}
					for (uint32_t i = 0; i < pipe.uavBufferCount; ++i)
					{
						const int32_t rIdx = cj.uavBuffers[i].internalIndex;
						if (rIdx <= 0) continue;
						const auto& r = ctx->pResources[rIdx];
						dev->CopyDescriptorsSimple(1,
							CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base + pipe.uavBufferBindings[i].slotIndex),
							CpuHandle(ctx->descHeapUavCpu, ctx->cbvSrvUavInc, r.uavDescIndex),
							D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
					}
					cmd->SetComputeRootDescriptorTable(rootParam++, GpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base));
				}

				if (srvSpan > 0)
				{
					const uint32_t base = AllocRingSlots(ctx, srvSpan);
					const auto nullSrv = CpuHandle(ctx->descHeapSrvCpu, ctx->cbvSrvUavInc, ctx->nullSrvIndex);
					for (uint32_t s = 0; s < srvSpan; ++s)
						dev->CopyDescriptorsSimple(1, CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base + s),
							nullSrv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

					for (uint32_t i = 0; i < pipe.srvTextureCount; ++i)
					{
						const int32_t rIdx = cj.srvTextures[i].internalIndex;
						if (rIdx <= 0) continue;
						const auto& r = ctx->pResources[rIdx];
						dev->CopyDescriptorsSimple(1,
							CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base + pipe.srvTextureBindings[i].slotIndex),
							CpuHandle(ctx->descHeapSrvCpu, ctx->cbvSrvUavInc, r.srvDescIndex),
							D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
					}
					for (uint32_t i = 0; i < pipe.srvBufferCount; ++i)
					{
						const int32_t rIdx = cj.srvBuffers[i].internalIndex;
						if (rIdx <= 0) continue;
						const auto& r = ctx->pResources[rIdx];
						dev->CopyDescriptorsSimple(1,
							CpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base + pipe.srvBufferBindings[i].slotIndex),
							CpuHandle(ctx->descHeapSrvCpu, ctx->cbvSrvUavInc, r.srvDescIndex),
							D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
					}
					cmd->SetComputeRootDescriptorTable(rootParam++, GpuHandle(ctx->descRingGpu, ctx->cbvSrvUavInc, base));
				}

				for (uint32_t i = 0; i < pipe.constCount; ++i)
				{
					const uint32_t bytes = cj.cbs[i].num32BitEntries * sizeof(uint32_t);
					const uint32_t aligned = (bytes + 255u) & ~255u;
					if (ctx->cbUploadCursor + aligned > kCbUploadRingBytes)
						ctx->cbUploadCursor = 0;
					std::memcpy(ctx->cbUploadPtr + ctx->cbUploadCursor, cj.cbs[i].data, bytes);
					cmd->SetComputeRootConstantBufferView(rootParam++, ctx->cbUploadBuf->GetGPUVirtualAddress() + ctx->cbUploadCursor);
					ctx->cbUploadCursor += aligned;
				}

				cmd->Dispatch(cj.dimensions[0], cj.dimensions[1], cj.dimensions[2]);
			}
		}

		ctx->gpuJobCount = 0;
		return FFX_OK;
	}
}

extern "C"
{
	size_t ffxGetScratchMemorySizeDX12(size_t maxContexts)
	{
		const size_t resBytes = FFX_ALIGN_UP(maxContexts * kMaxResourcesPerContext * sizeof(SBackendResourceDX12), sizeof(uint64_t));
		const size_t ctxBytes = FFX_ALIGN_UP(maxContexts * sizeof(SEffectContextDX12), sizeof(uint64_t));
		const size_t jobBytes = FFX_ALIGN_UP(maxContexts * FFX_MAX_GPU_JOBS * sizeof(FfxGpuJobDescription), sizeof(uint64_t));
		return FFX_ALIGN_UP(sizeof(SBackendContextDX12) + resBytes + ctxBytes + jobBytes, sizeof(uint64_t));
	}

	FfxDevice ffxGetDeviceDX12(ID3D12Device* dx12Device)
	{
		return reinterpret_cast<FfxDevice>(dx12Device);
	}

	FfxCommandList ffxGetCommandListDX12(ID3D12GraphicsCommandList* cmdList)
	{
		return reinterpret_cast<FfxCommandList>(cmdList);
	}

	DXGI_FORMAT ffxGetDX12FormatFromSurfaceFormat(FfxSurfaceFormat fmt)
	{
		switch (fmt)
		{
		case FFX_SURFACE_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_TYPELESS;
		case FFX_SURFACE_FORMAT_R32G32B32A32_UINT:     return DXGI_FORMAT_R32G32B32A32_UINT;
		case FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT:    return DXGI_FORMAT_R32G32B32A32_FLOAT;
		case FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT:    return DXGI_FORMAT_R16G16B16A16_FLOAT;
		case FFX_SURFACE_FORMAT_R32G32_FLOAT:          return DXGI_FORMAT_R32G32_FLOAT;
		case FFX_SURFACE_FORMAT_R32_UINT:              return DXGI_FORMAT_R32_UINT;
		case FFX_SURFACE_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_TYPELESS;
		case FFX_SURFACE_FORMAT_R8G8B8A8_UNORM:        return DXGI_FORMAT_R8G8B8A8_UNORM;
		case FFX_SURFACE_FORMAT_R8G8B8A8_SRGB:         return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
		case FFX_SURFACE_FORMAT_R8G8B8A8_SNORM:        return DXGI_FORMAT_R8G8B8A8_SNORM;
		case FFX_SURFACE_FORMAT_R11G11B10_FLOAT:       return DXGI_FORMAT_R11G11B10_FLOAT;
		case FFX_SURFACE_FORMAT_R10G10B10A2_UNORM:     return DXGI_FORMAT_R10G10B10A2_UNORM;
		case FFX_SURFACE_FORMAT_R16G16_FLOAT:          return DXGI_FORMAT_R16G16_FLOAT;
		case FFX_SURFACE_FORMAT_R16G16_UINT:           return DXGI_FORMAT_R16G16_UINT;
		case FFX_SURFACE_FORMAT_R16G16_SINT:           return DXGI_FORMAT_R16G16_SINT;
		case FFX_SURFACE_FORMAT_R16_FLOAT:             return DXGI_FORMAT_R16_FLOAT;
		case FFX_SURFACE_FORMAT_R16_UINT:              return DXGI_FORMAT_R16_UINT;
		case FFX_SURFACE_FORMAT_R16_UNORM:             return DXGI_FORMAT_R16_UNORM;
		case FFX_SURFACE_FORMAT_R16_SNORM:             return DXGI_FORMAT_R16_SNORM;
		case FFX_SURFACE_FORMAT_R8_UNORM:              return DXGI_FORMAT_R8_UNORM;
		case FFX_SURFACE_FORMAT_R8_UINT:               return DXGI_FORMAT_R8_UINT;
		case FFX_SURFACE_FORMAT_R8G8_UINT:             return DXGI_FORMAT_R8G8_UINT;
		case FFX_SURFACE_FORMAT_R8G8_UNORM:            return DXGI_FORMAT_R8G8_UNORM;
		case FFX_SURFACE_FORMAT_R32_FLOAT:             return DXGI_FORMAT_R32_FLOAT;
		default:                                       return DXGI_FORMAT_UNKNOWN;
		}
	}

	FfxSurfaceFormat ffxGetSurfaceFormatDX12(DXGI_FORMAT fmt)
	{
		switch (fmt)
		{
		case DXGI_FORMAT_R32G32B32A32_TYPELESS: return FFX_SURFACE_FORMAT_R32G32B32A32_TYPELESS;
		case DXGI_FORMAT_R32G32B32A32_FLOAT:    return FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT;
		case DXGI_FORMAT_R32G32B32A32_UINT:     return FFX_SURFACE_FORMAT_R32G32B32A32_UINT;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS:
		case DXGI_FORMAT_R16G16B16A16_FLOAT:    return FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT;
		case DXGI_FORMAT_R32G32_TYPELESS:
		case DXGI_FORMAT_R32G32_FLOAT:          return FFX_SURFACE_FORMAT_R32G32_FLOAT;
		case DXGI_FORMAT_R32G8X24_TYPELESS:
		case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
		case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
		case DXGI_FORMAT_R32_TYPELESS:
		case DXGI_FORMAT_D32_FLOAT:
		case DXGI_FORMAT_R32_FLOAT:             return FFX_SURFACE_FORMAT_R32_FLOAT;
		case DXGI_FORMAT_R24G8_TYPELESS:
		case DXGI_FORMAT_D24_UNORM_S8_UINT:
		case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return FFX_SURFACE_FORMAT_R32_UINT;
		case DXGI_FORMAT_R10G10B10A2_TYPELESS:
		case DXGI_FORMAT_R10G10B10A2_UNORM:     return FFX_SURFACE_FORMAT_R10G10B10A2_UNORM;
		case DXGI_FORMAT_R11G11B10_FLOAT:       return FFX_SURFACE_FORMAT_R11G11B10_FLOAT;
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return FFX_SURFACE_FORMAT_R8G8B8A8_TYPELESS;
		case DXGI_FORMAT_R8G8B8A8_UNORM:        return FFX_SURFACE_FORMAT_R8G8B8A8_UNORM;
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return FFX_SURFACE_FORMAT_R8G8B8A8_SRGB;
		case DXGI_FORMAT_R8G8B8A8_SNORM:        return FFX_SURFACE_FORMAT_R8G8B8A8_SNORM;
		case DXGI_FORMAT_R16G16_TYPELESS:
		case DXGI_FORMAT_R16G16_FLOAT:          return FFX_SURFACE_FORMAT_R16G16_FLOAT;
		case DXGI_FORMAT_R16G16_UINT:           return FFX_SURFACE_FORMAT_R16G16_UINT;
		case DXGI_FORMAT_R16G16_SINT:           return FFX_SURFACE_FORMAT_R16G16_SINT;
		case DXGI_FORMAT_R32_UINT:              return FFX_SURFACE_FORMAT_R32_UINT;
		case DXGI_FORMAT_R16_TYPELESS:
		case DXGI_FORMAT_R16_FLOAT:             return FFX_SURFACE_FORMAT_R16_FLOAT;
		case DXGI_FORMAT_R16_UINT:              return FFX_SURFACE_FORMAT_R16_UINT;
		case DXGI_FORMAT_D16_UNORM:
		case DXGI_FORMAT_R16_UNORM:             return FFX_SURFACE_FORMAT_R16_UNORM;
		case DXGI_FORMAT_R16_SNORM:             return FFX_SURFACE_FORMAT_R16_SNORM;
		case DXGI_FORMAT_R8G8_TYPELESS:
		case DXGI_FORMAT_R8G8_UNORM:            return FFX_SURFACE_FORMAT_R8G8_UNORM;
		case DXGI_FORMAT_R8G8_UINT:             return FFX_SURFACE_FORMAT_R8G8_UINT;
		case DXGI_FORMAT_R8_TYPELESS:
		case DXGI_FORMAT_R8_UNORM:              return FFX_SURFACE_FORMAT_R8_UNORM;
		case DXGI_FORMAT_R8_UINT:               return FFX_SURFACE_FORMAT_R8_UINT;
		default:                                return FFX_SURFACE_FORMAT_UNKNOWN;
		}
	}

	FfxResourceDescription ffxGetResourceDescriptionDX12(const ID3D12Resource* pResource, FfxResourceUsage additionalUsages)
	{
		FfxResourceDescription out{};
		if (!pResource)
			return out;
		const D3D12_RESOURCE_DESC rd = const_cast<ID3D12Resource*>(pResource)->GetDesc();
		out.format = ffxGetSurfaceFormatDX12(rd.Format);
		out.mipCount = rd.MipLevels;
		out.usage = additionalUsages;
		if (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
			out.usage = FfxResourceUsage(out.usage | FFX_RESOURCE_USAGE_UAV);
		if (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
			out.usage = FfxResourceUsage(out.usage | FFX_RESOURCE_USAGE_RENDERTARGET);
		if (rd.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
			out.usage = FfxResourceUsage(out.usage | FFX_RESOURCE_USAGE_DEPTHTARGET);

		if (rd.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
		{
			out.type = FFX_RESOURCE_TYPE_BUFFER;
			out.size = uint32_t(rd.Width);
			out.stride = 4u;
		}
		else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D)
		{
			out.type = FFX_RESOURCE_TYPE_TEXTURE1D;
			out.width = uint32_t(rd.Width);
			out.height = 1u;
			out.depth = 1u;
		}
		else if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
		{
			out.type = FFX_RESOURCE_TYPE_TEXTURE3D;
			out.width = uint32_t(rd.Width);
			out.height = rd.Height;
			out.depth = rd.DepthOrArraySize;
		}
		else
		{
			out.type = FFX_RESOURCE_TYPE_TEXTURE2D;
			out.width = uint32_t(rd.Width);
			out.height = rd.Height;
			out.depth = rd.DepthOrArraySize;
		}
		return out;
	}

	FfxResource ffxGetResourceDX12(const ID3D12Resource* dx12Resource, FfxResourceDescription desc,
		const wchar_t* name, FfxResourceStates state)
	{
		FfxResource r{};
		r.resource = const_cast<ID3D12Resource*>(dx12Resource);
		r.description = desc;
		r.state = state;
		if (name)
			wcsncpy_s(r.name, name, _TRUNCATE);
		return r;
	}

	FfxErrorCode ffxGetInterfaceDX12(FfxInterface* backendInterface, FfxDevice device,
		void* scratchBuffer, size_t scratchBufferSize, size_t maxContexts)
	{
		if (!backendInterface || !scratchBuffer)
			return FFX_ERROR_INVALID_POINTER;
		if (scratchBufferSize < ffxGetScratchMemorySizeDX12(maxContexts))
			return FFX_ERROR_INSUFFICIENT_MEMORY;

		backendInterface->fpGetSDKVersion = GetSDKVersionDX12;
		backendInterface->fpCreateBackendContext = CreateBackendContextDX12;
		backendInterface->fpGetDeviceCapabilities = GetDeviceCapabilitiesDX12;
		backendInterface->fpDestroyBackendContext = DestroyBackendContextDX12;
		backendInterface->fpCreateResource = CreateResourceDX12;
		backendInterface->fpDestroyResource = DestroyResourceDX12;
		backendInterface->fpGetResource = GetResourceDX12;
		backendInterface->fpRegisterResource = RegisterResourceDX12;
		backendInterface->fpUnregisterResources = UnregisterResourcesDX12;
		backendInterface->fpGetResourceDescription = GetResourceDescriptorDX12;
		backendInterface->fpCreatePipeline = CreatePipelineDX12;
		backendInterface->fpGetPermutationBlobByIndex = ffxGetPermutationBlobByIndex;
		backendInterface->fpDestroyPipeline = DestroyPipelineDX12;
		backendInterface->fpScheduleGpuJob = ScheduleGpuJobDX12;
		backendInterface->fpExecuteGpuJobs = ExecuteGpuJobsDX12;
		backendInterface->fpSwapChainConfigureFrameGeneration = [](FfxFrameGenerationConfig const*) -> FfxErrorCode { return FFX_OK; };

		backendInterface->scratchBuffer = scratchBuffer;
		backendInterface->scratchBufferSize = scratchBufferSize;
		backendInterface->device = device;

		auto* ctx = static_cast<SBackendContextDX12*>(scratchBuffer);
		std::memset(ctx, 0, sizeof(SBackendContextDX12));
		ctx->maxEffectContexts = uint32_t(maxContexts);

		uint8_t* ptr = static_cast<uint8_t*>(scratchBuffer) + FFX_ALIGN_UP(sizeof(SBackendContextDX12), sizeof(uint64_t));
		ctx->pResources = reinterpret_cast<SBackendResourceDX12*>(ptr);
		ptr += FFX_ALIGN_UP(maxContexts * kMaxResourcesPerContext * sizeof(SBackendResourceDX12), sizeof(uint64_t));
		ctx->pEffectContexts = reinterpret_cast<SEffectContextDX12*>(ptr);
		ptr += FFX_ALIGN_UP(maxContexts * sizeof(SEffectContextDX12), sizeof(uint64_t));
		ctx->pGpuJobs = reinterpret_cast<FfxGpuJobDescription*>(ptr);

		return FFX_OK;
	}
}
