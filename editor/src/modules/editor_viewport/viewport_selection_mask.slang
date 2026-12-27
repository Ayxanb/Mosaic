// Draws the selected meshes into the mask that selection_outline.slang reads: r where they cover a
// pixel, g where the scene has nothing in front of them there.

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

struct MaskPush {
  float4x4 model_view_projection;
  uint depth; // the scene depth, Reverse-Z
};

[[vk::push_constant]]
ConstantBuffer<MaskPush> pc;

struct VertexIn {
  float3 position : POSITION;
};

struct VertexOut {
  float4 position : SV_Position;
};

[shader("vertex")]
VertexOut vertexMain(VertexIn input) {
  VertexOut output;
  output.position = mul(pc.model_view_projection, float4(input.position, 1.0));
  return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  const float scene = sampled_images[pc.depth].Load(int3(int2(input.position.xy), 0)).r;
  // The surface itself is in the scene depth, computed by another shader: allow for that.
  const bool visible = input.position.z >= scene * 0.998;
  return float4(1.0, visible ? 1.0 : 0.0, 0.0, 0.0);
}
