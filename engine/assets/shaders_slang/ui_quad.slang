/* Screen-space 2D UI quad vertex and fragment shader with bindless texture
 * sampling: solid color, RGBA texture, R8 alpha-mask text, and R8 SDF text. */

#include "common.slang"

struct UiPush
{
    float2 inv_viewport;
    uint   texture_slot;
    uint   sampler_slot;
    uint   flags;        /* bits 0..1: 0 = Rgba/Solid, 1 = AlphaMaskR8, 2 = SdfR8;
                            bit 2: encode the output as sRGB */
    float  sdf_px_range; /* reserved/optional screen-space SDF range */
    float  sdf_edge;     /* SDF alpha threshold (default 0.5) */
    uint   reserved;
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

float3 LinearToSrgb(float3 c)
{
    c = saturate(c);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

float4 Shade(UiVaryings input)
{
    if (push.texture_slot == 0u || push.sampler_slot == 0u) {
        return input.color;
    }

    float4 texel = sampledImages[NonUniformResourceIndex(push.texture_slot)].Sample(
        samplers[NonUniformResourceIndex(push.sampler_slot)], input.uv);
    uint mode = push.flags & 0x3u;
    if (mode == 1u) {
        return float4(input.color.rgb, input.color.a * texel.r);
    }
    if (mode == 2u) {
        float edge = (push.sdf_edge > 0.0) ? push.sdf_edge : 0.5;
        float fw = max(fwidth(texel.r), 1e-4);
        float alpha = smoothstep(edge - 0.5 * fw, edge + 0.5 * fw, texel.r);
        return float4(input.color.rgb, input.color.a * alpha);
    }
    return texel * input.color;
}

[shader("fragment")]
float4 fragmentMain(UiVaryings input) : SV_Target0
{
    float4 color = Shade(input);
    if ((push.flags & 0x4u) != 0u) {
        color.rgb = LinearToSrgb(color.rgb);
    }
    return color;
}
