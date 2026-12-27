/* Screen-Space Ambient Occlusion shader for Mosaic Engine.
   Reconstructs right-handed view-space position and 3-tap minimum-discontinuity
   finite-difference normal from a Reverse-Z D32_FLOAT depth buffer (near = 1.0,
   far = 0.0) under Vulkan negative-height viewport (top-left UV (0, 0) ->
   NDC (-1, +1), bottom-right UV (1, 1) -> NDC (+1, -1)). Evaluates a 16-tap
   interleaved-gradient-noise rotated spiral horizon-weighted hemisphere kernel
   with smooth quadratic distance falloff and outputs R8_UNORM occlusion in
   [0, 1]. Sky pixels (depth <= 1e-6) early-out to 1.0 so sky is never darkened. */

#include "common.slang"

static const float kTwoPi          = 6.28318530718;
static const float kCosGolden      = -0.737368878;
static const float kSinGolden      = 0.675490294;
static const uint  kSampleCount    = 12u;
static const float kSkyDepthThresh = 1e-6;

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 11);

struct SsaoPush {
    float4x4 inv_proj;
    float4   proj_params;    /* x: proj[0][0], y: proj[1][1], z: z_near, w: z_far */
    float4   ao_params;      /* x: radius, y: bias, z: intensity, w: power */
    float2   inv_resolution;
    uint     depth_tex_slot;
    uint     sampler_slot;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<SsaoPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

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
    if (push.depth_tex_slot == 0u || push.sampler_slot == 0u) {
        return 0.0;
    }
    return g_sampled_images[push.depth_tex_slot]
        .SampleLevel(g_samplers[push.sampler_slot], uv, 0.0)
        .r;
}

/* A position is right only at the center of the texel its depth is from. Pixels of a half-size
   target lie on the corners between texels, which otherwise bands sloped surfaces. */
float2 DepthTexelCenter(float2 uv) {
    if (push.depth_tex_slot == 0u) {
        return uv;
    }
    float2 size;
    g_sampled_images[push.depth_tex_slot].GetDimensions(size.x, size.y);
    return (min(floor(uv * size), size - 1.0) + 0.5) / size;
}

float3 ReconstructViewPos(float2 uv, float depth) {
    float ndc_x  = uv.x * 2.0 - 1.0;
    float ndc_y  = 1.0 - uv.y * 2.0;
    float view_w = push.inv_proj[3].z * depth + push.inv_proj[3].w;
    float inv_w  = (abs(view_w) > 1e-8) ? (1.0 / view_w) : 1.0;
    return float3(
        (push.inv_proj[0].x * ndc_x + push.inv_proj[0].w) * inv_w,
        (push.inv_proj[1].y * ndc_y + push.inv_proj[1].w) * inv_w,
        (push.inv_proj[2].z * depth + push.inv_proj[2].w) * inv_w);
}

/* Fast scalar view-space Z reconstruction from Reverse-Z depth using rows 2-3
   of inv_proj for minimum-discontinuity neighbor selection. */
float ReconstructViewZ(float depth) {
    float view_z = push.inv_proj[2].z * depth + push.inv_proj[2].w;
    float view_w = push.inv_proj[3].z * depth + push.inv_proj[3].w;
    float inv_w  = (abs(view_w) > 1e-8) ? (1.0 / view_w) : 1.0;
    return view_z * inv_w;
}

/* 3-tap minimum-discontinuity finite-difference normal reconstruction:
   selects the single horizontal and single vertical neighbor with minimum
   linear view-space Z discontinuity from center (ignoring sky neighbors) and
   reconstructs only those two neighbor positions, eliminating silhouette halos. */
float3 ReconstructViewNormal(float2 uv, float3 center_pos) {
    float2 dx = float2(push.inv_resolution.x, 0.0);
    float2 dy = float2(0.0, push.inv_resolution.y);

    float2 uv_r = uv + dx;
    float2 uv_l = uv - dx;
    float2 uv_d = uv + dy;
    float2 uv_u = uv - dy;

    float d_r = SampleDepth(uv_r);
    float d_l = SampleDepth(uv_l);
    float d_d = SampleDepth(uv_d);
    float d_u = SampleDepth(uv_u);

    float dz_r = (d_r > kSkyDepthThresh) ? abs(ReconstructViewZ(d_r) - center_pos.z) : 1e20;
    float dz_l = (d_l > kSkyDepthThresh) ? abs(ReconstructViewZ(d_l) - center_pos.z) : 1e20;
    float dz_u = (d_u > kSkyDepthThresh) ? abs(ReconstructViewZ(d_u) - center_pos.z) : 1e20;
    float dz_d = (d_d > kSkyDepthThresh) ? abs(ReconstructViewZ(d_d) - center_pos.z) : 1e20;

    float3 dp_dx;
    if (dz_r <= dz_l && d_r > kSkyDepthThresh) {
        dp_dx = ReconstructViewPos(uv_r, d_r) - center_pos;
    } else if (d_l > kSkyDepthThresh) {
        dp_dx = center_pos - ReconstructViewPos(uv_l, d_l);
    } else {
        dp_dx = float3(1.0, 0.0, 0.0);
    }

    /* UV.y increases downward (-Y in view space), so up - center and
       center - down both point along +Y in right-handed view space. */
    float3 dp_dy;
    if (dz_u <= dz_d && d_u > kSkyDepthThresh) {
        dp_dy = ReconstructViewPos(uv_u, d_u) - center_pos;
    } else if (d_d > kSkyDepthThresh) {
        dp_dy = center_pos - ReconstructViewPos(uv_d, d_d);
    } else {
        dp_dy = float3(0.0, 1.0, 0.0);
    }

    float3 n = cross(dp_dx, dp_dy);
    float  len_sq = dot(n, n);
    if (len_sq <= 1e-12) {
        return float3(0.0, 0.0, 1.0);
    }
    n *= rsqrt(len_sq);
    if (dot(n, -center_pos) < 0.0) {
        n = -n;
    }
    return n;
}

