/* Shadow map vertex and alpha-clipped fragment shader.
   Supports both direct per-draw push constants (object_buffer_slot == 0)
   and GPU-driven indirect multi-draw via GpuObjectData SSBO (object_buffer_slot != 0). */

#include "common.slang"
#include "vertex_pull.slang"

struct GpuObjectData
{
    float4x4 model;
    float4x4 prevModel;
    float4   baseColor;
    float4   emissiveColor;
    float4   materialParams;
    uint4    texSlots;
    uint4    meta;
};

struct ShadowPush
{
    float4x4 light_mvp;          /* Direct: light_vp * model. Indirect: cascade light_vp. */
    uint     albedo_slot;
    uint     sampler_slot;
    float    alpha_cutoff;
    float    uv_scale;
    uint     object_buffer_slot; /* Non-zero enables GPU-driven GpuObjectData fetch. */
    uint     flags;
    uint     vertex_buffer_slot;
    uint     instances_slot;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<ShadowPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_shadow_albedo[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuObjectData, ScalarDataLayout> g_shadow_objects[] MOSAIC_DXIL_REGISTER(t0, 12);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_shadow_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct ShadowVaryings
{
    float4 clip_pos : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint object_index : TEXCOORD1;
};

[shader("vertex")]
ShadowVaryings vertexMain(uint vid : SV_VulkanVertexID,
                          uint instanceId : SV_InstanceID,
                          uint startInstance : SV_StartInstanceLocation)
{
    ShadowVaryings o;
    uint vbSlot = push.vertex_buffer_slot;
    if (push.object_buffer_slot != 0u)
    {
        uint instIdx = startInstance + instanceId;
        uint objIdx = instIdx;
        float4x4 modelMat;
        GpuObjectData obj;
        if (push.instances_slot != 0u)
        {
            GpuInstanceData inst = g_instances[push.instances_slot][instIdx];
            objIdx = inst.object_index;
            obj = g_shadow_objects[push.object_buffer_slot][objIdx];
            modelMat = inst.model;
            if (inst.vertex_stream_slot != 0u)
            {
                vbSlot = inst.vertex_stream_slot;
            }
        }
        else
        {
            obj = g_shadow_objects[push.object_buffer_slot][objIdx];
            modelMat = obj.model;
        }
        float3 pulledPos;
        float2 pulledUv;
        PullVertexPosUv(vbSlot, vid, kVtxFmtStandard48, 48u, 0u, pulledPos, pulledUv);
        float4 worldPos = mul(modelMat, float4(pulledPos, 1.0));
        o.clip_pos = mul(push.light_mvp, worldPos);
        float uvScale = (obj.materialParams.z > 0.0) ? obj.materialParams.z : 1.0;
        o.uv = pulledUv * uvScale;
        o.object_index = objIdx;
    }
    else
    {
        float3 pulledPos;
        float2 pulledUv;
        PullVertexPosUv(vbSlot, vid, kVtxFmtStandard48, 48u, 0u, pulledPos, pulledUv);
        o.clip_pos = mul(push.light_mvp, float4(pulledPos, 1.0));
        float uvScale = (push.uv_scale > 0.0) ? push.uv_scale : 1.0;
        o.uv = pulledUv * uvScale;
        o.object_index = 0u;
    }
    return o;
}

[shader("fragment")]
void fragmentMain(ShadowVaryings input)
{
    uint albedoSlot = push.albedo_slot;
    uint samplerSlot = push.sampler_slot;
    float alphaCutoff = push.alpha_cutoff;
    if (push.object_buffer_slot != 0u)
    {
        GpuObjectData obj = g_shadow_objects[push.object_buffer_slot][input.object_index];
        albedoSlot = obj.texSlots.x & 0xFFFFu;
        samplerSlot = obj.meta.x & 0xFFFFu;
        alphaCutoff = float(obj.texSlots.w >> 16u) * (1.0 / 65535.0);
    }
    if (alphaCutoff > 0.0 && albedoSlot != 0u && samplerSlot != 0u)
    {
        /* Per-object slots vary across instances of one indirect draw. */
        float alpha = g_shadow_albedo[NonUniformResourceIndex(albedoSlot)]
                          .Sample(g_shadow_samplers[NonUniformResourceIndex(samplerSlot)], input.uv)
                          .a;
        if (alpha < alphaCutoff)
        {
            discard;
        }
    }
}
