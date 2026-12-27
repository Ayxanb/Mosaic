/* Screen-space 2D UI quad vertex and fragment shader with optional bindless
 * texture sampling (texture_slot == 0 renders untextured solid color). */

#include "common.slang"

struct UiPush
{
    float2 inv_viewport;
    uint   texture_slot;
    uint   sampler_slot;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<UiPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(0, 0) Texture2D<float4> sampledImages[] MOSAIC_DXIL_REGISTER(t0, 10);
MOSAIC_VK_BINDING(4, 0) SamplerState      samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct UiVertex
{
    MOSAIC_VK_LOCATION(0) float2 pos : POSITION;
    MOSAIC_VK_LOCATION(1) float2 uv : TEXCOORD0;
    MOSAIC_VK_LOCATION(2) float4 color : COLOR0;
};

struct UiVaryings
{
    float4 position : SV_Position;
    MOSAIC_VK_LOCATION(0) float2 uv : TEXCOORD0;
    MOSAIC_VK_LOCATION(1) float4 color : COLOR0;
};

[shader("vertex")]
UiVaryings vertexMain(UiVertex input)
{
    UiVaryings output;
    float ndc_x = input.pos.x * 2.0 * push.inv_viewport.x - 1.0;
    float ndc_y = 1.0 - input.pos.y * 2.0 * push.inv_viewport.y;
    output.position = float4(ndc_x, ndc_y, 0.0, 1.0);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}

[shader("fragment")]
float4 fragmentMain(UiVaryings input) : SV_Target0
{
    if (push.texture_slot != 0u && push.sampler_slot != 0u) {
        return sampledImages[NonUniformResourceIndex(push.texture_slot)].Sample(
                   samplers[NonUniformResourceIndex(push.sampler_slot)], input.uv) *
               input.color;
    }
    return input.color;
}
