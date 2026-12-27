#include "common.slang"
#include "hdr.slang"

static const float kPi = 3.14159265359;
static const uint kWaterFlagHasReflection = 1u << 0u;
static const uint kWaterFlagHasRefraction = 1u << 1u;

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
    float4   sky_horizon;    /* rgb: horizon sky and fog color, a: fog height falloff */
    float4   ground_col;     /* rgb: lower hemisphere ground color, a: fog start */
    uint4    slots;          /* x: shadow tex, y: shadow cmp sampler, z: output_mode, w: shadow_mode */
    float4x4 view;
    float4   cluster_params; /* x: z_near, y: z_far, z: viewport_w, w: viewport_h */
    uint4    cluster_slots;
    uint4    ibl_slots;
    float4   cascade_texel_sizes;
    uint4    post_slots;
    float4   clip_plane;
};

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 15);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 16);

struct WaterPush {
    float4 world_pos_half_x;    /* xyz: center, w: half_extent_x */
    float4 wave_params;         /* x: half_extent_z, y: time_sec, z: wave_amp, w: wave_freq */
    float4 foam_params;         /* x: wave_speed, y: normal_strength, z: foam_depth, w: foam_intensity */
    float4 shallow_color_rough; /* rgb: shallow color, a: roughness */
    float4 deep_color_abs;      /* rgb: deep color, a: absorption_rate */
    float4 optical_params;      /* x: refraction_str, y: reflection_str, z: fresnel_f0, w: inv_grid_subdivs */
    uint4  slots0;              /* x: frame_ubo, y: color_snap, z: depth_snap, w: refl_tex */
    uint4  slots1;              /* x: linear_clamp_samp, y: grid_subdivs, z: flags, w: reserved */
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<WaterPush> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexOut {
    float4 clip_pos  : SV_Position;
    float3 world_pos : TEXCOORD0;
    float2 grid_uv   : TEXCOORD1;
};

float EvalGerstnerHeight(float2 xz, float t, float freq, float speed, float amp) {
    float2 d0 = normalize(float2( 0.85,  0.52));
    float2 d1 = normalize(float2(-0.42,  0.91));
    float2 d2 = normalize(float2( 0.25, -0.97));

    float p0 = dot(xz, d0) * freq + t * speed;
    float p1 = dot(xz, d1) * (freq * 1.73) - t * (speed * 1.29);
    float p2 = dot(xz, d2) * (freq * 2.89) + t * (speed * 1.61);

    return (sin(p0) * 0.55 + sin(p1) * 0.30 + sin(p2) * 0.15) * amp;
}

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VertexID) {
    FrameUBO f = g_frame_ubos[pc.slots0.x];

    uint n = max(pc.slots1.y, 1u);
    uint quad_idx = vid / 6u;
    uint corner_idx = vid % 6u;
    uint qx = quad_idx % n;
    uint qz = quad_idx / n;

    static const uint2 kCorners[6] = {
        uint2(0u, 0u), uint2(1u, 0u), uint2(0u, 1u),
        uint2(0u, 1u), uint2(1u, 0u), uint2(1u, 1u)
    };
    uint2 c = kCorners[corner_idx];
    float2 uv = float2(float(qx + c.x), float(qz + c.y)) * pc.optical_params.w;

    float2 local_xz = (uv * 2.0 - 1.0) * float2(pc.world_pos_half_x.w, pc.wave_params.x);
    float3 world_p = float3(pc.world_pos_half_x.x + local_xz.x,
                            pc.world_pos_half_x.y,
                            pc.world_pos_half_x.z + local_xz.y);

    world_p.y += EvalGerstnerHeight(world_p.xz, pc.wave_params.y,
                                    pc.wave_params.w, pc.foam_params.x,
                                    pc.wave_params.z);

    VertexOut o;
    o.clip_pos  = mul(f.view_proj, float4(world_p, 1.0));
    o.world_pos = world_p;
    o.grid_uv   = uv;
    return o;
}

float Hash21(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + float2(1.0, 0.0));
    float c = Hash21(i + float2(0.0, 1.0));
    float d = Hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float3 ComputeProceduralWaterNormal(float2 xz, float t, float freq, float speed, float strength) {
    float eps = 0.08;
    float2 uv0 = xz * (freq * 1.15) + float2(t * speed * 0.11, t * speed * 0.07);
    float2 uv1 = xz * (freq * 2.07) - float2(t * speed * 0.09, -t * speed * 0.13);

    float h0c = ValueNoise(uv0);
    float h0x = ValueNoise(uv0 + float2(eps, 0.0));
    float h0z = ValueNoise(uv0 + float2(0.0, eps));

    float h1c = ValueNoise(uv1);
    float h1x = ValueNoise(uv1 + float2(eps, 0.0));
    float h1z = ValueNoise(uv1 + float2(0.0, eps));

    float dx = ((h0x - h0c) + (h1x - h1c) * 0.5) / eps;
    float dz = ((h0z - h0c) + (h1z - h1c) * 0.5) / eps;
    return normalize(float3(-dx * strength, 1.0, -dz * strength));
}

