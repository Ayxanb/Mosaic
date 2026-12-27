#include "common.slang"
#include "vertex_pull.slang"
#include "hdr.slang"
/* Game-agnostic forward PBR shader for Mosaic Engine.
   Uses interleaved MeshVertex (POSITION, NORMAL, TEXCOORD0, TANGENT), a
   736-byte bindless FrameUBO shared with sky_dome.slang, and a 128-byte
   PushData block with bindless PBR textures (albedo, tangent-space normal,
   packed ORM, emissive), alpha-clip / double-sided / alpha-blend opacity,
   world-space Cook-Torrance GGX PBR, opt-in 16x9x24 clustered point/spot
   lighting, single shadow map or 4-cascade 2x2 atlas CSM with 16-tap rotated
   Poisson PCF and cascade cross-fading, split-sum cubemap IBL with GGX BRDF
   LUT (falling back to Karis analytical EnvBRDFApprox), cool/warm fill lights,
   optional procedural checker/grid detail, exponential height/distance fog
   with sun in-scattering, and linear HDR / ACES filmic LDR output modes. */

static const float kPi                  = 3.14159265359;
static const uint  kClusterDimX         = 16u;
static const uint  kClusterDimY         = 9u;
static const uint  kClusterDimZ         = 24u;
static const uint  kMaxLightsPerCluster = 64u;
static const uint  kLightTypeSpot       = 1u;
static const uint  kLightFlagEnabled    = 1u;

static const uint  kFlagSkipShadow      = 1u << 0u;
static const uint  kFlagSkipFog         = 1u << 1u;
static const uint  kFlagAlphaClip       = 1u << 2u;
static const uint  kFlagDoubleSided     = 1u << 3u;
static const uint  kFlagAlphaBlend      = 1u << 4u;
static const uint  kFlagGpuDriven       = 1u << 5u;
static const uint  kFlagParallax        = 1u << 6u;

static const float2 kPoisson16[16] = {
    float2(-0.94201624, -0.39906216), float2( 0.94558609, -0.76890725),
    float2(-0.09418410, -0.92938870), float2( 0.34495938,  0.29387760),
    float2(-0.91588581,  0.45771432), float2(-0.81544232, -0.87912464),
    float2(-0.38277543,  0.27676845), float2( 0.97484398,  0.75648379),
    float2( 0.44323325, -0.97511554), float2( 0.53742981, -0.47373420),
    float2(-0.26496911, -0.41893023), float2( 0.79197514,  0.19090188),
    float2(-0.24188840,  0.99706507), float2(-0.81409955,  0.91437590),
    float2( 0.19984126,  0.78641367), float2( 0.14383161, -0.14100790)
};

struct FrameUBO {
    float4x4 view_proj;
    float4x4 inv_view_proj;
    float4x4 light_vp;
    float4x4 cascade_vp[4];
    float4   cascade_splits;
    float4   cam_pos;        /* xyz: world camera pos, w: fog density */
    float4   sun_dir;        /* xyz: normalized dir toward sun, w: sun intensity */
    float4   sun_color;      /* rgb: linear sun color, a: exposure */
    float4   sky_zenith;     /* rgb: zenith sky color, a: ambient intensity */
    float4   sky_horizon;    /* rgb: horizon sky & fog color, a: fog height falloff */
    float4   ground_col;     /* rgb: lower hemisphere ground color, a: fog start */
    uint4    slots;          /* x: shadow tex, y: shadow cmp sampler, z: output_mode, w: shadow_mode */
    float4x4 view;
    float4   cluster_params; /* x: z_near, y: z_far, z: viewport_w, w: viewport_h */
    uint4    cluster_slots;  /* x: lights_ssbo_slot, y: grid_ssbo_slot, z: indices_ssbo_slot, w: cluster_enabled */
    uint4    ibl_slots;      /* x: env_cube_bindless, y: brdf_lut_bindless, z: env_mip_count, w: ibl_sampler_bindless */
    float4   cascade_texel_sizes;
    uint4    post_slots;     /* x: ao_tex_slot, y: ao_sampler | (ao_strength_u16 << 16), z: shadow_atlas_res, w: velocity_slot */
    float4   clip_plane;     /* xyz: world clip normal (0 disables), w: plane offset */
};

struct GpuLight {
    float4 pos_range;       /* xyz: world position, w: range > 0 */
    float4 color_intensity; /* rgb: linear color, a: intensity */
    float4 dir_cos_outer;   /* xyz: normalized world spot direction, w: cos(outer_half_angle) */
    uint4  params;          /* x: type (0=Point, 1=Spot), y: asuint(cos_inner), z: flags (bit 0=enabled), w: asuint(source_radius) */
};

struct ClusterGridEntry {
    uint offset;
    uint count;
};

struct GpuObjectData {
    float4x4 model;
    float4x4 prev_model;
    float4   base_color;      /* rgb: albedo tint, a: roughness */
    float4   emissive_color;  /* rgb: emissive color, a: emissive_strength */
    float4   material_params; /* x: reserved (0.0), y: metallic, z: uv_scale, w: normal_scale */
    uint4    tex_slots;       /* x: albedo | (height << 16), y: normal, z: orm, w: emissive | (alpha_cutoff_unorm16 << 16) */
    uint4    meta;            /* x: sampler | (custom_data << 16), y: flags | (transparency_unorm16 << 16), z: lod | (tess_u8 << 8) | (disp_u16 << 16), w: prev_skinned_vb_slot */
};

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(0, 0)
TextureCube<float4> g_sampled_cubes[] MOSAIC_DXIL_REGISTER(t0, 11);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuLight, ScalarDataLayout> g_lights[] MOSAIC_DXIL_REGISTER(t0, 12);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<ClusterGridEntry, ScalarDataLayout> g_cluster_grids[] MOSAIC_DXIL_REGISTER(t0, 13);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<uint, ScalarDataLayout> g_cluster_indices[] MOSAIC_DXIL_REGISTER(t0, 14);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuObjectData, ScalarDataLayout> g_objects[] MOSAIC_DXIL_REGISTER(t0, 18);

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 15);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 16);

