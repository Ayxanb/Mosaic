/* HDR post-process tone-mapping shader for Mosaic Engine.
   Combines linear HDR scene color with optional mip bloom, applies exposure,
   optional radial vignette, ACES filmic tone mapping, optional subtle film
   grain, and conditional sRGB encoding based on whether the destination
   render target is sRGB. Ambient occlusion is applied physically to indirect
   and IBL lighting before tonemapping rather than as a post-lighting hack. */

#include "common.slang"
#include "hdr.slang"

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct TonemapPostPush {
    uint  hdr_tex;
    uint  bloom_tex;
    uint  sampler_slot;
    uint  flags; /* bit 0: dst_is_srgb, bit 1: bloom, bit 2: agx, bit 3: luma_alpha */
    float exposure;
    float bloom_intensity;
    float vignette_strength;
    float grain_strength;
    float sharpen_strength;
    float inv_res_x;
    float inv_res_y;
    uint  frame_seed;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<TonemapPostPush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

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

float3 AcesToneMap(float3 x) {
    /* Soft-toe filmic tone mapper: preserves dark shadow/night detail instead
       of Narkowicz ACES's 0.214x toe crush while keeping smooth highlight roll-off. */
    float3 v    = max(x, 0.0);
    float3 aces = saturate((v * (2.51 * v + 0.03)) / (v * (2.43 * v + 0.59) + 0.14));
    float3 soft = v / (v + 0.85);
    float  lum  = dot(v, float3(0.2126, 0.7152, 0.0722));
    float  t    = smoothstep(0.02, 0.35, lum);
    return saturate(lerp(soft, aces, t));
}

float3 AgxDefaultContrastApprox(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return + 15.5     * x4 * x2
           - 40.14    * x4 * x
           + 31.96    * x4
           - 6.868    * x2 * x
           + 0.4298   * x2
           + 0.1191   * x
           - 0.00232;
}

float3 AgxToneMap(float3 val) {
    static const float3x3 agx_mat = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104
    );
    static const float3x3 agx_mat_inv = float3x3(
         1.19687900512017,  -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562, 1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241, 1.15107367264116
    );
    const float min_ev = -12.47393;
    const float max_ev =   4.026069;

    float3 v = mul(agx_mat, max(val, float3(1e-10, 1e-10, 1e-10)));
    v = clamp(log2(max(v, float3(1e-10, 1e-10, 1e-10))), min_ev, max_ev);
    v = (v - min_ev) / (max_ev - min_ev);
    v = AgxDefaultContrastApprox(v);
    v = mul(agx_mat_inv, v);
    /* AgX sigmoid output is display-encoded (~gamma 2.2); linearize so downstream
       conditional LinearToSrgb matches sRGB vs UNORM swapchain targets. */
    return pow(saturate(v), float3(2.2, 2.2, 2.2));
}

float3 LinearToSrgb(float3 c) {
    float3 clamped = saturate(c);
    float3 lo      = clamped * 12.92;
    float3 hi      = 1.055 * pow(clamped, 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, clamped));
}

float FilmGrainNoise(float2 pixel_coord, uint frame_seed) {
    float2 offset = float2(float(frame_seed & 1023u) * 5.588238,
                           float((frame_seed >> 4u) & 1023u) * 1.618034);
    return frac(52.9829189 * frac(dot(pixel_coord + offset, float2(0.06711056, 0.00583715)))) - 0.5;
}

float3 EvalTonemappedLinear(SamplerState samp, float2 uv) {
    float3 hdr = SanitizeHdr(g_sampled_images[pc.hdr_tex].SampleLevel(samp, uv, 0.0).rgb);
    if ((pc.flags & 2u) != 0u && pc.bloom_tex != 0u) {
        float3 bloom = SanitizeHdr(g_sampled_images[pc.bloom_tex].SampleLevel(samp, uv, 0.0).rgb);
        hdr += bloom * max(pc.bloom_intensity, 0.0);
    }
    float3 color = SanitizeHdr(hdr * max(pc.exposure, 0.0));
    if (pc.vignette_strength > 0.0) {
        float2 centered = uv * 2.0 - 1.0;
        color *= saturate(1.0 - dot(centered, centered) * 0.5 * pc.vignette_strength);
    }
    return ((pc.flags & 4u) != 0u) ? AgxToneMap(color) : AcesToneMap(color);
}

