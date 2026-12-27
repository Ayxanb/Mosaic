// Fragment stage of the unlit and wireframe modes. It takes the vertex output and the draw
// constants of the engine's forward_pbr.slang and writes linear color into the HDR scene target.

#include "common.slang"

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

[[vk::binding(4, 0)]]
SamplerState samplers[];

struct DrawPush {
  float4x4 model;
  float4 base_color; // rgb albedo tint, a roughness
  float4 material;   // y metallic, z emissive strength, w uv scale
  uint4 slots0;      // x frame constants, y albedo texture
  uint4 slots1;      // x sampler, y flags, w emissive texture | alpha cutoff << 16
};

[[vk::push_constant]]
ConstantBuffer<DrawPush> pc;

[[vk::constant_id(0)]]
const uint kWireframe = 0;

static const uint kFlagAlphaClip = 1u << 2u;
static const float kWireGray = 0.5;

struct VertexOut {
  float4 clip_pos : SV_Position;
  float3 world_pos : TEXCOORD0;
  float3 world_normal : TEXCOORD1;
  float2 uv : TEXCOORD2;
  float4 world_tangent : TEXCOORD3;
  nointerpolation uint object_index : TEXCOORD4;
};

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
  if (kWireframe != 0) {
    return float4(kWireGray, kWireGray, kWireGray, 1.0);
  }
  float3 albedo = pc.base_color.rgb;
  float alpha = 1.0;
  const uint sampler_slot = pc.slots1.x & 0xFFFFu;
  if (sampler_slot != 0u && pc.slots0.y != 0u) {
    const float4 texel = sampled_images[NonUniformResourceIndex(pc.slots0.y)].Sample(
        samplers[NonUniformResourceIndex(sampler_slot)], input.uv * max(pc.material.w, 1e-4));
    albedo *= texel.rgb;
    alpha = texel.a;
  }
  const float cutoff = float(pc.slots1.w >> 16u) / 65535.0;
  if ((pc.slots1.y & kFlagAlphaClip) != 0u && alpha < cutoff) {
    discard;
  }
  return float4(albedo * (1.0 + pc.material.z), 1.0);
}
