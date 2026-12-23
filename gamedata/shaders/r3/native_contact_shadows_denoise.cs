#include "native_common.hlsli"

Texture2D<float>    g_ContactRaw     : register(t0);
#ifdef USE_MSAA
Texture2DMS<float4> g_Position       : register(t1);
Texture2DMS<float4> g_MotionVectors  : register(t3);
#else
Texture2D<float4>   g_Position       : register(t1);
Texture2D<float4>   g_MotionVectors  : register(t3);
#endif
Texture2D<float2>   g_ContactHistory : register(t2);

SamplerState g_SmpLinear : register(s0);

// .r = resolved contact shadow visibility [0..1], .g = signed linear viewZ (< 0 for HUD, > 0 for world, 0 for sky)
RWTexture2D<float2> g_ContactOut : register(u0);

// In checkerboard mode only every other pixel of g_ContactRaw was traced this frame
bool IsTraced(int2 p)
{
    return vMisc.z < 0.5f || ((p.x ^ p.y) & 1) == 0;
}

float ComputeOutwardEdgeDistPx(float2 uv, float2 sunScrDir, float2 dimsF)
{
    float distPx = 1e5f;
    if (sunScrDir.x > 0.05f)
        distPx = min(distPx, (1.0f - uv.x) * dimsF.x / sunScrDir.x);
    else if (sunScrDir.x < -0.05f)
        distPx = min(distPx, uv.x * dimsF.x / (-sunScrDir.x));

    if (sunScrDir.y > 0.05f)
        distPx = min(distPx, (1.0f - uv.y) * dimsF.y / sunScrDir.y);
    else if (sunScrDir.y < -0.05f)
        distPx = min(distPx, uv.y * dimsF.y / (-sunScrDir.y));

    return distPx;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 dims = uint2(vScreenParams.xy);
    if (any(id.xy >= dims))
        return;

#ifdef USE_MSAA
    float4 centerPos = g_Position.Load(int2(id.xy), 0);
    float4 mvCenter  = g_MotionVectors.Load(int2(id.xy), 0);
#else
    float4 centerPos = g_Position.Load(int3(id.xy, 0));
    float4 mvCenter  = g_MotionVectors.Load(int3(id.xy, 0));
#endif

    float centerZ = centerPos.z;
    if (centerZ <= 0.001f || isnan(centerZ) || isinf(centerZ))
    {
        g_ContactOut[id.xy] = float2(1.0f, 0.0f);
        return;
    }

    bool isHud = IsAtmosHudTag(mvCenter.b);
    bool isSkinned = (!isHud) && (abs(mvCenter.b + 0.7f) < 0.05f);
    float centerMtl = UnpackGBufMtl(centerPos.w);
    bool isFlora = !isHud && (IsFloraMtl(centerMtl) || IsAtmosFloraTag(mvCenter.b));

    float3 centerN = UnpackGBufNormal(centerPos.xy);
    bool centerTraced = IsTraced(int2(id.xy));
    float centerShadow = centerTraced ? g_ContactRaw.Load(int3(id.xy, 0)) : 1.0f;

    float depthSigma = isHud ? 0.008f : max(centerZ * (isFlora ? 0.032f : 0.018f), 0.010f);
    float invDepthSigma = 1.0f / depthSigma;

    // Higher center weight at full-res keeps crisp grass blades and Picatinny rail shadows sharp
    float centerWeight = (vMisc.z > 0.5f) ? 2.0f : (isHud ? 4.5f : 3.5f);
    float sum = centerTraced ? (centerShadow * centerWeight) : 0.0f;
    float weightSum = centerTraced ? centerWeight : 0.0f;
    float minS = centerTraced ? centerShadow : 1.0f;
    float maxS = centerTraced ? centerShadow : 0.0f;

    static const int2 kOffsets[8] = {
        int2(-1, -1), int2(0, -1), int2(1, -1),
        int2(-1,  0),              int2(1,  0),
        int2(-1,  1), int2(0,  1), int2(1,  1)
    };
    static const float kSpatial[8] = {
        0.5f, 1.0f, 0.5f,
        1.0f,       1.0f,
        0.5f, 1.0f, 0.5f
    };

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        int2 sp = clamp(int2(id.xy) + kOffsets[i], int2(0, 0), int2(dims) - 1);
        if (!IsTraced(sp))
            continue;
#ifdef USE_MSAA
        float4 sPos = g_Position.Load(sp, 0);
        float  sMvZ = g_MotionVectors.Load(sp, 0).b;
#else
        float4 sPos = g_Position.Load(int3(sp, 0));
        float  sMvZ = g_MotionVectors.Load(int3(sp, 0)).b;
#endif
        float sZ = sPos.z;
        if (sZ <= 0.001f || IsAtmosHudTag(sMvZ) != isHud)
            continue;

        float3 sN = UnpackGBufNormal(sPos.xy);
        float wDepth = exp(-abs(sZ - centerZ) * invDepthSigma);
        float wNorm = isFlora ? (0.35f + 0.65f * saturate(abs(dot(centerN, sN)))) : pow(saturate(dot(centerN, sN)), 8.0f);
        // The floor only matters for untraced pixels whose neighbours all sit on other surfaces
        float w = max(kSpatial[i] * wDepth * wNorm, 1e-3f);

        float sVal = g_ContactRaw.Load(int3(sp, 0));
        sum += sVal * w;
        weightSum += w;
        if (wDepth > 0.35f || !centerTraced)
        {
            minS = min(minS, sVal);
            maxS = max(maxS, sVal);
        }
    }

    float filtered = (weightSum > 0.0f) ? saturate(sum / weightSum) : 1.0f;
    if (minS > maxS)
    {
        minS = filtered;
        maxS = filtered;
    }

    // Compute screen-space sun march direction so we know if this pixel sits near the sun-facing viewport edge
    float2 uv = (float2(id.xy) + 0.5f) * vScreenParams.zw;
    float3 viewPos = ReconstructViewPos(uv, centerZ);
    float2 sunScrDir = float2(0.0f, 0.0f);
    float outwardDistPx = 1e5f;

    if (!isHud && vSunDirView.w > 0.5f)
    {
        float3 toSun = (vSunDirView.w > 1.5f)
            ? normalize(vSunDirView.xyz - viewPos)
            : normalize(-vSunDirView.xyz);
        float3 endScr = ProjectViewPosToUV(viewPos + toSun * min(max(centerZ * 0.15f, 0.25f), 2.0f));
        float2 dScr = endScr.xy - uv;
        float dLen = length(dScr);
        if (dLen > 1e-4f)
        {
            sunScrDir = dScr / dLen;
            outwardDistPx = ComputeOutwardEdgeDistPx(uv, sunScrDir, vScreenParams.xy);
        }
    }

    // Border-outward inward bilateral fill (outermost 28px along the sun-facing viewport edge):
    // When a pixel's sun ray exits the screen border early (especially step 0 at the last few columns),
    // inherit contact shadow density from depth- and material-matched neighbors of the same surface stepped inward
    // along -sunScrDir so grass and terrain never snap bright white along the screen edge.
    if (!isHud && outwardDistPx < 28.0f)
    {
        static const float kInwardSteps[4] = { 4.0f, 10.0f, 18.0f, 28.0f };
        float inwardSum = 0.0f;
        float inwardW = 0.0f;
        float invBorderDepthSigma = 1.0f / max(centerZ * (isFlora ? 0.09f : 0.045f), 0.03f);

        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            int2 ip = clamp(int2(round(float2(id.xy) - sunScrDir * kInwardSteps[k])), int2(0, 0), int2(dims) - 1);
            if (!IsTraced(ip))
                ip.x += (ip.x > 0) ? -1 : 1;
#ifdef USE_MSAA
            float4 iPos = g_Position.Load(ip, 0);
            float  iMvZ = g_MotionVectors.Load(ip, 0).b;
#else
            float4 iPos = g_Position.Load(int3(ip, 0));
            float  iMvZ = g_MotionVectors.Load(int3(ip, 0)).b;
#endif
            float iZ = iPos.z;
            if (iZ <= 0.001f || IsAtmosHudTag(iMvZ) != isHud)
                continue;

            bool iFlora = IsFloraMtl(UnpackGBufMtl(iPos.w)) || IsAtmosFloraTag(iMvZ);
            if (iFlora != isFlora)
                continue;

            float wD = exp(-abs(iZ - centerZ) * invBorderDepthSigma);
            float wN = isFlora ? 1.0f : pow(saturate(dot(centerN, UnpackGBufNormal(iPos.xy))), 4.0f);
            float w = wD * wN;
            if (w > 0.05f)
            {
                inwardSum += g_ContactRaw.Load(int3(ip, 0)) * w;
                inwardW += w;
            }
        }

        if (inwardW > 0.05f)
        {
            float inwardShadow = inwardSum / inwardW;
            float borderTrunc = 1.0f - saturate(outwardDistPx / 28.0f);
            // Only restore missing border shadow (never brighten valid in-bounds shadows)
            filtered = lerp(filtered, min(filtered, inwardShadow), borderTrunc * 0.92f);
            minS = min(minS, filtered);
        }
    }

    // Depth- and motion-vector-validated temporal stabilization (matches Atmos/SSS ssfx_sss.ps disocclusion):
    // Keeps contact shadows rock-steady and prevents right-side shadows from popping out when panning away
    // from an occluder that just crossed off-screen.
    float baseTemporal = vGtaoExtra.z;
    if (baseTemporal > 0.001f && !isHud && !isSkinned)
    {
        float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
        float4 prevClip = mul(float4(worldPos, 1.0f), mPrevViewProj);
        if (prevClip.w > 0.05f)
        {
            float2 prevUv;
            if (dot(mvCenter.xy, mvCenter.xy) > 1e-10f)
            {
                prevUv = uv - mvCenter.xy;
            }
            else
            {
                float2 prevNdc = prevClip.xy / prevClip.w;
                prevUv = float2(prevNdc.x * 0.5f + 0.5f, 0.5f - prevNdc.y * 0.5f);
            }

            if (all(prevUv > 0.0005f) && all(prevUv < 0.9995f))
            {
                float2 fPix = prevUv * float2(dims) - 0.5f;
                int2 p0 = clamp(int2(floor(fPix)), int2(0, 0), int2(dims) - 1);
                int2 p1 = min(p0 + int2(1, 1), int2(dims) - 1);
                float d00 = g_ContactHistory.Load(int3(p0.x, p0.y, 0)).g;
                float d10 = g_ContactHistory.Load(int3(p1.x, p0.y, 0)).g;
                float d01 = g_ContactHistory.Load(int3(p0.x, p1.y, 0)).g;
                float d11 = g_ContactHistory.Load(int3(p1.x, p1.y, 0)).g;

                float expectedPrevZ = prevClip.w;
                float minHistZ = min(min(d00, d10), min(d01, d11));
                float maxHistZ = max(max(d00, d10), max(d01, d11));
                float maxDepthErr = max(abs(minHistZ - expectedPrevZ), abs(maxHistZ - expectedPrevZ))
                                  / max(expectedPrevZ, 0.25f);

                if (minHistZ > 0.001f && maxDepthErr < 0.07f)
                {
                    float histS = g_ContactHistory.SampleLevel(g_SmpLinear, prevUv, 0.0f).r;
                    if (!isnan(histS) && !isinf(histS))
                    {
                        float prevOutwardDistPx = (length(sunScrDir) > 0.5f)
                            ? ComputeOutwardEdgeDistPx(prevUv, sunScrDir, vScreenParams.xy)
                            : 1e5f;
                        // When this pixel was further inward on the previous frame (camera panning away from the
                        // sun-facing edge), retain its validated shadow smoothly instead of popping bright.
                        bool movingOutwardNearEdge = (outwardDistPx < 72.0f) && (prevOutwardDistPx > outwardDistPx + 0.25f);
                        float edgeRetain = movingOutwardNearEdge ? (1.0f - saturate(outwardDistPx / 72.0f)) : 0.0f;

                        float loPad = lerp(0.04f, 0.55f, edgeRetain);
                        float hiPad = 0.04f;
                        histS = clamp(histS, saturate(minS - loPad), saturate(maxS + hiPad));

                        float depthReject = 1.0f - smoothstep(0.025f, 0.07f, maxDepthErr);
                        float2 vel = abs(prevUv - uv) * vScreenParams.xy;
                        float velReject = lerp(saturate(1.0f - length(vel) * 0.035f), 1.0f, edgeRetain);
                        float wBlend = lerp(baseTemporal, 0.86f, edgeRetain) * velReject * depthReject;
                        filtered = lerp(filtered, histS, wBlend);
                    }
                }
            }
        }
    }

    float signedZ = isHud ? -centerZ : centerZ;
    g_ContactOut[id.xy] = float2(saturate(filtered), signedZ);
}
