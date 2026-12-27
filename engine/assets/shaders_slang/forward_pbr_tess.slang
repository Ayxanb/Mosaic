#include "common.slang"
#include "vertex_pull.slang"
/* Hardware tessellation & heightmap displacement shader stages (vertex, hull,
   domain) for Mosaic Engine's GPU-driven Forward PBR pipeline.
   Outputs the exact VertexOut interface consumed by forward_pbr.slang's
   fragmentMain / fragmentMainOpaque entry points. */

static const uint kFlagGpuDriven = 1u << 5u;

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

struct GpuObjectData {
    float4x4 model;
    float4x4 prev_model;
    float4   base_color;      /* rgb: albedo tint, a: roughness */
    float4   emissive_color;  /* rgb: emissive color, a: emissive_strength */
    float4   material_params; /* x: reserved (0.0), y: metallic, z: uv_scale, w: normal_scale */
    uint4    tex_slots;       /* x: albedo | (height << 16), y: normal, z: orm, w: emissive | (alpha_cutoff_unorm16 << 16) */
    uint4    meta;            /* x: sampler | (custom << 16), y: flags | (trans_u16 << 16), z: lod | (tess_u8 << 8) | (disp_u16 << 16), w: prev_skinned_vb_slot */
};

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuObjectData, ScalarDataLayout> g_objects[] MOSAIC_DXIL_REGISTER(t0, 18);

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 15);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 16);

struct PushData {
    float4x4 model;
    float4   base_color;
    float4   material;
    uint4    slots0;
    uint4    slots1;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<PushData> pc MOSAIC_PUSH_CONSTANT_REGISTER;

struct VertexIn {
    float3 pos     : POSITION;
    float3 normal  : NORMAL;
    float2 uv      : TEXCOORD0;
    float4 tangent : TANGENT;
};

struct TessControlPoint {
    float3 world_pos     : TEXCOORD0;
    float3 world_normal  : TEXCOORD1;
    float2 uv            : TEXCOORD2;
    float4 world_tangent : TEXCOORD3;
    nointerpolation uint object_index : TEXCOORD4;
};

struct PatchTessFactors {
    float edges[3] : SV_TessFactor;
    float inside   : SV_InsideTessFactor;
};

struct VertexOut {
    float4 clip_pos      : SV_Position;
    float3 world_pos     : TEXCOORD0;
    float3 world_normal  : TEXCOORD1;
    float2 uv            : TEXCOORD2;
    float4 world_tangent : TEXCOORD3;
    nointerpolation uint object_index : TEXCOORD4;
    float  clip_dist[1]  : SV_ClipDistance;
};

[shader("vertex")]
TessControlPoint vertexMain(uint vid : SV_VulkanVertexID,
                            uint instance_id : SV_InstanceID,
                            uint start_instance : SV_StartInstanceLocation) {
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

    TessControlPoint o;
    o.world_pos     = world_p.xyz;
    o.world_normal  = normalize(mul(cof, v.normal));
    o.uv            = v.uv;
    o.world_tangent = float4(wt, v.tangent.w);
    o.object_index  = obj_idx;
    return o;
}

float ComputeEdgeTessFactor(float3 a, float3 b, float3 cam_pos, float max_tess) {
    float3 ab        = b - a;
    float  ab_len_sq = dot(ab, ab);
    /* Closest point on segment [a, b] is symmetric in (a, b) for crack-free shared edges. */
    float  proj      = (ab_len_sq > 1e-6) ? saturate(dot(cam_pos - a, ab) / ab_len_sq) : 0.0;
    float  dist      = length((a + ab * proj) - cam_pos);
    float  t         = 1.0 - smoothstep(6.0, 28.0, dist);
    float  edge_cap  = clamp(max_tess, 1.0, 8.0);
    return lerp(1.0, edge_cap, t);
}

float SampleDisplacedHeight(Texture2D<float4> h_tex, SamplerState h_smp, float2 h_uv) {
    /* Mip 1.5 suppresses single-texel micro-grain aliasing at vertex spacing while
       sampling normalized linear [0, 1] displacement directly. */
    return saturate(h_tex.SampleLevel(h_smp, h_uv, 1.5).r);
}

bool PatchOutsideFrustum(float4x4 vp, float3 p0, float3 p1, float3 p2, float pad) {
    float3 lo = min(p0, min(p1, p2)) - pad;
    float3 hi = max(p0, max(p1, p2)) + pad;
    uint out_mask = 0x3Fu;
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        float3 c = float3(((i & 1u) != 0u) ? hi.x : lo.x,
                          ((i & 2u) != 0u) ? hi.y : lo.y,
                          ((i & 4u) != 0u) ? hi.z : lo.z);
        float4 clip = mul(vp, float4(c, 1.0));
        uint m = 0u;
        if (clip.x + clip.w < 0.0) m |= 1u;
        if (clip.w - clip.x < 0.0) m |= 2u;
        if (clip.y + clip.w < 0.0) m |= 4u;
        if (clip.w - clip.y < 0.0) m |= 8u;
        if (clip.z < 0.0)          m |= 16u;
        if (clip.w - clip.z < 0.0) m |= 32u;
        out_mask &= m;
        if (out_mask == 0u) {
            return false;
        }
    }
    return true;
}

