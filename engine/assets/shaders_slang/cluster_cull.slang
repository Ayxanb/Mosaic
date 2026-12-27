/* Lock-free 16x9x24 clustered forward+ light culling compute shader for
   Mosaic Engine.
   Reads precomputed view-space cluster AABBs (cached on CPU and uploaded only
   when projection, depth range, or viewport dimensions change) in O(1),
   cooperatively batches pre-transformed view-space lights into groupshared
   memory (64 lights per batch = up to 64x global SSBO bandwidth reduction),
   and writes up to kMaxLightsPerCluster surviving light indices per cluster
   with zero atomic contention and zero global overflow.
   Uses bindless StorageBuffer descriptor arrays at set 0, binding 2
   (matching forward_pbr.slang and avoiding PhysicalStorageBuffer pointers). */

#include "common.slang"

static const uint kClusterDimX         = 16u;
static const uint kClusterDimY         = 9u;
static const uint kClusterDimZ         = 24u;
static const uint kMaxLightsPerCluster = 64u;
static const uint kMaxClusteredLights  = 1024u;
static const uint kLightBatchSize      = 64u;
static const uint kLightTypeSpot       = 1u;
static const uint kLightFlagEnabled    = 1u;

struct GpuLight {
    float4 pos_range;       /* xyz: view-space position, w: range > 0 */
    float4 color_intensity; /* rgb: linear color, a: intensity */
    float4 dir_cos_outer;   /* xyz: normalized view-space spot direction, w: cos(outer_half_angle) */
    uint4  params;          /* x: type (0=Point, 1=Spot), y: asuint(cos_inner), z: flags (bit 0=enabled), w: asuint(source_radius) */
};

struct ClusterAabb {
    float4 min_pt; /* xyz: view-space min corner, w: reserved */
    float4 max_pt; /* xyz: view-space max corner, w: reserved */
};

struct ClusterGridEntry {
    uint offset;
    uint count;
};

struct ClusterCullParams {
    float4x4 inv_proj;
    float4x4 view;
    float4   depth_viewport; /* x: z_near, y: z_far, z: viewport_w, w: viewport_h */
    uint4    dims_count;     /* x: dim_x, y: dim_y, z: dim_z, w: light_count */
};

struct ClusterCullPush {
    uint params_slot;
    uint lights_slot;
    uint grid_slot;
    uint light_indices_slot;
    uint aabb_slot;
};

MOSAIC_PUSH_CONSTANT
ConstantBuffer<ClusterCullPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<ClusterCullParams, ScalarDataLayout> g_cluster_params[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<GpuLight, ScalarDataLayout> g_cluster_lights[] MOSAIC_DXIL_REGISTER(t0, 11);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<ClusterAabb, ScalarDataLayout> g_cluster_aabbs[] MOSAIC_DXIL_REGISTER(t0, 12);

MOSAIC_VK_BINDING(2, 0)
RWStructuredBuffer<ClusterGridEntry, ScalarDataLayout> g_cluster_grids[] MOSAIC_DXIL_REGISTER(u0, 13);

MOSAIC_VK_BINDING(2, 0)
RWStructuredBuffer<uint, ScalarDataLayout> g_cluster_indices[] MOSAIC_DXIL_REGISTER(u0, 14);

groupshared GpuLight gs_lights[kLightBatchSize];

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID, uint group_index : SV_GroupIndex) {
    if (push.params_slot == 0u || push.lights_slot == 0u || push.grid_slot == 0u ||
        push.light_indices_slot == 0u || push.aabb_slot == 0u) {
        return;
    }

    ClusterCullParams p = g_cluster_params[push.params_slot][0];

    uint dim_x          = max(p.dims_count.x, 1u);
    uint dim_y          = max(p.dims_count.y, 1u);
    uint dim_z          = max(p.dims_count.z, 1u);
    uint total_clusters = dim_x * dim_y * dim_z;

    uint cluster_idx   = tid.x;
    bool valid_cluster = (cluster_idx < total_clusters);

    float3 aabb_min    = float3(0.0, 0.0, 0.0);
    float3 aabb_max    = float3(0.0, 0.0, 0.0);
    float3 aabb_center = float3(0.0, 0.0, 0.0);
    float  aabb_radius = 0.0;

    if (valid_cluster) {
        ClusterAabb aabb = g_cluster_aabbs[push.aabb_slot][cluster_idx];
        aabb_min         = aabb.min_pt.xyz;
        aabb_max         = aabb.max_pt.xyz;
        aabb_center      = 0.5 * (aabb_min + aabb_max);
        aabb_radius      = length(aabb_max - aabb_center);
    }

    uint base_offset = cluster_idx * kMaxLightsPerCluster;
    uint local_count = 0u;
    uint light_count = min(p.dims_count.w, kMaxClusteredLights);

    /* Uniform control flow across the entire workgroup for all group barriers. */
    for (uint batch_start = 0u; batch_start < light_count; batch_start += kLightBatchSize) {
        uint batch_count = min(kLightBatchSize, light_count - batch_start);

        if (group_index < batch_count) {
            gs_lights[group_index] =
                g_cluster_lights[push.lights_slot][batch_start + group_index];
        }
        GroupMemoryBarrierWithGroupSync();

        if (valid_cluster) {
            for (uint local_i = 0u; local_i < batch_count; ++local_i) {
                GpuLight light = gs_lights[local_i];
                if ((light.params.z & kLightFlagEnabled) == 0u || light.pos_range.w <= 0.0) {
                    continue;
                }

                float3 c       = light.pos_range.xyz;
                float  range   = light.pos_range.w;
                float3 closest = clamp(c, aabb_min, aabb_max);
                float3 diff    = c - closest;
                if (dot(diff, diff) > range * range) {
                    continue;
                }

                /* Conservative cone-vs-bounding-sphere second-stage reject for
                   spot lights with half-angle < 90 degrees (dir already in view space). */
                if (light.params.x == kLightTypeSpot && light.dir_cos_outer.w > 0.0) {
                    float3 dir_v = light.dir_cos_outer.xyz;
                    if (dot(dir_v, dir_v) > 1e-12) {
                        float3 v               = aabb_center - c;
                        float  v_len_sq        = dot(v, v);
                        float  v1_len          = dot(v, dir_v);
                        float  cos_outer       = clamp(light.dir_cos_outer.w, -1.0, 1.0);
                        float  sin_outer       = sqrt(max(1.0 - cos_outer * cos_outer, 0.0));
                        float  dist_closest_pt = cos_outer * sqrt(max(v_len_sq - v1_len * v1_len, 0.0)) -
                                                 v1_len * sin_outer;
                        bool   angle_cull      = dist_closest_pt > aabb_radius;
                        bool   front_cull      = v1_len > aabb_radius + range;
                        bool   back_cull       = v1_len < -aabb_radius;
                        if (angle_cull || front_cull || back_cull) {
                            continue;
                        }
                    }
                }

                if (local_count < kMaxLightsPerCluster) {
                    g_cluster_indices[push.light_indices_slot][base_offset + local_count] =
                        batch_start + local_i;
                    local_count += 1u;
                }
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (valid_cluster) {
        ClusterGridEntry entry;
        entry.offset = base_offset;
        entry.count  = local_count;
        g_cluster_grids[push.grid_slot][cluster_idx] = entry;
    }
}
