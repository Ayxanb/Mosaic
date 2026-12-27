/* Temporal Anti-Aliasing resolve shader for Mosaic Engine.
   Supports both dynamic/skinned screen-space velocity buffers (via 3x3
   closest-depth dilation in Reverse-Z) and properly unjittered camera-motion
   fallback reprojection when no velocity buffer is bound. Uses 5-tap
   Catmull-Rom history reconstruction, reversible Karis/Reinhard tone
   weighting, Salvi 2016 YCoCg variance AABB clipping, and adaptive
   motion/edge feedback. */

#include "common.slang"
#include "hdr.slang"

MOSAIC_VK_BINDING(0, 0) Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);
MOSAIC_VK_BINDING(4, 0) SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct TaaResolvePush {
    float4x4 reproj_matrix;
    uint hdr_tex;
    uint history_tex;
    uint depth_tex;
    uint velocity_tex;
    uint linear_sampler;
    uint point_sampler;
    uint flags;
    float res_x;
    float res_y;
    float jitter_x;
    float jitter_y;
    float feedback_min;
    float feedback_max;
    float variance_gamma;
    uint pad0;
    uint pad1;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<TaaResolvePush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VSOutput {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

[shader("vertex")]
VSOutput vertexMain(uint vid : SV_VertexID) {
    float2 ndc = float2((vid == 1u) ? 3.0 : -1.0, (vid == 2u) ? 3.0 : -1.0);
    VSOutput o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return o;
}

float Luma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

/* Reversible Karis/Reinhard tone weighting suppresses HDR specular fireflies
   during temporal blending and 3x3 neighborhood clamping. */
float3 ToneWeight(float3 c) {
    return c * rcp(1.0 + Luma(c));
}

float3 ToneUnweight(float3 c) {
    return c * rcp(max(1.0 - Luma(c), 1e-4));
}

float3 RgbToYCoCg(float3 rgb) {
    float y  =  0.25 * rgb.r + 0.50 * rgb.g + 0.25 * rgb.b;
    float co =  0.50 * rgb.r                - 0.50 * rgb.b;
    float cg = -0.25 * rgb.r + 0.50 * rgb.g - 0.25 * rgb.b;
    return float3(y, co, cg);
}

float3 YCoCgToRgb(float3 ycocg) {
    float tmp = ycocg.x - ycocg.z;
    return float3(tmp + ycocg.y, ycocg.x + ycocg.z, tmp - ycocg.y);
}

/* 5-tap Catmull-Rom bicubic history filter prevents bilinear softening. */
float3 SampleHistoryCatmullRom(Texture2D<float4> tex, SamplerState samp,
                               float2 uv, float2 tex_size, float2 inv_size) {
    float2 pos    = uv * tex_size;
    float2 center = floor(pos - 0.5) + 0.5;
    float2 f      = pos - center;
    float2 f2     = f * f;
    float2 f3     = f2 * f;

    float2 w0 = f2 - 0.5 * (f3 + f);
    float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3 = 0.5 * (f3 - f2);
    float2 w2 = 1.0 - w0 - w1 - w3;

    float2 w12  = w1 + w2;
    float2 tc0  = (center - 1.0) * inv_size;
    float2 tc12 = (center + w2 / max(w12, float2(1e-5, 1e-5))) * inv_size;
    float2 tc3  = (center + 2.0) * inv_size;

    float3 s0 = tex.SampleLevel(samp, float2(tc12.x, tc0.y),  0.0).rgb;
    float3 s1 = tex.SampleLevel(samp, float2(tc0.x,  tc12.y), 0.0).rgb;
    float3 s2 = tex.SampleLevel(samp, float2(tc12.x, tc12.y), 0.0).rgb;
    float3 s3 = tex.SampleLevel(samp, float2(tc3.x,  tc12.y), 0.0).rgb;
    float3 s4 = tex.SampleLevel(samp, float2(tc12.x, tc3.y),  0.0).rgb;

    float cw0 = w12.x * w0.y;
    float cw1 = w0.x  * w12.y;
    float cw2 = w12.x * w12.y;
    float cw3 = w3.x  * w12.y;
    float cw4 = w12.x * w3.y;

    float3 acc  = s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4;
    float  wsum = max(cw0 + cw1 + cw2 + cw3 + cw4, 1e-5);
    return max(acc / wsum, float3(0.0, 0.0, 0.0));
}

/* Ray-AABB intersection in YCoCg space preserves hue better than hard clamping. */
float3 ClipToAabb(float3 aabb_min, float3 aabb_max, float3 history) {
    float3 center   = 0.5 * (aabb_max + aabb_min);
    float3 extent   = max(0.5 * (aabb_max - aabb_min), float3(1e-5, 1e-5, 1e-5));
    float3 delta    = history - center;
    float3 unit     = abs(delta / extent);
    float  max_unit = max(unit.x, max(unit.y, unit.z));
    if (max_unit > 1.0) {
        return center + delta / max_unit;
    }
    return history;
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0 {
    if (pc.hdr_tex == 0u || pc.point_sampler == 0u) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    Texture2D<float4> hdr_img = g_sampled_images[pc.hdr_tex];
    SamplerState pt_samp      = g_samplers[pc.point_sampler];

    float2 tex_res = max(float2(pc.res_x, pc.res_y), float2(1.0, 1.0));
    float2 inv_res = rcp(tex_res);

    float3 curr_raw = SanitizeHdr(hdr_img.SampleLevel(pt_samp, input.uv, 0.0).rgb);

    /* First frame, post-resize, camera teleport, or unbound history/depth: seed history cleanly. */
    if ((pc.flags & 1u) == 0u || pc.history_tex == 0u || pc.depth_tex == 0u || pc.linear_sampler == 0u) {
        return float4(curr_raw, 1.0);
    }

    Texture2D<float4> hist_img  = g_sampled_images[pc.history_tex];
    Texture2D<float4> depth_img = g_sampled_images[pc.depth_tex];
    SamplerState lin_samp       = g_samplers[pc.linear_sampler];

    /* 3x3 neighborhood: accumulate tone-weighted YCoCg moments and find
       closest Reverse-Z depth (largest value: near = 1.0, far = 0.0). */
    float3 m1    = float3(0.0, 0.0, 0.0);
    float3 m2    = float3(0.0, 0.0, 0.0);

    float  best_depth = -1.0;
    float2 best_uv    = input.uv;
    float  depth_min  = 1.0;
    float  depth_max  = 0.0;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            float2 s_uv    = clamp(input.uv + float2(float(dx), float(dy)) * inv_res,
                                   inv_res * 0.5, 1.0 - inv_res * 0.5);
            float3 s_hdr   = hdr_img.SampleLevel(pt_samp, s_uv, 0.0).rgb;
            float3 s_ycocg = RgbToYCoCg(ToneWeight(s_hdr));
            m1 += s_ycocg;
            m2 += s_ycocg * s_ycocg;

            /* 5-tap X depth dilation (center + 4 corners). */
            if (dx == 0 && dy == 0 || (dx != 0 && dy != 0)) {
                float d = depth_img.SampleLevel(pt_samp, s_uv, 0.0).r;
                depth_min = min(depth_min, d);
                depth_max = max(depth_max, d);
                if (d > best_depth) {
                    best_depth = d;
                    best_uv    = s_uv;
                }
            }
        }
    }

    float2 velocity_uv  = float2(0.0, 0.0);
    bool   reproj_valid = true;

    if (pc.velocity_tex != 0u && best_depth > 1e-5) {
        /* Sample screen-space motion vector from the velocity buffer using
           3x3 closest-depth dilation (max Reverse-Z depth) so moving dynamic
           and skinned foreground edges reproject cleanly without halos. */
        Texture2D<float4> vel_img = g_sampled_images[pc.velocity_tex];
        velocity_uv = vel_img.SampleLevel(pt_samp, best_uv, 0.0).rg;
        if (any(isnan(velocity_uv)) || any(isinf(velocity_uv))) {
            velocity_uv  = float2(0.0, 0.0);
            reproj_valid = false;
        }
    } else {
        /* Fallback camera-only reprojection from dilated Reverse-Z depth.
           Unjitter the screen NDC by the current frame's projection jitter
           before multiplying by reproj_matrix (prev_unjittered_vp * curr_unjittered_inv_vp)
           so static geometry reprojects with sub-pixel accuracy and zero jitter-swim. */
        float2 best_ndc_jittered   = float2(best_uv.x * 2.0 - 1.0, 1.0 - best_uv.y * 2.0);
        float2 best_ndc_unjittered = best_ndc_jittered - float2(pc.jitter_x, pc.jitter_y);
        float2 best_uv_unjittered  = float2(best_ndc_unjittered.x * 0.5 + 0.5,
                                            0.5 - best_ndc_unjittered.y * 0.5);
        float  safe_depth          = max(best_depth, 1e-5);
        float4 prev_clip           = mul(pc.reproj_matrix, float4(best_ndc_unjittered, safe_depth, 1.0));
        if (prev_clip.w <= 0.0) {
            reproj_valid = false;
        } else {
            float2 prev_best_ndc = prev_clip.xy / max(abs(prev_clip.w), 1e-6);
            float2 prev_best_uv  = float2(prev_best_ndc.x * 0.5 + 0.5, 0.5 - prev_best_ndc.y * 0.5);
            velocity_uv          = best_uv_unjittered - prev_best_uv;
        }
    }

    float2 prev_uv = input.uv - velocity_uv;

    if (!reproj_valid || any(prev_uv < float2(0.0, 0.0)) || any(prev_uv > float2(1.0, 1.0))) {
        return float4(curr_raw, 1.0);
    }

    float3 hist_raw = SampleHistoryCatmullRom(hist_img, lin_samp, prev_uv, tex_res, inv_res);

    float vel_px   = length(velocity_uv * tex_res);
    float motion_t = saturate(vel_px * 0.125);

    /* 3x3 YCoCg variance AABB clipping (Salvi 2016) with wider static margin. */
    float  gamma    = lerp(pc.variance_gamma * 1.25, pc.variance_gamma, motion_t);
    float3 mean     = m1 * (1.0 / 9.0);
    float3 sigma    = sqrt(max(m2 * (1.0 / 9.0) - mean * mean, float3(0.0, 0.0, 0.0)));
    float3 aabb_min = mean - gamma * sigma;
    float3 aabb_max = mean + gamma * sigma;

    float3 curr_ycocg   = RgbToYCoCg(ToneWeight(curr_raw));
    float3 hist_ycocg   = RgbToYCoCg(ToneWeight(hist_raw));
    float3 clipped_hist = ClipToAabb(aabb_min, aabb_max, hist_ycocg);

    /* Gate edge/clip feedback by motion so static edges stay rock-solid. */
    float depth_edge   = saturate((depth_max - depth_min) * 32.0);
    float clip_dist    = saturate(length(hist_ycocg - clipped_hist) * 4.0);
    float static_relax = 0.15 + 0.85 * motion_t;
    float alpha        = lerp(pc.feedback_min, pc.feedback_max,
                              max(motion_t, max(depth_edge * 0.25, clip_dist * 0.5) * static_relax));

    float3 blended_ycocg = lerp(clipped_hist, curr_ycocg, alpha);
    float3 resolved      = ToneUnweight(max(YCoCgToRgb(blended_ycocg), float3(0.0, 0.0, 0.0)));

    return float4(SanitizeHdr(resolved), 1.0);
}
