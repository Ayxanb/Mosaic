// The ambient gradient behind the editor: a soft, warped blend of three colors with static grain.

struct BackdropPush {
  float4 stops[3];    // sRGB-encoded rgb
  float2 size;        // target, in pixels
  float2 direction;   // unit vector of the gradient angle, y down
  float saturation;
  float grain;        // peak brightness change
  float alpha;        // the output is premultiplied by it
  uint linear_output; // the target is _SRGB
};

[[vk::push_constant]]
ConstantBuffer<BackdropPush> pc;

[shader("vertex")]
float4 vertexMain(uint vertex_id : SV_VertexID) : SV_Position {
  float2 ndc = float2(vertex_id == 1u ? 3.0 : -1.0, vertex_id == 2u ? 3.0 : -1.0);
  return float4(ndc, 0.0, 1.0);
}

// Two independent values in [0, 1) that depend only on the pixel, so the grain does not move.
float2 PixelNoise(uint2 pixel) {
  uint2 v = pixel * 1664525u + 1013904223u;
  v.x += v.y * 1664525u;
  v.y += v.x * 1664525u;
  v ^= v >> 16;
  v.x += v.y * 1664525u;
  v.y += v.x * 1664525u;
  v ^= v >> 16;
  return float2(v >> 8) * (1.0 / 16777216.0);
}

float3 SrgbToLinear(float3 c) {
  return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

[shader("fragment")]
float4 fragmentMain(float4 position : SV_Position) : SV_Target {
  float2 uv = position.xy / pc.size;
  float2 centered = position.xy - 0.5 * pc.size;
  // 0 and 1 fall on the two corners furthest along the angle.
  float length_px = dot(abs(pc.direction), pc.size);
  float t = saturate(dot(centered, pc.direction) / length_px + 0.5);

  // Bends the lines of equal color like a mesh gradient. |warp| <= 0.17 keeps t monotonic along
  // the angle and inside [0, 1].
  float2 q = uv * 3.14159265;
  float warp = 0.11 * sin(q.x * 1.6 + 0.7) * sin(q.y * 1.3 + 0.2) +
               0.06 * sin((q.x - q.y) * 1.2 + 2.1);
  t += 4.0 * warp * t * (1.0 - t);

  // A Bezier curve: smooth through the middle color, and never outside the three.
  float s = 1.0 - t;
  float3 color = s * s * pc.stops[0].rgb + 2.0 * s * t * pc.stops[1].rgb +
                 t * t * pc.stops[2].rgb;

  float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
  color = lerp(float3(luma, luma, luma), color, pc.saturation);

  // Triangular noise of at least one 8-bit step hides the bands of a shallow gradient.
  float2 noise = PixelNoise(uint2(position.xy));
  color = saturate(color + (noise.x + noise.y - 1.0) * max(pc.grain, 1.0 / 255.0));

  color *= pc.alpha;
  if (pc.linear_output != 0u)
    color = SrgbToLinear(color);
  return float4(color, pc.alpha);
}