float3 CompressCas(float3 x) {
    float3 v = max(x, 0.0);
    return sqrt(v / (1.0 + v));
}

float3 ApplyCasLinear(float3 c, float3 n, float3 s, float3 e, float3 w, float strength) {
    float3 cp   = CompressCas(c);
    float3 np   = CompressCas(n);
    float3 sp   = CompressCas(s);
    float3 ep   = CompressCas(e);
    float3 wp   = CompressCas(w);
    float3 mn   = min(cp, min(min(np, sp), min(ep, wp)));
    float3 mx   = max(cp, max(max(np, sp), max(ep, wp)));
    float3 amp  = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, float3(1e-5, 1e-5, 1e-5))));
    float  peak = -1.0 / lerp(8.0, 5.0, saturate(strength));
    float3 wt   = amp * peak;
    float3 lo   = min(c, min(min(n, s), min(e, w)));
    float3 hi   = max(c, max(max(n, s), max(e, w)));
    float3 res  = (c + (n + s + e + w) * wt) / (1.0 + 4.0 * wt);
    return clamp(res, lo, hi);
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    if (pc.sampler_slot == 0u || pc.hdr_tex == 0u) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    SamplerState linear_samp = g_samplers[pc.sampler_slot];
    float3 color;

    if ((pc.flags & 8u) != 0u) {
        color = EvalTonemappedLinear(linear_samp, input.uv);
        float3 srgb = LinearToSrgb(color);
        return float4(srgb, dot(srgb, float3(0.299, 0.587, 0.114)));
    }

    if (pc.sharpen_strength > 0.0 && pc.inv_res_x > 0.0 && pc.inv_res_y > 0.0) {
        float3 bloom_add = float3(0.0, 0.0, 0.0);
        if ((pc.flags & 2u) != 0u && pc.bloom_tex != 0u) {
            bloom_add = SanitizeHdr(g_sampled_images[pc.bloom_tex].SampleLevel(linear_samp, input.uv, 0.0).rgb) *
                        max(pc.bloom_intensity, 0.0);
        }
        float exposure_vig = max(pc.exposure, 0.0);
        if (pc.vignette_strength > 0.0) {
            float2 centered = input.uv * 2.0 - 1.0;
            exposure_vig *= saturate(1.0 - dot(centered, centered) * 0.5 * pc.vignette_strength);
        }
        float3 c = (SanitizeHdr(g_sampled_images[pc.hdr_tex].SampleLevel(linear_samp, input.uv, 0.0).rgb) + bloom_add) * exposure_vig;
        float3 n = (SanitizeHdr(g_sampled_images[pc.hdr_tex].SampleLevel(linear_samp, input.uv + float2(0.0, -pc.inv_res_y), 0.0).rgb) + bloom_add) * exposure_vig;
        float3 s = (SanitizeHdr(g_sampled_images[pc.hdr_tex].SampleLevel(linear_samp, input.uv + float2(0.0,  pc.inv_res_y), 0.0).rgb) + bloom_add) * exposure_vig;
        float3 e = (SanitizeHdr(g_sampled_images[pc.hdr_tex].SampleLevel(linear_samp, input.uv + float2( pc.inv_res_x, 0.0), 0.0).rgb) + bloom_add) * exposure_vig;
        float3 w = (SanitizeHdr(g_sampled_images[pc.hdr_tex].SampleLevel(linear_samp, input.uv + float2(-pc.inv_res_x, 0.0), 0.0).rgb) + bloom_add) * exposure_vig;
        float3 sharp = SanitizeHdr(ApplyCasLinear(c, n, s, e, w, pc.sharpen_strength));
        color = ((pc.flags & 4u) != 0u) ? AgxToneMap(sharp) : AcesToneMap(sharp);
    } else {
        color = EvalTonemappedLinear(linear_samp, input.uv);
    }

    if (pc.grain_strength > 0.0) {
        color = saturate(color + FilmGrainNoise(input.clip_pos.xy, pc.frame_seed) * pc.grain_strength);
    }

    if ((pc.flags & 1u) == 0u) {
        color = LinearToSrgb(color);
    }
    return float4(color, 1.0);
}
