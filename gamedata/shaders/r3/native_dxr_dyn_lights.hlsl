// ============================================================================
// Native DX12 DXR 1.1 Ray-Traced Dynamic Light Soft Shadows (SM 6.6 DXIL)
// ============================================================================
// Replaces rasterized shadow maps for nearby dynamic point & spot lights
// (campfires, lamps, flashlights) with hardware area-light soft RayQuery shadows
// calibrated 1:1 to Enhanced Shaders / SSS 24 / Atmospherics v2.69 PBR BRDF
// (and vanilla Anomaly's pre-albedo accumulator automatically!).
//  - CSMain:    Evaluates top contributing RT shadowed lights per pixel with
//               STBN-jittered area-light shadow rays (true soft penumbras!)
//  - CSDenoise: Depth/normal edge-stopping bilateral spatial filter + additive
//               blend into rt_Accumulator

#include "native_dxr_common.hlsli"

cbuffer DxrDynLightRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_colSrvIdx;
    uint g_mvSrvIdx;
    uint g_stbnSrvIdx;
    uint g_rtLightsSrvIdx;   // StructuredBuffer<DxrWorldLightGPU> (RT-handled shadowed lights)
    uint g_inRawSrvIdx;      // CSDenoise: raw diffuse+spec RT light lighting
    uint g_outUavIdx;        // CSMain: raw UAV | CSDenoise: denoised out UAV
    uint g_accumUavIdx;      // CSDenoise: rt_Accumulator (read-modify-write additive!)
    uint g_width;
    uint g_height;
    uint g_lightCount;
    uint g_frameIndex;
    uint g_flags;            // bit0=stereoNormals, bit1=dlssRR, bits2..3=quality, bit4=pbrAccum
    uint g_smpLinearWrapIdx;
    uint g_pad0;
};

cbuffer DxrDynLightPassCB : register(b1)
{
    row_major float4x4 mInvView;
    float4 vProjParams;      // P00, P11, P20, P21
    float4 vScreenInv;       // 1/W, 1/H, 0, 0
};

cbuffer DxrDynLightSceneCB : register(b2)
{
    DxrSceneCBData g_scene;
};

float3 DxrEvalPbrBRDF(float3 N, float3 V, float3 L, float3 linAlbedo, float roughness, float metal, bool isFlora)
{
    float ndl = saturate(dot(N, L));
    float ndv = max(dot(N, V), 0.001f);

    float3 F0 = lerp(float3(0.04f, 0.04f, 0.04f), linAlbedo, metal);
    float3 H = normalize(V + L);
    float ndh = saturate(dot(N, H));
    float vdh = saturate(dot(V, H));

    // GGX NDF + Smith Schlick-GGX + Schlick Fresnel (matches Enhanced Shaders / Atmos Lit_BRDF)
    float a = max(roughness * roughness, 0.04f);
    float a2 = a * a;
    float d = ndh * ndh * (a2 - 1.0f) + 1.0f;
    float D = a2 / max(DXR_PI * d * d, 1e-5f);
    float k = (roughness + 1.0f);
    k = (k * k) * 0.125f;
    float G = (ndv / (ndv * (1.0f - k) + k)) * (ndl / (ndl * (1.0f - k) + k));
    float3 F = F0 + (1.0f - F0) * pow(1.0f - vdh, 5.0f);
    float3 spec = min((D * G * F) / max(4.0f * ndv * max(ndl, 0.001f), 1e-4f), float3(4.0f, 4.0f, 4.0f));

    float3 kD = (1.0f - F) * (1.0f - metal);
    // Match Enhanced Shaders / Atmos Lit_BRDF energy normalization (PI-cancelled diffuse)
    float3 diff = kD * linAlbedo;

    float3 res = (diff + spec * 1.35f) * ndl;
    if (isFlora)
    {
        // Warm subsurface scattering through grass & bushes around campfires
        float sss = pow(saturate(dot(V, -L)), 3.0f) * 0.45f + saturate(-dot(N, L)) * 0.25f;
        res += linAlbedo * (sss * 0.55f);
    }
    return res;
}

