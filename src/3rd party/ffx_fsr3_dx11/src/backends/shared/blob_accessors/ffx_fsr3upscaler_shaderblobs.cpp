// AMD FidelityFX FSR 3.1.2 DX11 SM 5.0 shader blob accessor (single Wave32 FP32 shader table; zero duplicate bloat)
#include <FidelityFX/host/ffx_util.h>
#include "ffx_fsr3upscaler_shaderblobs.h"
#include "fsr3upscaler/ffx_fsr3upscaler_private.h"

#include <ffx_fsr3upscaler_autogen_reactive_pass_permutations.h>
#include <ffx_fsr3upscaler_accumulate_pass_permutations.h>
#include <ffx_fsr3upscaler_luma_pyramid_pass_permutations.h>
#include <ffx_fsr3upscaler_prepare_reactivity_pass_permutations.h>
#include <ffx_fsr3upscaler_prepare_inputs_pass_permutations.h>
#include <ffx_fsr3upscaler_shading_change_pass_permutations.h>
#include <ffx_fsr3upscaler_rcas_pass_permutations.h>
#include <ffx_fsr3upscaler_shading_change_pyramid_pass_permutations.h>
#include <ffx_fsr3upscaler_luma_instability_pass_permutations.h>
#include <ffx_fsr3upscaler_debug_view_pass_permutations.h>

#include <string.h>

#if defined(POPULATE_PERMUTATION_KEY)
#undef POPULATE_PERMUTATION_KEY
#endif
#define POPULATE_PERMUTATION_KEY(options, key)                                                                \
key.index = 0;                                                                                                \
key.FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE = FFX_CONTAINS_FLAG(options, FSR3UPSCALER_SHADER_PERMUTATION_USE_LANCZOS_TYPE); \
key.FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT = FFX_CONTAINS_FLAG(options, FSR3UPSCALER_SHADER_PERMUTATION_HDR_COLOR_INPUT);             \
key.FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS = FFX_CONTAINS_FLAG(options, FSR3UPSCALER_SHADER_PERMUTATION_LOW_RES_MOTION_VECTORS); \
key.FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS = FFX_CONTAINS_FLAG(options, FSR3UPSCALER_SHADER_PERMUTATION_JITTER_MOTION_VECTORS); \
key.FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH = FFX_CONTAINS_FLAG(options, FSR3UPSCALER_SHADER_PERMUTATION_DEPTH_INVERTED);               \
key.FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING = FFX_CONTAINS_FLAG(options, FSR3UPSCALER_SHADER_PERMUTATION_ENABLE_SHARPENING);

#define DEFINE_FSR3_DX11_BLOB_GETTER(FnName, PassPrefix) \
static FfxShaderBlob FnName(uint32_t permutationOptions) \
{ \
    PassPrefix##_PermutationKey key; \
    POPULATE_PERMUTATION_KEY(permutationOptions, key); \
    const int32_t tableIndex = g_##PassPrefix##_IndirectionTable[key.index]; \
    return POPULATE_SHADER_BLOB_FFX(g_##PassPrefix##_PermutationInfo, tableIndex); \
}

DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetPrepareReactivityPassBlob, ffx_fsr3upscaler_prepare_reactivity_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetShadingChangePassBlob, ffx_fsr3upscaler_shading_change_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetAccumulatePassBlob, ffx_fsr3upscaler_accumulate_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetRCASPassBlob, ffx_fsr3upscaler_rcas_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetLumaPyramidPassBlob, ffx_fsr3upscaler_luma_pyramid_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetAutogenReactivePassBlob, ffx_fsr3upscaler_autogen_reactive_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetPrepareInputsPassBlob, ffx_fsr3upscaler_prepare_inputs_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetShadingChangePyramidPassBlob, ffx_fsr3upscaler_shading_change_pyramid_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetLumaInstabilityPassBlob, ffx_fsr3upscaler_luma_instability_pass)
DEFINE_FSR3_DX11_BLOB_GETTER(fsr3UpscalerGetDebugViewPassBlob, ffx_fsr3upscaler_debug_view_pass)

FfxErrorCode fsr3UpscalerGetPermutationBlobByIndex(
    FfxFsr3UpscalerPass passId,
    uint32_t permutationOptions,
    FfxShaderBlob* outBlob)
{
#define RETURN_FSR3_BLOB(FnCall) do { FfxShaderBlob blob = FnCall; memcpy(outBlob, &blob, sizeof(FfxShaderBlob)); return FFX_OK; } while (0)
    switch (passId)
    {
        case FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS:          RETURN_FSR3_BLOB(fsr3UpscalerGetPrepareInputsPassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY:      RETURN_FSR3_BLOB(fsr3UpscalerGetPrepareReactivityPassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE:          RETURN_FSR3_BLOB(fsr3UpscalerGetShadingChangePassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_ACCUMULATE:
        case FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN:      RETURN_FSR3_BLOB(fsr3UpscalerGetAccumulatePassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_RCAS:                    RETURN_FSR3_BLOB(fsr3UpscalerGetRCASPassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID:            RETURN_FSR3_BLOB(fsr3UpscalerGetLumaPyramidPassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_GENERATE_REACTIVE:       RETURN_FSR3_BLOB(fsr3UpscalerGetAutogenReactivePassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID:  RETURN_FSR3_BLOB(fsr3UpscalerGetShadingChangePyramidPassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_LUMA_INSTABILITY:        RETURN_FSR3_BLOB(fsr3UpscalerGetLumaInstabilityPassBlob(permutationOptions));
        case FFX_FSR3UPSCALER_PASS_DEBUG_VIEW:              RETURN_FSR3_BLOB(fsr3UpscalerGetDebugViewPassBlob(permutationOptions));
        default:
            memset(outBlob, 0, sizeof(FfxShaderBlob));
            return FFX_ERROR_INVALID_ARGUMENT;
    }
#undef RETURN_FSR3_BLOB
}

FfxErrorCode fsr3UpscalerIsWave64(uint32_t permutationOptions, bool& isWave64)
{
    (void)permutationOptions;
    isWave64 = false;
    return FFX_OK;
}
