// Copies a texture over the viewport. Between targets of one size every pixel reads its own texel.

struct CopyPush {
  uint source;
  uint source_sampler;
};

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

[[vk::binding(4, 0)]]
SamplerState samplers[];

[[vk::push_constant]]
ConstantBuffer<CopyPush> pc;

struct VertexOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vertex_id : SV_VertexID) {
  float2 ndc = float2(vertex_id == 1u ? 3.0 : -1.0, vertex_id == 2u ? 3.0 : -1.0);
  VertexOut output;
  output.position = float4(ndc, 0.0, 1.0);
  output.uv = float2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y);
  return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  return sampled_images[pc.source].SampleLevel(samplers[pc.source_sampler], input.uv, 0.0);
}