MOSAIC_VK_BINDING(4, 0)
SamplerComparisonState g_cmp_samplers[] MOSAIC_DXIL_REGISTER(s0, 17);

struct VertexOut {
    float4 clip_pos      : SV_Position;
    float3 world_pos     : TEXCOORD0;
    float3 world_normal  : TEXCOORD1;
    float2 uv            : TEXCOORD2;
    float4 world_tangent : TEXCOORD3;
    nointerpolation uint object_index : TEXCOORD4;
    float  clip_dist[1]  : SV_ClipDistance;
};

struct PushData {
    float4x4 model;
    float4   base_color; /* rgb: albedo tint, a: roughness */
    float4   material;   /* x: reserved (0.0), y: metallic, z: emissive_strength, w: uv_scale */
    uint4    slots0;     /* GPU-driven: x=frame_ubo, y=objects, z=instances, w=fallback_vb; Direct: x=frame_ubo, y=albedo, z=normal, w=orm|(vb<<16) */
    uint4    slots1;     /* x: sampler_bindless | (custom_data_slot << 16), y: flags | (transparency_unorm16 << 16), z: normal_scale_bits, w: emissive_bindless | (alpha_cutoff_unorm16 << 16) */
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<PushData> pc MOSAIC_PUSH_CONSTANT_REGISTER;

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VulkanVertexID,
                     uint instance_id : SV_InstanceID,
                     uint start_instance : SV_StartInstanceLocation) {
    FrameUBO f = g_frame_ubos[pc.slots0.x];

    bool     gpu_driven = (pc.slots1.y & kFlagGpuDriven) != 0u;
    uint     inst_idx   = start_instance + instance_id;
    uint     obj_idx    = inst_idx;
    uint     vb_slot    = gpu_driven ? pc.slots0.w : (pc.slots0.w >> 16u);
    float4x4 model_mat  = pc.model;
    if (gpu_driven) {
        if (pc.slots0.z != 0u) {
            GpuInstanceData inst = g_instances[pc.slots0.z][inst_idx];
            obj_idx   = inst.object_index;
            model_mat = inst.model;
            if (inst.vertex_stream_slot != 0u) {
                vb_slot = inst.vertex_stream_slot;
            }
        } else {
            model_mat = g_objects[pc.slots0.y][obj_idx].model;
        }
    }
    PulledVertex v = PullVertexFull(vb_slot, vid, kVtxFmtStandard48, 48u, 0u);

    float4   world_p = mul(model_mat, float4(v.pos, 1.0));
    float3x3 m       = (float3x3)model_mat;
    /* Cofactor normal matrix preserves exact normals under non-uniform scaling. */
    float3x3 cof     = float3x3(
        cross(m[1], m[2]),
        cross(m[2], m[0]),
        cross(m[0], m[1])
    );

    float3 wt_raw = mul(m, v.tangent.xyz);
    float  wt_len = length(wt_raw);
    float3 wt     = (wt_len > 1e-6) ? (wt_raw / wt_len) : float3(0.0, 0.0, 0.0);

    VertexOut o;
    o.clip_pos      = mul(f.view_proj, world_p);
    o.world_pos     = world_p.xyz;
    o.world_normal  = normalize(mul(cof, v.normal));
    o.uv            = v.uv;
    o.world_tangent = float4(wt, v.tangent.w);
    o.object_index  = obj_idx;
    o.clip_dist[0]  = (dot(f.clip_plane.xyz, f.clip_plane.xyz) > 0.0 || f.clip_plane.w != 0.0)
                          ? (dot(world_p.xyz, f.clip_plane.xyz) + f.clip_plane.w)
                          : 1.0;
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

float3 LinearToSrgb(float3 c) {
    float3 clamped = saturate(c);
    float3 lo      = clamped * 12.92;
    float3 hi      = 1.055 * pow(clamped, 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, clamped));
}

