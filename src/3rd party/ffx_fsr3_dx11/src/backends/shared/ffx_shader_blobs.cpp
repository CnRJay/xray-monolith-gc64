// Minimal FidelityFX DX11 shader blob dispatcher (FSR 3.1.2 Upscaler only)
#include "ffx_shader_blobs.h"
#include "blob_accessors/ffx_fsr3upscaler_shaderblobs.h"
#include <string.h>

FfxErrorCode ffxGetPermutationBlobByIndex(
    FfxEffect effectId,
    FfxPass passId,
    FfxBindStage stageId,
    uint32_t permutationOptions,
    FfxShaderBlob* outBlob)
{
    (void)stageId;
    if (effectId == FFX_EFFECT_FSR3UPSCALER)
        return fsr3UpscalerGetPermutationBlobByIndex((FfxFsr3UpscalerPass)passId, permutationOptions, outBlob);

    memset(outBlob, 0, sizeof(FfxShaderBlob));
    return FFX_ERROR_INVALID_ARGUMENT;
}

FfxErrorCode ffxIsWave64(FfxEffect effectId, uint32_t permutationOptions, bool& isWave64)
{
    (void)effectId;
    (void)permutationOptions;
    isWave64 = false;
    return FFX_OK;
}
