#include "common.slang"
#include "hdr.slang"
/* Physically-based bloom upsample shader for Mosaic Engine.
   Implements a 9-tap tent filter (1, 2, 1; 2, 4, 2; 1, 2, 1) / 16.0 sampled at
   inv_src_size * filter_radius, intended for additive blending (ONE + ONE)
   onto the next higher bloom mip level. */

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct BloomUpsamplePush {
    uint   src_tex;
    uint   sampler_slot;
    uint   reserved0;
    uint   reserved1;
    float2 inv_src_size;
    float  filter_radius;
    float  reserved2;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<BloomUpsamplePush> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexOut {
    float4 clip_pos : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VertexID) {
    /* Fullscreen triangle covering NDC [-1, 1] x [-1, 1].
       Vulkan negative-height viewport maps NDC y = +1 to top (v = 0) and
       NDC y = -1 to bottom (v = 1). */
    float2 ndc = float2((vid == 1u) ? 3.0 : -1.0,
                        (vid == 2u) ? 3.0 : -1.0);
    VertexOut o;
    o.clip_pos = float4(ndc, 0.0, 1.0);
    o.uv       = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return o;
}

float3 SampleSrc(float2 uv) {
    if (pc.src_tex == 0u || pc.sampler_slot == 0u) return float3(0.0);
    float3 c = g_sampled_images[pc.src_tex]
                   .SampleLevel(g_samplers[pc.sampler_slot], uv, 0.0)
                   .rgb;
    return SanitizeHdr(c);
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    float2 uv = input.uv;
    float  x  = pc.inv_src_size.x * pc.filter_radius;
    float  y  = pc.inv_src_size.y * pc.filter_radius;

    /* 3x3 tent kernel:
       1 2 1
       2 4 2  * (1 / 16)
       1 2 1 */
    float3 a = SampleSrc(uv + float2(-x,  y));
    float3 b = SampleSrc(uv + float2( 0.0, y));
    float3 c = SampleSrc(uv + float2( x,  y));

    float3 d = SampleSrc(uv + float2(-x,  0.0));
    float3 e = SampleSrc(uv);
    float3 f = SampleSrc(uv + float2( x,  0.0));

    float3 g = SampleSrc(uv + float2(-x, -y));
    float3 h = SampleSrc(uv + float2( 0.0, -y));
    float3 i = SampleSrc(uv + float2( x, -y));

    float3 color = (e * 4.0 + (b + d + f + h) * 2.0 + (a + c + g + i)) * (1.0 / 16.0);
    return float4(SanitizeHdr(color), 1.0);
}