float InterleavedGradientNoise(float2 pixel) {
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

float DistributionGGX(float ndoth, float roughness) {
    float a  = roughness * roughness;
    float a2 = a * a;
    float d  = ndoth * ndoth * (a2 - 1.0) + 1.0;
    return a2 / max(kPi * d * d, 1e-6);
}

float GeometrySchlickGGX(float ndotx, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return ndotx / max(ndotx * (1.0 - k) + k, 1e-6);
}

float GeometrySmith(float ndotv, float ndotl, float roughness) {
    return GeometrySchlickGGX(ndotv, roughness) *
           GeometrySchlickGGX(ndotl, roughness);
}

float Pow5(float x) {
    float x2 = x * x;
    return x2 * x2 * x;
}

float3 FresnelSchlick(float cos_theta, float3 f0) {
    return f0 + (1.0 - f0) * Pow5(saturate(1.0 - cos_theta));
}

/* Hammon fast height-correlated Smith GGX visibility. */
float VisibilitySmithGGXFast(float ndotv, float ndotl, float roughness) {
    float a = roughness * roughness;
    return 0.5 / max(lerp(2.0 * ndotl * ndotv, ndotl + ndotv, a), 1e-5);
}

/* Tokuyoshi & Kaplanyan (2021) geometric specular anti-aliasing. */
float ApplySpecularAA(float3 geo_n, float roughness) {
    float3 dndu              = ddx(geo_n);
    float3 dndv              = ddy(geo_n);
    float  variance          = 0.25 * (dot(dndu, dndu) + dot(dndv, dndv));
    float  kernel_roughness2 = min(2.0 * variance, 0.18);
    return sqrt(saturate(roughness * roughness + kernel_roughness2));
}

/* Karis analytical split-sum BRDF LUT approximation for energy-conserving
   specular IBL fallback. */
float2 EnvBRDFApprox(float roughness, float ndotv) {
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4( 1.0,  0.0425,  1.04, -0.04);
    float4 r        = roughness * c0 + c1;
    float  a004     = min(r.x * r.x, exp2(-9.28 * ndotv)) * r.x + r.y;
    return float2(-1.04, 1.04) * a004 + r.zw;
}

float3 EvalSkyReflection(FrameUBO f, float3 r_dir, float roughness) {
    float  elev      = r_dir.y;
    float  horizon_t = pow(1.0 - saturate(elev), 2.4);
    float3 sky       = lerp(f.sky_zenith.rgb, f.sky_horizon.rgb, horizon_t);
    float3 ground    = lerp(f.sky_horizon.rgb * 0.45, f.ground_col.rgb,
                            saturate(-elev * 3.0));
    float3 env_col   = lerp(ground, sky, smoothstep(-0.08, 0.12, elev));

    /* Softened analytical sun specular lobe scaled by roughness. */
    float3 sun_dir   = normalize(f.sun_dir.xyz);
    float  sun_cos   = max(dot(r_dir, sun_dir), 0.0);
    float  lobe_pow  = lerp(128.0, 6.0, roughness * roughness);
    float  lobe_amp  = lerp(1.4, 0.18, roughness);
    env_col += f.sun_color.rgb * pow(sun_cos, lobe_pow) * lobe_amp *
               smoothstep(-0.05, 0.10, elev);
    return env_col;
}

float3 EvalClusteredLighting(FrameUBO f, float3 world_pos, float linear_depth,
                             float2 pixel, float3 n, float3 v, float ndotv,
                             float3 albedo, float roughness, float metallic,
                             float3 f0) {
    float  z_near_safe  = max(f.cluster_params.x, 1e-4);
    float  z_far_safe   = max(f.cluster_params.y, z_near_safe * 1.0001);
    if (linear_depth < z_near_safe || linear_depth > z_far_safe) {
        return float3(0.0, 0.0, 0.0);
    }

    float vp_w = max(f.cluster_params.z, 1.0);
    float vp_h = max(f.cluster_params.w, 1.0);
    uint  cx   = min(uint(floor(clamp(pixel.x / vp_w, 0.0, 0.999999) * float(kClusterDimX))),
                     kClusterDimX - 1u);
    uint  cy   = min(uint(floor(clamp(pixel.y / vp_h, 0.0, 0.999999) * float(kClusterDimY))),
                     kClusterDimY - 1u);

    float log_ratio   = log2(max(z_far_safe / z_near_safe, 1.0001));
    float d_clamped   = clamp(linear_depth, z_near_safe, z_far_safe);
    float slice_f     = log2(max(d_clamped / z_near_safe, 1.0)) / log_ratio * float(kClusterDimZ);
    uint  cz          = min(uint(max(floor(slice_f), 0.0)), kClusterDimZ - 1u);

    if (f.cluster_slots.x == 0u || f.cluster_slots.y == 0u || f.cluster_slots.z == 0u) {
        return float3(0.0, 0.0, 0.0);
    }

    uint cluster_idx = cx + cy * kClusterDimX + cz * (kClusterDimX * kClusterDimY);

    ClusterGridEntry entry =
        g_cluster_grids[f.cluster_slots.y][cluster_idx];
    uint light_count = min(entry.count, kMaxLightsPerCluster);

    float3 accum = float3(0.0, 0.0, 0.0);
    for (uint i = 0u; i < light_count; ++i) {
        uint light_idx =
            g_cluster_indices[f.cluster_slots.z][entry.offset + i];
        GpuLight light =
            g_lights[f.cluster_slots.x][light_idx];

        if ((light.params.z & kLightFlagEnabled) == 0u || light.pos_range.w <= 0.0) {
            continue;
        }

        float3 to_light = light.pos_range.xyz - world_pos;
        float  dist_sq  = dot(to_light, to_light);
        float  range    = light.pos_range.w;
        float  range_sq = range * range;
        if (dist_sq >= range_sq) {
            continue;
        }

        float  inv_dist = rsqrt(max(dist_sq, 1e-6));
        float3 l_dir    = to_light * inv_dist;
        float  ndotl_pt = max(dot(n, l_dir), 0.0);
        if (ndotl_pt <= 0.0) {
            continue;
        }

        float source_radius    = max(asfloat(light.params.w), 0.01);
        float source_radius_sq = source_radius * source_radius;
        float ratio2 = dist_sq / range_sq;
        float window = saturate(1.0 - ratio2 * ratio2);
        float att    = (window * window) / (dist_sq + source_radius_sq);

        if (light.params.x == kLightTypeSpot) {
            float  spot_len  = length(light.dir_cos_outer.xyz);
            float3 spot_dir  = (spot_len > 1e-6) ? (light.dir_cos_outer.xyz / spot_len)
                                                 : float3(0.0, -1.0, 0.0);
            float  cos_inner = clamp(asfloat(light.params.y), -1.0, 1.0);
            float  cos_outer = min(clamp(light.dir_cos_outer.w, -1.0, 1.0),
                                   cos_inner - 1e-5);
            att *= smoothstep(cos_outer, cos_inner, dot(-l_dir, spot_dir));
        }

        if (att <= 1e-5) {
            continue;
        }

        float3 hv_pt    = l_dir + v;
        float3 h_pt     = hv_pt * rsqrt(max(dot(hv_pt, hv_pt), 1e-12));
        float  ndoth_pt = max(dot(n, h_pt), 0.0);
        float  vdoth_pt = max(dot(v, h_pt), 0.0);

        /* Representative-sphere roughness widening based on caller-supplied light radius. */
        float  spec_rough = clamp(roughness + saturate(source_radius * 0.5 * inv_dist) * 0.35,
                                  0.08, 1.0);
        float  ndf_pt     = DistributionGGX(ndoth_pt, spec_rough);
        float  vis_pt     = VisibilitySmithGGXFast(ndotv, ndotl_pt, spec_rough);
        float3 fres_pt    = FresnelSchlick(vdoth_pt, f0);
        float3 spec_pt    = ndf_pt * vis_pt * fres_pt;
        float3 kd_pt      = (1.0 - fres_pt) * (1.0 - metallic);
        float3 radiance   = light.color_intensity.rgb * light.color_intensity.a * att;
        accum += (kd_pt * albedo / kPi + spec_pt) * radiance * ndotl_pt;
    }

    return accum;
}

float SampleShadowSinglePCF(FrameUBO f, float3 world_pos, float ndotl,
                            float2 pixel) {
    float4 light_clip = mul(f.light_vp, float4(world_pos, 1.0));
    if (light_clip.w <= 0.0) {
        return 1.0;
    }
    float3 proj = light_clip.xyz / light_clip.w;
    if (any(abs(proj.xy) > 1.0) || proj.z < 0.0 || proj.z > 1.0) {
        return 1.0;
    }

    /* Vulkan negative-height viewport flips clip Y into top-down texture V. */
    float2 uv    = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    float  ref_z = saturate(proj.z + max(0.0015 * (1.0 - ndotl), 0.0004));

    uint sw = 1u;
    uint sh = 1u;
    g_sampled_images[f.slots.x].GetDimensions(sw, sh);
    float2 texel = 1.0 / float2(max(sw, 1u), max(sh, 1u));

    float angle = InterleavedGradientNoise(pixel) * 6.2831853;
    float s     = 0.0;
    float c     = 1.0;
    sincos(angle, s, c);
    float2x2 rot = float2x2(c, -s, s, c);

    const float filter_radius = 1.85;
    float shadow = 0.0;
    for (int i = 0; i < 16; ++i) {
        float2 offset = mul(rot, kPoisson16[i]) * texel * filter_radius;
        shadow += g_sampled_images[f.slots.x].SampleCmpLevelZero(
            g_cmp_samplers[f.slots.y],
            uv + offset,
            ref_z);
    }
    return shadow * (1.0 / 16.0);
}

static const float2 kVogel8[8] = {
    float2( 0.2500000,  0.0000000), float2(-0.3192901,  0.2924959),
    float2( 0.0488725, -0.5568765), float2( 0.4024445,  0.5249176),
    float2(-0.7385351, -0.1306365), float2( 0.6996049, -0.4450314),
    float2(-0.2340042,  0.8704838), float2(-0.4462713, -0.8592682)
};

static const float2 kVogel4[4] = {
    float2( 0.3535534,  0.0000000), float2(-0.4515444,  0.4136516),
    float2( 0.0691161, -0.7875424), float2( 0.5691424,  0.7423455)
};

float SampleCascadeAtlasPCF(FrameUBO f, uint cascade_idx, float3 world_pos,
                            float3 geo_n, float3 l_dir, float2 pixel) {
    float texel_world = max(f.cascade_texel_sizes[cascade_idx], 0.005);
    float ndotl_geo   = saturate(dot(geo_n, l_dir));

    /* Lifts the receiver along its normal just far enough that no filter tap, nor the texel it
       lands in, reaches below a flat surface at this angle to the sun. */
    float  filter_radius = clamp(0.045 / texel_world, 1.0, 3.5);
    float  sin_geo       = sqrt(saturate(1.0 - ndotl_geo * ndotl_geo));
    float  normal_offset = texel_world * (filter_radius + 0.75) * sin_geo;
    float3 biased_pos    = world_pos + geo_n * normal_offset;

    float4 light_clip = mul(f.cascade_vp[cascade_idx], float4(biased_pos, 1.0));
    if (light_clip.w <= 0.0) {
        return 1.0;
    }
    float3 proj = light_clip.xyz / light_clip.w;
    if (any(abs(proj.xy) > 1.0) || proj.z < 0.0 || proj.z > 1.0) {
        return 1.0;
    }

    float  inv_atlas = 1.0 / float(max(f.post_slots.z, 1u));
    float2 texel     = float2(inv_atlas, inv_atlas);

    float2 uv_local = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    float2 q_origin = float2(float(cascade_idx & 1u), float(cascade_idx >> 1u)) * 0.5;
    float2 atlas_uv = q_origin + uv_local * 0.5;
    float2 q_min    = q_origin + texel * 1.5;
    float2 q_max    = q_origin + float2(0.5, 0.5) - texel * 1.5;

    float ref_z         = saturate(proj.z + 0.00005 * (1.0 + 0.35 * float(cascade_idx)));
    float base_angle    = InterleavedGradientNoise(pixel) * 6.2831853;
    float s             = 0.0;
    float c             = 1.0;
    sincos(base_angle, s, c);
    float2 scale = texel * filter_radius;

    float shadow = 0.0;
    if (cascade_idx <= 1u) {
        [unroll]
        for (uint i = 0u; i < 8u; ++i) {
            float2 v         = kVogel8[i];
            float2 offset    = float2(v.x * c - v.y * s, v.x * s + v.y * c) * scale;
            float2 sample_uv = clamp(atlas_uv + offset, q_min, q_max);
            shadow += g_sampled_images[f.slots.x].SampleCmpLevelZero(
                g_cmp_samplers[f.slots.y], sample_uv, ref_z);
        }
        return shadow * (1.0 / 8.0);
    }
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        float2 v         = kVogel4[i];
        float2 offset    = float2(v.x * c - v.y * s, v.x * s + v.y * c) * scale;
        float2 sample_uv = clamp(atlas_uv + offset, q_min, q_max);
        shadow += g_sampled_images[f.slots.x].SampleCmpLevelZero(
            g_cmp_samplers[f.slots.y], sample_uv, ref_z);
    }
    return shadow * (1.0 / 4.0);
}

