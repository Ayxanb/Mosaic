#include <mosaic/gfx_3d/gpu_scene.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>
#include <utility>

#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/staging_uploader.hpp>

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] glm::vec3 SafeNormalize(const glm::vec3 &v, const glm::vec3 &fallback) noexcept {
  const f32 len_sq = glm::dot(v, v);
  if (len_sq <= 1e-12f) {
    return fallback;
  }
  return v / std::sqrt(len_sq);
}

void ComputeMeshBounds(std::span<const assets::MeshVertex> vertices, glm::vec3 &out_min,
                       glm::vec3 &out_max) noexcept {
  out_min = glm::vec3{F32_MAX, F32_MAX, F32_MAX};
  out_max = glm::vec3{F32_MIN, F32_MIN, F32_MIN};
  for (const assets::MeshVertex &v : vertices) {
    const glm::vec3 pos{v.px, v.py, v.pz};
    out_min = glm::min(out_min, pos);
    out_max = glm::max(out_max, pos);
  }
}

/* Copies a device-local mega buffer into its larger replacement. Uploads earlier in enc may have
 * written the source, and later ones write the destination. */
[[nodiscard]] VoidResult CopyGrownBuffer(rhi::CommandEncoder &enc, rhi::BufferHandle from,
                                         rhi::BufferHandle to, u64 bytes, rhi::AccessFlags read) {
  MOSAIC_TRY(enc.Barrier(rhi::BufferBarrier{
      .buffer = from,
      .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferRead},
      .size = bytes,
  }));
  MOSAIC_TRY(enc.CopyBuffer(from, to, {.size = bytes}));
  return enc.Barrier(rhi::BufferBarrier{
      .buffer = to,
      .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .after = {rhi::PipelineStage::Transfer | rhi::PipelineStage::VertexInput |
                    rhi::PipelineStage::Compute | rhi::PipelineStage::AllGraphics,
                rhi::AccessFlags::TransferWrite | read | rhi::AccessFlags::ShaderRead},
      .size = bytes,
  });
}

} /* namespace */

CascadeShadowData ComputeCascadeMatrices(const glm::mat4 &camera_view, f32 fovy_rad, f32 aspect,
                                         f32 near_z, f32 far_z, const glm::vec3 &light_dir,
                                         u32 shadow_map_res, f32 lambda) {
  CascadeShadowData out{};

  const f32 safe_near = std::max(near_z, 1e-4f);
  const f32 safe_far = std::max(far_z, safe_near + 1e-3f);
  const f32 safe_aspect = std::max(aspect, 1e-4f);
  const f32 safe_fovy = std::clamp(fovy_rad, 1e-3f, glm::pi<f32>() - 1e-3f);
  const f32 safe_lambda = std::clamp(lambda, 0.0f, 1.0f);
  out.camera_pos = glm::vec3(glm::inverse(camera_view)[3]);
  out.fovy_rad = safe_fovy;
  const u32 safe_res = std::max(shadow_map_res, 1u);

  const glm::vec3 dir = SafeNormalize(light_dir, glm::vec3{0.0f, -1.0f, 0.0f});
  const glm::vec3 up = (std::abs(glm::dot(dir, glm::vec3{0.0f, 1.0f, 0.0f})) > 0.99f)
                           ? glm::vec3{0.0f, 0.0f, 1.0f}
                           : glm::vec3{0.0f, 1.0f, 0.0f};

  /* Rotation-only light view basis used for texel-grid snapping. */
  const glm::mat4 light_rot = glm::lookAt(glm::vec3{0.0f}, dir, up);
  const glm::mat4 inv_light_rot = glm::inverse(light_rot);

  const f32 ratio = safe_far / safe_near;
  const f32 range = safe_far - safe_near;

  constexpr u32 kCascadeCount = 4u;
  const glm::mat4 inv_view = glm::inverse(camera_view);
  const f32 tan_half_y = std::tan(safe_fovy * 0.5f);
  const f32 tan_half_x = tan_half_y * safe_aspect;

  f32 prev_split = safe_near;
  for (u32 i = 0u; i < kCascadeCount; ++i) {
    const f32 p = static_cast<f32>(i + 1u) / static_cast<f32>(kCascadeCount);
    const f32 log_split = safe_near * std::pow(ratio, p);
    const f32 uniform_split = safe_near + range * p;
    const f32 split_depth = safe_lambda * log_split + (1.0f - safe_lambda) * uniform_split;
    out.split_depths[i] = split_depth;

    /* Analytical view-space bounding sphere is strictly invariant under camera
     * rotation and translation, eliminating texel-grid swimming. */
    const f32 mid_z = 0.5f * (prev_split + split_depth);
    const f32 half_len = 0.5f * (split_depth - prev_split);
    const f32 far_h = split_depth * tan_half_y;
    const f32 far_w = split_depth * tan_half_x;
    const f32 raw_radius = std::sqrt(far_w * far_w + far_h * far_h + half_len * half_len);
    const f32 radius = std::max(std::ceil(raw_radius * 16.0f) / 16.0f, 0.25f);
    const glm::vec3 center = glm::vec3(inv_view * glm::vec4(0.0f, 0.0f, -mid_z, 1.0f));

    /* Snap cascade center in light space to texel increments to prevent
     * shadow swimming during camera translation. */
    const f32 texel_size = (2.0f * radius) / static_cast<f32>(safe_res);
    out.texel_sizes[i] = texel_size;
    glm::vec3 center_ls = glm::vec3(light_rot * glm::vec4(center, 1.0f));
    center_ls.x = std::floor(center_ls.x / texel_size) * texel_size;
    center_ls.y = std::floor(center_ls.y / texel_size) * texel_size;
    const glm::vec3 snapped_center = glm::vec3(inv_light_rot * glm::vec4(center_ls, 1.0f));

    const f32 z_pullback = std::max(radius * 4.0f, 50.0f);
    const glm::vec3 light_eye = snapped_center - dir * (radius + z_pullback);
    const glm::mat4 light_view = glm::lookAt(light_eye, snapped_center, up);
    const glm::mat4 light_proj =
        ReverseZOrtho(-radius, radius, -radius, radius, 0.0f, 2.0f * radius + z_pullback);

    out.light_vp[i] = light_proj * light_view;
    prev_split = split_depth;
  }

  return out;
}

GpuScene::GpuScene(GpuScene &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), mega_vb_(std::exchange(other.mega_vb_, {})),
      mega_ib_(std::exchange(other.mega_ib_, {})),
      mega_memory_(std::exchange(other.mega_memory_, rhi::MemoryAccess::Upload)),
      mega_vertex_capacity_(std::exchange(other.mega_vertex_capacity_, 0u)),
      mega_index_capacity_(std::exchange(other.mega_index_capacity_, 0u)),
      mega_vertex_used_(std::exchange(other.mega_vertex_used_, 0u)),
      mega_index_used_(std::exchange(other.mega_index_used_, 0u)),
      free_vertex_ranges_(std::move(other.free_vertex_ranges_)),
      free_index_ranges_(std::move(other.free_index_ranges_)),
      pending_vertex_frees_(std::move(other.pending_vertex_frees_)),
      pending_index_frees_(std::move(other.pending_index_frees_)),
      meshes_(std::move(other.meshes_)), mesh_levels_(std::move(other.mesh_levels_)),
      mesh_alive_(std::move(other.mesh_alive_)), mesh_versions_(std::move(other.mesh_versions_)),
      free_mesh_slots_(std::move(other.free_mesh_slots_)), materials_(std::move(other.materials_)),
      material_alive_(std::move(other.material_alive_)),
      material_versions_(std::move(other.material_versions_)),
      free_material_slots_(std::move(other.free_material_slots_)), queue_(std::move(other.queue_)),
      instanced_batches_(std::move(other.instanced_batches_)) {
  other.free_vertex_ranges_.clear();
  other.free_index_ranges_.clear();
  other.pending_vertex_frees_.clear();
  other.pending_index_frees_.clear();
  other.meshes_.clear();
  other.mesh_levels_.clear();
  other.mesh_alive_.clear();
  other.mesh_versions_.clear();
  other.free_mesh_slots_.clear();
  other.materials_.clear();
  other.material_alive_.clear();
  other.material_versions_.clear();
  other.free_material_slots_.clear();
  other.queue_.clear();
  other.instanced_batches_.clear();
}

