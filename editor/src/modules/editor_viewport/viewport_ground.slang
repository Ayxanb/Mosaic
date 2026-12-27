// The background, where the scene has nothing, and the ground grid: lines every 1 and 10 units on
// the plane y = 0, the X and Z axes in their own colors, fading with distance. Both are drawn over
// the finished picture, and the scene depth hides them.

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

struct GroundPush {
  float4 eye;          // xyz camera position, w near plane
  float4 right;        // xyz camera right, scaled to half the picture's width at distance 1; w far
  float4 up;           // xyz camera up, scaled likewise; w distance at which the grid has faded
  float4 forward;      // xyz camera forward
  float4 line_color;   // sRGB-encoded, as the two axis colors
  float4 x_axis_color;
  float4 z_axis_color;
  uint depth;             // the scene depth, Reverse-Z
  uint background_top;    // sRGB-encoded RGBA8; alpha 0 keeps the picture
  uint background_bottom;
};

[[vk::push_constant]]
ConstantBuffer<GroundPush> pc;

struct VertexOut {
  float4 position : SV_Position;
  float2 ndc : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vertex_id : SV_VertexID) {
  const float2 ndc = float2(vertex_id == 1u ? 3.0 : -1.0, vertex_id == 2u ? 3.0 : -1.0);
  VertexOut output;
  output.position = float4(ndc, 0.0, 1.0);
  output.ndc = ndc;
  return output;
}

// One pixel wide lines at whole numbers of `coordinate`, antialiased.
float Lines(float2 coordinate) {
  const float2 width = max(fwidth(coordinate), 1e-6);
  const float2 pixels = abs(frac(coordinate - 0.5) - 0.5) / width;
  return 1.0 - saturate(min(pixels.x, pixels.y));
}

float4 Unpack(uint color) {
  return float4(color & 0xFFu, (color >> 8u) & 0xFFu, (color >> 16u) & 0xFFu, color >> 24u) / 255.0;
}

// Interleaved gradient noise of one 8-bit step, which hides the steps of a dark gradient.
float Dither(float2 pixel) {
  return (frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
}

float SceneDepth(int2 pixel) {
  uint width, height;
  sampled_images[pc.depth].GetDimensions(width, height);
  const int2 last = int2(width, height) - 1;
  return sampled_images[pc.depth].Load(int3(clamp(pixel, 0, last), 0)).r;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  // forward is a unit vector and the other two are across it, so t is the view distance.
  const float3 ray = pc.forward.xyz + pc.right.xyz * input.ndc.x + pc.up.xyz * input.ndc.y;
  const float t = -pc.eye.y / (abs(ray.y) > 1e-6 ? ray.y : 1e-6);
  const float2 ground = pc.eye.xz + ray.xz * t;
  const float2 footprint = fwidth(ground);
  const float minor = Lines(ground) * saturate(1.0 - 4.0 * max(footprint.x, footprint.y));
  const float major = Lines(ground * 0.1);
  const float2 axes = 1.0 - saturate(abs(ground) / max(footprint, 1e-6) - 0.25);
  const int2 pixel = int2(input.position.xy);
  const float scene = SceneDepth(pixel);
  const float near = pc.eye.w;
  const float far = pc.right.w;
  const bool shown =
      t > 0.0 && (scene <= 0.0 || near * far / (scene * (far - near) + near) >= t * 0.998);

  float3 color = pc.line_color.rgb;
  float alpha = max(minor * 0.5, major) * pc.line_color.a;
  if (axes.y > 0.0) {
    color = pc.x_axis_color.rgb;
    alpha = max(alpha, axes.y * pc.x_axis_color.a);
  } else if (axes.x > 0.0) {
    color = pc.z_axis_color.rgb;
    alpha = max(alpha, axes.x * pc.z_axis_color.a);
  }
  const float distance = length(ground - pc.eye.xz);
  const float fade = 1.0 - smoothstep(0.25 * pc.up.w, pc.up.w, distance);
  // Lines seen nearly edge on would pile up into a band.
  const float facing = saturate(abs(normalize(ray).y) * 12.0);
  alpha = shown ? alpha * fade * facing : 0.0;

  const float4 background = lerp(Unpack(pc.background_bottom), Unpack(pc.background_top),
                                 0.5 + 0.5 * input.ndc.y);
  // Next to a mesh the picture already holds a blend of it and about this color.
  const float around = max(max(SceneDepth(pixel + int2(1, 0)), SceneDepth(pixel - int2(1, 0))),
                           max(SceneDepth(pixel + int2(0, 1)), SceneDepth(pixel - int2(0, 1))));
  if (max(scene, around) <= 0.0 && background.a > 0.5) {
    return float4(lerp(background.rgb, color, alpha) + Dither(input.position.xy), 1.0);
  }
  if (alpha <= 0.002) {
    discard;
  }
  return float4(color, alpha);
}
