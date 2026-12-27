// One step of a dual Kawase blur, down or up, over a premultiplied source.

struct BlurPush {
  uint source;
  uint source_sampler; // linear, clamped to the edge, so that the edges do not darken
  float2 step;         // distance of the diagonal taps, in source texture coordinates
  uint upsample;
  float dither;        // peak noise, in encoded values
  uint linear_values;  // the textures are _SRGB
};

[[vk::binding(0, 0)]]
Texture2D<float4> sampled_images[];

[[vk::binding(4, 0)]]
SamplerState samplers[];

[[vk::push_constant]]
ConstantBuffer<BlurPush> pc;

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

float4 Tap(float2 uv) {
  return sampled_images[pc.source].SampleLevel(samplers[pc.source_sampler], uv, 0.0);
}

float3 SrgbToLinear(float3 c) {
  return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

float3 LinearToSrgb(float3 c) {
  return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

// Triangular noise in (-1, 1) that depends only on the pixel.
float PixelNoise(uint2 pixel) {
  uint2 v = pixel * 1664525u + 1013904223u;
  v.x += v.y * 1664525u;
  v.y += v.x * 1664525u;
  v ^= v >> 16;
  v.x += v.y * 1664525u;
  v.y += v.x * 1664525u;
  v ^= v >> 16;
  float2 n = float2(v >> 8) * (1.0 / 16777216.0);
  return n.x + n.y - 1.0;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target {
  float2 uv = input.uv;
  float2 d = pc.step;
  float4 sum;
  if (pc.upsample == 0u) {
    sum = Tap(uv) * 4.0;
    sum += Tap(uv + float2(-d.x, -d.y)) + Tap(uv + float2(d.x, -d.y));
    sum += Tap(uv + float2(-d.x, d.y)) + Tap(uv + float2(d.x, d.y));
    sum /= 8.0;
  } else {
    float2 h = 0.5 * d;
    sum = Tap(uv + float2(-d.x, 0.0)) + Tap(uv + float2(d.x, 0.0));
    sum += Tap(uv + float2(0.0, -d.y)) + Tap(uv + float2(0.0, d.y));
    sum += 2.0 * (Tap(uv + float2(-h.x, -h.y)) + Tap(uv + float2(h.x, -h.y)));
    sum += 2.0 * (Tap(uv + float2(-h.x, h.y)) + Tap(uv + float2(h.x, h.y)));
    sum /= 12.0;
  }

  if (pc.dither > 0.0) {
    float noise = PixelNoise(uint2(input.position.xy)) * pc.dither;
    float3 color = pc.linear_values != 0u ? LinearToSrgb(sum.rgb) : sum.rgb;
    color = saturate(color + noise);
    sum.rgb = pc.linear_values != 0u ? SrgbToLinear(color) : color;
  }
  return sum;
}