void DxrSelectTopDynLights(
    StructuredBuffer<DxrWorldLightGPU> lights,
    uint lightCount,
    uint maxTraced,
    float3 worldPos,
    float3 worldN,
    bool isFlora,
    out uint topIdx[6],
    out float topScore[6])
{
    [unroll]
    for (uint z = 0u; z < 6u; ++z)
    {
        topIdx[z] = 0u;
        topScore[z] = 0.0f;
    }

    uint count = min(lightCount, 32u);
    [loop]
    for (uint li = 0u; li < count; ++li)
    {
        DxrWorldLightGPU L = lights[li];
        float3 toL = L.posRange.xyz - worldPos;
        float distSq = dot(toL, toL);
        float effRange = max(L.posRange.w * 0.95f, 0.1f);
        if (distSq >= effRange * effRange || distSq < 1e-4f)
            continue;

        float dist = sqrt(distSq);
        float3 lDir = toL / dist;
        float ndl = isFlora ? (saturate(dot(worldN, lDir)) * 0.75f + 0.25f) : saturate(dot(worldN, lDir));
        if (ndl <= 0.002f)
            continue;

        // Exact X-Ray / Enhanced Shaders plight_local attenuation: SRGBToLinear(saturate(1 - r^2 / R^2))
        float attLin = saturate(1.0f - distSq / (effRange * effRange));
        float att = pow(attLin, 2.2f);
        if (att <= 0.001f)
            continue;

        if (L.colorType.w > 0.5f)
        {
            float spotCos = dot(-lDir, L.dirCone.xyz);
            float spotAtt = saturate((spotCos - L.dirCone.w) * L.extra.x);
            if (spotAtt <= 0.002f)
                continue;
            att *= spotAtt * spotAtt;
        }

        float3 linCol = pow(max(L.colorType.rgb, 0.0f), 2.2f);
        float score = dot(linCol, float3(0.2126f, 0.7152f, 0.0722f)) * att * ndl;
        if (score <= 0.0005f)
            continue;

        uint worstSlot = 0u;
        float worstVal = topScore[0];
        [unroll]
        for (uint k = 1u; k < 6u; ++k)
        {
            if (k < maxTraced && topScore[k] < worstVal)
            {
                worstVal = topScore[k];
                worstSlot = k;
            }
        }
        if (score > worstVal)
        {
            topScore[worstSlot] = score;
            topIdx[worstSlot] = li;
        }
    }
}

