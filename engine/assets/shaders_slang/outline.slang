#include "common.slang"
#include "vertex_pull.slang"

struct FrameUBO {
    float4x4 view_proj;
};

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 15);

struct OutlinePush {
    float4x4 model;
    float4   color;
    float    thickness;
    uint     frame_ubo_slot;
    uint     vertex_buffer_slot;
    uint     reserved;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<OutlinePush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexOut {
    float4 clip_pos : SV_Position;
};

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VulkanVertexID) {
    FrameUBO f = g_frame_ubos[pc.frame_ubo_slot];
    PulledVertex v = PullVertexFull(pc.vertex_buffer_slot, vid, kVtxFmtStandard48, 48u, 0u);

    float3 n = v.normal;
    float nlen = length(n);
    n = (nlen > 1e-6) ? (n / nlen) : float3(0.0, 1.0, 0.0);

    float3 local_extruded = v.pos + n * pc.thickness;
    float4 world_p = mul(pc.model, float4(local_extruded, 1.0));

    VertexOut o;
    o.clip_pos = mul(f.view_proj, world_p);
    return o;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    return pc.color;
}