PatchTessFactors patchConstFunc(InputPatch<TessControlPoint, 3> patch) {
    FrameUBO f          = g_frame_ubos[pc.slots0.x];
    bool     gpu_driven = (pc.slots1.y & kFlagGpuDriven) != 0u;
    float    max_tess   = 1.0;
    float    disp_scale = 0.0;
    if (gpu_driven) {
        GpuObjectData obj = g_objects[pc.slots0.y][patch[0].object_index];
        max_tess   = max(float((obj.meta.z >> 8u) & 0xFFu), 1.0);
        disp_scale = float(obj.meta.z >> 16u) * (1.0 / 65535.0);
    }

    PatchTessFactors o;
    if (PatchOutsideFrustum(f.view_proj, patch[0].world_pos, patch[1].world_pos,
                            patch[2].world_pos, disp_scale)) {
        o.edges[0] = 0.0;
        o.edges[1] = 0.0;
        o.edges[2] = 0.0;
        o.inside   = 0.0;
        return o;
    }

    /* Edge i is opposite control point i for crack-free shared-edge tessellation. */
    o.edges[0] = ComputeEdgeTessFactor(patch[1].world_pos, patch[2].world_pos, f.cam_pos.xyz, max_tess);
    o.edges[1] = ComputeEdgeTessFactor(patch[2].world_pos, patch[0].world_pos, f.cam_pos.xyz, max_tess);
    o.edges[2] = ComputeEdgeTessFactor(patch[0].world_pos, patch[1].world_pos, f.cam_pos.xyz, max_tess);
    o.inside   = (o.edges[0] + o.edges[1] + o.edges[2]) * (1.0 / 3.0);
    return o;
}

[shader("hull")]
[domain("tri")]
[partitioning("fractional_odd")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("patchConstFunc")]
TessControlPoint hullMain(InputPatch<TessControlPoint, 3> patch,
                          uint cp_id : SV_OutputControlPointID) {
    return patch[cp_id];
}

/* Repeats the hull attributes: Slang otherwise emits equal spacing here, which
   Vulkan rejects as a mismatch with the hull stage. triangle_cw matches CCW
   screen-space winding under Vulkan's default UPPER_LEFT domain origin. */
