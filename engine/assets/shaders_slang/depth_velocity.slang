/* Reverse-Z Depth + 2D screen-space velocity pre-pass shader.
   Reads per-object transforms (model, prev_model) and material alpha-clip info
   from the GPU-driven GpuObjectData StorageBuffer, supports previous-frame
   skinned vertex positions for deforming characters, and writes RG16F UV-space
   motion vectors (current_uv - prev_uv) for TAA reprojection. */

#include "common.slang"
#include "vertex_pull.slang"

static const uint kFlagAlphaClip = 1u << 2u;

struct DepthVelocityFrameData
{
    float4x4 currViewProjJittered;
    float4x4 currViewProjUnjittered;
    float4x4 prevViewProjUnjittered;
    float4   clipPlane;
};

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

struct SkinnedVertexPos
{
    float3 position;
    float3 normal;
    float2 uv;
    float4 tangent;
};

struct DepthVelocityPush
{
    uint frameParamsSlot;
    uint objectBufferSlot;
    uint flags;
    uint baseInstance;
    uint instancesSlot;
    uint vertexBufferSlot;
    uint pad0;
    uint pad1;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<DepthVelocityPush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<DepthVelocityFrameData, ScalarDataLayout> g_dv_frames[] MOSAIC_DXIL_REGISTER(t0, 11);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuObjectData, ScalarDataLayout> g_objects[] MOSAIC_DXIL_REGISTER(t0, 12);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<SkinnedVertexPos, ScalarDataLayout> g_prev_skinned[] MOSAIC_DXIL_REGISTER(t0, 13);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 14);

struct VertexOut
{
    float4 clipPos     : SV_Position;
    float4 currClip    : TEXCOORD0;
    float4 prevClip    : TEXCOORD1;
    float2 uv          : TEXCOORD2;
    nointerpolation uint objectIndex : TEXCOORD3;
    float  clip_dist[1] : SV_ClipDistance;
};

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VulkanVertexID,
                     uint localVid : SV_VertexID,
                     uint instanceId : SV_InstanceID,
                     uint startInstance : SV_StartInstanceLocation)
{
    uint instIdx = startInstance + instanceId + pc.baseInstance;
    DepthVelocityFrameData frame = g_dv_frames[pc.frameParamsSlot][0];
    uint objIdx = instIdx;
    uint vbSlot = pc.vertexBufferSlot;
    float4x4 currModel;
    float4x4 prevModel;
    uint prevSkinnedSlot = 0u;
    GpuObjectData obj;
    if (pc.instancesSlot != 0u)
    {
        GpuInstanceData inst = g_instances[pc.instancesSlot][instIdx];
        objIdx = inst.object_index;
        obj = g_objects[pc.objectBufferSlot][objIdx];
        currModel = inst.model;
        prevModel = inst.prev_model;
        prevSkinnedSlot = inst.prev_skinned_vb_slot;
        if (inst.vertex_stream_slot != 0u)
        {
            vbSlot = inst.vertex_stream_slot;
        }
    }
    else
    {
        obj = g_objects[pc.objectBufferSlot][objIdx];
        currModel = obj.model;
        prevModel = obj.prevModel;
        prevSkinnedSlot = obj.meta.w;
    }

    float3 pulledPos;
    float2 pulledUv;
    PullVertexPosUv(vbSlot, vid, kVtxFmtStandard48, 48u, 0u, pulledPos, pulledUv);

    float3 prevLocalPos = pulledPos;
    if (prevSkinnedSlot != 0u)
    {
        prevLocalPos = g_prev_skinned[NonUniformResourceIndex(prevSkinnedSlot)][localVid].position;
    }

    float4 currWorld = mul(currModel, float4(pulledPos, 1.0));
    float4 prevWorld = mul(prevModel, float4(prevLocalPos, 1.0));

    VertexOut o;
    o.clipPos      = mul(frame.currViewProjJittered, currWorld);
    o.currClip     = mul(frame.currViewProjUnjittered, currWorld);
    o.prevClip     = mul(frame.prevViewProjUnjittered, prevWorld);
    o.uv           = pulledUv * obj.materialParams.z;
    o.objectIndex  = objIdx;
    o.clip_dist[0] = (dot(frame.clipPlane.xyz, frame.clipPlane.xyz) > 0.0 || frame.clipPlane.w != 0.0)
                         ? (dot(currWorld.xyz, frame.clipPlane.xyz) + frame.clipPlane.w)
                         : 1.0;
    return o;
}

void AlphaClipTest(VertexOut input)
{
    GpuObjectData obj = g_objects[pc.objectBufferSlot][input.objectIndex];
    uint flags = obj.meta.y & 0xFFFFu;
    if ((flags & kFlagAlphaClip) != 0u)
    {
        uint albedoSlot = obj.texSlots.x & 0xFFFFu;
        uint samplerSlot = obj.meta.x & 0xFFFFu;
        float alphaCutoff = float(obj.texSlots.w >> 16u) * (1.0 / 65535.0);
        float alpha = 1.0 - float(obj.meta.y >> 16u) * (1.0 / 65535.0);
        if (albedoSlot != 0u && samplerSlot != 0u)
        {
            alpha *= g_sampled_images[NonUniformResourceIndex(albedoSlot)]
                         .Sample(g_samplers[NonUniformResourceIndex(samplerSlot)], input.uv)
                         .a;
        }
        if (alpha < alphaCutoff)
        {
            discard;
        }
    }
}

[shader("fragment")]
float2 fragmentMain(VertexOut input) : SV_Target0
{
    AlphaClipTest(input);

    float currInvW = (abs(input.currClip.w) > 1e-6) ? (1.0 / input.currClip.w) : 0.0;
    float prevInvW = (abs(input.prevClip.w) > 1e-6) ? (1.0 / input.prevClip.w) : 0.0;

    float2 currNdc = input.currClip.xy * currInvW;
    float2 prevNdc = input.prevClip.xy * prevInvW;

    float2 currUv = currNdc * float2(0.5, -0.5) + float2(0.5, 0.5);
    float2 prevUv = prevNdc * float2(0.5, -0.5) + float2(0.5, 0.5);

    return currUv - prevUv;
}

[shader("fragment")]
void fragmentMainDepthOnly(VertexOut input)
{
    AlphaClipTest(input);
}