GpuScene &GpuScene::operator=(GpuScene &&other) noexcept {
  if (this != &other) {
    DestroyAll();
    device_ = std::exchange(other.device_, nullptr);
    mega_vb_ = std::exchange(other.mega_vb_, {});
    mega_ib_ = std::exchange(other.mega_ib_, {});
    mega_memory_ = std::exchange(other.mega_memory_, rhi::MemoryAccess::Upload);
    mega_vertex_capacity_ = std::exchange(other.mega_vertex_capacity_, 0u);
    mega_index_capacity_ = std::exchange(other.mega_index_capacity_, 0u);
    mega_vertex_used_ = std::exchange(other.mega_vertex_used_, 0u);
    mega_index_used_ = std::exchange(other.mega_index_used_, 0u);
    free_vertex_ranges_ = std::move(other.free_vertex_ranges_);
    free_index_ranges_ = std::move(other.free_index_ranges_);
    pending_vertex_frees_ = std::move(other.pending_vertex_frees_);
    pending_index_frees_ = std::move(other.pending_index_frees_);
    meshes_ = std::move(other.meshes_);
    mesh_levels_ = std::move(other.mesh_levels_);
    mesh_alive_ = std::move(other.mesh_alive_);
    mesh_versions_ = std::move(other.mesh_versions_);
    free_mesh_slots_ = std::move(other.free_mesh_slots_);
    materials_ = std::move(other.materials_);
    material_alive_ = std::move(other.material_alive_);
    material_versions_ = std::move(other.material_versions_);
    free_material_slots_ = std::move(other.free_material_slots_);
    queue_ = std::move(other.queue_);
    instanced_batches_ = std::move(other.instanced_batches_);
    other.free_vertex_ranges_.clear();
    other.free_index_ranges_.clear();
    other.pending_vertex_frees_.clear();
    other.pending_index_frees_.clear();
    other.meshes_.clear();
    other.mesh_levels_.clear();
    other.mesh_alive_.clear();
    other.mesh_versions_.clear();
    other.free_mesh_slots_.clear();
    other.materials_.clear();
    other.material_alive_.clear();
    other.material_versions_.clear();
    other.free_material_slots_.clear();
    other.queue_.clear();
    other.instanced_batches_.clear();
  }
  return *this;
}

GpuScene::~GpuScene() noexcept { DestroyAll(); }

bool GpuScene::TryAllocRange(std::vector<FreeRange> &ranges, u32 count, u32 &out_offset) noexcept {
  for (size_t i = 0u; i < ranges.size(); ++i) {
    if (ranges[i].count >= count) {
      out_offset = ranges[i].offset;
      if (ranges[i].count == count) {
        ranges.erase(ranges.begin() + static_cast<ptrdiff_t>(i));
      } else {
        ranges[i].offset += count;
        ranges[i].count -= count;
      }
      return true;
    }
  }
  return false;
}

void GpuScene::FreeRangeBlock(std::vector<FreeRange> &ranges, u32 offset, u32 count) {
  if (count == 0u) {
    return;
  }
  auto it = std::lower_bound(ranges.begin(), ranges.end(), offset,
                             [](const FreeRange &r, u32 off) { return r.offset < off; });
  it = ranges.insert(it, FreeRange{.offset = offset, .count = count});
  if (it + 1 != ranges.end() && it->offset + it->count == (it + 1)->offset) {
    it->count += (it + 1)->count;
    ranges.erase(it + 1);
  }
  if (it != ranges.begin() && (it - 1)->offset + (it - 1)->count == it->offset) {
    (it - 1)->count += it->count;
    ranges.erase(it);
  }
}

VoidResult GpuScene::EnableMegaBuffer(rhi::RhiDevice &device, const MegaBufferConfig &cfg) {
  if (HasMegaBuffer()) {
    return {};
  }
  if (cfg.initial_vertex_capacity == 0u || cfg.initial_index_capacity == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::EnableMegaBuffer: initial capacities must be non-zero",
    });
  }

  const rhi::BufferDesc vb_desc{
      .size = static_cast<u64>(cfg.initial_vertex_capacity) * sizeof(assets::MeshVertex),
      .usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
               rhi::BufferUsage::TransferSource | rhi::BufferUsage::TransferDestination,
      .memory = cfg.memory,
      .debug_name = "MegaVertexBuffer",
  };
  auto vb_res = device.CreateBoundBuffer(vb_desc, rhi::DescriptorTable::StorageBuffer);
  if (!vb_res) {
    return std::unexpected(vb_res.error());
  }

  const rhi::BufferDesc ib_desc{
      .size = static_cast<u64>(cfg.initial_index_capacity) * sizeof(u32),
      .usage = rhi::BufferUsage::Index | rhi::BufferUsage::Storage |
               rhi::BufferUsage::TransferSource | rhi::BufferUsage::TransferDestination,
      .memory = cfg.memory,
      .debug_name = "MegaIndexBuffer",
  };
  auto ib_res = device.CreateBoundBuffer(ib_desc, rhi::DescriptorTable::StorageBuffer);
  if (!ib_res) {
    (void)device.Destroy(vb_res->handle);
    return std::unexpected(ib_res.error());
  }

  mega_vb_ = *vb_res;
  mega_ib_ = *ib_res;
  mega_memory_ = cfg.memory;
  mega_vertex_capacity_ = cfg.initial_vertex_capacity;
  mega_index_capacity_ = cfg.initial_index_capacity;
  mega_vertex_used_ = 0u;
  mega_index_used_ = 0u;
  free_vertex_ranges_ = {FreeRange{.offset = 0u, .count = cfg.initial_vertex_capacity}};
  free_index_ranges_ = {FreeRange{.offset = 0u, .count = cfg.initial_index_capacity}};
  device_ = &device;
  return {};
}

VoidResult GpuScene::GrowMegaVertexBuffer(rhi::RhiDevice &device, u32 min_capacity,
                                          rhi::CommandEncoder *encoder) {
  const u32 old_cap = mega_vertex_capacity_;
  const u32 new_cap = std::max(old_cap * 2u, min_capacity);
  const u64 old_bytes = static_cast<u64>(old_cap) * sizeof(assets::MeshVertex);
  const u64 new_bytes = static_cast<u64>(new_cap) * sizeof(assets::MeshVertex);

  const rhi::BufferDesc desc{
      .size = new_bytes,
      .usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
               rhi::BufferUsage::TransferSource | rhi::BufferUsage::TransferDestination,
      .memory = mega_memory_,
      .debug_name = "MegaVertexBuffer",
  };
  auto nb = device.CreateBoundBuffer(desc, rhi::DescriptorTable::StorageBuffer);
  if (!nb) {
    return std::unexpected(nb.error());
  }

  if (old_bytes > 0u) {
    if (mega_memory_ == rhi::MemoryAccess::Upload) {
      auto src_map = device.MapBuffer(mega_vb_.handle);
      auto dst_map = device.MapBuffer(nb->handle);
      if (!src_map || !dst_map || src_map->size() < old_bytes || dst_map->size() < old_bytes) {
        (void)device.Destroy(nb->handle);
        return std::unexpected(
            Error{ErrorCategory::DeviceFailure, "GpuScene::GrowMegaVertexBuffer: map copy failed"});
      }
      std::memcpy(dst_map->data(), src_map->data(), static_cast<size_t>(old_bytes));
      if (auto fl = device.FlushMappedBuffer(nb->handle, 0u, old_bytes); !fl) {
        (void)device.Destroy(nb->handle);
        return std::unexpected(fl.error());
      }
    } else if (encoder != nullptr) {
      if (auto cp = CopyGrownBuffer(*encoder, mega_vb_.handle, nb->handle, old_bytes,
                                    rhi::AccessFlags::VertexRead);
          !cp) {
        (void)device.Destroy(nb->handle);
        return std::unexpected(cp.error());
      }
    } else {
      (void)device.Destroy(nb->handle);
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "GpuScene::GrowMegaVertexBuffer: device-local growth requires "
                                   "a CommandEncoder"});
    }
  }

  (void)device.Destroy(mega_vb_.handle);
  mega_vb_ = *nb;
  mega_vertex_capacity_ = new_cap;
  for (size_t i = 0u; i < meshes_.size(); ++i) {
    if (mesh_alive_[i] != 0u && meshes_[i].in_mega_buffer) {
      meshes_[i].vertex_buffer = mega_vb_.handle;
      meshes_[i].vertex_buffer_slot = mega_vb_.slot;
    }
  }
  FreeRangeBlock(free_vertex_ranges_, old_cap, new_cap - old_cap);
  FlushPendingRanges(pending_vertex_frees_, free_vertex_ranges_, mega_vertex_used_);
  return {};
}