[shader("domain")]
[domain("tri")]
[partitioning("fractional_odd")]
[outputtopology("triangle_cw")]
VertexOut domainMain(PatchTessFactors factors,
                     float3 bary : SV_DomainLocation,
                     const OutputPatch<TessControlPoint, 3> patch) {
    FrameUBO f = g_frame_ubos[pc.slots0.x];

    float3 world_pos = patch[0].world_pos * bary.x +
                       patch[1].world_pos * bary.y +
                       patch[2].world_pos * bary.z;
    float3 world_n   = normalize(patch[0].world_normal * bary.x +
                                 patch[1].world_normal * bary.y +
                                 patch[2].world_normal * bary.z);
    float2 uv        = patch[0].uv * bary.x +
                       patch[1].uv * bary.y +
                       patch[2].uv * bary.z;
    float3 wt_raw    = patch[0].world_tangent.xyz * bary.x +
                       patch[1].world_tangent.xyz * bary.y +
                       patch[2].world_tangent.xyz * bary.z;
    float  wt_len    = length(wt_raw);
    float3 wt        = (wt_len > 1e-6) ? (wt_raw / wt_len) : float3(0.0, 0.0, 0.0);

    uint obj_idx    = patch[0].object_index;
    bool gpu_driven = (pc.slots1.y & kFlagGpuDriven) != 0u;
    if (gpu_driven) {
        GpuObjectData obj = g_objects[pc.slots0.y][obj_idx];
        uint  height_slot = obj.tex_slots.x >> 16u;
        uint  samp_slot   = obj.meta.x & 0xFFFFu;
        float disp_scale  = float(obj.meta.z >> 16u) * (1.0 / 65535.0);
        float uv_scale    = max(obj.material_params.z, 1e-4);
        if (height_slot != 0u && samp_slot != 0u && disp_scale > 0.0) {
            float disp_fade = 1.0 - smoothstep(6.0, 28.0, length(world_pos - f.cam_pos.xyz));
            float eff_disp  = disp_scale * disp_fade;
            if (disp_fade > 1e-4 && eff_disp > 1e-5) {
                Texture2D<float4> h_tex = g_sampled_images[NonUniformResourceIndex(height_slot)];
                SamplerState      h_smp = g_samplers[NonUniformResourceIndex(samp_slot)];
                float2 h_uv = uv * uv_scale;
                float  h_c  = SampleDisplacedHeight(h_tex, h_smp, h_uv);
                world_pos += world_n * (h_c * eff_disp);

                /* Forward-difference heightfield gradient reuses h_c (3 taps vs 5). */
                float3 t_proj = wt - world_n * dot(wt, world_n);
                float  t_len  = length(t_proj);
                if (disp_fade > 0.05 && eff_disp > 1e-4 && t_len > 1e-5) {
                    const float eps  = 0.006;
                    float  h_u         = SampleDisplacedHeight(h_tex, h_smp, h_uv + float2(eps, 0.0));
                    float  h_v         = SampleDisplacedHeight(h_tex, h_smp, h_uv + float2(0.0, eps));
                    float3 t_vec       = t_proj / t_len;
                    float  handed      = (patch[0].world_tangent.w < 0.0) ? -1.0 : 1.0;
                    float3 b_vec       = cross(world_n, t_vec) * handed;
                    float  slope_scale = eff_disp * 3.0;
                    float  dh_du       = clamp(((h_u - h_c) / eps) * slope_scale, -1.75, 1.75);
                    float  dh_dv       = clamp(((h_v - h_c) / eps) * slope_scale, -1.75, 1.75);
                    world_n            = normalize(world_n - t_vec * dh_du - b_vec * dh_dv);
                }
            }
        }
    }

    VertexOut o;
    o.clip_pos      = mul(f.view_proj, float4(world_pos, 1.0));
    o.world_pos     = world_pos;
    o.world_normal  = world_n;
    o.uv            = uv;
    o.world_tangent = float4(wt, patch[0].world_tangent.w);
    o.object_index  = obj_idx;
    o.clip_dist[0]  = (dot(f.clip_plane.xyz, f.clip_plane.xyz) > 0.0 || f.clip_plane.w != 0.0)
                          ? (dot(world_pos, f.clip_plane.xyz) + f.clip_plane.w)
                          : 1.0;
    return o;
}
