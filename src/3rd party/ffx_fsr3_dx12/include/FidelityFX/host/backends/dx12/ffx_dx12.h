#pragma once

#include <d3d12.h>
#include <FidelityFX/host/ffx_interface.h>

#if defined(__cplusplus)
extern "C" {
#endif

FFX_API size_t ffxGetScratchMemorySizeDX12(size_t maxContexts);

FFX_API FfxErrorCode ffxGetInterfaceDX12(
    FfxInterface* backendInterface,
    FfxDevice device,
    void* scratchBuffer,
    size_t scratchBufferSize,
    size_t maxContexts);

FFX_API FfxDevice ffxGetDeviceDX12(ID3D12Device* dx12Device);
FFX_API FfxCommandList ffxGetCommandListDX12(ID3D12GraphicsCommandList* cmdList);

FFX_API FfxResourceDescription ffxGetResourceDescriptionDX12(
    const ID3D12Resource* pResource,
    FfxResourceUsage additionalUsages = FFX_RESOURCE_USAGE_READ_ONLY);

FFX_API FfxResource ffxGetResourceDX12(
    const ID3D12Resource* dx12Resource,
    FfxResourceDescription ffxResDescription,
    const wchar_t* ffxResName,
    FfxResourceStates state = FFX_RESOURCE_STATE_COMPUTE_READ);

FFX_API DXGI_FORMAT ffxGetDX12FormatFromSurfaceFormat(FfxSurfaceFormat surfaceFormat);
FFX_API FfxSurfaceFormat ffxGetSurfaceFormatDX12(DXGI_FORMAT format);

#if defined(__cplusplus)
}
#endif
