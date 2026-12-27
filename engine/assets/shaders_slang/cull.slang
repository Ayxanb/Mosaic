/* GPU-driven frustum + conservative Reverse-Z Hi-Z occlusion culling compute
   shader with atomic stream compaction into bucketed indirect draw buffers.
   Supports both legacy 1:1 indirect writing (compactEnabled == 0) and
   stream-compacted DrawIndexedIndirectCount mode (compactEnabled == 1). */

#include "common.slang"

struct CullCommand
{
    float3 aabbMin;
    uint indexCount;
    float3 aabbMax;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
    uint instanceCount;
    uint bucketIndex;
};

struct IndirectDrawCommand
{
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
};

struct CullBucketInfo
{
    uint indirectBase;
    uint drawCountIndex;
};

struct HzbCullInfo
{
    float4x4 viewProj;
    float2 hzbBaseSize;
    uint mipCount;
    uint bucketsSlot;
    uint mipSlots[12];
};

struct CullPush
{
    float4 planes[6];
    uint commandsSlot;
    uint drawsSlot;
    uint batchCount;
    /* bit 0: useHzb, bit 1: compactEnabled, bits 16..31: drawCountSlot */
    uint useHzb;
    /* low 16 bits: hzbSamplerSlot, high 16 bits: hzbInfoSlot */
    uint hzbSamplerSlot;
    /* Bucket table base offset for multi-view / CSM culling (0 for main camera). */
    uint frameSlot;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<CullPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_hzb_mips[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<CullCommand, ScalarDataLayout> g_cull_commands[] MOSAIC_DXIL_REGISTER(t0, 11);

MOSAIC_VK_BINDING(2, 0)
RWStructuredBuffer<IndirectDrawCommand, ScalarDataLayout> g_cull_draws[] MOSAIC_DXIL_REGISTER(u0, 12);

MOSAIC_VK_BINDING(2, 0)
RWStructuredBuffer<uint, ScalarDataLayout> g_draw_counts[] MOSAIC_DXIL_REGISTER(u0, 13);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<HzbCullInfo, ScalarDataLayout> g_hzb_infos[] MOSAIC_DXIL_REGISTER(t0, 14);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<CullBucketInfo, ScalarDataLayout> g_cull_buckets[] MOSAIC_DXIL_REGISTER(t0, 15);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_cull_samplers[] MOSAIC_DXIL_REGISTER(s0, 16);

bool outsideFrustum(float3 minimum, float3 maximum)
{
    for (uint i = 0u; i < 6u; ++i)
    {
        float4 plane = push.planes[i];
        float3 corner = select(plane.xyz >= 0.0, maximum, minimum);
        if (dot(plane.xyz, corner) + plane.w < 0.0)
            return true;
    }
    return false;
}

/* Conservative Reverse-Z Hi-Z occlusion test: projects all 8 world-space AABB
   corners into the previous frame's HZB pyramid and culls only when the AABB's
   nearest Reverse-Z depth is strictly behind the pyramid's minimum occluder
   depth over the projected footprint. */
bool occludedByHzb(float3 minimum, float3 maximum, HzbCullInfo info, uint samplerSlot)
{
    if (info.mipCount == 0u || samplerSlot == 0u)
    {
        return false;
    }

    float2 uvMin = float2(1e30, 1e30);
    float2 uvMax = float2(-1e30, -1e30);
    float maxReverseZ = 0.0;

    for (uint c = 0u; c < 8u; ++c)
    {
        float3 corner = float3(
            ((c & 1u) != 0u) ? maximum.x : minimum.x,
            ((c & 2u) != 0u) ? maximum.y : minimum.y,
            ((c & 4u) != 0u) ? maximum.z : minimum.z
        );
        float4 clip = mul(info.viewProj, float4(corner, 1.0));
        /* If any corner is behind or straddling the near plane, keep visible. */
        if (clip.w <= 1e-4)
        {
            return false;
        }
        float invW = 1.0 / clip.w;
        float3 ndc = clip.xyz * invW;
        float2 uv = ndc.xy * float2(0.5, -0.5) + float2(0.5, 0.5);
        uvMin = min(uvMin, uv);
        uvMax = max(uvMax, uv);
        maxReverseZ = max(maxReverseZ, ndc.z);
    }

    if (uvMin.x < 0.0 || uvMin.y < 0.0 || uvMax.x > 1.0 || uvMax.y > 1.0 ||
        uvMax.x <= uvMin.x || uvMax.y <= uvMin.y)
    {
        return false;
    }

    float2 footprintPx = (uvMax - uvMin) * info.hzbBaseSize;
    float maxDim = max(footprintPx.x, footprintPx.y);
    uint mip = uint(clamp(ceil(log2(max(maxDim, 1.0))), 0.0, float(min(info.mipCount, 12u) - 1u)));
    uint mipSlot = info.mipSlots[mip];
    if (mipSlot == 0u)
    {
        return false;
    }

    /* mipSlot depends on each object's screen footprint, so it varies per thread. */
    SamplerState samp = g_cull_samplers[samplerSlot];
    Texture2D<float4> hzb = g_hzb_mips[NonUniformResourceIndex(mipSlot)];
    float d00 = hzb.SampleLevel(samp, float2(uvMin.x, uvMin.y), 0.0).r;
    float d10 = hzb.SampleLevel(samp, float2(uvMax.x, uvMin.y), 0.0).r;
    float d01 = hzb.SampleLevel(samp, float2(uvMin.x, uvMax.y), 0.0).r;
    float d11 = hzb.SampleLevel(samp, float2(uvMax.x, uvMax.y), 0.0).r;

    float occluderMinZ = min(min(d00, d10), min(d01, d11));
    return (maxReverseZ + 2e-3) < occluderMinZ;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= push.batchCount || push.commandsSlot == 0u || push.drawsSlot == 0u)
        return;

    CullCommand command = g_cull_commands[push.commandsSlot][thread.x];
    bool culled = outsideFrustum(command.aabbMin, command.aabbMax);

    bool useHzb = (push.useHzb & 1u) != 0u;
    bool compactEnabled = (push.useHzb & 2u) != 0u;
    uint drawCountSlot = push.useHzb >> 16u;
    uint hzbSamplerSlot = push.hzbSamplerSlot & 0xFFFFu;
    uint hzbInfoSlot = push.hzbSamplerSlot >> 16u;

    uint bucketsSlot = 0u;
    if (hzbInfoSlot != 0u)
    {
        HzbCullInfo info = g_hzb_infos[hzbInfoSlot][0];
        bucketsSlot = info.bucketsSlot;
        if (!culled && useHzb)
        {
            culled = occludedByHzb(command.aabbMin, command.aabbMax, info, hzbSamplerSlot);
        }
    }
    /* When Hi-Z is disabled, low 16 bits of hzbSamplerSlot carry per-cascade
       minimum shadow caster radius in millimeters (0 disables). */
    if (!culled && !useHzb && hzbSamplerSlot != 0u)
    {
        float3 ext = command.aabbMax - command.aabbMin;
        float minD = float(hzbSamplerSlot) * 0.002;
        if (dot(ext, ext) < minD * minD)
        {
            culled = true;
        }
    }

    if (compactEnabled && drawCountSlot != 0u)
    {
        if (culled || command.instanceCount == 0u)
        {
            return;
        }
        uint indirectBase = 0u;
        uint countIndex = 0u;
        if (bucketsSlot != 0u)
        {
            CullBucketInfo b = g_cull_buckets[bucketsSlot][command.bucketIndex + push.frameSlot];
            indirectBase = b.indirectBase;
            countIndex = b.drawCountIndex;
        }
        uint localSlot = 0u;
        InterlockedAdd(g_draw_counts[drawCountSlot][countIndex], 1u, localSlot);

        IndirectDrawCommand draw;
        draw.indexCount = command.indexCount;
        draw.instanceCount = command.instanceCount;
        draw.firstIndex = command.firstIndex;
        draw.vertexOffset = command.vertexOffset;
        draw.firstInstance = command.firstInstance;
        g_cull_draws[push.drawsSlot][indirectBase + localSlot] = draw;
        return;
    }

    IndirectDrawCommand draw;
    draw.indexCount = command.indexCount;
    draw.instanceCount = culled ? 0u : command.instanceCount;
    draw.firstIndex = command.firstIndex;
    draw.vertexOffset = command.vertexOffset;
    draw.firstInstance = command.firstInstance;
    g_cull_draws[push.drawsSlot][thread.x] = draw;
}
