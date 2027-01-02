#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/clustered_lighting.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <span>
#include <utility>
#include <vector>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "gfx_3d_log.hpp"

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] glm::vec3 UnprojectToViewRay(const glm::mat4 &inv_proj, f32 nx, f32 ny) noexcept {
  /* Reverse-Z near plane lies at ndc_z = 1.0. */
  const glm::vec4 v = inv_proj * glm::vec4{nx, ny, 1.0f, 1.0f};
  const f32 w = (std::abs(v.w) > 1e-8f) ? v.w : 1.0f;
  return glm::vec3{v.x, v.y, v.z} / w;
}

[[nodiscard]] glm::vec3 IntersectRayWithDepthPlane(const glm::vec3 &ray, f32 depth) noexcept {
  return ray * (-depth / std::min(ray.z, -1e-6f));
}

} /* namespace */

GpuLight GpuLight::Point(const glm::vec3 &pos, f32 range, const glm::vec3 &color, f32 intensity,
                         f32 source_radius) noexcept {
  GpuLight light{};
  light.pos_range = glm::vec4{pos, std::max(range, 0.0f)};
  light.color_intensity = glm::vec4{color, std::max(intensity, 0.0f)};
  light.dir_cos_outer = glm::vec4{0.0f, -1.0f, 0.0f, 0.0f};
  light.params = glm::uvec4{kLightTypePoint, 0u, kLightFlagEnabled,
                            std::bit_cast<u32>(std::max(source_radius, 0.0f))};
  return light;
}

GpuLight GpuLight::Spot(const glm::vec3 &pos, const glm::vec3 &dir, f32 range,
                        const glm::vec3 &color, f32 intensity, f32 inner_angle, f32 outer_angle,
                        f32 source_radius) noexcept {
  const f32 dir_len = glm::length(dir);
  const glm::vec3 norm_dir = (dir_len > 1e-6f) ? (dir / dir_len) : glm::vec3{0.0f, -1.0f, 0.0f};

  const f32 clamped_outer = std::clamp(outer_angle, glm::radians(0.01f), glm::radians(179.9f));
  const f32 clamped_inner = std::clamp(inner_angle, 0.0f, clamped_outer);
  const f32 cos_outer = std::cos(clamped_outer);
  const f32 cos_inner = std::cos(clamped_inner);

  GpuLight light{};
  light.pos_range = glm::vec4{pos, std::max(range, 0.0f)};
  light.color_intensity = glm::vec4{color, std::max(intensity, 0.0f)};
  light.dir_cos_outer = glm::vec4{norm_dir, cos_outer};
  light.params = glm::uvec4{kLightTypeSpot, std::bit_cast<u32>(cos_inner), kLightFlagEnabled,
                            std::bit_cast<u32>(std::max(source_radius, 0.0f))};
  return light;
}

u32 ComputeClusterDepthSlice(f32 linear_depth, f32 z_near, f32 z_far, u32 dim_z) noexcept {
  if (dim_z == 0u) {
    return 0u;
  }
  const f32 z_near_safe = std::max(z_near, 1e-4f);
  const f32 z_far_safe = std::max(z_far, z_near_safe * 1.0001f);
  const f32 d = std::clamp(linear_depth, z_near_safe, z_far_safe);
  const f32 log_ratio = std::log(std::max(z_far_safe / z_near_safe, 1.0001f));
  const f32 slice_f =
      std::log(std::max(d / z_near_safe, 1.0f)) / log_ratio * static_cast<f32>(dim_z);
  const u32 slice = static_cast<u32>(std::max(std::floor(slice_f), 0.0f));
  return std::min(slice, dim_z - 1u);
}

std::pair<f32, f32> ComputeClusterSliceDepthRange(u32 slice, f32 z_near, f32 z_far,
                                                  u32 dim_z) noexcept {
  const f32 z_near_safe = std::max(z_near, 1e-4f);
  const f32 z_far_safe = std::max(z_far, z_near_safe * 1.0001f);
  if (dim_z == 0u) {
    return {z_near_safe, z_far_safe};
  }
  const u32 clamped_slice = std::min(slice, dim_z - 1u);
  const f32 ratio = z_far_safe / z_near_safe;
  const f32 d_near =
      z_near_safe * std::pow(ratio, static_cast<f32>(clamped_slice) / static_cast<f32>(dim_z));
  const f32 d_far =
      z_near_safe * std::pow(ratio, static_cast<f32>(clamped_slice + 1u) / static_cast<f32>(dim_z));
  return {d_near, d_far};
}

