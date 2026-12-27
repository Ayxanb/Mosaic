/* 3D debug line-list vertex and fragment shader. */

#include "common.slang"

struct DebugLinePush
{
    float4x4 view_proj;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<DebugLinePush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

struct DebugLineVertex
{
    MOSAIC_VK_LOCATION(0) float3 pos : POSITION;
    MOSAIC_VK_LOCATION(1) float4 color : COLOR0;
};

struct DebugLineVaryings
{
    float4 position : SV_Position;
    MOSAIC_VK_LOCATION(0) float4 color : COLOR0;
};

[shader("vertex")]
DebugLineVaryings vertexMain(DebugLineVertex input)
{
    DebugLineVaryings output;
    output.position = mul(push.view_proj, float4(input.pos, 1.0));
    output.color = input.color;
    return output;
}

[shader("fragment")]
float4 fragmentMain(DebugLineVaryings input) : SV_Target0
{
    return input.color;
}