float SampleShadowCSM4(FrameUBO f, float3 world_pos, float cam_dist,
                       float3 geo_n, float3 l_dir, float2 pixel) {
    if (cam_dist >= f.cascade_splits.w) {
        return 1.0;
    }

    uint  cascade_idx = 3u;
    float prev_split  = f.cascade_splits.z;
    float curr_split  = f.cascade_splits.w;
    if (cam_dist < f.cascade_splits.x) {
        cascade_idx = 0u; prev_split = 0.0;               curr_split = f.cascade_splits.x;
    } else if (cam_dist < f.cascade_splits.y) {
        cascade_idx = 1u; prev_split = f.cascade_splits.x; curr_split = f.cascade_splits.y;
    } else if (cam_dist < f.cascade_splits.z) {
        cascade_idx = 2u; prev_split = f.cascade_splits.y; curr_split = f.cascade_splits.z;
    }

    /* Stochastic single-cascade IGN selection across the 25% overlap band. */
    if (cascade_idx < 3u) {
        float blend_width = max((curr_split - prev_split) * 0.25, 0.5);
        float blend_t     = smoothstep(0.0, 1.0, saturate((cam_dist - (curr_split - blend_width)) / blend_width));
        if (blend_t > 0.0 && InterleavedGradientNoise(pixel + float2(17.0, 31.0)) < blend_t) {
            cascade_idx += 1u;
        }
    }
    float shadow   = SampleCascadeAtlasPCF(f, cascade_idx, world_pos, geo_n, l_dir, pixel);
    float far_fade = saturate((f.cascade_splits.w - cam_dist) / max(f.cascade_splits.w * 0.10, 1.0));
    return lerp(1.0, shadow, far_fade);
}

