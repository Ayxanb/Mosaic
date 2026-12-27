/* AAA PBR lit shader for the Mosaic UE-style First-Person Arena Sample.
   Uses interleaved MeshVertex (POSITION, NORMAL, TEXCOORD0, TANGENT), a
   304-byte bindless FrameUBO, and a 112-byte PushData block with world-space
   Cook-Torrance GGX PBR, 16-tap rotated Poisson PCF directional shadows,
   hemisphere sky/ground ambient + analytical sky reflection, cool/warm fill
   lights, procedural UE greybox grid, exponential height/distance fog with
   sun in-scattering, ACES filmic tone mapping, and conditional sRGB output. */

static const float kPi = 3.14159265359;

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
    float4   cam_pos;     /* xyz: world camera pos, w: fog density */
    float4   sun_dir;     /* xyz: normalized dir toward sun, w: sun intensity */
    float4   sun_color;   /* rgb: linear sun color, a: exposure */
    float4   sky_zenith;  /* rgb: zenith sky color, a: ambient intensity */
    float4   sky_horizon; /* rgb: horizon sky & fog color, a: fog height falloff */
    float4   ground_col;  /* rgb: lower hemisphere ground color, a: fog start */
    uint4    slots;       /* x: shadow tex, y: shadow sampler, z: is_srgb, w: shadow_en */
};

[[vk::binding(0, 0)]]
Texture2D<float4> g_sampled_images[];

[[vk::binding(3, 0)]]
ConstantBuffer<FrameUBO> g_frame_ubos[];

[[vk::binding(4, 0)]]
SamplerComparisonState g_cmp_samplers[];

struct VertexIn {
    float3 pos     : POSITION;
    float3 normal  : NORMAL;
    float2 uv      : TEXCOORD0;
    float4 tangent : TANGENT;
};

struct VertexOut {
    float4 clip_pos     : SV_Position;
    float3 world_pos    : TEXCOORD0;
    float3 world_normal : TEXCOORD1;
    float2 uv           : TEXCOORD2;
};

struct PushData {
    float4x4 model;
    float4   base_color; /* rgb: albedo, a: roughness */
    float4   material;   /* x: grid_scale, y: metallic, z: emissive, w: flags */
    uint4    frame_slot; /* x: frame_ubo_slot */
};

[[vk::push_constant]]
ConstantBuffer<PushData> pc;

[shader("vertex")]
VertexOut vertexMain(VertexIn input) {
    FrameUBO f = g_frame_ubos[pc.frame_slot.x];

    float4 world_p = mul(pc.model, float4(input.pos, 1.0));
    float3x3 m     = (float3x3)pc.model;
    /* Cofactor normal matrix preserves exact normals under non-uniform scaling. */
    float3x3 cof   = float3x3(
        cross(m[1], m[2]),
        cross(m[2], m[0]),
        cross(m[0], m[1])
    );

    VertexOut o;
    o.clip_pos     = mul(f.view_proj, world_p);
    o.world_pos    = world_p.xyz;
    o.world_normal = normalize(mul(cof, input.normal));
    o.uv           = input.uv;
    return o;
}

float3 AcesToneMap(float3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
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

float3 FresnelSchlick(float cos_theta, float3 f0) {
    return f0 + (1.0 - f0) * pow(saturate(1.0 - cos_theta), 5.0);
}

float3 FresnelSchlickRoughness(float cos_theta, float3 f0, float roughness) {
    float3 max_f = max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), f0);
    return f0 + (max_f - f0) * pow(saturate(1.0 - cos_theta), 5.0);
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

float SampleShadowPCF(FrameUBO f, float3 world_pos, float ndotl, float2 pixel) {
    if (f.slots.w == 0u || ndotl <= 0.0) {
        return 1.0;
    }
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
    g_sampled_images[NonUniformResourceIndex(f.slots.x)].GetDimensions(sw, sh);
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
        shadow += g_sampled_images[NonUniformResourceIndex(f.slots.x)].SampleCmp(
            g_cmp_samplers[NonUniformResourceIndex(f.slots.y)],
            uv + offset,
            ref_z);
    }
    return shadow * (1.0 / 16.0);
}