VoidResult GpuScene::GrowMegaIndexBuffer(rhi::RhiDevice &device, u32 min_capacity,
                                         rhi::CommandEncoder *encoder) {
  const u32 old_cap = mega_index_capacity_;
  const u32 new_cap = std::max(old_cap * 2u, min_capacity);
  const u64 old_bytes = static_cast<u64>(old_cap) * sizeof(u32);
  const u64 new_bytes = static_cast<u64>(new_cap) * sizeof(u32);

  const rhi::BufferDesc desc{
      .size = new_bytes,
      .usage = rhi::BufferUsage::Index | rhi::BufferUsage::Storage |
               rhi::BufferUsage::TransferSource | rhi::BufferUsage::TransferDestination,
      .memory = mega_memory_,
      .debug_name = "MegaIndexBuffer",
  };
  auto nb = device.CreateBoundBuffer(desc, rhi::DescriptorTable::StorageBuffer);
  if (!nb) {
    return std::unexpected(nb.error());
  }

  if (old_bytes > 0u) {
    if (mega_memory_ == rhi::MemoryAccess::Upload) {
      auto src_map = device.MapBuffer(mega_ib_.handle);
      auto dst_map = device.MapBuffer(nb->handle);
      if (!src_map || !dst_map || src_map->size() < old_bytes || dst_map->size() < old_bytes) {
        (void)device.Destroy(nb->handle);
        return std::unexpected(
            Error{ErrorCategory::DeviceFailure, "GpuScene::GrowMegaIndexBuffer: map copy failed"});
      }
      std::memcpy(dst_map->data(), src_map->data(), static_cast<size_t>(old_bytes));
      if (auto fl = device.FlushMappedBuffer(nb->handle, 0u, old_bytes); !fl) {
        (void)device.Destroy(nb->handle);
        return std::unexpected(fl.error());
      }
    } else if (encoder != nullptr) {
      if (auto cp = CopyGrownBuffer(*encoder, mega_ib_.handle, nb->handle, old_bytes,
                                    rhi::AccessFlags::IndexRead);
          !cp) {
        (void)device.Destroy(nb->handle);
        return std::unexpected(cp.error());
      }
    } else {
      (void)device.Destroy(nb->handle);
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "GpuScene::GrowMegaIndexBuffer: device-local growth requires "
                                   "a CommandEncoder"});
    }
  }

  (void)device.Destroy(mega_ib_.handle);
  mega_ib_ = *nb;
  mega_index_capacity_ = new_cap;
  for (size_t i = 0u; i < meshes_.size(); ++i) {
    if (mesh_alive_[i] != 0u && meshes_[i].in_mega_buffer) {
      meshes_[i].index_buffer = mega_ib_.handle;
    }
  }
  FreeRangeBlock(free_index_ranges_, old_cap, new_cap - old_cap);
  FlushPendingRanges(pending_index_frees_, free_index_ranges_, mega_index_used_);
  return {};
}

void GpuScene::ReclaimPendingRanges(rhi::RhiDevice &device, rhi::BufferHandle buffer,
                                    std::vector<PendingRange> &pending,
                                    std::vector<FreeRange> &free_list, u32 &used) noexcept {
  if (pending.empty()) {
    return;
  }
  bool refreshed = false;
  std::array<u64, 3> latest{};
  bool have_latest = false;
  std::array<bool, 3> need{};
  for (PendingRange &p : pending) {
    const bool is_pinned_sentinel = (p.fences[0] == rhi::WholeSize) ||
                                    (p.fences[1] == rhi::WholeSize) ||
                                    (p.fences[2] == rhi::WholeSize);
    if (is_pinned_sentinel) {
      if (!refreshed) {
        refreshed = true;
        if (buffer) {
          if (auto cur_use = device.GetBufferLastUse(buffer)) {
            latest = *cur_use;
            have_latest = true;
          }
        }
      }
      if (have_latest) {
        p.fences = latest;
      }
    }
    const bool still_pinned = (p.fences[0] == rhi::WholeSize) || (p.fences[1] == rhi::WholeSize) ||
                              (p.fences[2] == rhi::WholeSize);
    if (still_pinned) {
      continue;
    }
    for (size_t q = 0u; q < 3u; ++q) {
      need[q] = need[q] || (p.fences[q] != 0u);
    }
  }
  std::array<u64, 3> completed{};
  for (size_t q = 0u; q < 3u; ++q) {
    if (!need[q]) {
      continue;
    }
    if (auto cur = device.QueryTimeline(static_cast<rhi::QueueType>(q))) {
      completed[q] = *cur;
    }
  }
  for (size_t i = 0u; i < pending.size();) {
    const PendingRange &p = pending[i];
    if (p.fences[0] <= completed[0] && p.fences[1] <= completed[1] && p.fences[2] <= completed[2]) {
      FreeRangeBlock(free_list, p.offset, p.count);
      used = (used >= p.count) ? (used - p.count) : 0u;
      pending[i] = pending.back();
      pending.pop_back();
    } else {
      ++i;
    }
  }
}

void GpuScene::FlushPendingRanges(std::vector<PendingRange> &pending,
                                  std::vector<FreeRange> &free_list, u32 &used) noexcept {
  for (const PendingRange &p : pending) {
    FreeRangeBlock(free_list, p.offset, p.count);
    used = (used >= p.count) ? (used - p.count) : 0u;
  }
  pending.clear();
}

Result<u32> GpuScene::AllocMegaVertices(rhi::RhiDevice &device, u32 count,
                                        rhi::CommandEncoder *encoder) {
  ReclaimPendingRanges(device, mega_vb_.handle, pending_vertex_frees_, free_vertex_ranges_,
                       mega_vertex_used_);
  u32 offset = 0u;
  if (TryAllocRange(free_vertex_ranges_, count, offset)) {
    mega_vertex_used_ += count;
    return offset;
  }
  if (auto gr = GrowMegaVertexBuffer(device, mega_vertex_capacity_ + count, encoder); !gr) {
    return std::unexpected(gr.error());
  }
  if (!TryAllocRange(free_vertex_ranges_, count, offset)) {
    return std::unexpected(Error{ErrorCategory::OutOfMemory,
                                 "GpuScene::AllocMegaVertices: allocation failed after growth"});
  }
  mega_vertex_used_ += count;
  return offset;
}

Result<u32> GpuScene::AllocMegaIndices(rhi::RhiDevice &device, u32 count,
                                       rhi::CommandEncoder *encoder) {
  ReclaimPendingRanges(device, mega_ib_.handle, pending_index_frees_, free_index_ranges_,
                       mega_index_used_);
  u32 offset = 0u;
  if (TryAllocRange(free_index_ranges_, count, offset)) {
    mega_index_used_ += count;
    return offset;
  }
  if (auto gr = GrowMegaIndexBuffer(device, mega_index_capacity_ + count, encoder); !gr) {
    return std::unexpected(gr.error());
  }
  if (!TryAllocRange(free_index_ranges_, count, offset)) {
    return std::unexpected(Error{ErrorCategory::OutOfMemory,
                                 "GpuScene::AllocMegaIndices: allocation failed after growth"});
  }
  mega_index_used_ += count;
  return offset;
}

void GpuScene::ReleaseMegaBuffers(rhi::RhiDevice &device) noexcept {
  if (mega_vb_.handle) {
    (void)device.Destroy(mega_vb_.handle);
    mega_vb_ = {};
  }
  if (mega_ib_.handle) {
    (void)device.Destroy(mega_ib_.handle);
    mega_ib_ = {};
  }
  mega_vertex_capacity_ = 0u;
  mega_index_capacity_ = 0u;
  mega_vertex_used_ = 0u;
  mega_index_used_ = 0u;
  free_vertex_ranges_.clear();
  free_index_ranges_.clear();
  pending_vertex_frees_.clear();
  pending_index_frees_.clear();
}

MeshHandle GpuScene::AllocateMeshSlot(const GpuMesh &gpu_mesh) {
  if (!free_mesh_slots_.empty()) {
    const u32 idx = free_mesh_slots_.back();
    free_mesh_slots_.pop_back();
    meshes_[idx] = gpu_mesh;
    mesh_alive_[idx] = 1u;
    return MeshHandle{idx, mesh_versions_[idx]};
  }
  meshes_.push_back(gpu_mesh);
  mesh_levels_.emplace_back();
  mesh_alive_.push_back(1u);
  mesh_versions_.push_back(1u);
  return MeshHandle{static_cast<u32>(meshes_.size() - 1u), 1u};
}

void GpuScene::FreeMeshSlot(u32 idx) {
  meshes_[idx] = GpuMesh{};
  mesh_levels_[idx] = MeshLevels{};
  mesh_alive_[idx] = 0u;
  ++mesh_versions_[idx];
  free_mesh_slots_.push_back(idx);
}

bool GpuScene::IsChangeable(MeshHandle mesh) const noexcept {
  return GetMesh(mesh) != nullptr && !mesh_levels_[mesh.index].borrowed;
}

void GpuScene::DropLevels(u32 idx) {
  const MeshLevels levels = std::exchange(mesh_levels_[idx], MeshLevels{});
  for (u32 i = 1u; i < levels.count; ++i) {
    FreeMeshSlot(levels.lods[i].mesh.index);
  }
}