// Pass 1: Trace soft area-light RayQuery shadow rays ONLY and output demodulated
// per-channel shadow visibility (rgb=vis[0..1], a=litValid). Never blurs albedo/normals/spec!
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    RWTexture2D<float4> outRaw = ResourceDescriptorHeap[g_outUavIdx];
    if (g_lightCount == 0u)
    {
        outRaw[id.xy] = float4(1.0f, 1.0f, 1.0f, 0.0f);
        return;
    }

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > 180.0f || isnan(viewZ) || isinf(viewZ))
    {
        outRaw[id.xy] = float4(1.0f, 1.0f, 1.0f, 0.0f);
        return;
    }

    Texture2D<float4> mvTex   = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    StructuredBuffer<DxrWorldLightGPU> lights = ResourceDescriptorHeap[g_rtLightsSrvIdx];
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
    SamplerState smpLinearWrap = SamplerDescriptorHeap[g_smpLinearWrapIdx];

    float mvz = mvTex.Load(int3(id.xy, 0)).b;
    bool isHud = DxrIsHudTag(mvz);
    float mtl = DxrUnpackMtl(gpos.w);
    bool isFlora = DxrIsFloraMtl(mtl) || DxrIsFloraTag(mvz);

    float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, g_flags & 1u);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    uint quality = (g_flags >> 2u) & 3u;
    uint maxTraced = (quality >= 2u) ? 6u : ((quality == 1u) ? 4u : 3u);

    uint  topIdx[6];
    float topScore[6];
    DxrSelectTopDynLights(lights, g_lightCount, maxTraced, worldPos, worldN, isFlora, topIdx, topScore);

    float3 unshSum = float3(0.0f, 0.0f, 0.0f);
    float3 shSum   = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (uint k = 0u; k < maxTraced; ++k)
    {
        if (topScore[k] <= 0.0f)
            continue;

        DxrWorldLightGPU L = lights[topIdx[k]];
        float3 toL = L.posRange.xyz - worldPos;
        float distSq = dot(toL, toL);
        float dist = sqrt(max(distSq, 1e-6f));
        float3 lDir = toL / dist;
        float effRange = max(L.posRange.w * 0.95f, 0.1f);

        float attLin = saturate(1.0f - distSq / (effRange * effRange));
        float att = pow(attLin, 2.2f);
        if (L.colorType.w > 0.5f)
        {
            float spotCos = dot(-lDir, L.dirCone.xyz);
            float spotAtt = saturate((spotCos - L.dirCone.w) * L.extra.x);
            att *= spotAtt * spotAtt;
        }
        float ndl = isFlora ? (saturate(dot(worldN, lDir)) * 0.75f + 0.25f) : saturate(dot(worldN, lDir));
        float3 wCol = pow(max(L.colorType.rgb, 0.0f), 2.2f) * (att * ndl);

        float vis = 1.0f;
        bool isPoint = (L.colorType.w <= 0.5f);
        float endpointClear = isPoint ? 0.72f : 0.25f;
        if (!isHud && dist > endpointClear + 0.15f)
        {
            float3 lT, lB;
            DxrBuildOrthonormalBasis(lDir, lT, lB);
            float4 rnd = stbnTex.Load(int4((id.x + k * 11u) & 31u, (id.y + k * 17u) & 31u, (g_frameIndex + k * 23u) & 63u, 0));
            float angle = rnd.x * 6.2831853f;
            float rad = sqrt(rnd.y) * max(L.extra.y, 0.06f);
            float3 lightCenter = L.posRange.xyz + (isPoint ? float3(0.0f, 0.18f, 0.0f) : float3(0.0f, 0.0f, 0.0f));
            float3 targetPos = lightCenter + (lT * cos(angle) + lB * sin(angle)) * rad;

            float grazing = 1.0f - saturate(dot(worldN, lDir));
            float nBias = (0.075f + 0.0028f * viewZ) * (1.0f + grazing * 1.5f);
            float3 origin = worldPos + worldN * nBias + lDir * 0.06f;
            float3 rayVec = targetPos - origin;
            float rayLen = length(rayVec);
            float traceMax = rayLen - endpointClear;
            if (traceMax > 0.05f)
            {
                float hitT;
                bool occluded = DxrTraceShadowOccluded(
                    tlas, origin, rayVec / max(rayLen, 1e-4f), 0.03f, traceMax, DXR_LIGHT_RAY_FLAGS,
                    g_scene, smpLinearWrap, hitT);
                vis = occluded ? 0.0f : 1.0f;
            }
        }

        unshSum += wCol;
        shSum   += wCol * vis;
    }

    float maxUnsh = max(unshSum.r, max(unshSum.g, unshSum.b));
    if (maxUnsh <= 1e-5f)
    {
        outRaw[id.xy] = float4(1.0f, 1.0f, 1.0f, 0.0f);
        return;
    }

    float3 visRatio = saturate(shSum / max(unshSum, float3(1e-5f, 1e-5f, 1e-5f)));
    outRaw[id.xy] = float4(visRatio, 1.0f);
}

