/* Separable 1D depth-aware bilateral blur shader for Mosaic Engine SSAO.
   Executed in two passes (horizontal then vertical via push.blur_direction)
   for a 7-tap 1D kernel per pass (14 taps total vs 49 in 2D). Uses precomputed
   spatial Gaussian weights (sigma = 2.0) modulated by perspective-consistent
   Reverse-Z depth difference weights to preserve sharp silhouettes across near
   and far depths. Sky pixels (depth <= 1e-6) always output 1.0. */

#include "common.slang"

static const float kSkyDepthThresh = 1e-6;
/* Precomputed exp(-d^2 / (2 * 2.0^2)) for |d| = 0, 1, 2, 3. */
static const float kSpatialWeights[4] = {
    1.0,
    0.88249690,
    0.60653066,
    0.32465247,
};

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct SsaoBlurPush {
    float2 inv_resolution;
    float  depth_sigma;
    float  pad;
    uint   raw_ao_slot;
    uint   depth_tex_slot;
    uint   sampler_slot;
    uint   blur_direction; /* 0u = horizontal (+X), 1u = vertical (+Y) */
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<SsaoBlurPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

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

float SampleDepth(float2 uv) {
    return g_sampled_images[push.depth_tex_slot]
        .SampleLevel(g_samplers[push.sampler_slot], uv, 0.0)
        .r;
}

float SampleInputAo(float2 uv) {
    return g_sampled_images[push.raw_ao_slot]
        .SampleLevel(g_samplers[push.sampler_slot], uv, 0.0)
        .r;
}

[shader("fragment")]
float fragmentMain(VertexOut input) : SV_Target0 {
    if (push.depth_tex_slot == 0u || push.raw_ao_slot == 0u || push.sampler_slot == 0u) {
        return 1.0;
    }

    float center_depth = SampleDepth(input.uv);
    if (center_depth <= kSkyDepthThresh) {
        return 1.0;
    }

    /* Scale Reverse-Z depth tolerance proportionally to center_depth so edge
       preservation stays consistent in view-space Z from near to far planes. */
    float base_sigma  = max(push.depth_sigma, 1e-6);
    float depth_sigma = max(base_sigma * max(center_depth * 10.0, 0.1), 1e-5);
    float inv_two_dsq = (0.5 / (depth_sigma * depth_sigma)) * 1.44269504;

    /* Mode 2: 2x2 depth-aware bilateral upsample from half-res AO to full-res. */
    if (push.blur_direction == 2u) {
        float2 low_res = 1.0 / max(push.inv_resolution, float2(1e-6, 1e-6));
        float2 coord   = input.uv * low_res - 0.5;
        float2 base    = floor(coord);
        float2 frac_uv = coord - base;
        float  ao_sum  = 0.0;
        float  w_sum   = 0.0;
        [unroll]
        for (int dy = 0; dy <= 1; ++dy) {
            [unroll]
            for (int dx = 0; dx <= 1; ++dx) {
                float2 s_uv = saturate((base + float2(float(dx), float(dy)) + 0.5) * push.inv_resolution);
                float  s_d  = SampleDepth(s_uv);
                if (s_d <= kSkyDepthThresh) {
                    continue;
                }
                float w_bilin = (dx == 0 ? (1.0 - frac_uv.x) : frac_uv.x) *
                                (dy == 0 ? (1.0 - frac_uv.y) : frac_uv.y);
                float d_diff  = s_d - center_depth;
                float w       = w_bilin * exp2(-(d_diff * d_diff) * inv_two_dsq);
                ao_sum       += SampleInputAo(s_uv) * w;
                w_sum        += w;
            }
        }
        return (w_sum > 1e-5) ? saturate(ao_sum / w_sum) : saturate(SampleInputAo(input.uv));
    }

    float2 step_uv    = (push.blur_direction == 0u)
                            ? float2(push.inv_resolution.x, 0.0)
                            : float2(0.0, push.inv_resolution.y);

    /* Center tap (d = 0): spatial weight = 1.0, depth weight = 1.0. */
    float ao_sum     = SampleInputAo(input.uv);
    float weight_sum = 1.0;

    [unroll]
    for (int d = -2; d <= 2; ++d) {
        if (d == 0) {
            continue;
        }
        float2 sample_uv    = saturate(input.uv + step_uv * float(d));
        float  sample_depth = SampleDepth(sample_uv);
        if (sample_depth <= kSkyDepthThresh) {
            continue;
        }

        float sample_ao = SampleInputAo(sample_uv);
        float d_diff    = sample_depth - center_depth;
        float w_spatial = kSpatialWeights[abs(d)];
        float w_depth   = exp2(-(d_diff * d_diff) * inv_two_dsq);
        float w         = w_spatial * w_depth;

        ao_sum     += sample_ao * w;
        weight_sum += w;
    }

    return saturate(ao_sum / weight_sum);
}