VoidResult GpuScene::SetMeshLods(MeshHandle handle, std::span<const assets::MeshLodRange> levels) {
  if (!IsChangeable(handle) ||
      (!meshes_[handle.index].owns_buffers && !meshes_[handle.index].in_mega_buffer)) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "GpuScene::SetMeshLods: needs a live mesh that was uploaded"});
  }
  const u32 idx = handle.index;
  const u32 index_count =
      mesh_levels_[idx].count > 0u ? mesh_levels_[idx].index_count : meshes_[idx].index_count;
  bool valid = levels.size() <= kMaxMeshLods && (levels.empty() || levels[0].first_index == 0u);
  f32 error = 0.0f;
  for (const assets::MeshLodRange &level : levels) {
    valid = valid && level.index_count > 0u && level.first_index <= index_count &&
            level.index_count <= index_count - level.first_index && std::isfinite(level.error) &&
            level.error >= error;
    error = level.error;
  }
  if (!valid) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "GpuScene::SetMeshLods: needs up to 4 ranges within the indices, the first from "
              "index 0, with errors that do not decrease"});
  }

  DropLevels(idx);
  meshes_[idx].index_count = levels.empty() ? index_count : levels[0].index_count;
  if (levels.empty()) {
    return {};
  }

  const GpuMesh whole = meshes_[idx];
  const f32 radius = 0.5f * glm::length(whole.aabb_max - whole.aabb_min);
  MeshLevels made{.count = static_cast<u32>(levels.size()), .index_count = index_count};
  for (u32 i = 0u; i < made.count; ++i) {
    MeshLod &lod = made.lods[i];
    lod.mesh = handle;
    if (i > 0u) {
      GpuMesh part = whole;
      part.first_index += levels[i].first_index;
      part.index_count = levels[i].index_count;
      part.owns_buffers = false;
      lod.mesh = AllocateMeshSlot(part);
      mesh_levels_[lod.mesh.index].borrowed = true;
    }
    /* A level is needed while the object is so large that the error of the next one would show.
       Half of a 1080-line screen is 540 pixels. */
    if (i + 1u < made.count) {
      const f32 next_error = 540.0f * levels[i + 1u].error;
      lod.min_screen_coverage = next_error > radius * 1e-6f ? radius / next_error : F32_MAX;
    }
  }
  mesh_levels_[idx] = made;
  return {};
}

std::span<const MeshLod> GpuScene::MeshLods(MeshHandle mesh) const noexcept {
  if (GetMesh(mesh) == nullptr) {
    return {};
  }
  const MeshLevels &levels = mesh_levels_[mesh.index];
  return std::span(levels.lods).first(levels.count);
}

MaterialHandle GpuScene::AllocateMaterialSlot(const GpuMaterial &mat) {
  if (!free_material_slots_.empty()) {
    const u32 idx = free_material_slots_.back();
    free_material_slots_.pop_back();
    materials_[idx] = mat;
    material_alive_[idx] = 1u;
    return MaterialHandle{idx, material_versions_[idx]};
  }
  materials_.push_back(mat);
  material_alive_.push_back(1u);
  material_versions_.push_back(1u);
  return MaterialHandle{static_cast<u32>(materials_.size() - 1u), 1u};
}

Result<MeshHandle> GpuScene::UploadMesh(rhi::RhiDevice &device, const assets::LoadedMesh &mesh) {
  if (mesh.vertices.empty() || mesh.indices.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UploadMesh: mesh must contain non-empty vertices and indices",
    });
  }

  const u32 v_count = static_cast<u32>(mesh.vertices.size());
  const u32 i_count = static_cast<u32>(mesh.indices.size());
  const u64 vb_bytes = static_cast<u64>(v_count) * sizeof(assets::MeshVertex);
  const u64 ib_bytes = static_cast<u64>(i_count) * sizeof(u32);

  glm::vec3 aabb_min{0.0f};
  glm::vec3 aabb_max{0.0f};
  ComputeMeshBounds(mesh.vertices, aabb_min, aabb_max);

  if (HasMegaBuffer() && mega_memory_ == rhi::MemoryAccess::Upload) {
    auto v_off = AllocMegaVertices(device, v_count, nullptr);
    if (!v_off) {
      return std::unexpected(v_off.error());
    }
    auto i_off = AllocMegaIndices(device, i_count, nullptr);
    if (!i_off) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      mega_vertex_used_ -= v_count;
      return std::unexpected(i_off.error());
    }
    const u64 vb_offset_bytes = static_cast<u64>(*v_off) * sizeof(assets::MeshVertex);
    const u64 ib_offset_bytes = static_cast<u64>(*i_off) * sizeof(u32);
    auto v_map = device.MapBuffer(mega_vb_.handle);
    auto i_map = device.MapBuffer(mega_ib_.handle);
    if (!v_map || !i_map || v_map->size() < vb_offset_bytes + vb_bytes ||
        i_map->size() < ib_offset_bytes + ib_bytes) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ -= v_count;
      mega_index_used_ -= i_count;
      return std::unexpected(
          Error{ErrorCategory::DeviceFailure, "GpuScene::UploadMesh: mega-buffer map failed"});
    }
    std::memcpy(v_map->data() + vb_offset_bytes, mesh.vertices.data(),
                static_cast<size_t>(vb_bytes));
    std::memcpy(i_map->data() + ib_offset_bytes, mesh.indices.data(),
                static_cast<size_t>(ib_bytes));
    if (auto fl = device.FlushMappedBuffer(mega_vb_.handle, vb_offset_bytes, vb_bytes); !fl) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ -= v_count;
      mega_index_used_ -= i_count;
      return std::unexpected(fl.error());
    }
    if (auto fl = device.FlushMappedBuffer(mega_ib_.handle, ib_offset_bytes, ib_bytes); !fl) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ -= v_count;
      mega_index_used_ -= i_count;
      return std::unexpected(fl.error());
    }

    GpuMesh gpu_mesh{};
    gpu_mesh.vertex_buffer = mega_vb_.handle;
    gpu_mesh.index_buffer = mega_ib_.handle;
    gpu_mesh.vertex_count = v_count;
    gpu_mesh.index_count = i_count;
    gpu_mesh.first_index = *i_off;
    gpu_mesh.vertex_offset = static_cast<i32>(*v_off);
    gpu_mesh.vertex_buffer_slot = mega_vb_.slot;
    gpu_mesh.aabb_min = aabb_min;
    gpu_mesh.aabb_max = aabb_max;
    gpu_mesh.owns_buffers = false;
    gpu_mesh.in_mega_buffer = true;
    device_ = &device;
    return AllocateMeshSlot(gpu_mesh);
  }

  auto vb_res = gfx::CreateUploadBuffer(device,
                                        rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
                                            rhi::BufferUsage::TransferDestination,
                                        std::as_bytes(std::span{mesh.vertices}));
  if (!vb_res) {
    return std::unexpected(vb_res.error());
  }
  auto vb_slot_res = device.GetBindlessIndex(*vb_res, rhi::DescriptorTable::StorageBuffer);
  if (!vb_slot_res) {
    (void)device.Destroy(*vb_res);
    return std::unexpected(vb_slot_res.error());
  }

  auto ib_res = gfx::CreateUploadBuffer(
      device, rhi::BufferUsage::Index | rhi::BufferUsage::TransferDestination,
      std::as_bytes(std::span{mesh.indices}));
  if (!ib_res) {
    (void)device.Destroy(*vb_res);
    return std::unexpected(ib_res.error());
  }

  GpuMesh gpu_mesh{};
  gpu_mesh.vertex_buffer = *vb_res;
  gpu_mesh.index_buffer = *ib_res;
  gpu_mesh.vertex_count = v_count;
  gpu_mesh.index_count = i_count;
  gpu_mesh.vertex_buffer_slot = *vb_slot_res;
  gpu_mesh.aabb_min = aabb_min;
  gpu_mesh.aabb_max = aabb_max;
  gpu_mesh.owns_buffers = true;
  device_ = &device;

  return AllocateMeshSlot(gpu_mesh);
}

