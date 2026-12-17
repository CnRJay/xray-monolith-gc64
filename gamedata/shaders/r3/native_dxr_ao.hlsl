// ============================================================================
// Native DX12 DXR 1.1 Inline RayQuery Ambient Occlusion (SM 6.6 DXIL)
// ============================================================================
// Traces 2 cosine-weighted STBN-jittered hemisphere AO rays per pixel against
// the static level TLAS, writing (packedBentNormal.xyz, ao) in R16G16B16A16F.

cbuffer DxrAoRootIndices : register(b0)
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

cbuffer DxrAoPassCB : register(b1)
{
    row_major float4x4 mInvView;
    float4 vProjParams;     // P00, P11, P20, P21
    float4 vAoParams;       // x = radius (m), y = intensity, z = maxDist (m), w = invW
    float4 vScreenInv;      // x = invW, y = invH, z = 0, w = 0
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

    Texture2D<float4>  posTex = ResourceDescriptorHeap[g_posSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float4 gpos = posTex.Load(int3(id.xy, 0));
    float viewZ = gpos.z;
    if (viewZ <= 0.005f || viewZ > vAoParams.z || isnan(viewZ) || isinf(viewZ))
    {
        outTex[id.xy] = float4(0.5f, 0.5f, 1.0f, 1.0f);
        return;
    }

    if (g_hasMv != 0u)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_mvSrvIdx];
        if (mvTex.Load(int3(id.xy, 0)).b > 0.5f)
        {
            outTex[id.xy] = float4(0.5f, 0.5f, 1.0f, 1.0f);
            return;
        }
    }

    float2 uv = (float2(id.xy) + 0.5f) * vScreenInv.xy;
    float3 viewPos = ReconstructViewPos(uv, viewZ);
    float3 viewN = UnpackViewNormal(gpos.xy);
    float3 worldPos = mul(float4(viewPos, 1.0f), mInvView).xyz;
    float3 worldN = normalize(mul(float4(viewN, 0.0f), mInvView).xyz);

    float3 t, b;
    BuildOrthonormalBasis(worldN, t, b);

    Texture3D<float4> stbnTex = ResourceDescriptorHeap[g_stbnSrvIdx];
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_tlasSrvIdx];

    float bias = 0.035f + 0.0018f * viewZ;
    float3 origin = worldPos + worldN * bias;
    float radius = vAoParams.x;

    float occSum = 0.0f;
    [unroll]
    for (uint s = 0u; s < 2u; ++s)
    {
        float4 rnd = stbnTex.Load(int4((id.x + s * 17u) & 31u, (id.y + s * 11u) & 31u, (g_frameIndex + s * 29u) & 63u, 0));
        float phi = rnd.x * 6.2831853f;
        float cosTheta = sqrt(1.0f - rnd.y);
        float sinTheta = sqrt(rnd.y);
        float3 dir = normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + worldN * cosTheta);

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = dir;
        ray.TMin = 0.02f;
        ray.TMax = radius;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> q;
        q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFFu, ray);
        q.Proceed();

        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            float hitT = q.CommittedRayT();
            float atten = 1.0f - saturate(hitT / max(radius, 0.01f));
            occSum += atten * atten;
        }
    }

    float ao = saturate(1.0f - (occSum * 0.5f) * vAoParams.y);
    outTex[id.xy] = float4(viewN * 0.5f + 0.5f, ao);
}

[numthreads(8, 8, 1)]
void CSDenoiseAO(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_width || id.y >= g_height)
        return;

    Texture2D<float4>  posTex = ResourceDescriptorHeap[g_posSrvIdx];
    Texture2D<float4>  rawTex = ResourceDescriptorHeap[g_inRawSrvIdx];
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[g_outUavIdx];

    float centerZ = posTex.Load(int3(id.xy, 0)).z;
    float4 centerVal = rawTex.Load(int3(id.xy, 0));
    if (centerZ <= 0.005f || centerZ > vAoParams.z)
    {
        outTex[id.xy] = float4(0.5f, 0.5f, 1.0f, 1.0f);
        return;
    }

    float zTol = max(0.05f, centerZ * 0.025f);
    float sumAo = centerVal.a * 4.0f;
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
            sumAo += rawTex.Load(int3(p, 0)).a * w;
            wSum += w;
        }
    }

    outTex[id.xy] = float4(centerVal.rgb, saturate(sumAo / max(wSum, 1e-4f)));
}
