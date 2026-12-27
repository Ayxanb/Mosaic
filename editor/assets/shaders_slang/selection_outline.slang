// Outlines the covered area of a selection mask in one color, outside of it. The mask has covered
// pixels in r and, of those, the ones that nothing is in front of in g.

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

struct OutlinePush {
  float4 color;          // sRGB-encoded
  float width;           // pixels
  float hidden_opacity;  // where the selection is behind something
  uint mask;
};

[[vk::push_constant]]
ConstantBuffer<OutlinePush> pc;

struct VertexOut {
  float4 position : SV_Position;
};

[shader("vertex")]
VertexOut vertexMain(uint vertex_id : SV_VertexID) {
  VertexOut output;
  output.position =
      float4(vertex_id == 1u ? 3.0 : -1.0, vertex_id == 2u ? 3.0 : -1.0, 0.0, 1.0);
  return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  uint width, height;
  sampled_images[pc.mask].GetDimensions(width, height);
  const int2 pixel = int2(input.position.xy);
  const int2 last = int2(width, height) - 1;
  if (sampled_images[pc.mask].Load(int3(pixel, 0)).r > 0.5) {
    discard;
  }
  const int reach = int(ceil(pc.width)) + 1;
  float nearest = 1e9;
  float visible = 0.0;
  for (int y = -reach; y <= reach; ++y) {
    for (int x = -reach; x <= reach; ++x) {
      const float2 texel = sampled_images[pc.mask].Load(int3(clamp(pixel + int2(x, y), 0, last), 0)).rg;
      const float distance = length(float2(x, y));
      if (texel.r > 0.5 && distance < pc.width + 1.0) {
        nearest = min(nearest, distance);
        visible = max(visible, texel.g);
      }
    }
  }
  const float coverage = saturate(pc.width + 1.0 - nearest);
  if (coverage <= 0.0) {
    discard;
  }
  const float opacity = visible > 0.5 ? 1.0 : pc.hidden_opacity;
  return float4(pc.color.rgb, pc.color.a * coverage * opacity);
}