std::pair<glm::vec3, glm::vec3> ComputeClusterAabbViewSpace(u32 cx, u32 cy, u32 cz,
                                                            const glm::mat4 &inv_proj, f32 z_near,
                                                            f32 z_far, u32 dim_x, u32 dim_y,
                                                            u32 dim_z) noexcept {
  const u32 safe_dim_x = std::max(dim_x, 1u);
  const u32 safe_dim_y = std::max(dim_y, 1u);
  const u32 safe_dim_z = std::max(dim_z, 1u);
  const u32 clamped_x = std::min(cx, safe_dim_x - 1u);
  const u32 clamped_y = std::min(cy, safe_dim_y - 1u);
  const u32 clamped_z = std::min(cz, safe_dim_z - 1u);

  const auto [d_near, d_far] = ComputeClusterSliceDepthRange(clamped_z, z_near, z_far, safe_dim_z);

  /* Account for Vulkan negative-height viewport top-left Y-flip. */
  const f32 ndc_x0 = 2.0f * (static_cast<f32>(clamped_x) / static_cast<f32>(safe_dim_x)) - 1.0f;
  const f32 ndc_x1 =
      2.0f * (static_cast<f32>(clamped_x + 1u) / static_cast<f32>(safe_dim_x)) - 1.0f;
  const f32 ndc_y_top = 1.0f - 2.0f * (static_cast<f32>(clamped_y) / static_cast<f32>(safe_dim_y));
  const f32 ndc_y_bot =
      1.0f - 2.0f * (static_cast<f32>(clamped_y + 1u) / static_cast<f32>(safe_dim_y));

  const glm::vec3 r00 = UnprojectToViewRay(inv_proj, ndc_x0, ndc_y_bot);
  const glm::vec3 r10 = UnprojectToViewRay(inv_proj, ndc_x1, ndc_y_bot);
  const glm::vec3 r01 = UnprojectToViewRay(inv_proj, ndc_x0, ndc_y_top);
  const glm::vec3 r11 = UnprojectToViewRay(inv_proj, ndc_x1, ndc_y_top);

  const std::array<glm::vec3, 8> corners{
      IntersectRayWithDepthPlane(r00, d_near), IntersectRayWithDepthPlane(r10, d_near),
      IntersectRayWithDepthPlane(r01, d_near), IntersectRayWithDepthPlane(r11, d_near),
      IntersectRayWithDepthPlane(r00, d_far),  IntersectRayWithDepthPlane(r10, d_far),
      IntersectRayWithDepthPlane(r01, d_far),  IntersectRayWithDepthPlane(r11, d_far),
  };

  glm::vec3 aabb_min = corners[0];
  glm::vec3 aabb_max = corners[0];
  for (std::size_t i = 1u; i < corners.size(); ++i) {
    aabb_min = glm::min(aabb_min, corners[i]);
    aabb_max = glm::max(aabb_max, corners[i]);
  }
  return {aabb_min, aabb_max};
}

void ComputeClusterAabbsViewSpace(const glm::mat4 &inv_proj, f32 z_near, f32 z_far,
                                  std::span<ClusterAabb, kClusterCount> out_aabbs) noexcept {
  const f32 z_near_safe = std::max(z_near, 1e-4f);
  const f32 z_far_safe = std::max(z_far, z_near_safe * 1.0001f);
  const f32 ratio = z_far_safe / z_near_safe;

  /* Precompute the 25 logarithmic depth planes once (instead of 6,912 pow()). */
  std::array<f32, kClusterDimZ + 1u> depth_planes{};
  for (u32 iz = 0u; iz <= kClusterDimZ; ++iz) {
    depth_planes[iz] =
        z_near_safe * std::pow(ratio, static_cast<f32>(iz) / static_cast<f32>(kClusterDimZ));
  }

  /* Precompute the (16 + 1) x (9 + 1) = 170 shared frustum corner view rays
   * once (instead of 13,824 inv_proj unprojections). */
  constexpr u32 kCornersX = kClusterDimX + 1u;
  constexpr u32 kCornersY = kClusterDimY + 1u;
  std::array<glm::vec3, kCornersX * kCornersY> corner_rays{};
  for (u32 iy = 0u; iy < kCornersY; ++iy) {
    const f32 ndc_y = 1.0f - 2.0f * (static_cast<f32>(iy) / static_cast<f32>(kClusterDimY));
    for (u32 ix = 0u; ix < kCornersX; ++ix) {
      const f32 ndc_x = 2.0f * (static_cast<f32>(ix) / static_cast<f32>(kClusterDimX)) - 1.0f;
      corner_rays[iy * kCornersX + ix] = UnprojectToViewRay(inv_proj, ndc_x, ndc_y);
    }
  }

  constexpr u32 kSliceArea = kClusterDimX * kClusterDimY;
  for (u32 cz = 0u; cz < kClusterDimZ; ++cz) {
    const f32 d_near = depth_planes[cz];
    const f32 d_far = depth_planes[cz + 1u];
    const u32 z_base = cz * kSliceArea;

    for (u32 cy = 0u; cy < kClusterDimY; ++cy) {
      const u32 row_top = cy * kCornersX;
      const u32 row_bot = (cy + 1u) * kCornersX;
      const u32 y_base = z_base + cy * kClusterDimX;

      for (u32 cx = 0u; cx < kClusterDimX; ++cx) {
        const glm::vec3 &r00 = corner_rays[row_bot + cx];
        const glm::vec3 &r10 = corner_rays[row_bot + cx + 1u];
        const glm::vec3 &r01 = corner_rays[row_top + cx];
        const glm::vec3 &r11 = corner_rays[row_top + cx + 1u];

        const std::array<glm::vec3, 8> corners{
            IntersectRayWithDepthPlane(r00, d_near), IntersectRayWithDepthPlane(r10, d_near),
            IntersectRayWithDepthPlane(r01, d_near), IntersectRayWithDepthPlane(r11, d_near),
            IntersectRayWithDepthPlane(r00, d_far),  IntersectRayWithDepthPlane(r10, d_far),
            IntersectRayWithDepthPlane(r01, d_far),  IntersectRayWithDepthPlane(r11, d_far),
        };

        glm::vec3 aabb_min = corners[0];
        glm::vec3 aabb_max = corners[0];
        for (std::size_t i = 1u; i < corners.size(); ++i) {
          aabb_min = glm::min(aabb_min, corners[i]);
          aabb_max = glm::max(aabb_max, corners[i]);
        }

        ClusterAabb &dst = out_aabbs[y_base + cx];
        dst.min_pt = glm::vec4{aabb_min, 0.0f};
        dst.max_pt = glm::vec4{aabb_max, 0.0f};
      }
    }
  }
}

