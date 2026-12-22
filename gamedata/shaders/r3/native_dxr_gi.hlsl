// ============================================================================
// Native DX12 DXR 1.1 Hybrid Path-Traced Global Illumination (SM 6.6 DXIL)
// ============================================================================
// Half-resolution hardware cosine-weighted hemisphere RayQuery diffuse GI:
//  - On-screen ray hit -> samples live direct + emissive scene radiance (exact 1st-bounce color bleed!)
//  - Off-screen ray hit -> samples 2-cascade World GI 3D Radiance Clipmap (infinite-bounce cache, ZERO wall leaks!)
//  - Sky miss -> subtle outdoor sky-visibility tracking
//  - Motion-vector temporal SVGF + depth/normal edge-stopping spatial denoise
// Output matches CNativeWorldGI's half-res R16G16B16A16F format (rgb=irradiance, a=skyVis)
// so native_gi_apply.ps handles full-res joint-bilateral upsample & Atmos/SSS24 calibration identically!

#include "native_dxr_common.hlsli"

cbuffer DxrGiRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_colSrvIdx;
    uint g_accumSrvIdx;
    uint g_mvSrvIdx;
    uint g_hizSrvIdx;
    uint g_stbnSrvIdx;
    uint g_wgiClip0SrvIdx;
    uint g_wgiClip1SrvIdx;
    uint g_inRawSrvIdx;      // CSDenoise: raw half-res GI SRV
    uint g_histSrvIdx;       // CSDenoise: prev denoised half-res GI SRV
    uint g_outUavIdx;        // CSMain: raw UAV | CSDenoise: denoised out UAV
    uint g_smpPointIdx;
    uint g_smpLinearIdx;
    uint g_smpLinearWrapIdx;
    uint g_flags;            // bit0=stereoNormals, bit1=hemiSq, bit2=historyValid, bit3=dlssRR, bits4..5=quality
};

cbuffer DxrGiPassCB : register(b1)
{
    row_major float4x4 mView;
    row_major float4x4 mInvView;
    row_major float4x4 mPrevViewProj;
    float4 vFullParams;      // fullW, fullH, 1/fullW, 1/fullH
    float4 vHalfParams;      // halfW, halfH, 1/halfW, 1/halfH
    float4 vProjParams;      // P00, P11, P20, P21
    float4 vSunDirWorld;     // xyz = dir TOWARD sun, w = sunActive (0/1)
    float4 vSunColor;        // rgb = sun radiance, w = frameIndex
    float4 vSkyColor;        // rgb = sky radiance, w = isUnderground (0/1)
    float4 vParams;          // x = unused, y = maxRayDist, z = maxViewZ, w = hasClipmap (0/1)
};

