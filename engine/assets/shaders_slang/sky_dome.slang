/* Procedural atmospheric sky dome shader for Mosaic Engine.
   Renders a fullscreen triangle at Reverse-Z far plane (z = 0.0), unprojects
   NDC through inv_view_proj (Vulkan Y-flip: NDC y = +1 top, y = -1 bottom),
   and evaluates Rayleigh sky gradient, Mie solar glow, crisp sun disc +
   corona, lower hemisphere ground reflection, and linear HDR or ACES filmic
   LDR output modes. */

#include "common.slang"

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
    uint4    post_slots;
    float4   clip_plane;     /* xyz: world clip normal (0 disables), w: plane offset */
};

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 10);

struct SkyPush {
    uint4 frame_slot; /* x: frame_ubo_slot */
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<SkyPush> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexOut {
    float4 clip_pos : SV_Position;
    float2 ndc      : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VertexID) {
    /* Fullscreen triangle covering NDC [-1, 1] x [-1, 1] at Reverse-Z far (z = 0.0). */
    float2 ndc = float2((vid == 1u) ? 3.0 : -1.0,
                        (vid == 2u) ? 3.0 : -1.0);
    VertexOut o;
    o.clip_pos = float4(ndc, 0.0, 1.0);
    o.ndc      = ndc;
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

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    if (pc.frame_slot.x == 0u) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    FrameUBO f = g_frame_ubos[pc.frame_slot.x];

    /* Unproject NDC ray through inv_view_proj (Reverse-Z: near = 1.0, far = 0.0;
       Vulkan negative viewport height keeps NDC y = +1 at top, y = -1 at bottom). */
    float4 near_h  = mul(f.inv_view_proj, float4(input.ndc, 1.0, 1.0));
    float4 far_h   = mul(f.inv_view_proj, float4(input.ndc, 0.0, 1.0));
    float3 ray_dir = normalize(far_h.xyz / far_h.w - near_h.xyz / near_h.w);

    float3 sun_dir = normalize(f.sun_dir.xyz);
    float  elev    = ray_dir.y;

    /* Rayleigh sky gradient from horizon to zenith with soft horizon haze. */
    float  horizon_t = pow(1.0 - saturate(elev), 2.5);
    float3 sky       = lerp(f.sky_zenith.rgb, f.sky_horizon.rgb, horizon_t);
    float  haze_band = exp(-abs(elev) * 14.0);
    sky += f.sky_horizon.rgb * haze_band * 0.22;

    /* Mie warm atmospheric forward-scattering glow around the sun. */
    float  sun_cos   = max(dot(ray_dir, sun_dir), 0.0);
    float  mie_wide  = pow(sun_cos, 6.0) * 0.35;
    float  mie_tight = pow(sun_cos, 48.0) * 0.60;
    float3 mie_tint  = f.sun_color.rgb;
    float  above_hor = smoothstep(-0.06, 0.12, elev);
    sky += mie_tint * (mie_wide + mie_tight) * above_hor;

    /* Crisp solar disc + soft atmospheric corona. */
    float sun_disc   = smoothstep(0.99935, 0.99978, sun_cos);
    float sun_corona = pow(sun_cos, 384.0) * 2.2 + pow(sun_cos, 24.0) * 0.16;
    float disc_mask  = smoothstep(-0.02, 0.03, elev);
    sky += f.sun_color.rgb * (sun_disc * 14.0 + sun_corona) * disc_mask;

    /* Lower hemisphere ground bounce gradient blended across the horizon. */
    float3 ground = lerp(f.sky_horizon.rgb * 0.55, f.ground_col.rgb,
                         saturate(-elev * 3.5));
    float3 color  = lerp(ground, sky, smoothstep(-0.03, 0.015, elev));

    /* Output mode: 2 = linear HDR, 1 = ACES LDR (sRGB target), 0 = ACES + sRGB encode. */
    if (f.slots.z == 2u) {
        return float4(color, 1.0);
    }
    color = AcesToneMap(color * max(f.sun_color.a, 0.01));
    if (f.slots.z == 0u) {
        color = LinearToSrgb(color);
    }
    return float4(color, 1.0);
}