float SampleShadow(FrameUBO f, float3 world_pos, float linear_depth,
                   float3 geo_n, float3 l_dir, float ndotl, float2 pixel) {
    if (f.slots.w == 0u || f.slots.x == 0u || f.slots.y == 0u || f.sun_dir.w <= 1e-4) {
        return 1.0;
    }
    float geo_ndotl = dot(geo_n, l_dir);
    if (geo_ndotl <= -0.05) {
        return 0.0;
    }
    if (f.slots.w == 2u) {
        return SampleShadowCSM4(f, world_pos, linear_depth, geo_n, l_dir, pixel);
    }
    return SampleShadowSinglePCF(f, world_pos, ndotl, pixel);
}

float SampleHeightLod0(Texture2D<float4> tex, SamplerState samp, float2 p_uv) {
    float luma = saturate(dot(tex.SampleLevel(samp, p_uv, 0.0).rgb,
                              float3(0.299, 0.587, 0.114)));
    return luma * (1.5 - 0.5 * luma);
}

float4 ShadeForwardPbr(VertexOut input, bool is_front_face, bool allow_discard) {
    FrameUBO f = g_frame_ubos[pc.slots0.x];

    /* Optional world-space cutaway/reflection clip plane (skipped in Early-Z opaque entry). */
    if (allow_discard && (dot(f.clip_plane.xyz, f.clip_plane.xyz) > 0.0 || f.clip_plane.w != 0.0)) {
        if (dot(input.world_pos, f.clip_plane.xyz) + f.clip_plane.w < 0.0) {
            discard;
        }
    }

    bool gpu_driven = (pc.slots1.y & kFlagGpuDriven) != 0u;

    float4 base_color_val;
    float3 emissive_color_val;
    float  emissive_strength;
    float  metallic_val;
    float  uv_scale;
    float  normal_scale;
    uint   albedo_slot;
    uint   height_slot;
    uint   normal_slot;
    uint   orm_slot;
    uint   emissive_and_cutoff;
    uint   mat_sampler_slot;
    uint   flags;
    uint   tess_u8;
    float  pom_scale;

    if (gpu_driven) {
        GpuObjectData obj   = g_objects[pc.slots0.y][input.object_index];
        base_color_val      = obj.base_color;
        emissive_color_val  = obj.emissive_color.rgb;
        emissive_strength   = obj.emissive_color.a;
        metallic_val        = obj.material_params.y;
        uv_scale            = obj.material_params.z;
        normal_scale        = obj.material_params.w;
        albedo_slot         = obj.tex_slots.x & 0xFFFFu;
        height_slot         = obj.tex_slots.x >> 16u;
        normal_slot         = obj.tex_slots.y;
        orm_slot            = obj.tex_slots.z;
        emissive_and_cutoff = obj.tex_slots.w;
        mat_sampler_slot    = obj.meta.x & 0xFFFFu;
        flags               = obj.meta.y;
        tess_u8             = (obj.meta.z >> 8u) & 0xFFu;
        pom_scale           = float(obj.meta.z >> 16u) / 65535.0;
    } else {
        base_color_val      = pc.base_color;
        uint em_packed      = asuint(pc.material.x);
        if ((em_packed & 0x01000000u) != 0u) {
            emissive_color_val = float3(float(em_packed & 0xFFu),
                                        float((em_packed >> 8u) & 0xFFu),
                                        float((em_packed >> 16u) & 0xFFu)) * (1.0 / 255.0);
        } else {
            emissive_color_val = pc.base_color.rgb;
        }
        emissive_strength   = pc.material.z;
        metallic_val        = pc.material.y;
        uv_scale            = pc.material.w;
        normal_scale        = asfloat(pc.slots1.z);
        albedo_slot         = pc.slots0.y;
        height_slot         = 0u;
        normal_slot         = pc.slots0.z;
        orm_slot            = pc.slots0.w & 0xFFFFu;
        emissive_and_cutoff = pc.slots1.w;
        mat_sampler_slot    = pc.slots1.x & 0xFFFFu;
        flags               = pc.slots1.y;
        tess_u8             = 0u;
        pom_scale           = 0.0;
    }

    bool  skip_shadow      = (flags & kFlagSkipShadow) != 0u;
    bool  skip_fog         = (flags & kFlagSkipFog) != 0u;
    bool  alpha_clip       = (flags & kFlagAlphaClip) != 0u;
    bool  double_sided     = (flags & kFlagDoubleSided) != 0u;
    bool  alpha_blend      = (flags & kFlagAlphaBlend) != 0u;
    float material_opacity = 1.0 - float(flags >> 16u) / 65535.0;

    uint  emissive_slot = emissive_and_cutoff & 0xFFFFu;
    float alpha_cutoff  = float(emissive_and_cutoff >> 16u) / 65535.0;

    float2 uv = input.uv * max(uv_scale, 1e-4);

    float3 n         = normalize(input.world_normal);
    if (double_sided && !is_front_face) {
        n = -n;
    }

    float  roughness = clamp(base_color_val.a, 0.045, 1.0);
    float  metallic  = saturate(metallic_val);
    float  ao        = 1.0;
    float3 albedo    = base_color_val.rgb;
    float  alpha     = material_opacity;

    /* Preserve geometric normal for shadow normal-offset bias and Specular AA. */
    float3 geo_n = n;

    /* Precompute UV derivatives before POM offset to prevent mip-level blur. */
    float2 ddx_uv = ddx(uv);
    float2 ddy_uv = ddy(uv);

    /* Share view vector and camera distance across POM, PBR, and fog. */
    float3 to_cam       = f.cam_pos.xyz - input.world_pos;
    float  cam_dist_sq  = dot(to_cam, to_cam);
    float  inv_cam_dist = rsqrt(max(cam_dist_sq, 1e-12));
    float  cam_dist     = cam_dist_sq * inv_cam_dist;
    float3 v            = to_cam * inv_cam_dist;
    float  linear_depth = -dot(f.view[2], float4(input.world_pos, 1.0));

    /* Opt-in Steep Parallax Occlusion Mapping (fast 4-10 LOD0 taps + offset limiting). */
    float pom_shadow = 1.0;
    float pom_ao     = 1.0;
    if ((flags & kFlagParallax) != 0u && height_slot != 0u && mat_sampler_slot != 0u &&
        pom_scale > 0.0 && tess_u8 <= 1u) {
        float  pom_fade = 1.0 - smoothstep(6.0, 14.0, cam_dist);
        float3 t_proj   = input.world_tangent.xyz - n * dot(input.world_tangent.xyz, n);
        float  t_len    = length(t_proj);
        if (pom_fade > 1e-3 && t_len > 1e-5 && cam_dist > 1e-4) {
            float3 t_vec  = t_proj / t_len;
            float  handed = (input.world_tangent.w < 0.0) ? -1.0 : 1.0;
            float3 b_vec  = cross(n, t_vec) * handed;
            float3 v_ts   = float3(dot(v, t_vec), dot(v, b_vec), dot(v, n));
            float  graz   = smoothstep(0.10, 0.45, v_ts.z);
            if (graz > 1e-3) {
                SamplerState h_samp = g_samplers[NonUniformResourceIndex(mat_sampler_slot)];
                Texture2D<float4> h_tex = g_sampled_images[NonUniformResourceIndex(height_slot)];

                float num_layers  = lerp(10.0, 4.0, saturate(v_ts.z));
                float layer_depth = 1.0 / num_layers;
                float eff_scale   = pom_scale * pom_fade * graz;
                float2 delta_uv   = (v_ts.xy / max(v_ts.z, 0.35)) * eff_scale * layer_depth;

                float2 cur_uv     = uv;
                float  cur_layer  = 0.0;
                float  cur_depth  = 1.0 - SampleHeightLod0(h_tex, h_samp, cur_uv);
                float  prev_depth = cur_depth;
                float2 prev_uv    = cur_uv;

                for (int step_i = 0; step_i < 10; ++step_i) {
                    if (cur_layer >= cur_depth || float(step_i) >= num_layers) {
                        break;
                    }
                    prev_uv    = cur_uv;
                    prev_depth = cur_depth;
                    cur_uv    -= delta_uv;
                    cur_layer += layer_depth;
                    cur_depth  = 1.0 - SampleHeightLod0(h_tex, h_samp, cur_uv);
                }

                float after_d   = cur_depth - cur_layer;
                float before_d  = prev_depth - (cur_layer - layer_depth);
                float weight    = saturate((-after_d) / max(before_d - after_d, 1e-5));
                uv              = lerp(cur_uv, prev_uv, weight);
                float hit_depth = lerp(cur_depth, prev_depth, weight);
                pom_ao          = lerp(1.0, 0.80, saturate(hit_depth) * pom_fade * graz);

                /* Fast 2-step POM self-shadowing within 10m along directional sun vector. */
                if (cam_dist < 10.0 && f.sun_dir.w > 1e-4) {
                    float3 l_w  = normalize(f.sun_dir.xyz);
                    float3 l_ts = float3(dot(l_w, t_vec), dot(l_w, b_vec), dot(l_w, n));
                    if (l_ts.z > 0.10) {
                        float2 l_step_uv = (l_ts.xy / max(l_ts.z, 0.35)) * eff_scale * 0.5;
                        float  l_step_d  = hit_depth * 0.5;
                        float  max_occ   = 0.0;
                        [unroll]
                        for (int s_i = 1; s_i <= 2; ++s_i) {
                            float  sample_layer = hit_depth - l_step_d * float(s_i);
                            float2 sample_uv    = uv + l_step_uv * float(s_i);
                            float  sample_depth = 1.0 - SampleHeightLod0(h_tex, h_samp, sample_uv);
                            max_occ = max(max_occ, (sample_layer - sample_depth) * (1.0 - float(s_i) * 0.25));
                        }
                        pom_shadow = saturate(1.0 - max_occ * 2.5 * pom_fade * graz);
                    }
                }
            }
        }
    }

    if (mat_sampler_slot != 0u) {
        SamplerState mat_samp = g_samplers[NonUniformResourceIndex(mat_sampler_slot)];
        if (albedo_slot != 0u) {
            float4 albedo_tex = g_sampled_images[NonUniformResourceIndex(albedo_slot)]
                                    .SampleGrad(mat_samp, uv, ddx_uv, ddy_uv);
            albedo *= albedo_tex.rgb;
            alpha  *= albedo_tex.a;
        }
    }

    if (allow_discard && alpha_clip && alpha < alpha_cutoff) {
        discard;
    }

    if (mat_sampler_slot != 0u) {
        SamplerState mat_samp = g_samplers[NonUniformResourceIndex(mat_sampler_slot)];
        if (orm_slot != 0u) {
            float3 orm = g_sampled_images[NonUniformResourceIndex(orm_slot)]
                             .SampleGrad(mat_samp, uv, ddx_uv, ddy_uv).rgb;
            ao        = (orm.r > 0.001) ? orm.r : 1.0;
            roughness = clamp(roughness * orm.g, 0.045, 1.0);
            metallic  = saturate(metallic * orm.b);
        }
        if (normal_slot != 0u) {
            float2 n_xy = g_sampled_images[NonUniformResourceIndex(normal_slot)]
                              .SampleGrad(mat_samp, uv, ddx_uv, ddy_uv).xy * 2.0 - 1.0;
            n_xy *= normal_scale;
            float  n_z  = sqrt(max(1.0 - dot(n_xy, n_xy), 0.0));
            float3 n_ts = normalize(float3(n_xy, n_z));

            /* Gram-Schmidt orthogonalized TBN with guard against degenerate tangents. */
            float3 t_proj = input.world_tangent.xyz - n * dot(input.world_tangent.xyz, n);
            float  t_len  = length(t_proj);
            if (t_len > 1e-5) {
                float3 t_vec  = t_proj / t_len;
                float  handed = (input.world_tangent.w < 0.0) ? -1.0 : 1.0;
                float3 b_vec  = cross(n, t_vec) * handed;
                n             = normalize(t_vec * n_ts.x + b_vec * n_ts.y + n * n_ts.z);
            }
        }
    }
    ao *= pom_ao;
    roughness = ApplySpecularAA(geo_n, roughness);

    /* Consume bindless screen-space ambient occlusion when available (defaults to 1.0 when 0). */
    uint ao_tex_slot     = f.post_slots.x;
    uint ao_sampler_slot = f.post_slots.y & 0xFFFFu;
    float ao_strength    = float(f.post_slots.y >> 16u) / 65535.0;
    if (ao_tex_slot != 0u && ao_sampler_slot != 0u && ao_strength > 0.0) {
        float2 screen_uv = input.clip_pos.xy / max(f.cluster_params.zw, float2(1.0, 1.0));
        float  ssao_val  = g_sampled_images[ao_tex_slot].SampleLevel(g_samplers[ao_sampler_slot], screen_uv, 0.0).r;
        ao *= lerp(1.0, saturate(ssao_val), ao_strength);
    }

    float3 l = normalize(f.sun_dir.xyz);
    float3 h = (l + v) * rsqrt(max(dot(l + v, l + v), 1e-12));

    float ndotl = max(dot(n, l), 0.0);
    float ndotv = max(dot(n, v), 1e-4);
    float ndoth = max(dot(n, h), 0.0);
    float vdoth = max(dot(v, h), 0.0);

    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    /* Direct sun Cook-Torrance GGX PBR with adaptive 8/4-tap Vogel CSM PCF shadow. */
    float  geo_ndotl = dot(geo_n, l);
    float  shadow    = (skip_shadow ? 1.0
                                    : ((ndotl <= 1e-4 && geo_ndotl <= 1e-4)
                                           ? 0.0
                                           : SampleShadow(f, input.world_pos, linear_depth,
                                                          geo_n, l, ndotl,
                                                          input.clip_pos.xy))) * pom_shadow;
    float  ndf     = DistributionGGX(ndoth, roughness);
    float  vis     = VisibilitySmithGGXFast(ndotv, ndotl, roughness);
    float3 fres    = FresnelSchlick(vdoth, f0);
    float3 spec    = ndf * vis * fres;
    float3 kd      = (1.0 - fres) * (1.0 - metallic);
    float3 sun_rad = f.sun_color.rgb * f.sun_dir.w;
    float3 direct  = (kd * albedo / kPi + spec) * sun_rad * ndotl * shadow;

    /* Multi-bounce AO and shadow-attenuated sky visibility. */
    float3 multi_ao   = ao / max(1.0 - albedo * (1.0 - ao) * 0.65, 0.15);
    float  sun_on     = saturate(f.sun_dir.w * 0.5);
    float  sky_shadow = lerp(1.0, shadow, smoothstep(-0.05, 0.15, geo_ndotl));
    float  sky_vis    = lerp(1.0, lerp(0.38, 1.0, sky_shadow), sun_on);
    float3 live_sky   = lerp(f.sky_horizon.rgb, f.sky_zenith.rgb, 0.5);
    float  amb_scale  = max(f.sky_zenith.a, 0.0);

    float3 refl_dir = reflect(-v, n);
    float3 amb_diff;
    float3 env_spec;
    if (f.ibl_slots.x != 0u && f.ibl_slots.y != 0u && f.ibl_slots.w != 0u) {
        float max_lod  = float(max(f.ibl_slots.z, 1u) - 1u);
        float spec_lod = roughness * max_lod;
        SamplerState ibl_samp = g_samplers[f.ibl_slots.w];
        float3 irradiance =
            g_sampled_cubes[f.ibl_slots.x].SampleLevel(ibl_samp, n, max_lod).rgb;
        float3 prefiltered =
            g_sampled_cubes[f.ibl_slots.x].SampleLevel(ibl_samp, refl_dir, spec_lod).rgb;
        float2 brdf =
            g_sampled_images[f.ibl_slots.y]
                .SampleLevel(ibl_samp, float2(saturate(ndotv), saturate(roughness)), 0.0)
                .rg;
        float3 env_fres = f0 * brdf.x + brdf.y;
        float3 kd_env   = (1.0 - env_fres) * (1.0 - metallic);
        amb_diff        = kd_env * albedo * irradiance * amb_scale * sky_vis * multi_ao;
        env_spec        = prefiltered * env_fres * amb_scale * sky_vis * ao;
    } else {
        float  hemi_t   = n.y * 0.5 + 0.5;
        float3 hemi_irr = lerp(f.ground_col.rgb * 0.90, live_sky, hemi_t) * amb_scale;
        float2 env_ab   = EnvBRDFApprox(roughness, ndotv);
        float3 env_fres = f0 * env_ab.x + env_ab.y;
        float3 kd_env   = (1.0 - env_fres) * (1.0 - metallic);
        amb_diff        = kd_env * albedo * hemi_irr * sky_vis * multi_ao;
        env_spec        = EvalSkyReflection(f, refl_dir, roughness) * env_fres *
                          amb_scale * sky_vis * ao;
    }

    /* Optional emissive contribution: GpuMaterial::emissive_color multiplied with optional emissive map. */
    float3 emissive = float3(0.0, 0.0, 0.0);
    if (emissive_strength > 0.0) {
        if (emissive_slot != 0u && mat_sampler_slot != 0u) {
            float3 em_tex = g_sampled_images[NonUniformResourceIndex(emissive_slot)]
                                .SampleGrad(g_samplers[NonUniformResourceIndex(mat_sampler_slot)],
                                            uv, ddx_uv, ddy_uv).rgb;
            emissive = em_tex * emissive_color_val * emissive_strength;
        } else {
            emissive = emissive_color_val * emissive_strength;
        }
    }

    float3 color = direct + amb_diff + env_spec + emissive;

    /* Opt-in 16x9x24 clustered point/spot lighting (zero overhead when disabled). */
    if (f.cluster_slots.w != 0u) {
        color += EvalClusteredLighting(f, input.world_pos, linear_depth,
                                       input.clip_pos.xy, n, v, ndotv, albedo,
                                       roughness, metallic, f0);
    }

    /* Exponential height/distance atmospheric fog with sun in-scattering. */
    if (!skip_fog && f.cam_pos.w > 0.0) {
        float  fog_d         = max(cam_dist - f.ground_col.a, 0.0);
        float  height_factor = exp2(max(input.world_pos.y, 0.0) * f.sky_horizon.a * -1.44269504);
        float  fog_amount    = 1.0 - exp2(fog_d * f.cam_pos.w *
                                          (0.45 + 0.55 * height_factor) * -1.44269504);
        fog_amount           = saturate(fog_amount);
        float  sun_scatter   = pow(max(dot(-v, l), 0.0), 8.0);
        float3 fog_col       = lerp(f.sky_horizon.rgb, f.sun_color.rgb * 1.15,
                                    sun_scatter * 0.45);
        color                = lerp(color, fog_col, fog_amount);
    }

    float final_alpha = alpha_blend ? saturate(alpha) : 1.0;

    /* Output mode: 2 = linear HDR, 1 = ACES LDR (sRGB target), 0 = ACES + sRGB encode. */
    color = SanitizeHdr(color);
    if (f.slots.z == 2u) {
        return float4(color, final_alpha);
    }
    color = AcesToneMap(SanitizeHdr(color * max(f.sun_color.a, 0.01)));
    if (f.slots.z == 0u) {
        color = LinearToSrgb(color);
    }
    return float4(SanitizeHdr(color), final_alpha);
}

[shader("fragment")]
float4 fragmentMain(VertexOut input, bool is_front_face : SV_IsFrontFace) : SV_Target0 {
    return ShadeForwardPbr(input, is_front_face, true);
}

[earlydepthstencil]
[shader("fragment")]
float4 fragmentMainOpaque(VertexOut input, bool is_front_face : SV_IsFrontFace) : SV_Target0 {
    return ShadeForwardPbr(input, is_front_face, false);
}