GpuLight TransformLightToViewSpace(const GpuLight &light, const glm::mat4 &view) noexcept {
  GpuLight out = light;
  const glm::vec3 pos_v =
      glm::vec3{view * glm::vec4{light.pos_range.x, light.pos_range.y, light.pos_range.z, 1.0f}};
  out.pos_range = glm::vec4{pos_v, light.pos_range.w};

  if (light.params.x == kLightTypeSpot) {
    const glm::vec3 dir_raw =
        glm::mat3{view} *
        glm::vec3{light.dir_cos_outer.x, light.dir_cos_outer.y, light.dir_cos_outer.z};
    const f32 dir_len = glm::length(dir_raw);
    const glm::vec3 dir_v = (dir_len > 1e-6f) ? (dir_raw / dir_len) : glm::vec3{0.0f, 0.0f, 0.0f};
    out.dir_cos_outer = glm::vec4{dir_v, light.dir_cos_outer.w};
  }
  return out;
}

bool TestLightAgainstClusterAabb(const GpuLight &light, const glm::mat4 &view,
                                 const glm::vec3 &aabb_min, const glm::vec3 &aabb_max) noexcept {
  if ((light.params.z & kLightFlagEnabled) == 0u || light.pos_range.w <= 0.0f) {
    return false;
  }

  const GpuLight view_light = TransformLightToViewSpace(light, view);
  const glm::vec3 c{view_light.pos_range.x, view_light.pos_range.y, view_light.pos_range.z};
  const f32 range = view_light.pos_range.w;
  const glm::vec3 closest = glm::clamp(c, aabb_min, aabb_max);
  const glm::vec3 diff = c - closest;
  if (glm::dot(diff, diff) > range * range) {
    return false;
  }

  if (view_light.params.x == kLightTypeSpot && view_light.dir_cos_outer.w > 0.0f) {
    const glm::vec3 dir_v{view_light.dir_cos_outer.x, view_light.dir_cos_outer.y,
                          view_light.dir_cos_outer.z};
    if (glm::dot(dir_v, dir_v) > 1e-12f) {
      const glm::vec3 aabb_center = 0.5f * (aabb_min + aabb_max);
      const f32 aabb_radius = glm::length(aabb_max - aabb_center);
      const glm::vec3 v = aabb_center - c;
      const f32 v_len_sq = glm::dot(v, v);
      const f32 v1_len = glm::dot(v, dir_v);
      const f32 cos_outer = std::clamp(view_light.dir_cos_outer.w, -1.0f, 1.0f);
      const f32 sin_outer = std::sqrt(std::max(1.0f - cos_outer * cos_outer, 0.0f));
      const f32 dist_closest_pt =
          cos_outer * std::sqrt(std::max(v_len_sq - v1_len * v1_len, 0.0f)) - v1_len * sin_outer;
      const bool angle_cull = dist_closest_pt > aabb_radius;
      const bool front_cull = v1_len > aabb_radius + range;
      const bool back_cull = v1_len < -aabb_radius;
      if (angle_cull || front_cull || back_cull) {
        return false;
      }
    }
  }

  return true;
}

