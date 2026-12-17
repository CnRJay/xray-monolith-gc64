// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery Sun Shadows (SM 6.6 DXIL)
// ============================================================================
// Uses Root Signature B (16 inline bindless descriptor indices + b1 Pass CB).
// Traces hardware-accelerated world-space sun visibility rays against the
// static level TLAS with STBN blue-noise soft penumbra + bilateral spatial denoise.

cbuffer DxrRootIndices : register(b0)
{
    uint g_tlasSrvIdx;
    uint g_posSrvIdx;
    uint g_mvSrvIdx;
    uint g_stbnSrvIdx;
    uint g_inRawSrvIdx;
    uint g_outUavIdx;
    uint g_width;
    uint g_height;
    uint g_frameIndex;
    uint g_hasMv;
    uint g_pad[6];
};

cbuffer DxrPassCB : register(b1)
{
    row_major float4x4 mInvView;
    float4 vProjParams;     // P00, P11, P20, P21
    float4 vSunDirWorld;    // xyz = direction TOWARD sun (normalized), w = penumbraTanRadius
    float4 vParams;         // x = maxRayDist, y = shadowStrength, z = invW, w = invH
};

float3 UnpackViewNormal(float2 enc)
{
    float2 theta;
    sincos(enc.x * 3.14159265f, theta.x, theta.y);
    float2 phi = float2(sqrt(max(1.0f - enc.y * enc.y, 0.0f)), enc.y);
    float3 n = float3(theta.y * phi.x, theta.x * phi.x, phi.y);
    float lenSq = dot(n, n);
    return (lenSq > 1e-6f) ? (n * rsqrt(lenSq)) : float3(0.0f, 0.0f, -1.0f);
}

float3 ReconstructViewPos(float2 uv, float viewZ)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float vx = viewZ * (ndc.x - vProjParams.z) / max(abs(vProjParams.x), 1e-5f);
    float vy = viewZ * (ndc.y - vProjParams.w) / max(abs(vProjParams.y), 1e-5f);
    return float3(vx, vy, viewZ);
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    float3 up = (abs(n.y) < 0.99f) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    RWTexture2D<float> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > vParams.x || isnan(viewZ) || isinf(viewZ))
    {
        outTex[id.xy] = 1.0f;
        return;
    }

    if (g_hasMv != 0u)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
        if (mvTex.Load(int3(id.xy, 0)).b > 0.5f)
        {
            // HUD weapon/hands use cascade shadow maps; skip static world TLAS trace
            outTex[id.xy] = 1.0f;
            return;
        }
    }

    float2 uv = (float2(id.xy) + 0.5f) * vParams.zw;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackViewNormal(gpos.xy);

    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float3 toSun = normalize(vSunDirWorld.xyz);
    if (dot(worldN, toSun) <= 0.015f)
    {
        // Backfacing the sun — already darkened by NdotL diffuse term
        outTex[id.xy] = 1.0f;
        return;
    }

    // STBN 32x32x64 blue-noise jitter across the solar disc for soft penumbra
    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    float2 xi = stbnTex.Load(int4(id.x & 31u, id.y & 31u, g_frameIndex & 63u, 0)).xy;
    float angle = xi.x * 6.2831853f;
    float r = sqrt(xi.y) * vSunDirWorld.w;
    float3 t, b;
    BuildOrthonormalBasis(toSun, t, b);
    float3 rayDir = normalize(toSun + (t * cos(angle) + b * sin(angle)) * r);

    // Distance-adaptive bias prevents self-intersection across quantized G-Buffer depth
    float bias = 0.045f + 0.0022f * viewZ;
    RayDesc ray;
    ray.Origin = worldPos + worldN * bias + rayDir * 0.02f;
    ray.Direction = rayDir;
    ray.TMin = 0.01f;
    ray.TMax = min(220.0f, vParams.x);

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
    q.Proceed();

    float vis = (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? (1.0f - vParams.y) : 1.0f;
    outTex[id.xy] = vis;
}

// ----------------------------------------------------------------------------
// Depth-aware 3x3 bilateral spatial filter to smooth 1-spp soft sun penumbras
// ----------------------------------------------------------------------------
[numthreads(8, 8, 1)]
void CSDenoise(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4> posTex = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float>  rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float centerZ = posTex.Load(int3(id.xy, 0)).z;
    float centerVal = rawTex.Load(int3(id.xy, 0));
    if (centerZ <= 0.005f || centerZ > vParams.x)
    {
        outTex[id.xy] = 1.0f;
        return;
    }

    float zTol = max(0.06f, centerZ * 0.025f);
    float sum = centerVal * 4.0f;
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
            float nz = posTex.Load(int3(p, 0)).z;
            float dz = abs(nz - centerZ);
            float w = exp(-(dz * dz) / (zTol * zTol)) * ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
            sum += rawTex.Load(int3(p, 0)) * w;
            wSum += w;
        }
    }

    outTex[id.xy] = saturate(sum / max(wSum, 1e-4f));
}