// Pass 2: Demodulated depth+normal bilateral filter on shadow visibility ONLY,
// then evaluate crisp full-resolution PBR BRDF (zero texture/normal/specular blurring!)
[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    float4 centerRaw = rawTex.Load(int3(id.xy, 0));
    if (centerRaw.a < 0.5f)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    float4 gpos = posTex.Load(int3(id.xy, 0));
    float centerZ = gpos.z;
    if (centerZ <= 0.005f || centerZ > 180.0f || isnan(centerZ) || isinf(centerZ))
        return;

    const uint isStereo = g_flags & 1u;
    const bool dlssRR   = ((g_flags & 2u) != 0u);
    float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);

    float3 visFiltered = centerRaw.rgb;
    if (!dlssRR)
    {
        float zTol = max(0.05f, centerZ * 0.022f);
        float invZTolSq = 1.0f / (zTol * zTol);
        float3 sum = centerRaw.rgb * 4.0f;
        float wSum = 4.0f;

        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                int2 p = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), int2(int(g_width) - 1, int(g_height) - 1));
                float4 sRaw = rawTex.Load(int3(p, 0));
                if (sRaw.a < 0.5f)
                    continue;
                float4 np = posTex.Load(int3(p, 0));
                if (np.z <= 0.005f)
                    continue;
                float dz = np.z - centerZ;
                float wZ = exp(-(dz * dz) * invZTolSq);
                float3 sN = DxrUnpackViewNormal(np.xy, isStereo);
                float wN = pow(saturate(dot(centerN, sN)), 12.0f);
                float w = wZ * wN * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
                sum += sRaw.rgb * w;
                wSum += w;
            }
        }
        visFiltered = saturate(sum / max(wSum, 1e-4f));
    }

    if (max(visFiltered.r, max(visFiltered.g, visFiltered.b)) <= 1e-4f)
        return;

    Texture2D<float4> colTex = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> mvTex  = ResourceDescriptorHeap[g_mvSrvIdx];
    StructuredBuffer<DxrWorldLightGPU> lights = ResourceDescriptorHeap[g_rtLightsSrvIdx];
    RWTexture2D<float4> accumTex = ResourceDescriptorHeap[g_accumUavIdx];

    float4 gcol = colTex.Load(int3(id.xy, 0));
    float gloss = gcol.a;
    float roughness = clamp(1.0f - saturate(gloss * 1.05f), 0.08f, 0.96f);
    float mvz = mvTex.Load(int3(id.xy, 0)).b;
    bool isHud = DxrIsHudTag(mvz);
    float mtl = DxrUnpackMtl(gpos.w);
    bool isFlora = DxrIsFloraMtl(mtl) || DxrIsFloraTag(mvz);
    float metal = DxrIsAtmosPbrWorldOrHud(mtl, isHud) ? DxrAtmosPbrMetal(gcol) : (saturate((mtl - 0.75f) * 4.0f) * smoothstep(0.35f, 0.75f, gloss));
    float3 linAlbedo = pow(saturate(gcol.rgb), 2.2f);

    float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
    float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(centerN, 0.0f), mInvView).xyz);
    float3 worldV = normalize(g_scene.vCamPosPad.xyz - worldPos);

    bool isPbrAccum = ((g_flags & 16u) != 0u);
    uint quality = (g_flags >> 2u) & 3u;
    uint maxTraced = (quality >= 2u) ? 6u : ((quality == 1u) ? 4u : 3u);

    uint  topIdx[6];
    float topScore[6];
    DxrSelectTopDynLights(lights, g_lightCount, maxTraced, worldPos, worldN, isFlora, topIdx, topScore);

    float3 rgbSum = float3(0.0f, 0.0f, 0.0f);
    float  specAlphaSum = 0.0f;

    [loop]
    for (uint k = 0u; k < maxTraced; ++k)
    {
        if (topScore[k] <= 0.0f)
            continue;

        DxrWorldLightGPU L = lights[topIdx[k]];
        float3 toL = L.posRange.xyz - worldPos;
        float distSq = dot(toL, toL);
        float dist = sqrt(max(distSq, 1e-6f));
        float3 lDir = toL / dist;
        float effRange = max(L.posRange.w * 0.95f, 0.1f);

        float attLin = saturate(1.0f - distSq / (effRange * effRange));
        float att = pow(attLin, 2.2f);
        if (L.colorType.w > 0.5f)
        {
            float spotCos = dot(-lDir, L.dirCone.xyz);
            float spotAtt = saturate((spotCos - L.dirCone.w) * L.extra.x);
            att *= spotAtt * spotAtt;
        }

        if (isPbrAccum)
        {
            float3 linLightCol = pow(max(L.colorType.rgb, 0.0f), 2.2f);
            float3 brdf = DxrEvalPbrBRDF(worldN, worldV, lDir, linAlbedo, roughness, metal, isFlora);
            rgbSum += brdf * linLightCol * att;
        }
        else
        {
            float ndl = saturate(dot(worldN, lDir));
            float3 diff = L.colorType.rgb * (att * ndl);
            rgbSum += diff;
            float3 H = normalize(worldV + lDir);
            float sp = pow(saturate(dot(worldN, H)), lerp(8.0f, 64.0f, saturate(gloss))) * saturate(gloss);
            specAlphaSum += dot(diff, float3(0.2126f, 0.7152f, 0.0722f)) * sp * 0.35f;
        }
    }

    float3 shadedRgb = clamp(rgbSum * visFiltered, 0.0f, 16.0f);
    float  shadedSpec = clamp(specAlphaSum * dot(visFiltered, float3(0.3333f, 0.3333f, 0.3334f)), 0.0f, 16.0f);
    float4 finalContrib = float4(shadedRgb, shadedSpec);

    if (any(isnan(finalContrib)) || any(isinf(finalContrib)))
        return;
    if (dot(finalContrib, float4(1.0f, 1.0f, 1.0f, 1.0f)) <= 1e-5f)
        return;

    float4 curAccum = accumTex[id.xy];
    accumTex[id.xy] = curAccum + finalContrib;
}
