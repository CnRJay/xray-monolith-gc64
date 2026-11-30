#include "native_lighting_common.hlsli"

StructuredBuffer<SNativeClusterLight> tLights : register(t0);

RWStructuredBuffer<uint2> uClusterGrid    : register(u0); // x = base offset, y = light count
RWStructuredBuffer<uint>  uClusterIndices : register(u1); // flat light index list

static const uint MAX_LIGHTS_PER_CLUSTER = 64u;

float3 ScreenUVToViewPos(float2 uv, float viewZ)
{
    return NL_ReconstructViewPos(uv, viewZ);
}

bool SphereIntersectsAABB(float3 center, float radius, float3 aabbMin, float3 aabbMax)
{
    float3 closest = clamp(center, aabbMin, aabbMax);
    float3 d = center - closest;
    return dot(d, d) <= (radius * radius);
}

[numthreads(4, 4, 4)]
void main(uint3 cid : SV_DispatchThreadID)
{
    uint gx = (uint)vClusterParams.x;
    uint gy = (uint)vClusterParams.y;
    uint gz = (uint)vClusterParams.z;
    if (cid.x >= gx || cid.y >= gy || cid.z >= gz)
        return;

    uint clusterIdx = cid.x + cid.y * gx + cid.z * (gx * gy);
    uint baseOffset = clusterIdx * MAX_LIGHTS_PER_CLUSTER;

    float zNear = max(vClusterDepth.x, 0.05f);
    float zFar  = max(vClusterDepth.y, zNear + 1.0f);
    float zRatio = zFar / zNear;
    float sliceZ0 = zNear * pow(zRatio, float(cid.z) / float(gz));
    float sliceZ1 = zNear * pow(zRatio, float(cid.z + 1u) / float(gz));

    float2 uvMin = float2(cid.xy) / float2(gx, gy);
    float2 uvMax = float2(cid.xy + 1u) / float2(gx, gy);

    // Compute tight view-space AABB enclosing all 8 frustum cluster corners
    float3 c000 = ScreenUVToViewPos(float2(uvMin.x, uvMin.y), sliceZ0);
    float3 c100 = ScreenUVToViewPos(float2(uvMax.x, uvMin.y), sliceZ0);
    float3 c010 = ScreenUVToViewPos(float2(uvMin.x, uvMax.y), sliceZ0);
    float3 c110 = ScreenUVToViewPos(float2(uvMax.x, uvMax.y), sliceZ0);
    float3 c001 = ScreenUVToViewPos(float2(uvMin.x, uvMin.y), sliceZ1);
    float3 c101 = ScreenUVToViewPos(float2(uvMax.x, uvMin.y), sliceZ1);
    float3 c011 = ScreenUVToViewPos(float2(uvMin.x, uvMax.y), sliceZ1);
    float3 c111 = ScreenUVToViewPos(float2(uvMax.x, uvMax.y), sliceZ1);

    float3 aabbMin = min(min(min(c000, c100), min(c010, c110)), min(min(c001, c101), min(c011, c111)));
    float3 aabbMax = max(max(max(c000, c100), max(c010, c110)), max(max(c001, c101), max(c011, c111)));

    uint lightCount = (uint)vClusterParams.w;
    uint outCount = 0u;

    [loop]
    for (uint i = 0u; i < lightCount; ++i)
    {
        SNativeClusterLight L = tLights[i];
        if (SphereIntersectsAABB(L.posRange.xyz, L.posRange.w, aabbMin, aabbMax))
        {
            if (outCount < MAX_LIGHTS_PER_CLUSTER)
            {
                uClusterIndices[baseOffset + outCount] = i;
                ++outCount;
            }
        }
    }

    uClusterGrid[clusterIdx] = uint2(baseOffset, outCount);
}
