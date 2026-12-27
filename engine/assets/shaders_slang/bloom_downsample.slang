#include "common.slang"
#include "hdr.slang"
/* Physically-based bloom downsample shader for Mosaic Engine.
   Implements the Jimenez (Call of Duty: Advanced Warfare) 13-tap downsample
   filter. On mip 0, applies Karis luminance weighting across the 5 overlapping
   4-texel groups to suppress specular fireflies and applies a soft-knee
   quadratic brightness threshold. */

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct BloomDownsamplePush {
    uint   src_tex;
    uint   sampler_slot;
    uint   mip_index;
    uint   reserved;
    float2 inv_src_size;
    float  threshold;
    float  soft_knee;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<BloomDownsamplePush> pc MOSAIC_PUSH_CONSTANT_REGISTER;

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
    return (pc.mip_index == 0u) ? SanitizeHdr(c) : c;
}

float Luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float KarisWeight(float3 c) {
    return 1.0 / (1.0 + Luminance(c));
}

float3 ApplySoftThreshold(float3 c, float threshold, float soft_knee) {
    float thresh     = max(threshold, 0.0);
    float knee       = thresh * max(soft_knee, 0.0);
    float brightness = max(c.r, max(c.g, c.b));
    float soft       = brightness - thresh + knee;
    soft             = clamp(soft, 0.0, 2.0 * knee);
    soft             = (soft * soft) / (4.0 * knee + 1e-5);
    float contrib    = max(soft, brightness - thresh);
    contrib         /= max(brightness, 1e-5);
    return c * max(contrib, 0.0);
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    float2 uv = input.uv;
    float  x  = pc.inv_src_size.x;
    float  y  = pc.inv_src_size.y;

    /* 13-tap Jimenez pattern:
       a . b . c
       . j . k .
       d . e . f
       . l . m .
       g . h . i */
    float3 a = SampleSrc(uv + float2(-2.0 * x,  2.0 * y));
    float3 b = SampleSrc(uv + float2( 0.0,      2.0 * y));
    float3 c = SampleSrc(uv + float2( 2.0 * x,  2.0 * y));

    float3 d = SampleSrc(uv + float2(-2.0 * x,  0.0));
    float3 e = SampleSrc(uv);
    float3 f = SampleSrc(uv + float2( 2.0 * x,  0.0));

    float3 g = SampleSrc(uv + float2(-2.0 * x, -2.0 * y));
    float3 h = SampleSrc(uv + float2( 0.0,     -2.0 * y));
    float3 i = SampleSrc(uv + float2( 2.0 * x, -2.0 * y));

    float3 j = SampleSrc(uv + float2(-x,  y));
    float3 k = SampleSrc(uv + float2( x,  y));
    float3 l = SampleSrc(uv + float2(-x, -y));
    float3 m = SampleSrc(uv + float2( x, -y));

    float3 color;
    if (pc.mip_index == 0u) {
        /* 5 overlapping 4-texel groups with Karis luminance weighting to
           prevent single-pixel specular fireflies from shimmering. */
        float3 g0 = (a + b + d + e) * 0.25;
        float3 g1 = (b + c + e + f) * 0.25;
        float3 g2 = (d + e + g + h) * 0.25;
        float3 g3 = (e + f + h + i) * 0.25;
        float3 g4 = (j + k + l + m) * 0.25;

        float w0 = 0.125 * KarisWeight(g0);
        float w1 = 0.125 * KarisWeight(g1);
        float w2 = 0.125 * KarisWeight(g2);
        float w3 = 0.125 * KarisWeight(g3);
        float w4 = 0.500 * KarisWeight(g4);

        float w_sum = max(w0 + w1 + w2 + w3 + w4, 1e-5);
        color = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / w_sum;
        color = ApplySoftThreshold(color, pc.threshold, pc.soft_knee);
    } else {
        color  = e * 0.125;
        color += (a + c + g + i) * 0.03125;
        color += (b + d + f + h) * 0.0625;
        color += (j + k + l + m) * 0.125;
    }

    return float4(SanitizeHdr(color), 1.0);
}
