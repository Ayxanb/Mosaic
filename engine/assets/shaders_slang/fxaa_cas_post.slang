/* NVIDIA FXAA 3.11 Quality + AMD FidelityFX CAS post-process shader.
   Consumes sRGB LDR color with perceptual luma packed in .a (produced by
   tonemap_post.slang with kTonemapFlagLumaAlpha), applies edge-directed FXAA,
   followed by contrast-adaptive sharpening, and converts to linear when the
   destination render target is hardware sRGB. */

#include "common.slang"

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct FxaaCasPush {
    uint  ldr_tex;
    uint  sampler_slot;
    uint  flags; /* bit 0: dst_is_srgb */
    uint  frame_seed;
    float inv_res_x;
    float inv_res_y;
    float sharpen_strength;
    float grain_strength;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<FxaaCasPush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexOut {
    float4 clip_pos : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VertexID) {
    float2 ndc = float2((vid == 1u) ? 3.0 : -1.0,
                        (vid == 2u) ? 3.0 : -1.0);
    VertexOut o;
    o.clip_pos = float4(ndc, 0.0, 1.0);
    o.uv       = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return o;
}

float3 SrgbToLinear(float3 c) {
    float3 clamped = saturate(c);
    float3 lo      = clamped / 12.92;
    float3 hi      = pow((clamped + 0.055) / 1.055, 2.4);
    return lerp(lo, hi, step(0.04045, clamped));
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

float3 ApplyFxaa311(Texture2D<float4> img, SamplerState samp, float2 uv, float2 inv_res) {
    float4 center = img.SampleLevel(samp, uv, 0.0);
    float  luma_m = center.a;
    float  luma_n = img.SampleLevel(samp, uv + float2( 0.0, -inv_res.y), 0.0).a;
    float  luma_s = img.SampleLevel(samp, uv + float2( 0.0,  inv_res.y), 0.0).a;
    float  luma_e = img.SampleLevel(samp, uv + float2( inv_res.x,  0.0), 0.0).a;
    float  luma_w = img.SampleLevel(samp, uv + float2(-inv_res.x,  0.0), 0.0).a;

    float luma_min = min(luma_m, min(min(luma_n, luma_s), min(luma_e, luma_w)));
    float luma_max = max(luma_m, max(max(luma_n, luma_s), max(luma_e, luma_w)));
    float range    = luma_max - luma_min;
    if (range < max(0.0312, luma_max * 0.125)) {
        return center.rgb;
    }

    float luma_nw = img.SampleLevel(samp, uv + float2(-inv_res.x, -inv_res.y), 0.0).a;
    float luma_ne = img.SampleLevel(samp, uv + float2( inv_res.x, -inv_res.y), 0.0).a;
    float luma_sw = img.SampleLevel(samp, uv + float2(-inv_res.x,  inv_res.y), 0.0).a;
    float luma_se = img.SampleLevel(samp, uv + float2( inv_res.x,  inv_res.y), 0.0).a;

    /* Subpixel aliasing blend factor. */
    float luma_avg  = (2.0 * (luma_n + luma_s + luma_e + luma_w) +
                       (luma_nw + luma_ne + luma_sw + luma_se)) * (1.0 / 12.0);
    float subpix_a  = saturate(abs(luma_avg - luma_m) / max(range, 1e-5));
    float subpix_b  = (-2.0 * subpix_a + 3.0) * subpix_a * subpix_a;
    float subpix_f  = subpix_b * subpix_b * 0.75;

    /* Edge orientation (horizontal vs vertical). */
    float edge_h = abs(-2.0 * luma_w + luma_nw + luma_sw) +
                   abs(-2.0 * luma_m + luma_n  + luma_s ) * 2.0 +
                   abs(-2.0 * luma_e + luma_ne + luma_se);
    float edge_v = abs(-2.0 * luma_n + luma_nw + luma_ne) +
                   abs(-2.0 * luma_m + luma_w  + luma_e ) * 2.0 +
                   abs(-2.0 * luma_s + luma_sw + luma_se);
    bool is_horiz = (edge_h >= edge_v);

    float luma1 = is_horiz ? luma_n : luma_w;
    float luma2 = is_horiz ? luma_s : luma_e;
    float grad1 = abs(luma1 - luma_m);
    float grad2 = abs(luma2 - luma_m);
    bool  is_1_steepest = (grad1 >= grad2);
    float grad_scaled   = 0.25 * max(grad1, grad2);

    float step_len = is_horiz ? inv_res.y : inv_res.x;
    float luma_loc = 0.0;
    if (is_1_steepest) {
        step_len = -step_len;
        luma_loc = 0.5 * (luma1 + luma_m);
    } else {
        luma_loc = 0.5 * (luma2 + luma_m);
    }

    float2 cur_uv = uv;
    if (is_horiz) {
        cur_uv.y += step_len * 0.5;
    } else {
        cur_uv.x += step_len * 0.5;
    }

    float2 offset = is_horiz ? float2(inv_res.x, 0.0) : float2(0.0, inv_res.y);
    float2 uv1 = cur_uv - offset;
    float2 uv2 = cur_uv + offset;

    float luma_end1 = img.SampleLevel(samp, uv1, 0.0).a - luma_loc;
    float luma_end2 = img.SampleLevel(samp, uv2, 0.0).a - luma_loc;
    bool  reached1  = (abs(luma_end1) >= grad_scaled);
    bool  reached2  = (abs(luma_end2) >= grad_scaled);

    static const float kStepSizes[12] = {
        1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0
    };

    [unroll]
    for (uint i = 0u; i < 12u; ++i) {
        if (reached1 && reached2) {
            break;
        }
        float2 step_off = offset * kStepSizes[i];
        if (!reached1) {
            uv1      -= step_off;
            luma_end1 = img.SampleLevel(samp, uv1, 0.0).a - luma_loc;
            reached1  = (abs(luma_end1) >= grad_scaled);
        }
        if (!reached2) {
            uv2      += step_off;
            luma_end2 = img.SampleLevel(samp, uv2, 0.0).a - luma_loc;
            reached2  = (abs(luma_end2) >= grad_scaled);
        }
    }

    float dist1 = is_horiz ? (uv.x - uv1.x) : (uv.y - uv1.y);
    float dist2 = is_horiz ? (uv2.x - uv.x) : (uv2.y - uv.y);
    bool  is_dir1   = (dist1 < dist2);
    float dist_min  = min(dist1, dist2);
    float edge_span = max(dist1 + dist2, 1e-6);

    bool  luma_lt_loc = (luma_m < luma_loc);
    bool  good_span   = is_dir1 ? ((luma_end1 < 0.0) != luma_lt_loc)
                                : ((luma_end2 < 0.0) != luma_lt_loc);
    float pixel_off   = good_span ? (-dist_min / edge_span + 0.5) : 0.0;
    float final_off   = max(pixel_off, subpix_f);

    float2 final_uv = uv;
    if (is_horiz) {
        final_uv.y += final_off * step_len;
    } else {
        final_uv.x += final_off * step_len;
    }
    return img.SampleLevel(samp, final_uv, 0.0).rgb;
}

float3 ApplyCas5Tap(float3 c, float3 n, float3 s, float3 e, float3 w, float strength) {
    float3 mn = min(c, min(min(n, s), min(e, w)));
    float3 mx = max(c, max(max(n, s), max(e, w)));
    float3 amp = saturate(min(mn, 1.0 - mx) / max(mx, float3(1e-5, 1e-5, 1e-5)));
    amp = sqrt(amp);
    float peak = -1.0 / lerp(8.0, 5.0, saturate(strength));
    float3 wt  = amp * peak;
    return saturate((c + (n + s + e + w) * wt) / (1.0 + 4.0 * wt));
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    if (pc.sampler_slot == 0u || pc.ldr_tex == 0u) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    Texture2D<float4> img  = g_sampled_images[pc.ldr_tex];
    SamplerState      samp = g_samplers[pc.sampler_slot];
    float2 inv_res = float2(pc.inv_res_x, pc.inv_res_y);

    float3 raw_c = img.SampleLevel(samp, input.uv, 0.0).rgb;
    float3 color = ApplyFxaa311(img, samp, input.uv, inv_res);

    if (pc.sharpen_strength > 0.0) {
        float fxaa_delta = saturate(length(color - raw_c) * 8.0);
        float eff_sharp  = pc.sharpen_strength * (1.0 - fxaa_delta);
        if (eff_sharp > 1e-3) {
            float3 n = img.SampleLevel(samp, input.uv + float2( 0.0, -inv_res.y), 0.0).rgb;
            float3 s = img.SampleLevel(samp, input.uv + float2( 0.0,  inv_res.y), 0.0).rgb;
            float3 e = img.SampleLevel(samp, input.uv + float2( inv_res.x,  0.0), 0.0).rgb;
            float3 w = img.SampleLevel(samp, input.uv + float2(-inv_res.x,  0.0), 0.0).rgb;
            color = ApplyCas5Tap(color, n, s, e, w, eff_sharp);
        }
    }

    if (pc.grain_strength > 0.0) {
        color = SrgbToLinear(color);
        color = saturate(color + FilmGrainNoise(input.clip_pos.xy, pc.frame_seed) * pc.grain_strength);
        if ((pc.flags & 1u) == 0u) {
            color = LinearToSrgb(color);
        }
    } else if ((pc.flags & 1u) != 0u) {
        color = SrgbToLinear(color);
    }
    return float4(color, 1.0);
}