ClusteredLightingPass::ClusteredLightingPass(ClusteredLightingPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      shader_(std::exchange(other.shader_, rhi::ShaderHandle{})),
      default_pipeline_(std::exchange(other.default_pipeline_, rhi::PipelineHandle{})),
      custom_pipeline_(std::exchange(other.custom_pipeline_, rhi::PipelineHandle{})),
      params_bufs_(std::exchange(other.params_bufs_, {})),
      lights_bufs_(std::exchange(other.lights_bufs_, {})),
      view_lights_bufs_(std::exchange(other.view_lights_bufs_, {})),
      cluster_aabb_bufs_(std::exchange(other.cluster_aabb_bufs_, {})),
      grid_buf_(std::exchange(other.grid_buf_, rhi::BufferHandle{})),
      indices_buf_(std::exchange(other.indices_buf_, rhi::BufferHandle{})),
      params_slots_(std::exchange(other.params_slots_, {})),
      lights_slots_(std::exchange(other.lights_slots_, {})),
      view_lights_slots_(std::exchange(other.view_lights_slots_, {})),
      cluster_aabb_slots_(std::exchange(other.cluster_aabb_slots_, {})),
      aabb_slot_generations_(std::exchange(other.aabb_slot_generations_, {})),
      slot_fences_(std::exchange(other.slot_fences_, {})),
      frame_cursor_(std::exchange(other.frame_cursor_, 0u)),
      grid_slot_(std::exchange(other.grid_slot_, 0u)),
      indices_slot_(std::exchange(other.indices_slot_, 0u)),
      light_count_(std::exchange(other.light_count_, 0u)),
      cached_proj_(std::exchange(other.cached_proj_, glm::mat4{0.0f})),
      cached_inv_proj_(std::exchange(other.cached_inv_proj_, glm::mat4{1.0f})),
      cached_z_near_(std::exchange(other.cached_z_near_, 0.0f)),
      cached_z_far_(std::exchange(other.cached_z_far_, 0.0f)),
      cached_viewport_w_(std::exchange(other.cached_viewport_w_, 0u)),
      cached_viewport_h_(std::exchange(other.cached_viewport_h_, 0u)),
      aabb_cache_valid_(std::exchange(other.aabb_cache_valid_, false)),
      aabb_generation_(std::exchange(other.aabb_generation_, 0u)),
      aabb_rebuild_count_(std::exchange(other.aabb_rebuild_count_, 0u)),
      cached_aabbs_(std::move(other.cached_aabbs_)), graph_lights_(std::move(other.graph_lights_)) {
}

ClusteredLightingPass &ClusteredLightingPass::operator=(ClusteredLightingPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    shader_ = std::exchange(other.shader_, rhi::ShaderHandle{});
    default_pipeline_ = std::exchange(other.default_pipeline_, rhi::PipelineHandle{});
    custom_pipeline_ = std::exchange(other.custom_pipeline_, rhi::PipelineHandle{});
    params_bufs_ = std::exchange(other.params_bufs_, {});
    lights_bufs_ = std::exchange(other.lights_bufs_, {});
    view_lights_bufs_ = std::exchange(other.view_lights_bufs_, {});
    cluster_aabb_bufs_ = std::exchange(other.cluster_aabb_bufs_, {});
    grid_buf_ = std::exchange(other.grid_buf_, rhi::BufferHandle{});
    indices_buf_ = std::exchange(other.indices_buf_, rhi::BufferHandle{});
    params_slots_ = std::exchange(other.params_slots_, {});
    lights_slots_ = std::exchange(other.lights_slots_, {});
    view_lights_slots_ = std::exchange(other.view_lights_slots_, {});
    cluster_aabb_slots_ = std::exchange(other.cluster_aabb_slots_, {});
    aabb_slot_generations_ = std::exchange(other.aabb_slot_generations_, {});
    slot_fences_ = std::exchange(other.slot_fences_, {});
    frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
    grid_slot_ = std::exchange(other.grid_slot_, 0u);
    indices_slot_ = std::exchange(other.indices_slot_, 0u);
    light_count_ = std::exchange(other.light_count_, 0u);
    cached_proj_ = std::exchange(other.cached_proj_, glm::mat4{0.0f});
    cached_inv_proj_ = std::exchange(other.cached_inv_proj_, glm::mat4{1.0f});
    cached_z_near_ = std::exchange(other.cached_z_near_, 0.0f);
    cached_z_far_ = std::exchange(other.cached_z_far_, 0.0f);
    cached_viewport_w_ = std::exchange(other.cached_viewport_w_, 0u);
    cached_viewport_h_ = std::exchange(other.cached_viewport_h_, 0u);
    aabb_cache_valid_ = std::exchange(other.aabb_cache_valid_, false);
    aabb_generation_ = std::exchange(other.aabb_generation_, 0u);
    aabb_rebuild_count_ = std::exchange(other.aabb_rebuild_count_, 0u);
    cached_aabbs_ = std::move(other.cached_aabbs_);
    graph_lights_ = std::move(other.graph_lights_);
  }
  return *this;
}

ClusteredLightingPass::~ClusteredLightingPass() noexcept { Destroy(); }