float3 ApplyGreyboxPattern(float3 albedo, float2 uv, float scale,
                           inout float roughness) {
    float2 scaled = uv * scale;
    float2 cell   = floor(scaled);
    float  check  = fmod(abs(cell.x + cell.y), 2.0);
    float2 frac_g = frac(scaled);
    float2 dist_e = min(frac_g, 1.0 - frac_g);
    float  minor  = smoothstep(0.025, 0.055, min(dist_e.x, dist_e.y));

    float2 major_f = frac(scaled * 0.25);
    float2 major_d = min(major_f, 1.0 - major_f);
    float  major   = smoothstep(0.012, 0.028, min(major_d.x, major_d.y));

    float3 tile_col = lerp(albedo * 0.86, albedo * 1.08, check);
    tile_col        = lerp(albedo * 0.56, tile_col, minor);
    tile_col        = lerp(albedo * 0.36, tile_col, major);

    /* Subtle roughness variation between checker tiles and seam grooves. */
    roughness = clamp(roughness + (1.0 - check) * 0.06 + (1.0 - minor) * 0.10,
                      0.05, 0.98);
    return tile_col;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    FrameUBO f = g_frame_ubos[pc.frame_slot.x];

    uint flags       = uint(pc.material.w + 0.5);
    bool skip_shadow = (flags & 1u) != 0u;

    float3 n = normalize(input.world_normal);
    float3 v = normalize(f.cam_pos.xyz - input.world_pos);
    float3 l = normalize(f.sun_dir.xyz);
    float3 h = normalize(l + v);

    float ndotl = max(dot(n, l), 0.0);
    float ndotv = max(dot(n, v), 1e-4);
    float ndoth = max(dot(n, h), 0.0);
    float vdoth = max(dot(v, h), 0.0);

    float  roughness = clamp(pc.base_color.a, 0.045, 1.0);
    float  metallic  = saturate(pc.material.y);
    float3 albedo    = pc.base_color.rgb;
    if (pc.material.x > 0.01) {
        albedo = ApplyGreyboxPattern(albedo, input.uv, pc.material.x, roughness);
    }

    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    /* Direct sun Cook-Torrance GGX PBR with 16-tap rotated Poisson PCF shadow. */
    float  shadow = skip_shadow ? 1.0
                                : SampleShadowPCF(f, input.world_pos, ndotl,
                                                  input.clip_pos.xy);
    float  ndf    = DistributionGGX(ndoth, roughness);
    float  geom   = GeometrySmith(ndotv, ndotl, roughness);
    float3 fres   = FresnelSchlick(vdoth, f0);
    float3 spec   = (ndf * geom * fres) / max(4.0 * ndotv * ndotl, 1e-4);
    float3 kd     = (1.0 - fres) * (1.0 - metallic);
    float3 sun_rad = f.sun_color.rgb * f.sun_dir.w;
    float3 direct  = (kd * albedo / kPi + spec) * sun_rad * ndotl * shadow;

    /* Subtle cool opposite-azimuth sky fill + warm ground bounce fill. */
    float3 l_cool     = normalize(float3(-l.x, 0.65, -l.z));
    float  ndotl_cool = max(dot(n, l_cool), 0.0);
    float3 cool_fill  = (1.0 - metallic) * (albedo / kPi) *
                        float3(0.28, 0.42, 0.65) * 0.45 * ndotl_cool;

    float3 l_warm     = normalize(float3(l.x * 0.5, -0.75, l.z * 0.5));
    float  ndotl_warm = max(dot(n, l_warm), 0.0);
    float3 warm_fill  = (1.0 - metallic) * (albedo / kPi) *
                        float3(0.55, 0.42, 0.30) * 0.32 * ndotl_warm;

    /* Hemisphere sky/ground diffuse ambient + analytical sky specular reflection. */
    float  hemi_t   = n.y * 0.5 + 0.5;
    float3 sky_avg  = lerp(f.sky_horizon.rgb, f.sky_zenith.rgb, 0.45);
    float3 hemi_irr = lerp(f.ground_col.rgb * 0.90, sky_avg, hemi_t) *
                      f.sky_zenith.a;
    float3 ks_env   = FresnelSchlickRoughness(ndotv, f0, roughness);
    float3 kd_env   = (1.0 - ks_env) * (1.0 - metallic);
    float3 amb_diff = kd_env * albedo * hemi_irr;

    float3 refl_dir = reflect(-v, n);
    float3 env_spec = EvalSkyReflection(f, refl_dir, roughness) * ks_env *
                      (1.0 - roughness * 0.72) * f.sky_zenith.a;

    /* Emissive contribution (blaster core, muzzle flash, plasma projectiles). */
    float3 emissive = albedo * pc.material.z;

    float3 color = direct + cool_fill + warm_fill + amb_diff + env_spec + emissive;

    /* Exponential height/distance atmospheric fog with sun in-scattering
       (skipped for first-person viewmodel). */
    if (!skip_shadow && f.cam_pos.w > 0.0) {
        float  dist          = length(input.world_pos - f.cam_pos.xyz);
        float  fog_d         = max(dist - f.ground_col.a, 0.0);
        float  height_factor = exp(-max(input.world_pos.y, 0.0) * f.sky_horizon.a);
        float  fog_amount    = 1.0 - exp(-fog_d * f.cam_pos.w *
                                         (0.45 + 0.55 * height_factor));
        fog_amount           = saturate(fog_amount * 0.85);
        float  sun_scatter   = pow(max(dot(-v, l), 0.0), 8.0);
        float3 fog_col       = lerp(f.sky_horizon.rgb, f.sun_color.rgb * 1.15,
                                    sun_scatter * 0.45);
        color                = lerp(color, fog_col, fog_amount);
    }

    /* Exposure, ACES filmic tone map, and conditional sRGB encode. */
    color = AcesToneMap(color * max(f.sun_color.a, 0.01));
    if (f.slots.z == 0u) {
        color = LinearToSrgb(color);
    }
    return float4(color, 1.0);
}
