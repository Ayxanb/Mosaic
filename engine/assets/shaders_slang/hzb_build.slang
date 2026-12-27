/* Reverse-Z conservative hierarchical-Z (Hi-Z) multi-mip downsample shader.
   Reduces up to 4 consecutive even-sized mips per 16x16 workgroup using
   groupshared memory, falling back to a single odd-aware mip when source
   dimensions are not even. */

#include "common.slang"

struct HzbBuildPush
{
    uint srcTexSlot;
    uint dstUavSlot0;
    uint dstUavSlot1;
    uint dstUavSlot2;
    uint dstUavSlot3;
    uint srcWidth;
    uint srcHeight;
    uint dst0Width;
    uint dst0Height;
    uint batchMips;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<HzbBuildPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_hzb_src[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(1, 0)
MOSAIC_VK_IMAGE_FORMAT("r32f")
RWTexture2D<float> g_hzb_dst[] MOSAIC_DXIL_REGISTER(u0, 11);

groupshared float s_min0[16][16];
groupshared float s_min1[8][8];
groupshared float s_min2[4][4];

[shader("compute")]
[numthreads(16, 16, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID,
                 uint3 gid : SV_GroupID,
                 uint3 gtid : SV_GroupThreadID)
{
    if (push.srcTexSlot == 0u || push.dstUavSlot0 == 0u)
    {
        return;
    }

    float minDepth = 1.0;
    if (tid.x < push.dst0Width && tid.y < push.dst0Height)
    {
        int2 maxSrc = int2(max(int(push.srcWidth) - 1, 0), max(int(push.srcHeight) - 1, 0));
        int2 base = int2(tid.xy) * 2;

        float d00 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(0, 0), maxSrc), 0)).r;
        float d10 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(1, 0), maxSrc), 0)).r;
        float d01 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(0, 1), maxSrc), 0)).r;
        float d11 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(1, 1), maxSrc), 0)).r;
        minDepth = min(min(d00, d10), min(d01, d11));

        bool oddX = (push.srcWidth > 1u) && ((push.srcWidth & 1u) != 0u) && (tid.x + 1u == push.dst0Width);
        bool oddY = (push.srcHeight > 1u) && ((push.srcHeight & 1u) != 0u) && (tid.y + 1u == push.dst0Height);
        if (oddX)
        {
            float d20 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(2, 0), maxSrc), 0)).r;
            float d21 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(2, 1), maxSrc), 0)).r;
            minDepth = min(minDepth, min(d20, d21));
        }
        if (oddY)
        {
            float d02 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(0, 2), maxSrc), 0)).r;
            float d12 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(1, 2), maxSrc), 0)).r;
            minDepth = min(minDepth, min(d02, d12));
        }
        if (oddX && oddY)
        {
            float d22 = g_hzb_src[push.srcTexSlot].Load(int3(min(base + int2(2, 2), maxSrc), 0)).r;
            minDepth = min(minDepth, d22);
        }
        g_hzb_dst[push.dstUavSlot0][tid.xy] = minDepth;
    }

    if (push.batchMips < 2u || push.dstUavSlot1 == 0u)
    {
        return;
    }
    s_min0[gtid.y][gtid.x] = minDepth;
    GroupMemoryBarrierWithGroupSync();

    if (gtid.x < 8u && gtid.y < 8u)
    {
        uint2 p = gtid.xy * 2u;
        float m1 = min(min(s_min0[p.y][p.x], s_min0[p.y][p.x + 1u]),
                       min(s_min0[p.y + 1u][p.x], s_min0[p.y + 1u][p.x + 1u]));
        s_min1[gtid.y][gtid.x] = m1;
        uint2 o1 = gid.xy * 8u + gtid.xy;
        if (o1.x < max(push.dst0Width >> 1u, 1u) && o1.y < max(push.dst0Height >> 1u, 1u))
        {
            g_hzb_dst[push.dstUavSlot1][o1] = m1;
        }
    }

    if (push.batchMips < 3u || push.dstUavSlot2 == 0u)
    {
        return;
    }
    GroupMemoryBarrierWithGroupSync();

    if (gtid.x < 4u && gtid.y < 4u)
    {
        uint2 p = gtid.xy * 2u;
        float m2 = min(min(s_min1[p.y][p.x], s_min1[p.y][p.x + 1u]),
                       min(s_min1[p.y + 1u][p.x], s_min1[p.y + 1u][p.x + 1u]));
        s_min2[gtid.y][gtid.x] = m2;
        uint2 o2 = gid.xy * 4u + gtid.xy;
        if (o2.x < max(push.dst0Width >> 2u, 1u) && o2.y < max(push.dst0Height >> 2u, 1u))
        {
            g_hzb_dst[push.dstUavSlot2][o2] = m2;
        }
    }

    if (push.batchMips < 4u || push.dstUavSlot3 == 0u)
    {
        return;
    }
    GroupMemoryBarrierWithGroupSync();

    if (gtid.x < 2u && gtid.y < 2u)
    {
        uint2 p = gtid.xy * 2u;
        float m3 = min(min(s_min2[p.y][p.x], s_min2[p.y][p.x + 1u]),
                       min(s_min2[p.y + 1u][p.x], s_min2[p.y + 1u][p.x + 1u]));
        uint2 o3 = gid.xy * 2u + gtid.xy;
        if (o3.x < max(push.dst0Width >> 3u, 1u) && o3.y < max(push.dst0Height >> 3u, 1u))
        {
            g_hzb_dst[push.dstUavSlot3][o3] = m3;
        }
    }
}