Result<MeshHandle> GpuScene::UploadMeshDeviceLocal(rhi::RhiDevice &device,
                                                   gfx::StagingUploader &uploader,
                                                   rhi::CommandEncoder &encoder,
                                                   const assets::LoadedMesh &mesh) {
  if (mesh.vertices.empty() || mesh.indices.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UploadMeshDeviceLocal: mesh must contain non-empty vertices and indices",
    });
  }

  const u32 v_count = static_cast<u32>(mesh.vertices.size());
  const u32 i_count = static_cast<u32>(mesh.indices.size());
  const u64 vb_bytes = static_cast<u64>(v_count) * sizeof(assets::MeshVertex);
  const u64 ib_bytes = static_cast<u64>(i_count) * sizeof(u32);
  const std::span<const u8> vb_span(reinterpret_cast<const u8 *>(mesh.vertices.data()),
                                    static_cast<size_t>(vb_bytes));
  const std::span<const u8> ib_span(reinterpret_cast<const u8 *>(mesh.indices.data()),
                                    static_cast<size_t>(ib_bytes));

  glm::vec3 aabb_min{0.0f};
  glm::vec3 aabb_max{0.0f};
  ComputeMeshBounds(mesh.vertices, aabb_min, aabb_max);

  /* A staged copy into an Upload mega buffer would be lost if a later upload grew it, which copies
   * on the CPU, before the encoder ran. Write it mapped instead. */
  if (HasMegaBuffer() && mega_memory_ == rhi::MemoryAccess::Upload) {
    return UploadMesh(device, mesh);
  }

  if (HasMegaBuffer()) {
    auto v_off = AllocMegaVertices(device, v_count, &encoder);
    if (!v_off) {
      return std::unexpected(v_off.error());
    }
    auto i_off = AllocMegaIndices(device, i_count, &encoder);
    if (!i_off) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      mega_vertex_used_ -= v_count;
      return std::unexpected(i_off.error());
    }
    const u64 vb_off_bytes = static_cast<u64>(*v_off) * sizeof(assets::MeshVertex);
    const u64 ib_off_bytes = static_cast<u64>(*i_off) * sizeof(u32);
    if (auto sv = uploader.StageBufferUpload(encoder, mega_vb_.handle, vb_off_bytes, vb_span);
        !sv) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ -= v_count;
      mega_index_used_ -= i_count;
      return std::unexpected(sv.error());
    }
    if (auto si = uploader.StageBufferUpload(encoder, mega_ib_.handle, ib_off_bytes, ib_span);
        !si) {
      /* The vertex copy is already recorded: order it before whatever reuses these ranges. */
      for (const rhi::BufferHandle written : {mega_vb_.handle, mega_ib_.handle}) {
        (void)encoder.Barrier(rhi::BufferBarrier{
            .buffer = written,
            .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
            .after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
        });
      }
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ -= v_count;
      mega_index_used_ -= i_count;
      return std::unexpected(si.error());
    }
    std::array<rhi::BufferBarrier, 2> bars{};
    bars[0] = {.buffer = mega_vb_.handle,
               .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
               .after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::Compute |
                             rhi::PipelineStage::AllGraphics,
                         rhi::AccessFlags::VertexRead | rhi::AccessFlags::ShaderRead},
               .offset = vb_off_bytes,
               .size = vb_bytes};
    bars[1] = {.buffer = mega_ib_.handle,
               .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
               .after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::Compute |
                             rhi::PipelineStage::AllGraphics,
                         rhi::AccessFlags::IndexRead | rhi::AccessFlags::ShaderRead},
               .offset = ib_off_bytes,
               .size = ib_bytes};
    rhi::Barriers bdesc{};
    bdesc.buffers = bars;
    if (auto br = encoder.Barrier(bdesc); !br) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ -= v_count;
      mega_index_used_ -= i_count;
      return std::unexpected(br.error());
    }

    GpuMesh gpu_mesh{};
    gpu_mesh.vertex_buffer = mega_vb_.handle;
    gpu_mesh.index_buffer = mega_ib_.handle;
    gpu_mesh.vertex_count = v_count;
    gpu_mesh.index_count = i_count;
    gpu_mesh.first_index = *i_off;
    gpu_mesh.vertex_offset = static_cast<i32>(*v_off);
    gpu_mesh.vertex_buffer_slot = mega_vb_.slot;
    gpu_mesh.aabb_min = aabb_min;
    gpu_mesh.aabb_max = aabb_max;
    gpu_mesh.owns_buffers = false;
    gpu_mesh.in_mega_buffer = true;
    device_ = &device;
    return AllocateMeshSlot(gpu_mesh);
  }

  rhi::BufferDesc vb_desc{};
  vb_desc.size = vb_bytes;
  vb_desc.usage =
      rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage | rhi::BufferUsage::TransferDestination;
  vb_desc.memory = rhi::MemoryAccess::Device;
  vb_desc.debug_name = "StaticMeshVB";

  auto vb_res = device.CreateBuffer(vb_desc);
  if (!vb_res) {
    return std::unexpected(vb_res.error());
  }
  auto vb_slot_res = device.GetBindlessIndex(*vb_res, rhi::DescriptorTable::StorageBuffer);
  if (!vb_slot_res) {
    (void)device.Destroy(*vb_res);
    return std::unexpected(vb_slot_res.error());
  }

  rhi::BufferDesc ib_desc{};
  ib_desc.size = ib_bytes;
  ib_desc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::TransferDestination;
  ib_desc.memory = rhi::MemoryAccess::Device;
  ib_desc.debug_name = "StaticMeshIB";

  auto ib_res = device.CreateBuffer(ib_desc);
  if (!ib_res) {
    (void)device.Destroy(*vb_res);
    return std::unexpected(ib_res.error());
  }

  if (auto stage_vb = uploader.StageBufferUpload(encoder, *vb_res, 0u, vb_span); !stage_vb) {
    (void)device.Destroy(*ib_res);
    (void)device.Destroy(*vb_res);
    return std::unexpected(stage_vb.error());
  }
  if (auto stage_ib = uploader.StageBufferUpload(encoder, *ib_res, 0u, ib_span); !stage_ib) {
    (void)device.Destroy(*ib_res);
    (void)device.Destroy(*vb_res);
    return std::unexpected(stage_ib.error());
  }

  std::array<rhi::BufferBarrier, 2> buf_barriers{};
  buf_barriers[0].buffer = *vb_res;
  buf_barriers[0].before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
  buf_barriers[0].after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::VertexShader,
                           rhi::AccessFlags::VertexRead | rhi::AccessFlags::ShaderRead};
  buf_barriers[0].offset = 0u;
  buf_barriers[0].size = rhi::WholeSize;

  buf_barriers[1].buffer = *ib_res;
  buf_barriers[1].before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
  buf_barriers[1].after = {rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexRead};
  buf_barriers[1].offset = 0u;
  buf_barriers[1].size = rhi::WholeSize;

  rhi::Barriers barriers{};
  barriers.buffers = buf_barriers;
  if (auto bar_res = encoder.Barrier(barriers); !bar_res) {
    (void)device.Destroy(*ib_res);
    (void)device.Destroy(*vb_res);
    return std::unexpected(bar_res.error());
  }

  GpuMesh gpu_mesh{};
  gpu_mesh.vertex_buffer = *vb_res;
  gpu_mesh.index_buffer = *ib_res;
  gpu_mesh.vertex_count = v_count;
  gpu_mesh.index_count = i_count;
  gpu_mesh.vertex_buffer_slot = *vb_slot_res;
  gpu_mesh.aabb_min = aabb_min;
  gpu_mesh.aabb_max = aabb_max;
  gpu_mesh.owns_buffers = true;
  device_ = &device;

  return AllocateMeshSlot(gpu_mesh);
}

Result<MeshHandle> GpuScene::RegisterExternalMesh(const GpuMesh &mesh) {
  if (!mesh.vertex_buffer || !mesh.index_buffer || mesh.vertex_count == 0u ||
      mesh.index_count == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::RegisterExternalMesh: external mesh must have valid vertex/index buffers and "
        "non-zero vertex_count and index_count",
    });
  }

  GpuMesh entry = mesh;
  entry.owns_buffers = false;
  entry.in_mega_buffer = false;
  return AllocateMeshSlot(entry);
}

VoidResult GpuScene::SetExternalMeshVertexBuffer(MeshHandle handle, rhi::BufferHandle buffer,
                                                 u32 vb_slot) {
  if (GetMesh(handle) == nullptr || meshes_[handle.index].owns_buffers ||
      meshes_[handle.index].in_mega_buffer || !buffer) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::SetExternalMeshVertexBuffer: needs a live external mesh and a valid buffer",
    });
  }
  meshes_[handle.index].vertex_buffer = buffer;
  meshes_[handle.index].vertex_buffer_slot = vb_slot;
  return {};
}

