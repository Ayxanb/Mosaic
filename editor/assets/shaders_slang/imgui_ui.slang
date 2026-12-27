/* Dear ImGui triangles. Colors and textures are sRGB-encoded and stay so through blending; the
 * output is premultiplied alpha. */

#include "common.slang"

struct ImGuiPush
{
    float2 scale;
    float2 translate;
    float2 inv_target;
    uint   texture_slot;
    uint   sampler_slot;
    uint   flags;
};

static const uint kLinearOutput = 1u; // the target is _SRGB
static const uint kBackdrop = 2u;     // sample at the pixel's own position
static const uint kSrgbSource = 4u;   // the texture is _SRGB, so sampling has decoded it

MOSAIC_PUSH_CONSTANT ConstantBuffer<ImGuiPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(0, 0) Texture2D<float4> sampledImages[] MOSAIC_DXIL_REGISTER(t0, 10);
MOSAIC_VK_BINDING(4, 0) SamplerState      samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct ImGuiVertex
{
    MOSAIC_VK_LOCATION(0) float2 pos : POSITION;
    MOSAIC_VK_LOCATION(1) float2 uv : TEXCOORD0;
    MOSAIC_VK_LOCATION(2) float4 color : COLOR0;
};

struct ImGuiVaryings
{
    float4 position : SV_Position;
    MOSAIC_VK_LOCATION(0) float2 uv : TEXCOORD0;
    MOSAIC_VK_LOCATION(1) float4 color : COLOR0;
};

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

float3 LinearToSrgb(float3 c)
{
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

[shader("vertex")]
ImGuiVaryings vertexMain(ImGuiVertex input)
{
    ImGuiVaryings output;
    output.position = float4(input.pos * push.scale + push.translate, 0.0, 1.0);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}

[shader("fragment")]
float4 fragmentMain(ImGuiVaryings input) : SV_Target0
{
    const bool backdrop = (push.flags & kBackdrop) != 0u;
    const float2 uv = backdrop ? input.position.xy * push.inv_target : input.uv;
    float4 texel = sampledImages[NonUniformResourceIndex(push.texture_slot)].Sample(
        samplers[NonUniformResourceIndex(push.sampler_slot)], uv);
    if ((push.flags & kSrgbSource) != 0u)
        texel.rgb = LinearToSrgb(texel.rgb);
    // What lies below a glass surface is a finished screen, whose alpha carries no meaning.
    if (backdrop)
        texel.a = 1.0;

    float4 color = texel * input.color;
    if ((push.flags & kLinearOutput) != 0u)
        color.rgb = SrgbToLinear(color.rgb);
    return float4(color.rgb * color.a, color.a);
}