float LinearizeReverseZ(float z_ndc, float z_near, float z_far) {
    float zn = max(z_near, 1e-4);
    float zf = max(z_far, zn + 1e-3);
    return (zn * zf) / max(zn + z_ndc * (zf - zn), 1e-5);
}

float FresnelSchlick(float cos_theta, float f0) {
    float x = saturate(1.0 - cos_theta);
    float x2 = x * x;
    return f0 + (1.0 - f0) * (x2 * x2 * x);
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    FrameUBO f = g_frame_ubos[pc.slots0.x];
    SamplerState samp = g_samplers[pc.slots1.x];

    float2 vp = max(f.cluster_params.zw, float2(1.0, 1.0));
    float2 screen_uv = input.clip_pos.xy / vp;

    float3 to_cam = f.cam_pos.xyz - input.world_pos;
    float cam_dist = max(length(to_cam), 1e-4);
    float3 v = to_cam / cam_dist;

    float3 n = ComputeProceduralWaterNormal(input.world_pos.xz, pc.wave_params.y,
                                            pc.wave_params.w, pc.foam_params.x,
                                            pc.foam_params.y);
    float ndotv = max(dot(n, v), 1e-4);

    /* Reverse-Z depth delta between seabed and water surface. */
    float water_depth = 10.0;
    bool has_refract = (pc.slots1.z & kWaterFlagHasRefraction) != 0u &&
                       pc.slots0.y != 0u && pc.slots0.z != 0u;
    float2 refract_uv = clamp(screen_uv + n.xz * pc.optical_params.x, float2(0.001), float2(0.999));
    float3 refracted = pc.deep_color_abs.rgb;
    if (has_refract) {
        float bg_z_ndc = g_sampled_images[pc.slots0.z].SampleLevel(samp, refract_uv, 0.0).r;
        float bg_lin = LinearizeReverseZ(bg_z_ndc, f.cluster_params.x, f.cluster_params.y);
        float surf_lin = LinearizeReverseZ(input.clip_pos.z, f.cluster_params.x, f.cluster_params.y);
        water_depth = max(bg_lin - surf_lin, 0.0);

        if (bg_lin < surf_lin) {
            refract_uv = screen_uv;
            bg_z_ndc = g_sampled_images[pc.slots0.z].SampleLevel(samp, screen_uv, 0.0).r;
            bg_lin = LinearizeReverseZ(bg_z_ndc, f.cluster_params.x, f.cluster_params.y);
            water_depth = max(bg_lin - surf_lin, 0.0);
        }
        refracted = g_sampled_images[pc.slots0.y].SampleLevel(samp, refract_uv, 0.0).rgb;
    }

    /* Beer-Lambert depth absorption. */
    float absorb = exp(-water_depth * max(pc.deep_color_abs.a, 0.0));
    float3 water_tint = lerp(pc.deep_color_abs.rgb, pc.shallow_color_rough.rgb, absorb);
    float3 body_color = lerp(water_tint, refracted * water_tint * 2.2, absorb);

    /* Planar reflection sampling with sky gradient fallback. */
    float3 refl_color = lerp(f.sky_horizon.rgb, f.sky_zenith.rgb, saturate(reflect(-v, n).y));
    bool has_refl = (pc.slots1.z & kWaterFlagHasReflection) != 0u && pc.slots0.w != 0u;
    if (has_refl) {
        float2 refl_uv = clamp(screen_uv + n.xz * pc.optical_params.y, float2(0.001), float2(0.999));
        refl_color = g_sampled_images[pc.slots0.w].SampleLevel(samp, refl_uv, 0.0).rgb;
    }

    float fresnel = FresnelSchlick(ndotv, pc.optical_params.z);
    float3 color = lerp(body_color, refl_color, saturate(fresnel));

    /* Shoreline foam from shallow water depth delta modulated by noise. */
    float foam_range = max(pc.foam_params.z, 1e-3);
    float foam_mask = 1.0 - smoothstep(0.0, foam_range, water_depth);
    float foam_noise = ValueNoise(input.world_pos.xz * 2.5 + float2(pc.wave_params.y * 0.35, 0.0));
    float foam = saturate(foam_mask * smoothstep(0.25, 0.75, foam_noise) * pc.foam_params.w);
    float3 foam_col = lerp(f.sky_horizon.rgb, float3(0.95, 0.97, 1.0), 0.75) * max(f.sky_zenith.a, 0.5);
    color = lerp(color, foam_col, foam);

    /* Directional sun GGX specular highlight. */
    float3 l = normalize(f.sun_dir.xyz);
    float3 h = normalize(l + v);
    float ndoth = max(dot(n, h), 0.0);
    float rough = clamp(pc.shallow_color_rough.a, 0.04, 1.0);
    float a = rough * rough;
    float a2 = a * a;
    float denom = ndoth * ndoth * (a2 - 1.0) + 1.0;
    float ndf = a2 / max(kPi * denom * denom, 1e-6);
    float spec = ndf * FresnelSchlick(max(dot(v, h), 0.0), pc.optical_params.z) * max(dot(n, l), 0.0);
    color += f.sun_color.rgb * f.sun_dir.w * spec * 0.25;

    return float4(SanitizeHdr(color), 1.0);
}