VoidResult GpuScene::UpdateMeshVertices(rhi::RhiDevice &device, MeshHandle handle,
                                        std::span<const assets::MeshVertex> vertices) {
  if (!IsChangeable(handle)) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshVertices: invalid or stale mesh handle",
    });
  }
  if (vertices.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshVertices: vertices span must be non-empty",
    });
  }

  GpuMesh &mesh = meshes_[handle.index];
  if (!mesh.vertex_buffer) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshVertices: mesh has no valid vertex buffer",
    });
  }

  if (mesh.in_mega_buffer && vertices.size() != mesh.vertex_count) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshVertices: pooled mesh vertex count is fixed; use UpdateMeshDynamic",
    });
  }

  const u64 byte_size = static_cast<u64>(vertices.size()) * sizeof(assets::MeshVertex);
  const u64 byte_offset =
      mesh.in_mega_buffer ? static_cast<u64>(mesh.vertex_offset) * sizeof(assets::MeshVertex) : 0u;
  if (auto wait = device.WaitForBufferReuse(mesh.vertex_buffer); !wait) {
    return std::unexpected(wait.error());
  }
  auto map_res = device.MapBuffer(mesh.vertex_buffer);
  if (!map_res) {
    return std::unexpected(map_res.error());
  }
  if (map_res->size() < byte_offset + byte_size) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshVertices: vertex data exceeds vertex buffer capacity",
    });
  }

  std::memcpy(map_res->data() + byte_offset, vertices.data(), static_cast<size_t>(byte_size));

  if (auto flush_res = device.FlushMappedBuffer(mesh.vertex_buffer, byte_offset, byte_size);
      !flush_res) {
    return std::unexpected(flush_res.error());
  }

  mesh.vertex_count = static_cast<u32>(vertices.size());
  ComputeMeshBounds(vertices, mesh.aabb_min, mesh.aabb_max);
  for (const MeshLod &lod : MeshLods(handle)) {
    GpuMesh &level = meshes_[lod.mesh.index];
    level.vertex_count = mesh.vertex_count;
    level.aabb_min = mesh.aabb_min;
    level.aabb_max = mesh.aabb_max;
  }
  return {};
}

VoidResult GpuScene::UpdateMeshDynamic(rhi::RhiDevice &device, MeshHandle handle,
                                       std::span<const assets::MeshVertex> vertices,
                                       std::span<const u32> indices) {
  if (!IsChangeable(handle)) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshDynamic: invalid or stale mesh handle",
    });
  }
  if (vertices.empty() || indices.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshDynamic: vertices and indices must be non-empty",
    });
  }

  auto new_vb = gfx::CreateUploadBuffer(device,
                                        rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage |
                                            rhi::BufferUsage::TransferDestination,
                                        std::as_bytes(std::span{vertices}));
  if (!new_vb) {
    return std::unexpected(new_vb.error());
  }
  auto new_vb_slot = device.GetBindlessIndex(*new_vb, rhi::DescriptorTable::StorageBuffer);
  if (!new_vb_slot) {
    (void)device.Destroy(*new_vb);
    return std::unexpected(new_vb_slot.error());
  }

  auto new_ib = gfx::CreateUploadBuffer(
      device, rhi::BufferUsage::Index | rhi::BufferUsage::TransferDestination,
      std::as_bytes(std::span{indices}));
  if (!new_ib) {
    (void)device.Destroy(*new_vb);
    return std::unexpected(new_ib.error());
  }

  GpuMesh &mesh = meshes_[handle.index];
  if (mesh.in_mega_buffer) {
    if (auto recycled = RecycleMegaRanges(device, handle.index); !recycled) {
      (void)device.Destroy(*new_vb);
      (void)device.Destroy(*new_ib);
      return recycled;
    }
    mesh.in_mega_buffer = false;
  } else if (mesh.owns_buffers) {
    if (mesh.vertex_buffer) {
      (void)device.Destroy(mesh.vertex_buffer);
    }
    if (mesh.index_buffer) {
      (void)device.Destroy(mesh.index_buffer);
    }
  }

  DropLevels(handle.index);
  mesh.vertex_buffer = *new_vb;
  mesh.index_buffer = *new_ib;
  mesh.vertex_count = static_cast<u32>(vertices.size());
  mesh.index_count = static_cast<u32>(indices.size());
  mesh.first_index = 0u;
  mesh.vertex_offset = 0;
  mesh.vertex_buffer_slot = *new_vb_slot;
  mesh.owns_buffers = true;
  mesh.in_mega_buffer = false;
  device_ = &device;
  ComputeMeshBounds(vertices, mesh.aabb_min, mesh.aabb_max);
  return {};
}

