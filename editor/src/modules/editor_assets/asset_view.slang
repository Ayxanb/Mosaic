// Shows a texture in a rectangle of the target: all channels over a checkerboard, the colors alone,
// or one channel as gray. The stored values go to the target as they are.

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

[[vk::binding(4, 0)]]
SamplerState samplers[];

struct AssetViewPush {
  float2 origin; // of the picture in the target, pixels
  float2 size;   // of the picture, pixels
  uint source;
  uint source_sampler;
  uint channels; // 0 RGBA, 1 RGB, 2..5 R, G, B, A
  uint level;    // the mip level shown
  float4 light;  // the two colors of the checkerboard
  float4 dark;
  float cell; // the side of one of its squares, pixels
};

[[vk::push_constant]]
ConstantBuffer<AssetViewPush> pc;

struct VertexOut {
  float4 position : SV_Position;
};

[shader("vertex")]
VertexOut vertexMain(uint vertex_id : SV_VertexID) {
  VertexOut output;
  output.position = float4(vertex_id == 1u ? 3.0 : -1.0, vertex_id == 2u ? 3.0 : -1.0, 0.0, 1.0);
  return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  const float2 at = input.position.xy - pc.origin;
  if (any(at < 0.0) || any(at >= pc.size)) {
    return float4(0.0, 0.0, 0.0, 0.0);
  }
  uint width, height, levels;
  sampled_images[pc.source].GetDimensions(pc.level, width, height, levels);
  const float2 uv = at / pc.size;
  const float shrink = float(width) / pc.size.x;
  // Magnified texels stay sharp; a shrunk picture comes from the smaller levels.
  const float4 texel =
      shrink > 1.0
          ? sampled_images[pc.source].SampleLevel(samplers[pc.source_sampler], uv,
                                                  float(pc.level) + log2(shrink))
          : sampled_images[pc.source].Load(int3(int2(uv * float2(width, height)), pc.level));
  if (pc.channels == 0u) {
    const uint2 square = uint2(input.position.xy / pc.cell);
    const float3 behind = ((square.x + square.y) & 1u) != 0u ? pc.dark.rgb : pc.light.rgb;
    return float4(lerp(behind, texel.rgb, texel.a), 1.0);
  }
  if (pc.channels == 1u) {
    return float4(texel.rgb, 1.0);
  }
  return float4(texel[pc.channels - 2u].xxx, 1.0);
}