Result<ClusteredLightingPass> ClusteredLightingPass::Create(rhi::RhiDevice &device,
                                                            const Assets &assets,
                                                            const ClusteredLightingDesc &desc) {
  const std::string_view shader_path = desc.shader_path;
  if (shader_path.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "ClusteredLightingPass::Create: shader_path must not be empty",
    });
  }

  auto shader_res = gfx::LoadShaderModule(device, &assets, shader_path, rhi::ShaderStage::Compute,
                                          sizeof(ClusterCullPush));
  if (!shader_res) {
    return std::unexpected(shader_res.error());
  }

  ClusteredLightingPass pass;
  pass.device_ = &device;
  pass.shader_ = *shader_res;

  rhi::ComputePipelineDesc pipe_desc{};
  pipe_desc.shader = pass.shader_;
  pipe_desc.entry = "computeMain";

  auto pipe_res = device.CreateComputePipeline(pipe_desc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  pass.default_pipeline_ = *pipe_res;

  rhi::BufferDesc params_desc{};
  params_desc.size = sizeof(ClusterCullParams);
  params_desc.usage = rhi::BufferUsage::Storage;
  params_desc.memory = rhi::MemoryAccess::Upload;
  params_desc.debug_name = "ClusterCullParams";

  rhi::BufferDesc lights_desc{};
  lights_desc.size = static_cast<u64>(kMaxClusteredLights) * sizeof(GpuLight);
  lights_desc.usage = rhi::BufferUsage::Storage;
  lights_desc.memory = rhi::MemoryAccess::Upload;
  lights_desc.debug_name = "ClusterLights";

  rhi::BufferDesc view_lights_desc{};
  view_lights_desc.size = static_cast<u64>(kMaxClusteredLights) * sizeof(GpuLight);
  view_lights_desc.usage = rhi::BufferUsage::Storage;
  view_lights_desc.memory = rhi::MemoryAccess::Upload;
  view_lights_desc.debug_name = "ClusterViewLights";

  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto params_res = device.CreateBuffer(params_desc);
    if (!params_res) {
      return std::unexpected(params_res.error());
    }
    pass.params_bufs_[i] = *params_res;

    auto lights_res = device.CreateBuffer(lights_desc);
    if (!lights_res) {
      return std::unexpected(lights_res.error());
    }
    pass.lights_bufs_[i] = *lights_res;

    auto view_lights_res = device.CreateBuffer(view_lights_desc);
    if (!view_lights_res) {
      return std::unexpected(view_lights_res.error());
    }
    pass.view_lights_bufs_[i] = *view_lights_res;

    auto params_slot =
        device.GetBindlessIndex(pass.params_bufs_[i], rhi::DescriptorTable::StorageBuffer);
    if (!params_slot) {
      return std::unexpected(params_slot.error());
    }
    pass.params_slots_[i] = *params_slot;

    auto lights_slot =
        device.GetBindlessIndex(pass.lights_bufs_[i], rhi::DescriptorTable::StorageBuffer);
    if (!lights_slot) {
      return std::unexpected(lights_slot.error());
    }
    pass.lights_slots_[i] = *lights_slot;

    auto view_lights_slot =
        device.GetBindlessIndex(pass.view_lights_bufs_[i], rhi::DescriptorTable::StorageBuffer);
    if (!view_lights_slot) {
      return std::unexpected(view_lights_slot.error());
    }
    pass.view_lights_slots_[i] = *view_lights_slot;
  }

  rhi::BufferDesc aabb_desc{};
  aabb_desc.size = static_cast<u64>(kClusterCount) * sizeof(ClusterAabb);
  aabb_desc.usage = rhi::BufferUsage::Storage;
  aabb_desc.memory = rhi::MemoryAccess::Upload;
  aabb_desc.debug_name = "ClusterAabbs";

  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto aabb_res = device.CreateBuffer(aabb_desc);
    if (!aabb_res) {
      return std::unexpected(aabb_res.error());
    }
    pass.cluster_aabb_bufs_[i] = *aabb_res;

    auto aabb_slot =
        device.GetBindlessIndex(pass.cluster_aabb_bufs_[i], rhi::DescriptorTable::StorageBuffer);
    if (!aabb_slot) {
      return std::unexpected(aabb_slot.error());
    }
    pass.cluster_aabb_slots_[i] = *aabb_slot;
    pass.aabb_slot_generations_[i] = 0u;
  }

  rhi::BufferDesc grid_desc{};
  grid_desc.size = static_cast<u64>(kClusterCount) * sizeof(ClusterGridEntry);
  grid_desc.usage = rhi::BufferUsage::Storage;
  grid_desc.memory = rhi::MemoryAccess::Device;
  grid_desc.debug_name = "ClusterGrid";

  auto grid_res = device.CreateBuffer(grid_desc);
  if (!grid_res) {
    return std::unexpected(grid_res.error());
  }
  pass.grid_buf_ = *grid_res;

  rhi::BufferDesc indices_desc{};
  indices_desc.size =
      static_cast<u64>(kClusterCount) * static_cast<u64>(kMaxLightsPerCluster) * sizeof(u32);
  indices_desc.usage = rhi::BufferUsage::Storage;
  indices_desc.memory = rhi::MemoryAccess::Device;
  indices_desc.debug_name = "ClusterLightIndices";

  auto indices_res = device.CreateBuffer(indices_desc);
  if (!indices_res) {
    return std::unexpected(indices_res.error());
  }
  pass.indices_buf_ = *indices_res;

  auto grid_slot = device.GetBindlessIndex(pass.grid_buf_, rhi::DescriptorTable::StorageBuffer);
  if (!grid_slot) {
    return std::unexpected(grid_slot.error());
  }
  auto indices_slot =
      device.GetBindlessIndex(pass.indices_buf_, rhi::DescriptorTable::StorageBuffer);
  if (!indices_slot) {
    return std::unexpected(indices_slot.error());
  }

  pass.cached_aabbs_.resize(kClusterCount);
  pass.frame_cursor_ = 0u;
  pass.grid_slot_ = *grid_slot;
  pass.indices_slot_ = *indices_slot;
  pass.light_count_ = 0u;
  pass.aabb_cache_valid_ = false;
  pass.aabb_rebuild_count_ = 0u;
  return pass;
}

void ClusteredLightingPass::SetCustomPipeline(rhi::PipelineHandle custom_pipeline) noexcept {
  custom_pipeline_ = custom_pipeline;
}