VoidResult GpuScene::UpdateMeshStaged(rhi::RhiDevice &device, gfx::StagingUploader &uploader,
                                      rhi::CommandEncoder &encoder, MeshHandle handle,
                                      std::span<const assets::MeshVertex> vertices,
                                      std::span<const u32> indices) {
  if (!IsChangeable(handle)) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshStaged: invalid or stale mesh handle",
    });
  }
  if (vertices.empty() || indices.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMeshStaged: vertices and indices must be non-empty",
    });
  }

  const u32 v_count = static_cast<u32>(vertices.size());
  const u32 i_count = static_cast<u32>(indices.size());
  const u64 vb_bytes = static_cast<u64>(v_count) * sizeof(assets::MeshVertex);
  const u64 ib_bytes = static_cast<u64>(i_count) * sizeof(u32);
  const auto vb_span = std::as_bytes(vertices);
  const auto ib_span = std::as_bytes(indices);

  glm::vec3 aabb_min{0.0f};
  glm::vec3 aabb_max{0.0f};
  ComputeMeshBounds(vertices, aabb_min, aabb_max);

  if (HasMegaBuffer() && mega_memory_ == rhi::MemoryAccess::Upload) {
    const auto v_off = AllocMegaVertices(device, v_count, nullptr);
    if (!v_off) {
      return std::unexpected(v_off.error());
    }
    const auto i_off = AllocMegaIndices(device, i_count, nullptr);
    if (!i_off) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      mega_vertex_used_ = (mega_vertex_used_ >= v_count) ? (mega_vertex_used_ - v_count) : 0u;
      return std::unexpected(i_off.error());
    }
    const auto rollback_ranges = [&]() {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ = (mega_vertex_used_ >= v_count) ? (mega_vertex_used_ - v_count) : 0u;
      mega_index_used_ = (mega_index_used_ >= i_count) ? (mega_index_used_ - i_count) : 0u;
    };

    auto vb_map = device.MapBuffer(mega_vb_.handle);
    if (!vb_map) {
      rollback_ranges();
      return std::unexpected(vb_map.error());
    }
    auto ib_map = device.MapBuffer(mega_ib_.handle);
    if (!ib_map) {
      rollback_ranges();
      return std::unexpected(ib_map.error());
    }
    const u64 vb_off_bytes = static_cast<u64>(*v_off) * sizeof(assets::MeshVertex);
    const u64 ib_off_bytes = static_cast<u64>(*i_off) * sizeof(u32);
    if (vb_off_bytes + vb_bytes > vb_map->size() || ib_off_bytes + ib_bytes > ib_map->size()) {
      rollback_ranges();
      return std::unexpected(Error{ErrorCategory::OutOfMemory,
                                   "GpuScene::UpdateMeshStaged: upload mega-buffer out of range"});
    }
    std::memcpy(vb_map->data() + vb_off_bytes, vb_span.data(), vb_bytes);
    std::memcpy(ib_map->data() + ib_off_bytes, ib_span.data(), ib_bytes);
    if (auto fl = device.FlushMappedBuffer(mega_vb_.handle, vb_off_bytes, vb_bytes); !fl) {
      rollback_ranges();
      return fl;
    }
    if (auto fl = device.FlushMappedBuffer(mega_ib_.handle, ib_off_bytes, ib_bytes); !fl) {
      rollback_ranges();
      return fl;
    }

    const GpuMesh old_mesh = meshes_[handle.index];
    if (old_mesh.in_mega_buffer) {
      if (auto recycled = RecycleMegaRanges(device, handle.index); !recycled) {
        rollback_ranges();
        return recycled;
      }
    } else if (old_mesh.owns_buffers) {
      if (old_mesh.vertex_buffer) {
        (void)device.Destroy(old_mesh.vertex_buffer);
      }
      if (old_mesh.index_buffer) {
        (void)device.Destroy(old_mesh.index_buffer);
      }
    }

    DropLevels(handle.index);
    GpuMesh &dst = meshes_[handle.index];
    dst.vertex_buffer = mega_vb_.handle;
    dst.index_buffer = mega_ib_.handle;
    dst.vertex_count = v_count;
    dst.index_count = i_count;
    dst.first_index = *i_off;
    dst.vertex_offset = static_cast<i32>(*v_off);
    dst.vertex_buffer_slot = mega_vb_.slot;
    dst.aabb_min = aabb_min;
    dst.aabb_max = aabb_max;
    dst.owns_buffers = false;
    dst.in_mega_buffer = true;
    device_ = &device;
    return {};
  }

  if (HasMegaBuffer() && mega_memory_ == rhi::MemoryAccess::Device) {
    const auto v_off = AllocMegaVertices(device, v_count, &encoder);
    if (!v_off) {
      return std::unexpected(v_off.error());
    }
    const auto i_off = AllocMegaIndices(device, i_count, &encoder);
    if (!i_off) {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      mega_vertex_used_ = (mega_vertex_used_ >= v_count) ? (mega_vertex_used_ - v_count) : 0u;
      return std::unexpected(i_off.error());
    }
    const auto rollback_ranges = [&]() {
      FreeRangeBlock(free_vertex_ranges_, *v_off, v_count);
      FreeRangeBlock(free_index_ranges_, *i_off, i_count);
      mega_vertex_used_ = (mega_vertex_used_ >= v_count) ? (mega_vertex_used_ - v_count) : 0u;
      mega_index_used_ = (mega_index_used_ >= i_count) ? (mega_index_used_ - i_count) : 0u;
    };

    const u64 vb_off_bytes = static_cast<u64>(*v_off) * sizeof(assets::MeshVertex);
    const u64 ib_off_bytes = static_cast<u64>(*i_off) * sizeof(u32);
    const std::span<const u8> vb_u8(reinterpret_cast<const u8 *>(vb_span.data()), vb_span.size());
    const std::span<const u8> ib_u8(reinterpret_cast<const u8 *>(ib_span.data()), ib_span.size());
    if (auto sv = uploader.StageBufferUpload(encoder, mega_vb_.handle, vb_off_bytes, vb_u8); !sv) {
      rollback_ranges();
      return std::unexpected(sv.error());
    }
    if (auto si = uploader.StageBufferUpload(encoder, mega_ib_.handle, ib_off_bytes, ib_u8); !si) {
      for (const rhi::BufferHandle written : {mega_vb_.handle, mega_ib_.handle}) {
        (void)encoder.Barrier(rhi::BufferBarrier{
            .buffer = written,
            .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
            .after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
        });
      }
      rollback_ranges();
      return std::unexpected(si.error());
    }
    std::array<rhi::BufferBarrier, 2> bars{};
    bars[0] = {.buffer = mega_vb_.handle,
               .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
               .after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::Compute |
                             rhi::PipelineStage::AllGraphics,
                         rhi::AccessFlags::VertexRead | rhi::AccessFlags::ShaderRead},
               .offset = vb_off_bytes,
               .size = vb_bytes};
    bars[1] = {.buffer = mega_ib_.handle,
               .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
               .after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::Compute |
                             rhi::PipelineStage::AllGraphics,
                         rhi::AccessFlags::IndexRead | rhi::AccessFlags::ShaderRead},
               .offset = ib_off_bytes,
               .size = ib_bytes};
    rhi::Barriers bdesc{};
    bdesc.buffers = bars;
    if (auto br = encoder.Barrier(bdesc); !br) {
      rollback_ranges();
      return std::unexpected(br.error());
    }

    const GpuMesh old_mesh = meshes_[handle.index];
    if (old_mesh.in_mega_buffer) {
      if (auto recycled = RecycleMegaRanges(device, handle.index); !recycled) {
        rollback_ranges();
        return recycled;
      }
    } else if (old_mesh.owns_buffers) {
      if (old_mesh.vertex_buffer) {
        (void)device.Destroy(old_mesh.vertex_buffer);
      }
      if (old_mesh.index_buffer) {
        (void)device.Destroy(old_mesh.index_buffer);
      }
    }

    DropLevels(handle.index);
    GpuMesh &dst = meshes_[handle.index];
    dst.vertex_buffer = mega_vb_.handle;
    dst.index_buffer = mega_ib_.handle;
    dst.vertex_count = v_count;
    dst.index_count = i_count;
    dst.first_index = *i_off;
    dst.vertex_offset = static_cast<i32>(*v_off);
    dst.vertex_buffer_slot = mega_vb_.slot;
    dst.aabb_min = aabb_min;
    dst.aabb_max = aabb_max;
    dst.owns_buffers = false;
    dst.in_mega_buffer = true;
    device_ = &device;
    return {};
  }

  rhi::BufferDesc vb_desc{};
  vb_desc.size = vb_bytes;
  vb_desc.usage =
      rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage | rhi::BufferUsage::TransferDestination;
  vb_desc.memory = rhi::MemoryAccess::Device;
  vb_desc.debug_name = "StaticMeshVB";
  auto vb_res = device.CreateBuffer(vb_desc);
  if (!vb_res) {
    return std::unexpected(vb_res.error());
  }
  auto vb_slot_res = device.GetBindlessIndex(*vb_res, rhi::DescriptorTable::StorageBuffer);
  if (!vb_slot_res) {
    (void)device.Destroy(*vb_res);
    return std::unexpected(vb_slot_res.error());
  }

  rhi::BufferDesc ib_desc{};
  ib_desc.size = ib_bytes;
  ib_desc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::TransferDestination;
  ib_desc.memory = rhi::MemoryAccess::Device;
  ib_desc.debug_name = "StaticMeshIB";
  auto ib_res = device.CreateBuffer(ib_desc);
  if (!ib_res) {
    (void)device.Destroy(*vb_res);
    return std::unexpected(ib_res.error());
  }

  const std::span<const u8> vb_u8(reinterpret_cast<const u8 *>(vb_span.data()), vb_span.size());
  const std::span<const u8> ib_u8(reinterpret_cast<const u8 *>(ib_span.data()), ib_span.size());
  if (auto sv = uploader.StageBufferUpload(encoder, *vb_res, 0u, vb_u8); !sv) {
    (void)device.Destroy(*ib_res);
    (void)device.Destroy(*vb_res);
    return std::unexpected(sv.error());
  }
  if (auto si = uploader.StageBufferUpload(encoder, *ib_res, 0u, ib_u8); !si) {
    (void)device.Destroy(*ib_res);
    (void)device.Destroy(*vb_res);
    return std::unexpected(si.error());
  }

  std::array<rhi::BufferBarrier, 2> buf_barriers{};
  buf_barriers[0] = {.buffer = *vb_res,
                     .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
                     .after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::Compute |
                                   rhi::PipelineStage::AllGraphics,
                               rhi::AccessFlags::VertexRead | rhi::AccessFlags::ShaderRead},
                     .offset = 0u,
                     .size = rhi::WholeSize};
  buf_barriers[1] = {.buffer = *ib_res,
                     .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
                     .after = {rhi::PipelineStage::VertexInput | rhi::PipelineStage::Compute |
                                   rhi::PipelineStage::AllGraphics,
                               rhi::AccessFlags::IndexRead | rhi::AccessFlags::ShaderRead},
                     .offset = 0u,
                     .size = rhi::WholeSize};
  rhi::Barriers barriers{};
  barriers.buffers = buf_barriers;
  if (auto br = encoder.Barrier(barriers); !br) {
    (void)device.Destroy(*ib_res);
    (void)device.Destroy(*vb_res);
    return std::unexpected(br.error());
  }

  const GpuMesh old_mesh = meshes_[handle.index];
  if (old_mesh.in_mega_buffer) {
    if (auto recycled = RecycleMegaRanges(device, handle.index); !recycled) {
      (void)device.Destroy(*ib_res);
      (void)device.Destroy(*vb_res);
      return recycled;
    }
  } else if (old_mesh.owns_buffers) {
    if (old_mesh.vertex_buffer) {
      (void)device.Destroy(old_mesh.vertex_buffer);
    }
    if (old_mesh.index_buffer) {
      (void)device.Destroy(old_mesh.index_buffer);
    }
  }

  DropLevels(handle.index);
  GpuMesh &dst = meshes_[handle.index];
  dst.vertex_buffer = *vb_res;
  dst.index_buffer = *ib_res;
  dst.vertex_count = v_count;
  dst.index_count = i_count;
  dst.first_index = 0u;
  dst.vertex_offset = 0;
  dst.vertex_buffer_slot = *vb_slot_res;
  dst.aabb_min = aabb_min;
  dst.aabb_max = aabb_max;
  dst.owns_buffers = true;
  dst.in_mega_buffer = false;
  device_ = &device;
  return {};
}

VoidResult GpuScene::RecycleMegaRanges(rhi::RhiDevice &device, u32 idx) {
  const GpuMesh &mesh = meshes_[idx];
  const u32 index_count = std::max(mesh.index_count, mesh_levels_[idx].index_count);
  const auto vb_use = device.GetBufferLastUse(mega_vb_.handle);
  if (!vb_use) {
    return std::unexpected(vb_use.error());
  }
  const auto ib_use = device.GetBufferLastUse(mega_ib_.handle);
  if (!ib_use) {
    return std::unexpected(ib_use.error());
  }
  pending_vertex_frees_.push_back(
      PendingRange{static_cast<u32>(mesh.vertex_offset), mesh.vertex_count, *vb_use});
  pending_index_frees_.push_back(PendingRange{mesh.first_index, index_count, *ib_use});
  ReclaimPendingRanges(device, mega_vb_.handle, pending_vertex_frees_, free_vertex_ranges_,
                       mega_vertex_used_);
  ReclaimPendingRanges(device, mega_ib_.handle, pending_index_frees_, free_index_ranges_,
                       mega_index_used_);
  return {};
}