float InterleavedGradientNoise(float2 pixel_coord) {
    return frac(52.9829189 *
                frac(dot(pixel_coord, float2(0.06711056, 0.00583715))));
}

[shader("fragment")]
float fragmentMain(VertexOut input) : SV_Target0 {
    float2 uv    = DepthTexelCenter(input.uv);
    float  depth = SampleDepth(uv);
    if (depth <= kSkyDepthThresh) {
        return 1.0;
    }

    float radius    = max(push.ao_params.x, 1e-4);
    float bias      = saturate(push.ao_params.y);
    float intensity = max(push.ao_params.z, 0.0);
    float power     = max(push.ao_params.w, 1e-4);

    float3 view_pos    = ReconstructViewPos(uv, depth);
    float3 view_normal = ReconstructViewNormal(uv, view_pos);

    /* Project world-space radius to screen-space UV radius at view_pos.z.
       Clamp screen radius to avoid cache thrashing on very close surfaces. */
    float  inv_neg_z     = 1.0 / max(-view_pos.z, 1e-4);
    float2 screen_radius = float2(radius * push.proj_params.x * inv_neg_z * 0.5,
                                  radius * push.proj_params.y * inv_neg_z * 0.5);
    float  max_uv_rad    = 0.15;
    float  rad_len       = max(screen_radius.x, screen_radius.y);
    if (rad_len > max_uv_rad) {
        screen_radius *= (max_uv_rad / rad_len);
    }

    /* Early-out when projected radius is sub-pixel so distant geometry stays noise-free. */
    if (max(screen_radius.x / max(push.inv_resolution.x, 1e-6),
            screen_radius.y / max(push.inv_resolution.y, 1e-6)) < 1.0) {
        return 1.0;
    }

    float base_angle = InterleavedGradientNoise(input.clip_pos.xy) * kTwoPi;
    float bs         = 0.0;
    float bc         = 1.0;
    sincos(base_angle, bs, bc);
    float2 dir       = float2(bc, bs);
    float inv_rad_sq = 1.0 / (radius * radius);
    float occlusion  = 0.0;

    /* View-space horizon-weighted hemisphere occlusion (Alchemy/HBAO formulation):
       each spiral tap reconstructs the true occluder view-space vector and
       integrates max(dot(N, normalize(V)) - bias, 0) attenuated by smooth
       quadratic distance falloff to prevent background silhouette halos. */
    [unroll]
    for (uint i = 0u; i < kSampleCount; ++i) {
        float  t    = (float(i) + 0.5) / float(kSampleCount);
        float  r_t  = lerp(0.12, 1.0, t * t);
        float2 s_uv = uv + dir * (screen_radius * r_t);
        dir = float2(dir.x * kCosGolden - dir.y * kSinGolden,
                     dir.x * kSinGolden + dir.y * kCosGolden);

        if (any(s_uv < float2(0.0, 0.0)) || any(s_uv > float2(1.0, 1.0))) {
            continue;
        }

        s_uv          = DepthTexelCenter(s_uv);
        float s_depth = SampleDepth(s_uv);
        if (s_depth <= kSkyDepthThresh) {
            continue;
        }

        float3 occ_pos = ReconstructViewPos(s_uv, s_depth);
        float3 v       = occ_pos - view_pos;
        float  dist_sq = dot(v, v);
        if (dist_sq <= 1e-8) {
            continue;
        }

        float inv_dist  = rsqrt(dist_sq);
        float n_dot_v   = dot(view_normal, v) * inv_dist;
        float horizon   = max(n_dot_v - bias, 0.0);
        float falloff   = saturate(1.0 - dist_sq * inv_rad_sq);
        occlusion += horizon * falloff * falloff;
    }

    occlusion *= (2.0 / float(kSampleCount));
    float ao = saturate(1.0 - occlusion * intensity);
    return saturate(pow(ao, power));
}
