#include "common.slang"

struct FrameUBO {
    float4x4 view_proj;
    float4x4 inv_view_proj;
    float4x4 light_vp;
    float4x4 cascade_vp[4];
    float4   cascade_splits;
    float4   cam_pos;
    float4   sun_dir;
    float4   sun_color;
    float4   sky_zenith;
    float4   sky_horizon;
    float4   ground_col;
    uint4    slots;
    float4x4 view;
    float4   cluster_params; /* x: z_near, y: z_far, z: viewport_w, w: viewport_h */
};

struct GpuParticle3D {
    float4 pos_size; /* xyz: world pos, w: quad size */
    float4 color;    /* linear RGBA */
    uint4  meta;     /* x: rotation (asfloat), y: soft_depth_range (asfloat), z: tex_slot, w: flags */
};

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuParticle3D, ScalarDataLayout> g_particles[] MOSAIC_DXIL_REGISTER(t0, 23);

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 15);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 16);

struct Particle3DPush {
    uint   frame_ubo_slot;
    uint   particle_ssbo_slot;
    uint   depth_tex_slot;
    uint   default_sampler_slot;
    float2 inv_resolution;
    uint   particle_count;
    uint   flags;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<Particle3DPush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexOut {
    float4 clip_pos : SV_Position;
    float4 color    : TEXCOORD0;
    float2 uv       : TEXCOORD1;
    nointerpolation uint tex_slot   : TEXCOORD2;
    nointerpolation float soft_range : TEXCOORD3;
};

float LinearizeReverseZ(float z_ndc, float z_near, float z_far) {
    float zn = max(z_near, 1e-4);
    float zf = max(z_far, zn + 1e-3);
    return (zn * zf) / max(zn + z_ndc * (zf - zn), 1e-5);
}

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VertexID) {
    uint p_idx = vid / 6u;
    uint corner = vid % 6u;

    static const float2 kOffsets[6] = {
        float2(-0.5, -0.5), float2( 0.5, -0.5), float2(-0.5,  0.5),
        float2(-0.5,  0.5), float2( 0.5, -0.5), float2( 0.5,  0.5)
    };
    static const float2 kUvs[6] = {
        float2(0.0, 1.0), float2(1.0, 1.0), float2(0.0, 0.0),
        float2(0.0, 0.0), float2(1.0, 1.0), float2(1.0, 0.0)
    };

    FrameUBO f = g_frame_ubos[pc.frame_ubo_slot];
    GpuParticle3D p = g_particles[pc.particle_ssbo_slot][p_idx];

    float rot = asfloat(p.meta.x);
    float s = sin(rot);
    float c = cos(rot);
    float2 off = kOffsets[corner] * p.pos_size.w;
    float2 rot_off = float2(off.x * c - off.y * s, off.x * s + off.y * c);

    /* Camera right and up vectors from view matrix rows 0 and 1. */
    float3 cam_right = float3(f.view[0].x, f.view[0].y, f.view[0].z);
    float3 cam_up = float3(f.view[1].x, f.view[1].y, f.view[1].z);
    float3 world_p = p.pos_size.xyz + cam_right * rot_off.x + cam_up * rot_off.y;

    VertexOut o;
    o.clip_pos = mul(f.view_proj, float4(world_p, 1.0));
    o.color = p.color;
    o.uv = kUvs[corner];
    o.tex_slot = p.meta.z;
    o.soft_range = asfloat(p.meta.y);
    return o;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    float4 sample_col = float4(1.0, 1.0, 1.0, 1.0);
    if (input.tex_slot != 0u && pc.default_sampler_slot != 0u) {
        sample_col = g_sampled_images[input.tex_slot]
            .Sample(g_samplers[pc.default_sampler_slot], input.uv);
    } else {
        /* Procedural radial soft disc when no sprite texture is bound. */
        float2 d = input.uv * 2.0 - 1.0;
        float r2 = dot(d, d);
        if (r2 >= 1.0) {
            discard;
        }
        float falloff = 1.0 - r2;
        sample_col.a = falloff * falloff;
    }

    float soft_fade = 1.0;
    if (input.soft_range > 1e-4 && pc.depth_tex_slot != 0u && pc.default_sampler_slot != 0u) {
        FrameUBO f = g_frame_ubos[pc.frame_ubo_slot];
        float2 screen_uv = input.clip_pos.xy * pc.inv_resolution;
        float scene_z_ndc = g_sampled_images[pc.depth_tex_slot]
            .SampleLevel(g_samplers[pc.default_sampler_slot], screen_uv, 0.0).r;
        float scene_lin = LinearizeReverseZ(scene_z_ndc, f.cluster_params.x, f.cluster_params.y);
        float part_lin = LinearizeReverseZ(input.clip_pos.z, f.cluster_params.x, f.cluster_params.y);
        soft_fade = saturate((scene_lin - part_lin) / input.soft_range);
    }

    float4 out_col = input.color * sample_col;
    out_col.a *= soft_fade;
    if (out_col.a <= 1e-4) {
        discard;
    }
    return out_col;
}