VoidResult GpuScene::DestroyMesh(rhi::RhiDevice &device, MeshHandle handle) {
  if (!IsChangeable(handle)) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::DestroyMesh: invalid or stale mesh handle",
    });
  }

  const u32 idx = handle.index;
  GpuMesh &mesh = meshes_[idx];
  if (mesh.in_mega_buffer) {
    if (auto recycled = RecycleMegaRanges(device, handle.index); !recycled) {
      return recycled;
    }
  } else if (mesh.owns_buffers) {
    if (mesh.vertex_buffer) {
      (void)device.Destroy(mesh.vertex_buffer);
    }
    if (mesh.index_buffer) {
      (void)device.Destroy(mesh.index_buffer);
    }
  }
  DropLevels(idx);
  FreeMeshSlot(idx);
  return {};
}

Result<MaterialHandle> GpuScene::CreateMaterial(const GpuMaterial &mat) {
  return AllocateMaterialSlot(mat);
}

VoidResult GpuScene::UpdateMaterial(MaterialHandle material, const GpuMaterial &mat) {
  if (GetMaterial(material) == nullptr) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::UpdateMaterial: invalid or stale material handle",
    });
  }
  materials_[material.index] = mat;
  return {};
}

VoidResult GpuScene::DestroyMaterial(MaterialHandle material) {
  if (GetMaterial(material) == nullptr) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuScene::DestroyMaterial: invalid or stale material handle",
    });
  }

  const u32 idx = material.index;
  materials_[idx] = GpuMaterial{};
  material_alive_[idx] = 0u;
  ++material_versions_[idx];
  free_material_slots_.push_back(idx);
  return {};
}

void GpuScene::Submit(const RenderObject &obj) {
  RenderObject &queued = queue_.emplace_back(obj);
  if (queued.lod_count == 0u) {
    const std::span<const MeshLod> lods = MeshLods(queued.mesh);
    std::ranges::copy(lods, queued.lods.begin());
    queued.lod_count = static_cast<u8>(lods.size());
  }
}

void GpuScene::SubmitInstanced(MeshHandle mesh, MaterialHandle material,
                               std::span<const glm::mat4> transforms,
                               std::span<const glm::mat4> prev_transforms, u32 layer_mask,
                               bool casts_shadow) {
  if (transforms.empty()) {
    return;
  }
  InstancedBatch batch{};
  batch.mesh = mesh;
  batch.material = material;
  batch.transforms.assign(transforms.begin(), transforms.end());
  if (!prev_transforms.empty()) {
    batch.prev_transforms.assign(prev_transforms.begin(), prev_transforms.end());
  }
  batch.layer_mask = layer_mask;
  batch.casts_shadow = casts_shadow;
  instanced_batches_.push_back(std::move(batch));
}

void GpuScene::ClearQueue() {
  queue_.clear();
  instanced_batches_.clear();
  if (device_ != nullptr) {
    ReclaimPendingRanges(*device_, mega_vb_.handle, pending_vertex_frees_, free_vertex_ranges_,
                         mega_vertex_used_);
    ReclaimPendingRanges(*device_, mega_ib_.handle, pending_index_frees_, free_index_ranges_,
                         mega_index_used_);
  }
}

const std::vector<RenderObject> &GpuScene::Queue() const { return queue_; }

const std::vector<InstancedBatch> &GpuScene::InstancedBatches() const noexcept {
  return instanced_batches_;
}

const GpuMesh *GpuScene::GetMesh(MeshHandle mesh) const {
  if (mesh.index >= meshes_.size() || mesh_alive_[mesh.index] == 0u ||
      mesh_versions_[mesh.index] != mesh.version) {
    return nullptr;
  }
  return &meshes_[mesh.index];
}

const GpuMaterial *GpuScene::GetMaterial(MaterialHandle material) const {
  if (material.index >= materials_.size() || material_alive_[material.index] == 0u ||
      material_versions_[material.index] != material.version) {
    return nullptr;
  }
  return &materials_[material.index];
}

void GpuScene::ReleaseRegistries() noexcept {
  /* Versions survive so handles issued before the reset stay stale. */
  free_mesh_slots_.clear();
  for (size_t i = meshes_.size(); i-- > 0u;) {
    if (mesh_alive_[i] != 0u) {
      ++mesh_versions_[i];
      mesh_alive_[i] = 0u;
    }
    meshes_[i] = GpuMesh{};
    mesh_levels_[i] = MeshLevels{};
    free_mesh_slots_.push_back(static_cast<u32>(i));
  }
  free_material_slots_.clear();
  for (size_t i = materials_.size(); i-- > 0u;) {
    if (material_alive_[i] != 0u) {
      ++material_versions_[i];
      material_alive_[i] = 0u;
    }
    materials_[i] = GpuMaterial{};
    free_material_slots_.push_back(static_cast<u32>(i));
  }
  queue_.clear();
  instanced_batches_.clear();
}

void GpuScene::DestroyAll(rhi::RhiDevice &device) noexcept {
  for (size_t i = 0u; i < meshes_.size(); ++i) {
    if (mesh_alive_[i] == 0u) {
      continue;
    }
    GpuMesh &mesh = meshes_[i];
    if (!mesh.in_mega_buffer && mesh.owns_buffers) {
      if (mesh.vertex_buffer) {
        (void)device.Destroy(mesh.vertex_buffer);
      }
      if (mesh.index_buffer) {
        (void)device.Destroy(mesh.index_buffer);
      }
    }
    mesh.vertex_buffer = rhi::BufferHandle{};
    mesh.index_buffer = rhi::BufferHandle{};
  }
  ReleaseMegaBuffers(device);
  ReleaseRegistries();
  device_ = nullptr;
}

void GpuScene::DestroyAll() noexcept {
  if (device_ != nullptr) {
    DestroyAll(*device_);
  } else {
    mega_vb_ = {};
    mega_ib_ = {};
    mega_vertex_capacity_ = 0u;
    mega_index_capacity_ = 0u;
    mega_vertex_used_ = 0u;
    mega_index_used_ = 0u;
    free_vertex_ranges_.clear();
    free_index_ranges_.clear();
    pending_vertex_frees_.clear();
    pending_index_frees_.clear();
    ReleaseRegistries();
  }
}

MeshHandle SelectLodMesh(const RenderObject &obj, const GpuScene &scene, const glm::vec3 &cam_pos,
                         f32 fovy_rad, u32 *out_lod_level) noexcept {
  if (out_lod_level != nullptr) {
    *out_lod_level = 0u;
  }
  const u32 count = std::min<u32>(static_cast<u32>(obj.lod_count), kMaxMeshLods);
  if (count == 0u) {
    return obj.mesh;
  }

  const GpuMesh *base_mesh = scene.GetMesh(obj.mesh.IsValid() ? obj.mesh : obj.lods[0].mesh);
  glm::vec3 center = glm::vec3(obj.model[3]);
  f32 radius = 1.0f;
  if (base_mesh != nullptr) {
    const glm::vec3 local_center = 0.5f * (base_mesh->aabb_min + base_mesh->aabb_max);
    const glm::vec3 local_ext = 0.5f * (base_mesh->aabb_max - base_mesh->aabb_min);
    center = glm::vec3(obj.model * glm::vec4(local_center, 1.0f));
    const f32 sx = glm::length(glm::vec3(obj.model[0]));
    const f32 sy = glm::length(glm::vec3(obj.model[1]));
    const f32 sz = glm::length(glm::vec3(obj.model[2]));
    const f32 max_scale = std::max({sx, sy, sz, 1e-4f});
    radius = std::max(glm::length(local_ext) * max_scale, 0.01f);
  }

  const f32 dist = std::max(glm::length(center - cam_pos), 1e-3f);
  const f32 half_fov = std::clamp(fovy_rad * 0.5f, 1e-3f, glm::half_pi<f32>() - 1e-3f);
  const f32 tan_half_fov = std::tan(half_fov);
  const f32 screen_coverage = radius / std::max(dist * tan_half_fov, 1e-4f);

  MeshHandle fallback_mesh = obj.mesh;
  u32 fallback_level = 0u;
  for (u32 i = 0u; i < count; ++i) {
    const MeshLod &lod = obj.lods[i];
    if (!lod.mesh.IsValid()) {
      continue;
    }
    fallback_mesh = lod.mesh;
    fallback_level = i;

    const bool pass_cov =
        (lod.min_screen_coverage > 0.0f) && (screen_coverage >= lod.min_screen_coverage);
    const bool pass_dist = (lod.max_distance > 0.0f) && (dist <= lod.max_distance);
    const bool unconstrained = (lod.min_screen_coverage <= 0.0f && lod.max_distance <= 0.0f);
    if (pass_cov || pass_dist || unconstrained) {
      if (out_lod_level != nullptr) {
        *out_lod_level = i;
      }
      return lod.mesh;
    }
  }

  if (out_lod_level != nullptr) {
    *out_lod_level = fallback_level;
  }
  return fallback_mesh;
}

} /* namespace mosaic::gfx_3d */