cbuffer DxrGiWgiCB : register(b2)
{
    DxrSceneCBData g_scene;
};

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfParams.xy);
    uint2 fullDims = uint2(vFullParams.xy);
    if (any(id.xy >= halfDims))
        return;

    int2 fullPix = min(int2(id.xy * 2u), int2(fullDims) - 1);

    Texture2D<float4> posTex   = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> mvTex    = ResourceDescriptorHeap[g_mvSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(fullPix, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > vParams.z || isnan(viewZ) || isinf(viewZ))
    {
        outTex[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    float mvz = mvTex.Load(int3(fullPix, 0)).b;
    if (DxrIsHudTag(mvz))
    {
        outTex[id.xy] = float4(0.0f, 0.0f, 0.0f, 0.5f);
        return;
    }

    const uint isStereo = g_flags & 1u;
    const uint quality = (g_flags >> 4u) & 3u;
    const uint frameIdx = uint(vSunColor.w);

    float2 uv = (float2(fullPix) + 0.5f) * vFullParams.zw;
    float3 viewPos = DxrReconstructViewPos(uv, viewZ, vProjParams);
    float3 viewN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float3 T, B;
    DxrBuildOrthonormalBasis(worldN, T, B);

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
    Texture2D<float4> colTex   = ResourceDescriptorHeap[g_colSrvIdx];
    Texture2D<float4> accumTex = ResourceDescriptorHeap[g_accumSrvIdx];
    Texture2D<float2> hizTex   = ResourceDescriptorHeap[g_hizSrvIdx];
    Texture3D<float4> stbnTex  = ResourceDescriptorHeap[g_stbnSrvIdx];
    Texture3D<float4> clip0    = ResourceDescriptorHeap[g_wgiClip0SrvIdx];
    Texture3D<float4> clip1    = ResourceDescriptorHeap[g_wgiClip1SrvIdx];

    SamplerState smpPoint      = SamplerDescriptorHeap[g_smpPointIdx];
    SamplerState smpLinear     = SamplerDescriptorHeap[g_smpLinearIdx];
    SamplerState smpLinearWrap = SamplerDescriptorHeap[g_smpLinearWrapIdx];

    float bias = 0.06f + 0.0025f * viewZ;
    float3 origin = worldPos + worldN * bias;
    float maxRayDist = vParams.y;
    const uint spp = (quality >= 2u) ? 2u : 1u;

    float3 radSum = float3(0.0f, 0.0f, 0.0f);
    float skySum = 0.0f;

    [unroll]
    for (uint s = 0u; s < 2u; ++s)
    {
        if (s >= spp)
            break;

        float4 rnd = stbnTex.Load(int4((id.x + s * 19u) & 31u, (id.y + s * 13u) & 31u, (frameIdx + s * 31u) & 63u, 0));
        float phi = rnd.x * 6.2831853f;
        float cosTheta = sqrt(1.0f - rnd.y);
        float sinTheta = sqrt(rnd.y);
        float3 dir = normalize(T * (cos(phi) * sinTheta) + B * (sin(phi) * sinTheta) + worldN * cosTheta);

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = dir;
        ray.TMin = 0.05f;
        ray.TMax = maxRayDist;

        bool hit = false;
        uint hitInst = 0u;
        uint hitPrim = 0u;
        float2 hitBary = float2(0.0f, 0.0f);
        float3x3 hitWorldToObj = float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
        float hitT = 0.0f;

        if (g_scene.vSceneFlags.z != 0u)
        {
            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
            while (q.Proceed())
            {
                if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
                {
                    if (DxrAlphaTestCandidate(
                        q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                        q.CandidateTriangleBarycentrics(), g_scene, smpLinearWrap))
                    {
                        q.CommitNonOpaqueTriangleHit();
                    }
                }
            }
            if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            {
                hit = true;
                hitInst = q.CommittedInstanceID();
                hitPrim = q.CommittedPrimitiveIndex();
                hitBary = q.CommittedTriangleBarycentrics();
                hitWorldToObj = (float3x3)q.CommittedWorldToObject3x4();
                hitT = q.CommittedRayT();
            }
        }
        else
        {
            RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
            q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
            q.Proceed();
            if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            {
                hit = true;
                hitInst = q.CommittedInstanceID();
                hitPrim = q.CommittedPrimitiveIndex();
                hitBary = q.CommittedTriangleBarycentrics();
                hitT = q.CommittedRayT();
            }
        }

        if (hit)
        {
            float3 hitWorld = origin + dir * hitT;
            float3 bounceRad = float3(0.0f, 0.0f, 0.0f);
            bool gotScreen = false;

            // 1. Check on-screen live direct+emissive radiance first (gives vivid 1st-bounce color bleed!)
            float3 hitView = mul(float4(hitWorld, 1.0f), mView).xyz;
            if (hitView.z > 0.2f)
            {
                float3 proj = DxrProjectViewPosToUV(hitView, vProjParams);
                if (all(proj.xy > 0.01f) && all(proj.xy < 0.99f))
                {
                    float scrZ = hizTex.SampleLevel(smpPoint, proj.xy, 0.0f).x;
                    if (abs(scrZ - hitView.z) < max(0.45f, hitView.z * 0.09f))
                    {
                        float3 hitAccum = max(accumTex.SampleLevel(smpLinear, proj.xy, 0.0f).rgb, 0.0f);
                        bool isPbrAccum = ((g_flags & 3u) != 0u);
                        if (isPbrAccum)
                        {
                            bounceRad = min(hitAccum * 1.15f, float3(2.5f, 2.5f, 2.5f));
                        }
                        else
                        {
                            float3 hitAlbedo = pow(saturate(colTex.SampleLevel(smpLinear, proj.xy, 0.0f).rgb), 2.2f);
                            bounceRad = min(hitAlbedo * hitAccum * 1.15f, float3(2.5f, 2.5f, 2.5f));
                        }
                        gotScreen = true;
                    }
                }
            }

            // 2. Off-screen DXR hit: shade REAL bindless hit-surface texture + Sun + dynamic lights + SHARC!
            if (!gotScreen && g_scene.vSceneFlags.x != 0u)
            {
                float3 hitN;
                bounceRad = DxrEvaluateHitSurface(
                    tlas, hitInst, hitPrim, hitBary, hitWorldToObj, hitWorld, dir, hitT,
                    g_scene, smpLinearWrap, (quality >= 1u), hitN);
            }

            // 3. Multi-bounce fallback / blend with 3D World GI Radiance Clipmap cache
            if (vParams.w > 0.5f)
            {
                float4 voxRad = DxrSampleWorldClipmap(
                    hitWorld - dir * 0.30f, clip0, clip1, smpLinearWrap,
                    g_scene.vWgiClip0Origin, g_scene.vWgiClip0Extra,
                    g_scene.vWgiClip1Origin, g_scene.vWgiClip1Extra);
                if (!gotScreen && g_scene.vSceneFlags.x == 0u)
                    bounceRad = voxRad.rgb * 1.25f;
                else
                    bounceRad = max(bounceRad, voxRad.rgb * 0.55f);
            }

            // Distance attenuation keeps local bounce rich and avoids distant washout
            float distFade = 1.0f - smoothstep(maxRayDist * 0.65f, maxRayDist, hitT);
            radSum += bounceRad * distFade;
        }
        else
        {
            // Ray escaped to open sky (record sky visibility; combine_1 handles primary sky dome)
            skySum += (vSkyColor.w < 0.5f) ? saturate(dir.y * 1.5f + 0.25f) : 0.0f;
        }
    }

    float3 outRad = clamp(radSum / float(spp), 0.0f, 3.0f);
    float outSky = saturate(skySum / float(spp));
    outTex[id.xy] = float4(outRad, outSky);
}

// ----------------------------------------------------------------------------
// Pass 2: Half-Res Motion-Vector Temporal SVGF + Depth/Normal Bilateral Filter
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    uint2 halfDims = uint2(vHalfParams.xy);
    uint2 fullDims = uint2(vFullParams.xy);
    if (any(id.xy >= halfDims))
        return;

    int2 fullPix = min(int2(id.xy * 2u), int2(fullDims) - 1);
    Texture2D<float4> posTex  = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4> mvTex   = ResourceDescriptorHeap[g_mvSrvIdx];
    Texture2D<float4> rawTex  = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(fullPix, 0));
    float centerZ = gpos.z;
    if (centerZ <= 0.005f || centerZ > vParams.z || isnan(centerZ) || isinf(centerZ))
    {
        outTex[id.xy] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    const uint isStereo = g_flags & 1u;
    const bool histValid = ((g_flags & 4u) != 0u);
    const bool dlssRR = ((g_flags & 8u) != 0u);
    float3 centerN = DxrUnpackViewNormal(gpos.xy, isStereo);
    float4 cVal = rawTex.Load(int3(id.xy, 0));

    float invZTol = 1.0f / max(centerZ * 0.055f, 0.05f);
    float4 sumVal = cVal * 4.0f;
    float sumW = 4.0f;
    float3 minRgb = cVal.rgb;
    float3 maxRgb = cVal.rgb;

    int stride = dlssRR ? 1 : 2;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0)
                continue;
            int2 hp = clamp(int2(id.xy) + int2(dx, dy) * stride, int2(0, 0), int2(halfDims) - 1);
            int2 fp = min(hp * 2, int2(fullDims) - 1);
            float4 sp = posTex.Load(int3(fp, 0));
            if (sp.z <= 0.005f)
                continue;
            float wZ = exp(-abs(sp.z - centerZ) * invZTol);
            float3 sN = DxrUnpackViewNormal(sp.xy, isStereo);
            float wN = pow(saturate(dot(centerN, sN)), 5.0f);
            float w = wZ * wN * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
            float4 sv = rawTex.Load(int3(hp, 0));
            sumVal += sv * w;
            sumW += w;
            if (wZ > 0.35f)
            {
                minRgb = min(minRgb, sv.rgb);
                maxRgb = max(maxRgb, sv.rgb);
            }
        }
    }

    float4 filtered = sumVal / max(sumW, 1e-4f);

    if (histValid)
    {
        float4 mv = mvTex.Load(int3(fullPix, 0));
        if (!DxrIsHudTag(mv.b) && !DxrIsSkinnedTag(mv.b))
        {
            float2 uv = (float2(fullPix) + 0.5f) * vFullParams.zw;
            float3 viewPos = DxrReconstructViewPos(uv, centerZ, vProjParams);
            float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
            float2 prevUv;
            float prevZ;
            if (DxrComputePrevUV(uv, mv.xy, worldPos, mPrevViewProj, prevUv, prevZ))
            {
                Texture2D<float4> histTex = ResourceDescriptorHeap[g_histSrvIdx];
                SamplerState smpLinear = SamplerDescriptorHeap[g_smpLinearIdx];
                float4 hist = histTex.SampleLevel(smpLinear, prevUv, 0.0f);
                float3 pad = max((maxRgb - minRgb) * 0.35f, float3(0.05f, 0.05f, 0.05f));
                float3 clampedRgb = clamp(hist.rgb, max(minRgb - pad, 0.0f), maxRgb + pad);
                float blend = dlssRR ? 0.65f : 0.86f;
                filtered.rgb = lerp(filtered.rgb, clampedRgb, blend);
                filtered.a = lerp(filtered.a, hist.a, blend * 0.8f);
            }
        }
    }

    if (any(isnan(filtered)) || any(isinf(filtered)))
        filtered = float4(0.0f, 0.0f, 0.0f, 1.0f);

    outTex[id.xy] = float4(clamp(filtered.rgb, 0.0f, 3.0f), saturate(filtered.a));
}
