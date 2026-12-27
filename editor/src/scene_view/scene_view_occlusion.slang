// Shows the ambient occlusion buffer as gray: white where nothing is occluded.

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

struct OcclusionPush {
  uint source; // may be smaller than the picture
};

[[vk::push_constant]]
ConstantBuffer<OcclusionPush> pc;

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
  uint width, height;
  sampled_images[pc.source].GetDimensions(width, height);
  const float occlusion =
      sampled_images[pc.source].Load(int3(int2(input.uv * float2(width, height)), 0)).r;
  return float4(occlusion, occlusion, occlusion, 1.0);
}
