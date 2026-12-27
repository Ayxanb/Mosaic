#include "common.slang"

struct FrameUBO {
    float4x4 view_proj;
    float4x4 inv_view_proj;
};

struct GpuDecalData {
    float4x4 inv_model;
    float4   albedo_tint;
    uint4    tex_slots; /* x: albedo, y: normal, z: sampler, w: flags */
    float4   params;    /* x: roughness, y: metallic, z: edge_fade, w: opacity */
};

MOSAIC_VK_BINDING(0, 0)
Texture2D<float4> g_sampled_images[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuDecalData, ScalarDataLayout> g_decals[] MOSAIC_DXIL_REGISTER(t0, 22);

MOSAIC_VK_BINDING(3, 0)
ConstantBuffer<FrameUBO> g_frame_ubos[] MOSAIC_DXIL_REGISTER(b0, 15);

MOSAIC_VK_BINDING(4, 0)
SamplerState g_samplers[] MOSAIC_DXIL_REGISTER(s0, 16);

struct DecalPush {
    uint   frame_ubo_slot;
    uint   decal_ssbo_slot;
    uint   depth_tex_slot;
    uint   default_sampler_slot;
    float2 inv_resolution;
    uint   decal_count;
    uint   reserved;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<DecalPush, ScalarDataLayout> pc MOSAIC_PUSH_CONSTANT_REGISTER;

static const float3 kCubeVerts[36] = {
    /* -Z face */
    float3(-0.5, -0.5, -0.5), float3(-0.5,  0.5, -0.5), float3( 0.5,  0.5, -0.5),
    float3(-0.5, -0.5, -0.5), float3( 0.5,  0.5, -0.5), float3( 0.5, -0.5, -0.5),
    /* +Z face */
    float3(-0.5, -0.5,  0.5), float3( 0.5, -0.5,  0.5), float3( 0.5,  0.5,  0.5),
    float3(-0.5, -0.5,  0.5), float3( 0.5,  0.5,  0.5), float3(-0.5,  0.5,  0.5),
    /* -X face */
    float3(-0.5, -0.5, -0.5), float3(-0.5, -0.5,  0.5), float3(-0.5,  0.5,  0.5),
    float3(-0.5, -0.5, -0.5), float3(-0.5,  0.5,  0.5), float3(-0.5,  0.5, -0.5),
    /* +X face */
    float3( 0.5, -0.5, -0.5), float3( 0.5,  0.5, -0.5), float3( 0.5,  0.5,  0.5),
    float3( 0.5, -0.5, -0.5), float3( 0.5,  0.5,  0.5), float3( 0.5, -0.5,  0.5),
    /* -Y face */
    float3(-0.5, -0.5, -0.5), float3( 0.5, -0.5, -0.5), float3( 0.5, -0.5,  0.5),
    float3(-0.5, -0.5, -0.5), float3( 0.5, -0.5,  0.5), float3(-0.5, -0.5,  0.5),
    /* +Y face */
    float3(-0.5,  0.5, -0.5), float3(-0.5,  0.5,  0.5), float3( 0.5,  0.5,  0.5),
    float3(-0.5,  0.5, -0.5), float3( 0.5,  0.5,  0.5), float3( 0.5,  0.5, -0.5),
};

struct VertexOut {
    float4 clip_pos : SV_Position;
    nointerpolation uint decal_idx : TEXCOORD0;
};

/* Invert 4x4 affine matrix via cofactor/adjugate so GpuDecalData only stores inv_model. */
float3 TransformLocalToWorld(float3 p, float4x4 inv_m) {
    float3x3 a = (float3x3)inv_m;
    float3 c0 = cross(a[1], a[2]);
    float3 c1 = cross(a[2], a[0]);
    float3 c2 = cross(a[0], a[1]);
    float det = dot(a[0], c0);
    if (abs(det) < 1e-8) {
        return p;
    }
    float3x3 m = transpose(float3x3(c0, c1, c2)) / det;
    float3 t = float3(inv_m[0].w, inv_m[1].w, inv_m[2].w);
    return mul(m, p - t);
}

[shader("vertex")]
VertexOut vertexMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VertexOut o;
    GpuDecalData d = g_decals[pc.decal_ssbo_slot][iid];
    FrameUBO f = g_frame_ubos[pc.frame_ubo_slot];
    float3 world_p = TransformLocalToWorld(kCubeVerts[vid], d.inv_model);
    o.clip_pos = mul(f.view_proj, float4(world_p, 1.0));
    o.decal_idx = iid;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    if (pc.depth_tex_slot == 0u || pc.default_sampler_slot == 0u) {
        discard;
    }
    float2 uv = input.clip_pos.xy * pc.inv_resolution;
    float depth = g_sampled_images[pc.depth_tex_slot]
        .SampleLevel(g_samplers[pc.default_sampler_slot], uv, 0.0).r;
    if (depth <= 1e-6) {
        discard; /* Reverse-Z sky/far clear. */
    }

    FrameUBO f = g_frame_ubos[pc.frame_ubo_slot];
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 world_h = mul(f.inv_view_proj, float4(ndc, depth, 1.0));
    float3 world_p = world_h.xyz / max(abs(world_h.w), 1e-8) * (world_h.w < 0.0 ? -1.0 : 1.0);

    GpuDecalData d = g_decals[pc.decal_ssbo_slot][input.decal_idx];
    float3 local_p = mul(d.inv_model, float4(world_p, 1.0)).xyz;
    float3 abs_p = abs(local_p);
    if (any(abs_p > 0.5)) {
        discard;
    }

    float2 decal_uv = local_p.xz + 0.5;
    float4 tex = float4(1.0, 1.0, 1.0, 1.0);
    if (d.tex_slots.x != 0u) {
        uint samp = (d.tex_slots.z != 0u) ? d.tex_slots.z : pc.default_sampler_slot;
        tex = g_sampled_images[d.tex_slots.x].Sample(g_samplers[samp], decal_uv);
    }

    float fade_width = max(d.params.z, 1e-4);
    float edge_dist = 0.5 - max(abs_p.x, max(abs_p.y, abs_p.z));
    float fade = saturate(edge_dist / fade_width);
    float alpha = tex.a * d.albedo_tint.a * d.params.w * fade;
    if (alpha <= 1e-4) {
        discard;
    }
    return float4(tex.rgb * d.albedo_tint.rgb, alpha);
}
