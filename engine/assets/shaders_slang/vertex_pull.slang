/* Bindless programmable vertex pulling and GPU instancing helpers.
   Uses aligned 32-bit ByteAddressBuffer loads (no 8/16-bit storage extensions)
   and SV_VulkanVertexID so VkDrawIndexedIndirectCommand::vertexOffset applies. */

#ifndef MOSAIC_VERTEX_PULL_SLANG
#define MOSAIC_VERTEX_PULL_SLANG

struct GpuVertexStreamDesc
{
    uint buffer_slot;
    uint base_byte_offset;
    uint stride_bytes;
    uint format_flags;
};

struct GpuInstanceData
{
    float4x4 model;
    float4x4 prev_model;
    uint     object_index;
    uint     vertex_stream_slot;
    uint     prev_skinned_vb_slot;
    uint     flags;
};

MOSAIC_VK_BINDING(2, 0)
ByteAddressBuffer g_vertex_buffers[] MOSAIC_DXIL_REGISTER(t0, 19);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuInstanceData, ScalarDataLayout> g_instances[] MOSAIC_DXIL_REGISTER(t0, 20);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuVertexStreamDesc, ScalarDataLayout> g_vertex_streams[] MOSAIC_DXIL_REGISTER(t0, 21);

static const uint kVtxFmtStandard48      = 0u; /* 48B MeshVertex: pos(12), normal(12), uv(8), tangent(16) */
static const uint kVtxFmtStandard48Color = 1u; /* 48B vertex with RGBA color in tangent slot */
static const uint kVtxFmtVoxelPacked16   = 2u; /* 16B: 3x f16 pos + oct normal + uv + rgba8 color/ao */
static const uint kVtxFmtVoxelPacked8    = 3u; /*  8B: 3x u8 pos + face normal + ao + palette color */

struct PulledVertex
{
    float3 pos;
    float3 normal;
    float2 uv;
    float4 tangent;
};

float3 DecodeOctNormal(float2 e)
{
    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    float  t = saturate(-n.z);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

float3 DecodeCubeFaceNormal(uint face_id)
{
    if (face_id == 0u) return float3( 1.0,  0.0,  0.0);
    if (face_id == 1u) return float3(-1.0,  0.0,  0.0);
    if (face_id == 2u) return float3( 0.0,  1.0,  0.0);
    if (face_id == 3u) return float3( 0.0, -1.0,  0.0);
    if (face_id == 4u) return float3( 0.0,  0.0,  1.0);
    return float3(0.0, 0.0, -1.0);
}

/* Pure 32-bit IEEE-754 binary16 decode (avoids SPIR-V Float16/Int16 device capabilities). */
float UnpackHalf16(uint h)
{
    uint sign = (h & 0x8000u) << 16u;
    uint exp  = (h >> 10u) & 0x1Fu;
    uint mant = h & 0x03FFu;
    if (exp == 0u)
    {
        if (mant == 0u) return asfloat(sign);
        float f = float(mant) * exp2(-24.0);
        return (sign != 0u) ? -f : f;
    }
    if (exp == 31u)
    {
        return asfloat(sign | 0x7F800000u | (mant << 13u));
    }
    return asfloat(sign | ((exp + 112u) << 23u) | (mant << 13u));
}

/* Branch once on wave-uniform format_flags so Standard48 uses constant immediate offsets. */
PulledVertex PullVertexFull(uint vb_slot, uint vid, uint format_flags, uint stride_bytes,
                            uint base_offset_bytes)
{
    ByteAddressBuffer vb = g_vertex_buffers[NonUniformResourceIndex(vb_slot)];
    PulledVertex v;
    if (format_flags == kVtxFmtStandard48)
    {
        uint addr = base_offset_bytes + vid * 48u;
        v.pos     = asfloat(vb.Load3(addr + 0u));
        v.normal  = asfloat(vb.Load3(addr + 12u));
        v.uv      = asfloat(vb.Load2(addr + 24u));
        v.tangent = asfloat(vb.Load4(addr + 32u));
        return v;
    }
    if (format_flags == kVtxFmtStandard48Color)
    {
        uint addr = base_offset_bytes + vid * 48u;
        v.pos     = asfloat(vb.Load3(addr + 0u));
        v.normal  = asfloat(vb.Load3(addr + 12u));
        v.uv      = asfloat(vb.Load2(addr + 24u));
        v.tangent = float4(1.0, 0.0, 0.0, 1.0);
        return v;
    }
    if (format_flags == kVtxFmtVoxelPacked16)
    {
        uint addr = base_offset_bytes + vid * 16u;
        uint4 raw = vb.Load4(addr);
        v.pos     = float3(UnpackHalf16(raw.x & 0xFFFFu), UnpackHalf16(raw.x >> 16u),
                           UnpackHalf16(raw.y & 0xFFFFu));
        int nx    = int(raw.y << 8u) >> 24;
        int ny    = int(raw.y) >> 24;
        v.normal  = DecodeOctNormal(float2(float(nx) / 127.0, float(ny) / 127.0));
        v.uv      = float2(UnpackHalf16(raw.z & 0xFFFFu), UnpackHalf16(raw.z >> 16u));
        v.tangent = float4(1.0, 0.0, 0.0, 1.0);
        return v;
    }
    uint addr = base_offset_bytes + vid * max(stride_bytes, 8u);
    uint2 raw = vb.Load2(addr);
    v.pos     = float3(float(raw.x & 0xFFu), float((raw.x >> 8u) & 0xFFu),
                       float((raw.x >> 16u) & 0xFFu));
    v.normal  = DecodeCubeFaceNormal((raw.x >> 24u) & 0x7u);
    v.uv      = float2(float(raw.y & 0xFFFFu) / 65535.0, float(raw.y >> 16u) / 65535.0);
    v.tangent = float4(1.0, 0.0, 0.0, 1.0);
    return v;
}

void PullVertexPosUv(uint vb_slot, uint vid, uint format_flags, uint stride_bytes,
                     uint base_offset_bytes, out float3 out_pos, out float2 out_uv)
{
    ByteAddressBuffer vb = g_vertex_buffers[NonUniformResourceIndex(vb_slot)];
    if (format_flags == kVtxFmtStandard48 || format_flags == kVtxFmtStandard48Color)
    {
        uint addr = base_offset_bytes + vid * 48u;
        out_pos   = asfloat(vb.Load3(addr + 0u));
        out_uv    = asfloat(vb.Load2(addr + 24u));
        return;
    }
    PulledVertex v = PullVertexFull(vb_slot, vid, format_flags, stride_bytes, base_offset_bytes);
    out_pos = v.pos;
    out_uv  = v.uv;
}

#endif