VoidResult ClusteredLightingPass::RecordSlot(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                             std::span<const GpuLight> lights,
                                             const glm::mat4 &view, const glm::mat4 &proj,
                                             f32 z_near, f32 z_far, u32 viewport_w, u32 viewport_h,
                                             bool record_timestamp) {
  if (slot_fences_[frame_cursor_].value > 0u) {
    auto wait_res = device.Wait(slot_fences_[frame_cursor_]);
    if (!wait_res) {
      return std::unexpected(wait_res.error());
    }
    slot_fences_[frame_cursor_] = {};
  }
  const rhi::BufferHandle active_params_buf = params_bufs_[frame_cursor_];
  const rhi::BufferHandle active_lights_buf = lights_bufs_[frame_cursor_];
  const rhi::BufferHandle active_view_lights_buf = view_lights_bufs_[frame_cursor_];
  const rhi::BufferHandle active_aabb_buf = cluster_aabb_bufs_[frame_cursor_];
  const u32 active_params_slot = params_slots_[frame_cursor_];
  const u32 active_view_lights_slot = view_lights_slots_[frame_cursor_];
  const u32 active_aabb_slot = cluster_aabb_slots_[frame_cursor_];

  const f32 z_near_safe = std::max(z_near, 1e-4f);
  const f32 z_far_safe = std::max(z_far, z_near_safe * 1.0001f);
  const u32 safe_vp_w = std::max(viewport_w, 1u);
  const u32 safe_vp_h = std::max(viewport_h, 1u);

  /* Rebuild cached view-space cluster AABBs only when projection, depth range,
   * or viewport resolution actually changes. */
  const bool aabb_dirty = !aabb_cache_valid_ || (proj != cached_proj_) ||
                          (z_near_safe != cached_z_near_) || (z_far_safe != cached_z_far_) ||
                          (safe_vp_w != cached_viewport_w_) || (safe_vp_h != cached_viewport_h_);

  if (aabb_dirty) {
    const glm::mat4 inv_proj = glm::inverse(proj);
    if (cached_aabbs_.size() != kClusterCount) {
      cached_aabbs_.resize(kClusterCount);
    }
    ComputeClusterAabbsViewSpace(
        inv_proj, z_near_safe, z_far_safe,
        std::span<ClusterAabb, kClusterCount>{cached_aabbs_.data(), kClusterCount});

    cached_proj_ = proj;
    cached_inv_proj_ = inv_proj;
    cached_z_near_ = z_near_safe;
    cached_z_far_ = z_far_safe;
    cached_viewport_w_ = safe_vp_w;
    cached_viewport_h_ = safe_vp_h;
    aabb_cache_valid_ = true;
    ++aabb_generation_;
    ++aabb_rebuild_count_;
  }

  /* Upload updated cluster AABBs only into this frame's ring-buffered slot to
   * eliminate CPU/GPU write hazards and cross-frame fence stalls. */
  bool uploaded_aabb = false;
  if (aabb_slot_generations_[frame_cursor_] != aabb_generation_) {
    const u64 aabb_bytes = static_cast<u64>(kClusterCount) * sizeof(ClusterAabb);
    if (auto wait = device.WaitForBufferReuse(active_aabb_buf); !wait) {
      return std::unexpected(wait.error());
    }
    auto aabb_map = device.MapBuffer(active_aabb_buf);
    if (!aabb_map) {
      return std::unexpected(aabb_map.error());
    }
    if (aabb_map->size() < aabb_bytes) {
      return std::unexpected(Error{
          ErrorCategory::DeviceFailure,
          "ClusteredLightingPass: mapped AABB buffer smaller than "
          "payload",
      });
    }
    std::memcpy(aabb_map->data(), cached_aabbs_.data(), static_cast<std::size_t>(aabb_bytes));
    if (auto flush_res = device.FlushMappedBuffer(active_aabb_buf, 0u, aabb_bytes); !flush_res) {
      return std::unexpected(flush_res.error());
    }
    aabb_slot_generations_[frame_cursor_] = aabb_generation_;
    uploaded_aabb = true;
  }

  if (lights.size() > kMaxClusteredLights)
    MOSAIC_LOG_EVERY_SEC(logcat::LogRender3D, ::mosaic::logging::Priority::Warning, 10u,
                         "{} lights submitted; only the first {} are drawn", lights.size(),
                         kMaxClusteredLights);
  const u32 max_in = static_cast<u32>(
      std::min<std::size_t>(lights.size(), static_cast<std::size_t>(kMaxClusteredLights)));
  u32 light_count = 0u;
  if (max_in > 0u) {
    const u64 cap_bytes = static_cast<u64>(max_in) * sizeof(GpuLight);
    MOSAIC_TRY(device.WaitForBufferReuse(active_lights_buf));
    auto lights_map = device.MapBuffer(active_lights_buf);
    if (!lights_map || lights_map->size() < cap_bytes)
      return std::unexpected(
          Error{ErrorCategory::DeviceFailure, "ClusteredLightingPass: lights map"});
    MOSAIC_TRY(device.WaitForBufferReuse(active_view_lights_buf));
    auto view_map = device.MapBuffer(active_view_lights_buf);
    if (!view_map || view_map->size() < cap_bytes)
      return std::unexpected(
          Error{ErrorCategory::DeviceFailure, "ClusteredLightingPass: view lights map"});

    const f32 fx = std::abs(proj[0][0]);
    const f32 fy = std::abs(proj[1][1]);
    const bool sym =
        std::abs(proj[2][0]) < 1e-4f && std::abs(proj[2][1]) < 1e-4f && fx > 1e-4f && fy > 1e-4f;
    const f32 len_x = std::sqrt(fx * fx + 1.0f);
    const f32 len_y = std::sqrt(fy * fy + 1.0f);
    std::byte *world_dst = lights_map->data();
    std::byte *view_dst = view_map->data();

    for (u32 i = 0u; i < max_in; ++i) {
      const GpuLight &l = lights[i];
      if ((l.params.z & kLightFlagEnabled) == 0u || l.pos_range.w <= 0.0f)
        continue;
      const GpuLight vl = TransformLightToViewSpace(l, view);
      if (sym) {
        const f32 d = -vl.pos_range.z;
        const f32 r = vl.pos_range.w;
        if (d + r < z_near_safe || d - r > z_far_safe ||
            std::abs(vl.pos_range.x) * fx - d > r * len_x ||
            std::abs(vl.pos_range.y) * fy - d > r * len_y)
          continue;
      }
      const std::size_t off = static_cast<std::size_t>(light_count++) * sizeof(GpuLight);
      std::memcpy(world_dst + off, &l, sizeof(GpuLight));
      std::memcpy(view_dst + off, &vl, sizeof(GpuLight));
    }
    if (light_count > 0u) {
      const u64 upload_bytes = static_cast<u64>(light_count) * sizeof(GpuLight);
      MOSAIC_TRY(device.FlushMappedBuffer(active_lights_buf, 0u, upload_bytes));
      MOSAIC_TRY(device.FlushMappedBuffer(active_view_lights_buf, 0u, upload_bytes));
    }
  }

  ClusterCullParams params{};
  params.inv_proj = cached_inv_proj_;
  params.view = view;
  params.depth_viewport = glm::vec4{
      z_near_safe,
      z_far_safe,
      static_cast<f32>(safe_vp_w),
      static_cast<f32>(safe_vp_h),
  };
  params.dims_count = glm::uvec4{kClusterDimX, kClusterDimY, kClusterDimZ, light_count};

  if (auto wait = device.WaitForBufferReuse(active_params_buf); !wait)
    return std::unexpected(wait.error());
  auto params_map = device.MapBuffer(active_params_buf);
  if (!params_map) {
    return std::unexpected(params_map.error());
  }
  if (params_map->size() < sizeof(ClusterCullParams)) {
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "ClusteredLightingPass: mapped params buffer smaller than "
        "ClusterCullParams",
    });
  }
  std::memcpy(params_map->data(), &params, sizeof(ClusterCullParams));
  if (auto flush_res = device.FlushMappedBuffer(active_params_buf, 0u, sizeof(ClusterCullParams));
      !flush_res) {
    return std::unexpected(flush_res.error());
  }

  const gfx::ScopedGpuTimestamp timestamp_guard(enc, "ClusterCull", record_timestamp);

  if (auto use_res = enc.UseResource(active_params_buf); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(active_lights_buf); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(active_view_lights_buf); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(active_aabb_buf); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(grid_buf_); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(indices_buf_); !use_res) {
    return std::unexpected(use_res.error());
  }

  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  ClusterCullPush push{};
  push.params_slot = active_params_slot;
  push.lights_slot = active_view_lights_slot;
  push.grid_slot = grid_slot_;
  push.light_indices_slot = indices_slot_;
  push.aabb_slot = active_aabb_slot;

  if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
    return std::unexpected(pc_res.error());
  }

  /* Synchronize host writes (cluster AABBs, params, view-space lights) and
   * prior-frame fragment/compute reads on grid/indices before light culling. */
  std::array<rhi::BufferBarrier, 5> pre_barriers{};
  u32 pre_count = 0u;

  pre_barriers[pre_count++] = rhi::BufferBarrier{
      .buffer = grid_buf_,
      .before = {rhi::PipelineStage::FragmentShader | rhi::PipelineStage::Compute,
                 rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite},
      .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
      .offset = 0u,
      .size = rhi::WholeSize,
  };
  pre_barriers[pre_count++] = rhi::BufferBarrier{
      .buffer = indices_buf_,
      .before = {rhi::PipelineStage::FragmentShader | rhi::PipelineStage::Compute,
                 rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite},
      .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
      .offset = 0u,
      .size = rhi::WholeSize,
  };
  pre_barriers[pre_count++] = rhi::BufferBarrier{
      .buffer = active_params_buf,
      .before = {rhi::PipelineStage::Host, rhi::AccessFlags::HostWrite},
      .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderRead},
      .offset = 0u,
      .size = rhi::WholeSize,
  };
  if (uploaded_aabb) {
    pre_barriers[pre_count++] = rhi::BufferBarrier{
        .buffer = active_aabb_buf,
        .before = {rhi::PipelineStage::Host, rhi::AccessFlags::HostWrite},
        .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderRead},
        .offset = 0u,
        .size = rhi::WholeSize,
    };
  }
  if (light_count > 0u) {
    pre_barriers[pre_count++] = rhi::BufferBarrier{
        .buffer = active_view_lights_buf,
        .before = {rhi::PipelineStage::Host, rhi::AccessFlags::HostWrite},
        .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderRead},
        .offset = 0u,
        .size = rhi::WholeSize,
    };
  }

  rhi::Barriers before_dispatch{};
  before_dispatch.buffers = std::span<const rhi::BufferBarrier>(pre_barriers.data(), pre_count);
  if (auto sync = enc.Barrier(before_dispatch); !sync) {
    return std::unexpected(sync.error());
  }

  const u32 groups_x = (kClusterCount + kLightBatchSize - 1u) / kLightBatchSize;
  if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
    return std::unexpected(disp_res.error());
  }

  /* Synchronize light culling outputs and world-space light buffer for
   * downstream forward PBR shading. */
  std::array<rhi::BufferBarrier, 3> post_barriers{};
  u32 post_count = 0u;
  post_barriers[post_count++] = rhi::BufferBarrier{
      .buffer = grid_buf_,
      .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
      .after = {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
      .offset = 0u,
      .size = rhi::WholeSize,
  };
  post_barriers[post_count++] = rhi::BufferBarrier{
      .buffer = indices_buf_,
      .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
      .after = {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
      .offset = 0u,
      .size = rhi::WholeSize,
  };
  if (light_count > 0u) {
    post_barriers[post_count++] = rhi::BufferBarrier{
        .buffer = active_lights_buf,
        .before = {rhi::PipelineStage::Host, rhi::AccessFlags::HostWrite},
        .after = {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
        .offset = 0u,
        .size = rhi::WholeSize,
    };
  }

  rhi::Barriers barriers{};
  barriers.buffers = std::span<const rhi::BufferBarrier>(post_barriers.data(), post_count);
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }

  light_count_ = light_count;
  return {};
}

void ClusteredLightingPass::Release(rhi::RhiDevice &device) noexcept {
  gfx::DestroyHandle(device, indices_buf_);
  gfx::DestroyHandle(device, grid_buf_);
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    gfx::DestroyHandle(device, cluster_aabb_bufs_[i]);
    gfx::DestroyHandle(device, view_lights_bufs_[i]);
    gfx::DestroyHandle(device, lights_bufs_[i]);
    gfx::DestroyHandle(device, params_bufs_[i]);
    params_slots_[i] = 0u;
    lights_slots_[i] = 0u;
    view_lights_slots_[i] = 0u;
    cluster_aabb_slots_[i] = 0u;
    aabb_slot_generations_[i] = 0u;
    slot_fences_[i] = {};
  }
  gfx::DestroyHandle(device, default_pipeline_);
  gfx::DestroyHandle(device, shader_);
  custom_pipeline_ = rhi::PipelineHandle{};
  frame_cursor_ = 0u;
  grid_slot_ = 0u;
  indices_slot_ = 0u;
  light_count_ = 0u;
  cached_proj_ = glm::mat4{0.0f};
  cached_inv_proj_ = glm::mat4{1.0f};
  cached_z_near_ = 0.0f;
  cached_z_far_ = 0.0f;
  cached_viewport_w_ = 0u;
  cached_viewport_h_ = 0u;
  aabb_cache_valid_ = false;
  aabb_generation_ = 0u;
  aabb_rebuild_count_ = 0u;
  cached_aabbs_.clear();
  graph_lights_.clear();
  device_ = nullptr;
}

void ClusteredLightingPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

gfx::GraphHandle ClusteredLightingPass::AddToGraph(gfx::FrameBuilder &frame,
                                                   const ClusteredLightingInput &input) {
  if (frame.IsSkipped() || !IsValid()) {
    return {};
  }
  /* Claim the ring slot now so LightsBufferSlot() names this frame's buffer while the
   * caller fills FrameUniforms; the deferred pass records into the same slot. */
  frame_cursor_ = (frame_cursor_ + 1u) % kFramesInFlight;
  graph_lights_.assign(input.lights.begin(), input.lights.end());
  const u64 grid_bytes = static_cast<u64>(kClusterCount) * sizeof(ClusterGridEntry);
  const gfx::GraphHandle grid_res =
      frame.ImportBuffer("ClusterLightGrid", grid_buf_, grid_bytes, false, false);
  frame.AddPass("ClusteredLighting", rhi::QueueType::Graphics)
      .WriteBuffer(grid_res, rhi::PipelineStage::Compute)
      .Execute([this, view = input.view, proj = input.proj, z_near = input.near_z,
                z_far = input.far_z](gfx::RenderPassCtx &ctx) -> VoidResult {
        return RecordSlot(ctx.device, ctx.encoder, graph_lights_, view, proj, z_near, z_far,
                          ctx.width, ctx.height, ctx.gpu_profiler_enabled);
      });
  frame.OnSubmitted(
      [this, slot = frame_cursor_](rhi::TimelinePoint point) { slot_fences_[slot] = point; });
  return grid_res;
}

} /* namespace mosaic::gfx_3d */
