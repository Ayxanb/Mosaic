#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include <mosaic/gfx/pass.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::gfx_3d {

namespace {

[[nodiscard]] glm::vec4 NormalizePlane(glm::vec4 plane) noexcept {
  const f32 len = glm::length(glm::vec3(plane));
  if (len > 1e-8f) {
    plane /= len;
  }
  return plane;
}

[[nodiscard]] u8 SelectPipelineVariant(const GpuMaterial *mat) noexcept {
  if (mat == nullptr)
    return 0u;
  if (mat->blend_mode == gfx::MaterialBlendMode::Additive)
    return mat->double_sided ? 6u : 5u;
  if (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend)
    return mat->double_sided ? 3u : 2u;
  if (mat->blend_mode == gfx::MaterialBlendMode::Opaque && !mat->double_sided &&
      mat->tessellation_factor > 1.0f && mat->height_bindless != 0u)
    return 4u;
  return mat->double_sided ? 1u : 0u;
}

[[nodiscard]] bool HasValidLocalAabb(const glm::vec3 &local_min,
                                     const glm::vec3 &local_max) noexcept {
  const glm::vec3 extent = local_max - local_min;
  return (extent.x >= 0.0f && extent.y >= 0.0f && extent.z >= 0.0f) &&
         ((extent.x + extent.y + extent.z) > 1e-6f);
}

[[nodiscard]] GpuObjectData BuildGpuObjectData(const RenderObject &obj, const GpuMaterial *mat,
                                               u32 lod_level) noexcept {
  const glm::vec3 albedo = (mat != nullptr) ? glm::vec3(mat->base_color) : glm::vec3{1.0f};
  const f32 base_alpha = (mat != nullptr) ? mat->base_color.a : 1.0f;
  const f32 roughness = (mat != nullptr) ? mat->roughness : 0.5f;
  const f32 metallic = (mat != nullptr) ? mat->metallic : 0.0f;
  const f32 emissive_strength = (mat != nullptr) ? mat->emissive_strength : 0.0f;
  const glm::vec3 emissive_col =
      (mat != nullptr) ? mat->emissive_color : glm::vec3{1.0f, 1.0f, 1.0f};
  const f32 uv_scale = (mat != nullptr) ? mat->uv_scale : 1.0f;
  const f32 normal_scale = (mat != nullptr) ? mat->normal_scale : 1.0f;
  const f32 alpha_cutoff = (mat != nullptr) ? mat->alpha_cutoff : 0.5f;
  const u32 albedo_slot = (mat != nullptr) ? mat->albedo_bindless : 0u;
  const u32 normal_slot = (mat != nullptr) ? mat->normal_bindless : 0u;
  const u32 orm_slot = (mat != nullptr) ? mat->orm_bindless : 0u;
  const u32 sampler_slot = (mat != nullptr) ? mat->sampler_bindless : 0u;
  const u32 custom_data_slot = (mat != nullptr) ? mat->custom_data_slot : 0u;
  const u32 emissive_slot = (mat != nullptr) ? mat->emissive_bindless : 0u;
  const u32 height_slot = (mat != nullptr) ? mat->height_bindless : 0u;
  const f32 disp_scale = (mat != nullptr) ? mat->displacement_scale : 0.0f;
  const f32 tess_factor = (mat != nullptr) ? mat->tessellation_factor : 0.0f;
  const f32 parallax_scale = (mat != nullptr) ? mat->parallax_scale : 0.0f;

  u32 flags = 0u;
  if (mat != nullptr) {
    if (!mat->receive_shadows) {
      flags |= kForwardFlagSkipShadowReceive;
    }
    if (!mat->apply_fog) {
      flags |= kForwardFlagSkipFog;
    }
    if (mat->blend_mode == gfx::MaterialBlendMode::AlphaClip) {
      flags |= kForwardFlagAlphaClip;
    } else if (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
               mat->blend_mode == gfx::MaterialBlendMode::Additive) {
      flags |= kForwardFlagAlphaBlend;
    }
    if (mat->double_sided) {
      flags |= kForwardFlagDoubleSided;
    }
    if (mat->parallax_scale > 0.0f && mat->height_bindless != 0u) {
      flags |= kForwardFlagParallax;
    }
  }

  const u32 transparency_unorm16 =
      static_cast<u32>(std::clamp(1.0f - base_alpha, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 flags_packed = (flags & 0xFFFFu) | ((transparency_unorm16 & 0xFFFFu) << 16u);
  const u32 alpha_cutoff_unorm16 =
      static_cast<u32>(std::clamp(alpha_cutoff, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 emissive_and_cutoff =
      (emissive_slot & 0xFFFFu) | ((alpha_cutoff_unorm16 & 0xFFFFu) << 16u);
  const u32 sampler_and_custom = (sampler_slot & 0xFFFFu) | ((custom_data_slot & 0xFFFFu) << 16u);
  const u32 albedo_and_height = (albedo_slot & 0xFFFFu) | ((height_slot & 0xFFFFu) << 16u);
  const u32 tess_u8 = static_cast<u32>(std::clamp(tess_factor, 0.0f, 64.0f) + 0.5f);
  const f32 packed_disp =
      (tess_factor > 1.0f) ? disp_scale : ((parallax_scale > 0.0f) ? parallax_scale : disp_scale);
  const u32 disp_u16 = static_cast<u32>(std::clamp(packed_disp, 0.0f, 1.0f) * 65535.0f + 0.5f);
  const u32 lod_and_tess =
      (lod_level & 0xFFu) | ((tess_u8 & 0xFFu) << 8u) | ((disp_u16 & 0xFFFFu) << 16u);

  GpuObjectData out{};
  out.model = obj.model;
  out.prev_model = obj.has_prev_model ? obj.prev_model : obj.model;
  out.base_color = glm::vec4(albedo, roughness);
  out.emissive_color = glm::vec4(emissive_col, emissive_strength);
  out.material_params = glm::vec4(0.0f, metallic, uv_scale, normal_scale);
  out.tex_slots = glm::uvec4(albedo_and_height, normal_slot, orm_slot, emissive_and_cutoff);
  out.meta = glm::uvec4(sampler_and_custom, flags_packed, lod_and_tess, obj.prev_skinned_vb_slot);
  return out;
}

} /* namespace */

std::array<glm::vec4, 6> ExtractFrustumPlanesReverseZ(const glm::mat4 &view_proj) noexcept {
  const glm::vec4 row0{view_proj[0][0], view_proj[1][0], view_proj[2][0], view_proj[3][0]};
  const glm::vec4 row1{view_proj[0][1], view_proj[1][1], view_proj[2][1], view_proj[3][1]};
  const glm::vec4 row2{view_proj[0][2], view_proj[1][2], view_proj[2][2], view_proj[3][2]};
  const glm::vec4 row3{view_proj[0][3], view_proj[1][3], view_proj[2][3], view_proj[3][3]};

  return {
      NormalizePlane(row3 + row0), /* Left   (x >= -w) */
      NormalizePlane(row3 - row0), /* Right  (x <=  w) */
      NormalizePlane(row3 + row1), /* Bottom (y >= -w) */
      NormalizePlane(row3 - row1), /* Top    (y <=  w) */
      NormalizePlane(row2),        /* Far    (z >=  0) */
      NormalizePlane(row3 - row2), /* Near   (z <=  w) */
  };
}

std::pair<glm::vec3, glm::vec3> TransformAabb(const glm::vec3 &local_min,
                                              const glm::vec3 &local_max,
                                              const glm::mat4 &model) noexcept {
  const glm::vec3 lo = glm::min(local_min, local_max);
  const glm::vec3 hi = glm::max(local_min, local_max);

  glm::vec3 world_min{model[3][0], model[3][1], model[3][2]};
  glm::vec3 world_max = world_min;

  for (int col = 0; col < 3; ++col) {
    for (int row = 0; row < 3; ++row) {
      const f32 m = model[col][row];
      const f32 a = m * lo[col];
      const f32 b = m * hi[col];
      world_min[row] += std::min(a, b);
      world_max[row] += std::max(a, b);
    }
  }

  return {world_min, world_max};
}

bool IsAabbVisible(const std::array<glm::vec4, 6> &planes, const glm::vec3 &aabb_min,
                   const glm::vec3 &aabb_max) noexcept {
  for (const glm::vec4 &plane : planes) {
    const glm::vec3 p_vertex{
        plane.x >= 0.0f ? aabb_max.x : aabb_min.x,
        plane.y >= 0.0f ? aabb_max.y : aabb_min.y,
        plane.z >= 0.0f ? aabb_max.z : aabb_min.z,
    };
    if (glm::dot(glm::vec3(plane), p_vertex) + plane.w < 0.0f) {
      return false;
    }
  }
  return true;
}

GpuCullPass::GpuCullPass(GpuCullPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), shader_(std::move(other.shader_)),
      default_pipeline_(std::move(other.default_pipeline_)),
      custom_pipeline_(std::exchange(other.custom_pipeline_, rhi::PipelineHandle{})),
      commands_ring_(std::move(other.commands_ring_)),
      objects_ring_(std::move(other.objects_ring_)),
      instances_ring_(std::move(other.instances_ring_)),
      buckets_ring_(std::move(other.buckets_ring_)),
      hzb_info_ring_(std::move(other.hzb_info_ring_)),
      indirect_buffers_(std::move(other.indirect_buffers_)),
      indirect_slots_(std::exchange(other.indirect_slots_, {})),
      draw_count_buffers_(std::move(other.draw_count_buffers_)),
      draw_count_slots_(std::exchange(other.draw_count_slots_, {})),
      frame_cursor_(std::exchange(other.frame_cursor_, 0u)),
      max_commands_(std::exchange(other.max_commands_, 0u)),
      last_batch_count_(std::exchange(other.last_batch_count_, 0u)),
      compacted_active_(std::exchange(other.compacted_active_, false)),
      cascade_active_(std::exchange(other.cascade_active_, false)),
      scratch_commands_(std::move(other.scratch_commands_)),
      graph_commands_(std::move(other.graph_commands_)),
      scratch_objects_(std::move(other.scratch_objects_)),
      scratch_instances_(std::move(other.scratch_instances_)),
      scratch_bucket_infos_(std::move(other.scratch_bucket_infos_)),
      opaque_buckets_(std::move(other.opaque_buckets_)),
      transparent_buckets_(std::move(other.transparent_buckets_)),
      cascade_buckets_(std::move(other.cascade_buckets_)),
      scratch_sort_(std::move(other.scratch_sort_)),
      scratch_shadow_(std::move(other.scratch_shadow_)),
      scratch_base_buckets_(std::move(other.scratch_base_buckets_)) {
  other.scratch_commands_.clear();
  other.scratch_objects_.clear();
  other.scratch_instances_.clear();
  other.scratch_bucket_infos_.clear();
  other.opaque_buckets_.clear();
  other.transparent_buckets_.clear();
  for (auto &cb : other.cascade_buckets_) {
    cb.clear();
  }
}

GpuCullPass &GpuCullPass::operator=(GpuCullPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    shader_ = std::move(other.shader_);
    default_pipeline_ = std::move(other.default_pipeline_);
    custom_pipeline_ = std::exchange(other.custom_pipeline_, rhi::PipelineHandle{});
    commands_ring_ = std::move(other.commands_ring_);
    objects_ring_ = std::move(other.objects_ring_);
    instances_ring_ = std::move(other.instances_ring_);
    buckets_ring_ = std::move(other.buckets_ring_);
    hzb_info_ring_ = std::move(other.hzb_info_ring_);
    indirect_buffers_ = std::move(other.indirect_buffers_);
    indirect_slots_ = std::exchange(other.indirect_slots_, {});
    draw_count_buffers_ = std::move(other.draw_count_buffers_);
    draw_count_slots_ = std::exchange(other.draw_count_slots_, {});
    frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
    max_commands_ = std::exchange(other.max_commands_, 0u);
    last_batch_count_ = std::exchange(other.last_batch_count_, 0u);
    compacted_active_ = std::exchange(other.compacted_active_, false);
    cascade_active_ = std::exchange(other.cascade_active_, false);
    scratch_commands_ = std::move(other.scratch_commands_);
    graph_commands_ = std::move(other.graph_commands_);
    scratch_objects_ = std::move(other.scratch_objects_);
    scratch_instances_ = std::move(other.scratch_instances_);
    scratch_bucket_infos_ = std::move(other.scratch_bucket_infos_);
    opaque_buckets_ = std::move(other.opaque_buckets_);
    transparent_buckets_ = std::move(other.transparent_buckets_);
    cascade_buckets_ = std::move(other.cascade_buckets_);
    scratch_sort_ = std::move(other.scratch_sort_);
    scratch_shadow_ = std::move(other.scratch_shadow_);
    scratch_base_buckets_ = std::move(other.scratch_base_buckets_);
    other.scratch_commands_.clear();
    other.scratch_objects_.clear();
    other.scratch_instances_.clear();
    other.scratch_bucket_infos_.clear();
    other.opaque_buckets_.clear();
    other.transparent_buckets_.clear();
    for (auto &cb : other.cascade_buckets_) {
      cb.clear();
    }
  }
  return *this;
}

GpuCullPass::~GpuCullPass() noexcept { Destroy(); }

Result<GpuCullPass> GpuCullPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                        const GpuCullDesc &desc) {
  const std::string_view shader_spv_path = desc.shader_path;
  const u32 max_commands = desc.max_commands;
  if (shader_spv_path.empty()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::Create: shader_path must not be empty",
    });
  }
  if (max_commands == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::Create: max_commands must be greater than zero",
    });
  }

  auto shader_res = gfx::LoadShaderModule(device, &assets, shader_spv_path,
                                          rhi::ShaderStage::Compute, sizeof(GpuCullPush));
  if (!shader_res) {
    return std::unexpected(shader_res.error());
  }

  GpuCullPass pass;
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

  if (auto hzb_res = pass.hzb_info_ring_.Create(device, 1u, "GpuCullHzbInfo"); !hzb_res) {
    return std::unexpected(hzb_res.error());
  }

  if (auto grow_res = pass.EnsureCapacity(device, max_commands); !grow_res) {
    return std::unexpected(grow_res.error());
  }
  return pass;
}

namespace {

/* Zeroes the per-bucket atomic draw counts before a cull dispatch adds to them. */
[[nodiscard]] VoidResult ClearDrawCounts(rhi::CommandEncoder &enc, rhi::BufferHandle counts,
                                         u64 bytes) {
  /* Waits for an earlier cull's writes to, and indirect reads of, this ring buffer. */
  MOSAIC_TRY(enc.Barrier(rhi::BufferBarrier{
      .buffer = counts,
      .before = {rhi::PipelineStage::Compute | rhi::PipelineStage::Indirect,
                 rhi::AccessFlags::ShaderWrite | rhi::AccessFlags::IndirectRead},
      .after = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .size = bytes,
  }));
  MOSAIC_TRY(enc.FillBuffer(counts, 0u, bytes, 0u));
  return enc.Barrier(rhi::BufferBarrier{
      .buffer = counts,
      .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .after = {rhi::PipelineStage::Compute,
                rhi::AccessFlags::ShaderRead | rhi::AccessFlags::ShaderWrite},
      .size = bytes,
  });
}

} /* namespace */

GpuInstanceData MakeGpuInstance(const RenderObject &object, u32 object_index) noexcept {
  return {.model = object.model,
          .prev_model = object.has_prev_model ? object.prev_model : object.model,
          .object_index = object_index,
          .prev_skinned_vb_slot = object.prev_skinned_vb_slot};
}

VoidResult GpuCullPass::EnsureCapacity(rhi::RhiDevice &device, u32 required_commands) {
  if (required_commands <= max_commands_ && commands_ring_.IsValid() && objects_ring_.IsValid() &&
      instances_ring_.IsValid() && buckets_ring_.IsValid()) {
    return {};
  }

  u32 new_capacity = std::max(max_commands_, 64u);
  if (max_commands_ == 0u) {
    new_capacity = required_commands;
  } else {
    while (new_capacity < required_commands) {
      if (new_capacity > (std::numeric_limits<u32>::max() / 2u)) {
        new_capacity = required_commands;
        break;
      }
      new_capacity *= 2u;
    }
  }

  gfx::UploadStorageRing<GpuCullCommand, kFramesInFlight> new_ring{};
  if (auto ring_res = new_ring.Create(device, new_capacity, "GpuCullCommandsBuffer"); !ring_res) {
    return std::unexpected(ring_res.error());
  }

  gfx::UploadStorageRing<GpuObjectData, kFramesInFlight> new_objects{};
  if (auto obj_res = new_objects.Create(device, new_capacity, "GpuCullObjectsBuffer"); !obj_res) {
    new_ring.Destroy(device);
    return std::unexpected(obj_res.error());
  }

  gfx::UploadStorageRing<GpuInstanceData, kFramesInFlight> new_instances{};
  if (auto inst_res = new_instances.Create(device, new_capacity, "GpuCullInstancesBuffer");
      !inst_res) {
    new_objects.Destroy(device);
    new_ring.Destroy(device);
    return std::unexpected(inst_res.error());
  }

  gfx::UploadStorageRing<GpuCullBucketInfo, kFramesInFlight> new_buckets{};
  if (auto bkt_res = new_buckets.Create(device, new_capacity, "GpuCullBucketsBuffer"); !bkt_res) {
    new_instances.Destroy(device);
    new_objects.Destroy(device);
    new_ring.Destroy(device);
    return std::unexpected(bkt_res.error());
  }

  rhi::BufferDesc ind_desc{};
  ind_desc.size = static_cast<u64>(new_capacity) * sizeof(GpuIndirectDrawCommand);
  ind_desc.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect;
  ind_desc.memory = rhi::MemoryAccess::Device;
  ind_desc.debug_name = "GpuCullIndirectBuffer";

  rhi::BufferDesc cnt_desc{};
  cnt_desc.size = static_cast<u64>(new_capacity) * sizeof(u32);
  cnt_desc.usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect |
                   rhi::BufferUsage::TransferSource | rhi::BufferUsage::TransferDestination;
  cnt_desc.memory = rhi::MemoryAccess::Device;
  cnt_desc.debug_name = "GpuCullDrawCountBuffer";

  std::array<gfx::MovableHandle<rhi::BufferHandle>, kFramesInFlight> new_indirects{};
  std::array<u32, kFramesInFlight> new_slots{};
  std::array<gfx::MovableHandle<rhi::BufferHandle>, kFramesInFlight> new_counts{};
  std::array<u32, kFramesInFlight> new_count_slots{};

  auto cleanup_partial = [&](u32 count) {
    for (u32 j = 0u; j < count; ++j) {
      new_indirects[j].Destroy(device);
      new_counts[j].Destroy(device);
    }
    new_buckets.Destroy(device);
    new_instances.Destroy(device);
    new_objects.Destroy(device);
    new_ring.Destroy(device);
  };

  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto ind_res = device.CreateBuffer(ind_desc);
    if (!ind_res) {
      cleanup_partial(i);
      return std::unexpected(ind_res.error());
    }
    new_indirects[i] = *ind_res;

    auto ind_slot_res =
        device.GetBindlessIndex(new_indirects[i].Get(), rhi::DescriptorTable::StorageBuffer);
    if (!ind_slot_res) {
      cleanup_partial(i + 1u);
      return std::unexpected(ind_slot_res.error());
    }
    new_slots[i] = *ind_slot_res;

    auto cnt_res = device.CreateBuffer(cnt_desc);
    if (!cnt_res) {
      cleanup_partial(i + 1u);
      return std::unexpected(cnt_res.error());
    }
    new_counts[i] = *cnt_res;

    auto cnt_slot_res =
        device.GetBindlessIndex(new_counts[i].Get(), rhi::DescriptorTable::StorageBuffer);
    if (!cnt_slot_res) {
      cleanup_partial(i + 1u);
      return std::unexpected(cnt_slot_res.error());
    }
    new_count_slots[i] = *cnt_slot_res;
  }

  /* Retire old buffers cleanly via deferred RhiDevice destruction. */
  commands_ring_.Destroy(device);
  objects_ring_.Destroy(device);
  instances_ring_.Destroy(device);
  buckets_ring_.Destroy(device);
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    indirect_buffers_[i].Destroy(device);
    draw_count_buffers_[i].Destroy(device);
  }

  commands_ring_ = std::move(new_ring);
  objects_ring_ = std::move(new_objects);
  instances_ring_ = std::move(new_instances);
  buckets_ring_ = std::move(new_buckets);
  indirect_buffers_ = std::move(new_indirects);
  indirect_slots_ = new_slots;
  draw_count_buffers_ = std::move(new_counts);
  draw_count_slots_ = new_count_slots;
  max_commands_ = new_capacity;
  frame_cursor_ = 0u;
  return {};
}

void GpuCullPass::Release(rhi::RhiDevice &device) noexcept {
  commands_ring_.Destroy(device);
  objects_ring_.Destroy(device);
  instances_ring_.Destroy(device);
  buckets_ring_.Destroy(device);
  hzb_info_ring_.Destroy(device);
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    indirect_buffers_[i].Destroy(device);
    indirect_slots_[i] = 0u;
    draw_count_buffers_[i].Destroy(device);
    draw_count_slots_[i] = 0u;
  }
  default_pipeline_.Destroy(device);
  shader_.Destroy(device);
  custom_pipeline_ = rhi::PipelineHandle{};
  frame_cursor_ = 0u;
  max_commands_ = 0u;
  last_batch_count_ = 0u;
  compacted_active_ = false;
  cascade_active_ = false;
  scratch_commands_.clear();
  scratch_objects_.clear();
  scratch_instances_.clear();
  scratch_bucket_infos_.clear();
  scratch_sort_.clear();
  scratch_shadow_.clear();
  scratch_base_buckets_.clear();
  opaque_buckets_.clear();
  transparent_buckets_.clear();
  for (auto &cb : cascade_buckets_) {
    cb.clear();
  }
  device_ = nullptr;
}

void GpuCullPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

void GpuCullPass::SetCustomPipeline(rhi::PipelineHandle custom_pipeline) noexcept {
  custom_pipeline_ = custom_pipeline;
}

Result<u32> GpuCullPass::DispatchGpuDriven(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                           const GpuScene &scene, const glm::mat4 &view_proj,
                                           const glm::vec3 &cam_pos, f32 fovy_rad,
                                           const GpuHzbInput &hzb, u32 layer_mask,
                                           bool record_timestamp) {
  if (!IsValid()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::DispatchGpuDriven: pass is not initialized",
    });
  }

  opaque_buckets_.clear();
  transparent_buckets_.clear();
  scratch_commands_.clear();
  scratch_objects_.clear();
  scratch_instances_.clear();
  scratch_bucket_infos_.clear();
  compacted_active_ = false;

  const auto &queue = scene.Queue();
  const auto &instanced = scene.InstancedBatches();
  if (queue.empty() && instanced.empty()) {
    last_batch_count_ = 0u;
    return 0u;
  }

  std::size_t total_instanced_count = 0u;
  for (const InstancedBatch &b : instanced) {
    total_instanced_count += b.transforms.size();
  }
  scratch_sort_.clear();
  scratch_sort_.reserve(queue.size() + total_instanced_count);

  for (u32 obj_idx = 0u; obj_idx < static_cast<u32>(queue.size()); ++obj_idx) {
    const RenderObject &obj = queue[obj_idx];
    if ((obj.layer_mask & layer_mask) == 0u)
      continue;
    u32 lod_level = 0u;
    const MeshHandle resolved_mesh = SelectLodMesh(obj, scene, cam_pos, fovy_rad, &lod_level);
    const GpuMesh *mesh = scene.GetMesh(resolved_mesh);
    if (mesh == nullptr || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u)
      continue;
    const GpuMaterial *mat = scene.GetMaterial(obj.material);
    const u8 variant = SelectPipelineVariant(mat);
    const glm::vec3 delta = glm::vec3(obj.model[3]) - cam_pos;
    scratch_sort_.push_back(SortObj{
        .obj_idx = obj_idx,
        .lod_level = lod_level,
        .resolved_mesh = resolved_mesh,
        .mesh = mesh,
        .mat = mat,
        .custom_pipeline = mat ? mat->custom_pipeline : rhi::PipelineHandle{},
        .variant = variant,
        .is_transparent = (variant == 2u || variant == 3u || variant == 5u || variant == 6u),
        .alpha_clip = mat && mat->blend_mode == gfx::MaterialBlendMode::AlphaClip,
        .is_instanced = false,
        .dist_sq = glm::dot(delta, delta),
    });
  }

  for (u32 b_idx = 0u; b_idx < static_cast<u32>(instanced.size()); ++b_idx) {
    const InstancedBatch &batch = instanced[b_idx];
    if ((batch.layer_mask & layer_mask) == 0u || batch.transforms.empty())
      continue;
    const GpuMesh *mesh = scene.GetMesh(batch.mesh);
    if (mesh == nullptr || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u)
      continue;
    const GpuMaterial *mat = scene.GetMaterial(batch.material);
    const u8 variant = SelectPipelineVariant(mat);
    const bool is_trans = (variant == 2u || variant == 3u || variant == 5u || variant == 6u);
    const bool alpha_clip = mat && mat->blend_mode == gfx::MaterialBlendMode::AlphaClip;
    const rhi::PipelineHandle custom_pipe = mat ? mat->custom_pipeline : rhi::PipelineHandle{};
    for (u32 inst_i = 0u; inst_i < static_cast<u32>(batch.transforms.size()); ++inst_i) {
      const glm::vec3 delta = glm::vec3(batch.transforms[inst_i][3]) - cam_pos;
      scratch_sort_.push_back(SortObj{
          .batch_idx = b_idx,
          .instance_idx = inst_i,
          .resolved_mesh = batch.mesh,
          .mesh = mesh,
          .mat = mat,
          .custom_pipeline = custom_pipe,
          .variant = variant,
          .is_transparent = is_trans,
          .alpha_clip = alpha_clip,
          .is_instanced = true,
          .dist_sq = glm::dot(delta, delta),
      });
    }
  }

  if (scratch_sort_.empty()) {
    last_batch_count_ = 0u;
    return 0u;
  }

  std::sort(scratch_sort_.begin(), scratch_sort_.end(),
            [](const SortObj &a, const SortObj &b) noexcept {
              if (a.is_transparent != b.is_transparent)
                return !a.is_transparent;
              if (a.is_transparent && a.dist_sq != b.dist_sq)
                return a.dist_sq > b.dist_sq;
              if (a.custom_pipeline.Bits() != b.custom_pipeline.Bits())
                return a.custom_pipeline.Bits() < b.custom_pipeline.Bits();
              if (a.variant != b.variant)
                return a.variant < b.variant;
              if (a.mesh->vertex_buffer.Bits() != b.mesh->vertex_buffer.Bits())
                return a.mesh->vertex_buffer.Bits() < b.mesh->vertex_buffer.Bits();
              if (a.mesh->index_buffer.Bits() != b.mesh->index_buffer.Bits())
                return a.mesh->index_buffer.Bits() < b.mesh->index_buffer.Bits();
              return a.dist_sq < b.dist_sq;
            });

  const u32 total_objects = static_cast<u32>(scratch_sort_.size());
  MOSAIC_TRY(EnsureCapacity(device, total_objects));

  scratch_commands_.reserve(total_objects);
  scratch_objects_.reserve(queue.size() + instanced.size());
  scratch_instances_.reserve(total_objects);
  std::vector<u32> batch_obj_indices(instanced.size(), std::numeric_limits<u32>::max());

  u32 bucket_idx = 0u;
  for (std::size_t i = 0u; i < scratch_sort_.size();) {
    const SortObj &first = scratch_sort_[i];
    const u32 indirect_base = static_cast<u32>(i);
    std::size_t j = i + 1u;
    f32 accum_dist_sq = first.dist_sq;
    u64 accum_indices = static_cast<u64>(first.mesh->index_count);
    bool bucket_alpha_clip = first.alpha_clip;
    while (!first.is_transparent && j < scratch_sort_.size()) {
      const SortObj &cand = scratch_sort_[j];
      if (cand.is_transparent != first.is_transparent ||
          cand.custom_pipeline != first.custom_pipeline || cand.variant != first.variant ||
          cand.mesh->vertex_buffer != first.mesh->vertex_buffer ||
          cand.mesh->index_buffer != first.mesh->index_buffer)
        break;
      bucket_alpha_clip = bucket_alpha_clip || cand.alpha_clip;
      accum_dist_sq += cand.dist_sq;
      accum_indices += static_cast<u64>(cand.mesh->index_count);
      ++j;
    }

    const u32 group_count = static_cast<u32>(j - i);
    scratch_bucket_infos_.push_back({indirect_base, bucket_idx});
    GpuDrawBucket bucket{
        .mesh = first.resolved_mesh,
        .vertex_buffer = first.mesh->vertex_buffer,
        .index_buffer = first.mesh->index_buffer,
        .vertex_buffer_slot = first.mesh->vertex_buffer_slot,
        .custom_pipeline = first.custom_pipeline,
        .pipeline_variant = first.variant,
        .indirect_base = indirect_base,
        .max_draws = group_count,
        .draw_count_index = bucket_idx,
        .index_count = first.mesh->index_count,
        .total_indices = accum_indices,
        .is_transparent = first.is_transparent,
        .has_alpha_clip = bucket_alpha_clip,
        .sort_dist_sq = accum_dist_sq / static_cast<f32>(group_count),
    };
    (first.is_transparent ? transparent_buckets_ : opaque_buckets_).push_back(bucket);

    for (std::size_t k = i; k < j; ++k) {
      const SortObj &item = scratch_sort_[k];
      u32 gpu_obj_index = 0u;
      GpuInstanceData instance{};
      if (!item.is_instanced) {
        const RenderObject &obj = queue[item.obj_idx];
        gpu_obj_index = static_cast<u32>(scratch_objects_.size());
        scratch_objects_.push_back(BuildGpuObjectData(obj, item.mat, item.lod_level));
        instance = MakeGpuInstance(obj, gpu_obj_index);
      } else {
        const InstancedBatch &batch = instanced[item.batch_idx];
        if (batch_obj_indices[item.batch_idx] == std::numeric_limits<u32>::max()) {
          RenderObject stub{};
          stub.mesh = batch.mesh;
          stub.material = batch.material;
          batch_obj_indices[item.batch_idx] = static_cast<u32>(scratch_objects_.size());
          scratch_objects_.push_back(BuildGpuObjectData(stub, item.mat, 0u));
        }
        gpu_obj_index = batch_obj_indices[item.batch_idx];
        instance.model = batch.transforms[item.instance_idx];
        instance.prev_model = (item.instance_idx < batch.prev_transforms.size())
                                  ? batch.prev_transforms[item.instance_idx]
                                  : instance.model;
        instance.object_index = gpu_obj_index;
      }
      const glm::mat4 model = instance.model;
      const u32 inst_index = static_cast<u32>(scratch_instances_.size());
      scratch_instances_.push_back(instance);
      const auto [world_min, world_max] =
          TransformAabb(item.mesh->aabb_min, item.mesh->aabb_max, model);
      const glm::vec3 disp_pad((item.variant == 4u && item.mat != nullptr)
                                   ? std::max(item.mat->displacement_scale, 0.0f)
                                   : 0.0f);
      scratch_commands_.push_back(GpuCullCommand{
          .aabb_min = world_min - disp_pad,
          .index_count = item.mesh->index_count,
          .aabb_max = world_max + disp_pad,
          .first_index = item.mesh->first_index,
          .vertex_offset = item.mesh->vertex_offset,
          .first_instance = inst_index,
          .instance_count = 1u,
          .padding = bucket_idx,
      });
    }

    ++bucket_idx;
    i = j;
  }

  /* Sort opaque buckets front-to-back and transparent buckets back-to-front. */
  std::sort(opaque_buckets_.begin(), opaque_buckets_.end(),
            [](const GpuDrawBucket &a, const GpuDrawBucket &b) noexcept {
              if (a.custom_pipeline.Bits() != b.custom_pipeline.Bits()) {
                return a.custom_pipeline.Bits() < b.custom_pipeline.Bits();
              }
              if (a.pipeline_variant != b.pipeline_variant) {
                return a.pipeline_variant < b.pipeline_variant;
              }
              return a.sort_dist_sq < b.sort_dist_sq;
            });
  std::sort(transparent_buckets_.begin(), transparent_buckets_.end(),
            [](const GpuDrawBucket &a, const GpuDrawBucket &b) noexcept {
              return a.sort_dist_sq > b.sort_dist_sq;
            });

  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle cmd_buf = commands_ring_.Buffer(next);
  const rhi::BufferHandle obj_buf = objects_ring_.Buffer(next);
  const rhi::BufferHandle inst_buf = instances_ring_.Buffer(next);
  const rhi::BufferHandle bkt_buf = buckets_ring_.Buffer(next);
  const rhi::BufferHandle hzb_buf = hzb_info_ring_.Buffer(next);
  const rhi::BufferHandle ind_buf = indirect_buffers_[next].Get();
  const rhi::BufferHandle cnt_buf = draw_count_buffers_[next].Get();

  const u32 cmd_slot = commands_ring_.BindlessSlot(next);
  const u32 bkt_slot = buckets_ring_.BindlessSlot(next);
  const u32 hzb_info_slot = hzb_info_ring_.BindlessSlot(next);
  const u32 ind_slot = indirect_slots_[next];
  const u32 cnt_slot = draw_count_slots_[next];

  if (auto r = commands_ring_.WriteSlot(device, next, scratch_commands_); !r) {
    return std::unexpected(r.error());
  }
  if (auto r = objects_ring_.WriteSlot(device, next, scratch_objects_); !r) {
    return std::unexpected(r.error());
  }
  if (auto r = instances_ring_.WriteSlot(device, next, scratch_instances_); !r) {
    return std::unexpected(r.error());
  }
  if (auto r = buckets_ring_.WriteSlot(device, next, scratch_bucket_infos_); !r) {
    return std::unexpected(r.error());
  }

  GpuHzbCullInfo hzb_info{};
  hzb_info.view_proj = hzb.prev_view_proj;
  hzb_info.hzb_base_size = hzb.base_size;
  hzb_info.mip_count = hzb.valid ? std::min(hzb.mip_count, kMaxHzbPyramidMips) : 0u;
  hzb_info.buckets_slot = bkt_slot;
  hzb_info.mip_slots = hzb.mip_slots;
  if (auto r =
          hzb_info_ring_.WriteSlot(device, next, std::span<const GpuHzbCullInfo, 1>{&hzb_info, 1u});
      !r) {
    return std::unexpected(r.error());
  }

  gfx::ScopedGpuTimestamp cull_ts(enc, "GpuCullPass", record_timestamp);

  (void)enc.UseResource(cmd_buf);
  (void)enc.UseResource(obj_buf);
  (void)enc.UseResource(inst_buf);
  (void)enc.UseResource(bkt_buf);
  (void)enc.UseResource(hzb_buf);
  (void)enc.UseResource(ind_buf);
  (void)enc.UseResource(cnt_buf);

  MOSAIC_TRY(ClearDrawCounts(enc, cnt_buf, scratch_bucket_infos_.size() * sizeof(u32)));

  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  const bool use_hzb = hzb.valid && hzb.mip_count > 0u && hzb.sampler_slot != 0u;
  GpuCullPush push{};
  push.planes = ExtractFrustumPlanesReverseZ(view_proj);
  push.commands_slot = cmd_slot;
  push.draws_slot = ind_slot;
  push.batch_count = total_objects;
  /* bit 0: use_hzb, bit 1: compact_enabled (1), bits 16..31: draw_count_slot. */
  push.use_hzb = (use_hzb ? 1u : 0u) | 2u | ((cnt_slot & 0xFFFFu) << 16u);
  /* low 16 bits: hzb_sampler_slot, high 16 bits: hzb_info_slot. */
  push.hzb_sampler_slot = (hzb.sampler_slot & 0xFFFFu) | ((hzb_info_slot & 0xFFFFu) << 16u);
  push.frame_slot = 0u;

  if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
    return std::unexpected(pc_res.error());
  }

  const u32 groups_x = (total_objects + 63u) / 64u;
  if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
    return std::unexpected(disp_res.error());
  }

  const std::array<rhi::BufferBarrier, 2> post_bars = {
      rhi::BufferBarrier{
          .buffer = ind_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
      rhi::BufferBarrier{
          .buffer = cnt_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
  };
  rhi::Barriers barriers{};
  barriers.buffers = post_bars;
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }

  frame_cursor_ = next;
  last_batch_count_ = total_objects;
  compacted_active_ = true;
  cascade_active_ = false;
  return total_objects;
}

Result<u32> GpuCullPass::DispatchShadowCascades(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                                const GpuScene &scene,
                                                const CascadeShadowData &cascades, u32 layer_mask,
                                                bool record_timestamp) {
  if (!IsValid()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::DispatchShadowCascades: pass is not initialized",
    });
  }

  for (auto &cb : cascade_buckets_) {
    cb.clear();
  }
  scratch_commands_.clear();
  scratch_objects_.clear();
  scratch_instances_.clear();
  scratch_bucket_infos_.clear();
  cascade_active_ = false;

  std::vector<RenderObject> queue = scene.Queue();
  const auto &instanced = scene.InstancedBatches();
  for (RenderObject &obj : queue) {
    obj.mesh = SelectLodMesh(obj, scene, cascades.camera_pos, cascades.fovy_rad);
  }
  if (queue.empty() && instanced.empty()) {
    last_batch_count_ = 0u;
    return 0u;
  }

  constexpr glm::vec3 kCascadeCullEpsilon{0.05f, 0.05f, 0.05f};
  const f32 min_c0_radius = cascades.texel_sizes[0] * 1.5f;

  std::size_t total_instanced_count = 0u;
  for (const InstancedBatch &b : instanced) {
    total_instanced_count += b.transforms.size();
  }
  auto &items = scratch_shadow_;
  items.clear();
  items.reserve(queue.size() + total_instanced_count);
  for (u32 obj_idx = 0u; obj_idx < static_cast<u32>(queue.size()); ++obj_idx) {
    const RenderObject &obj = queue[obj_idx];
    if (!obj.casts_shadow || (obj.layer_mask & layer_mask) == 0u)
      continue;
    const GpuMesh *mesh = scene.GetMesh(obj.mesh);
    if (mesh == nullptr || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u)
      continue;
    const GpuMaterial *mat = scene.GetMaterial(obj.material);
    if (mat != nullptr && (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
                           mat->blend_mode == gfx::MaterialBlendMode::Additive))
      continue;
    glm::vec3 world_min{};
    glm::vec3 world_max{};
    if (HasValidLocalAabb(mesh->aabb_min, mesh->aabb_max)) {
      const auto [wmin, wmax] = TransformAabb(mesh->aabb_min, mesh->aabb_max, obj.model);
      if (0.5f * glm::length(wmax - wmin) < min_c0_radius)
        continue;
      world_min = wmin - kCascadeCullEpsilon;
      world_max = wmax + kCascadeCullEpsilon;
    } else {
      const glm::vec3 center(obj.model[3]);
      world_min = center - glm::vec3{1e4f};
      world_max = center + glm::vec3{1e4f};
    }
    u8 variant = 0u;
    if (mat != nullptr && mat->blend_mode == gfx::MaterialBlendMode::AlphaClip &&
        mat->alpha_cutoff > 0.0f && mat->albedo_bindless != 0u && mat->sampler_bindless != 0u) {
      variant = mat->double_sided ? 2u : 1u;
    }
    items.push_back(ShadowItem{
        .obj_idx = obj_idx,
        .mesh = mesh,
        .mat = mat,
        .variant = variant,
        .is_instanced = false,
        .world_min = world_min,
        .world_max = world_max,
    });
  }

  for (u32 b_idx = 0u; b_idx < static_cast<u32>(instanced.size()); ++b_idx) {
    const InstancedBatch &batch = instanced[b_idx];
    if (!batch.casts_shadow || (batch.layer_mask & layer_mask) == 0u || batch.transforms.empty())
      continue;
    const GpuMesh *mesh = scene.GetMesh(batch.mesh);
    if (mesh == nullptr || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u)
      continue;
    const GpuMaterial *mat = scene.GetMaterial(batch.material);
    if (mat != nullptr && (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
                           mat->blend_mode == gfx::MaterialBlendMode::Additive))
      continue;
    u8 variant = 0u;
    if (mat != nullptr && mat->blend_mode == gfx::MaterialBlendMode::AlphaClip &&
        mat->alpha_cutoff > 0.0f && mat->albedo_bindless != 0u && mat->sampler_bindless != 0u) {
      variant = mat->double_sided ? 2u : 1u;
    }
    const bool valid_aabb = HasValidLocalAabb(mesh->aabb_min, mesh->aabb_max);
    for (u32 inst_i = 0u; inst_i < static_cast<u32>(batch.transforms.size()); ++inst_i) {
      const glm::mat4 &xform = batch.transforms[inst_i];
      glm::vec3 world_min{};
      glm::vec3 world_max{};
      if (valid_aabb) {
        const auto [wmin, wmax] = TransformAabb(mesh->aabb_min, mesh->aabb_max, xform);
        if (0.5f * glm::length(wmax - wmin) < min_c0_radius)
          continue;
        world_min = wmin - kCascadeCullEpsilon;
        world_max = wmax + kCascadeCullEpsilon;
      } else {
        const glm::vec3 center(xform[3]);
        world_min = center - glm::vec3{1e4f};
        world_max = center + glm::vec3{1e4f};
      }
      items.push_back(ShadowItem{
          .batch_idx = b_idx,
          .instance_idx = inst_i,
          .mesh = mesh,
          .mat = mat,
          .variant = variant,
          .is_instanced = true,
          .world_min = world_min,
          .world_max = world_max,
      });
    }
  }

  if (items.empty()) {
    last_batch_count_ = 0u;
    return 0u;
  }

  std::sort(items.begin(), items.end(), [](const ShadowItem &a, const ShadowItem &b) noexcept {
    if (a.variant != b.variant)
      return a.variant < b.variant;
    if (a.mesh->vertex_buffer.Bits() != b.mesh->vertex_buffer.Bits())
      return a.mesh->vertex_buffer.Bits() < b.mesh->vertex_buffer.Bits();
    return a.mesh->index_buffer.Bits() < b.mesh->index_buffer.Bits();
  });

  const u32 total_objects = static_cast<u32>(items.size());
  MOSAIC_TRY(EnsureCapacity(device, total_objects * 4u));
  scratch_commands_.reserve(total_objects);
  scratch_objects_.reserve(queue.size() + instanced.size());
  scratch_instances_.reserve(total_objects);
  std::vector<u32> batch_obj_indices(instanced.size(), std::numeric_limits<u32>::max());

  auto &base_buckets = scratch_base_buckets_;
  base_buckets.clear();
  u32 local_bucket = 0u;
  for (std::size_t i = 0u; i < items.size();) {
    const ShadowItem &first = items[i];
    std::size_t j = i + 1u;
    u64 accum_indices = static_cast<u64>(first.mesh->index_count);
    while (j < items.size() && items[j].variant == first.variant &&
           items[j].mesh->vertex_buffer == first.mesh->vertex_buffer &&
           items[j].mesh->index_buffer == first.mesh->index_buffer) {
      accum_indices += static_cast<u64>(items[j].mesh->index_count);
      ++j;
    }
    const u32 group_count = static_cast<u32>(j - i);
    base_buckets.push_back(ShadowBaseBucket{
        .indirect_offset = static_cast<u32>(i),
        .max_draws = group_count,
        .index_count = first.mesh->index_count,
        .vb_slot = first.mesh->vertex_buffer_slot,
        .variant = first.variant,
        .vb = first.mesh->vertex_buffer,
        .ib = first.mesh->index_buffer,
        .total_indices = accum_indices,
    });
    for (std::size_t k = i; k < j; ++k) {
      const ShadowItem &it = items[k];
      u32 gpu_obj_index = 0u;
      glm::mat4 model{1.0f};
      if (!it.is_instanced) {
        const RenderObject &obj = queue[it.obj_idx];
        gpu_obj_index = static_cast<u32>(scratch_objects_.size());
        scratch_objects_.push_back(BuildGpuObjectData(obj, it.mat, 0u));
        model = obj.model;
      } else {
        const InstancedBatch &batch = instanced[it.batch_idx];
        if (batch_obj_indices[it.batch_idx] == std::numeric_limits<u32>::max()) {
          RenderObject stub{};
          stub.mesh = batch.mesh;
          stub.material = batch.material;
          batch_obj_indices[it.batch_idx] = static_cast<u32>(scratch_objects_.size());
          scratch_objects_.push_back(BuildGpuObjectData(stub, it.mat, 0u));
        }
        gpu_obj_index = batch_obj_indices[it.batch_idx];
        model = batch.transforms[it.instance_idx];
      }
      const u32 inst_index = static_cast<u32>(scratch_instances_.size());
      scratch_instances_.push_back(GpuInstanceData{
          .model = model,
          .prev_model = model,
          .object_index = gpu_obj_index,
      });
      scratch_commands_.push_back(GpuCullCommand{
          .aabb_min = it.world_min,
          .index_count = it.mesh->index_count,
          .aabb_max = it.world_max,
          .first_index = it.mesh->first_index,
          .vertex_offset = it.mesh->vertex_offset,
          .first_instance = inst_index,
          .instance_count = 1u,
          .padding = local_bucket,
      });
    }
    ++local_bucket;
    i = j;
  }

  const u32 num_buckets = static_cast<u32>(base_buckets.size());
  scratch_bucket_infos_.reserve(static_cast<size_t>(num_buckets) * 4u);
  for (u32 c = 0u; c < 4u; ++c) {
    cascade_buckets_[c].reserve(num_buckets);
    for (u32 b = 0u; b < num_buckets; ++b) {
      const ShadowBaseBucket &bb = base_buckets[b];
      const u32 ind_base = c * total_objects + bb.indirect_offset;
      const u32 cnt_idx = c * num_buckets + b;
      scratch_bucket_infos_.push_back(GpuCullBucketInfo{
          .indirect_base = ind_base,
          .draw_count_index = cnt_idx,
      });
      cascade_buckets_[c].push_back(GpuDrawBucket{
          .vertex_buffer = bb.vb,
          .index_buffer = bb.ib,
          .vertex_buffer_slot = bb.vb_slot,
          .pipeline_variant = bb.variant,
          .indirect_base = ind_base,
          .max_draws = bb.max_draws,
          .draw_count_index = cnt_idx,
          .index_count = bb.index_count,
          .total_indices = bb.total_indices,
      });
    }
  }

  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle cmd_buf = commands_ring_.Buffer(next);
  const rhi::BufferHandle obj_buf = objects_ring_.Buffer(next);
  const rhi::BufferHandle inst_buf = instances_ring_.Buffer(next);
  const rhi::BufferHandle bkt_buf = buckets_ring_.Buffer(next);
  const rhi::BufferHandle hzb_buf = hzb_info_ring_.Buffer(next);
  const rhi::BufferHandle ind_buf = indirect_buffers_[next].Get();
  const rhi::BufferHandle cnt_buf = draw_count_buffers_[next].Get();

  if (auto r = commands_ring_.WriteSlot(device, next, scratch_commands_); !r) {
    return std::unexpected(r.error());
  }
  if (auto r = objects_ring_.WriteSlot(device, next, scratch_objects_); !r) {
    return std::unexpected(r.error());
  }
  if (auto r = instances_ring_.WriteSlot(device, next, scratch_instances_); !r) {
    return std::unexpected(r.error());
  }
  if (auto r = buckets_ring_.WriteSlot(device, next, scratch_bucket_infos_); !r) {
    return std::unexpected(r.error());
  }

  GpuHzbCullInfo hzb_info{};
  hzb_info.buckets_slot = buckets_ring_.BindlessSlot(next);
  if (auto r =
          hzb_info_ring_.WriteSlot(device, next, std::span<const GpuHzbCullInfo, 1>{&hzb_info, 1u});
      !r) {
    return std::unexpected(r.error());
  }

  gfx::ScopedGpuTimestamp cull_ts(enc, "ShadowCsmCull", record_timestamp);

  (void)enc.UseResource(cmd_buf);
  (void)enc.UseResource(obj_buf);
  (void)enc.UseResource(inst_buf);
  (void)enc.UseResource(bkt_buf);
  (void)enc.UseResource(hzb_buf);
  (void)enc.UseResource(ind_buf);
  (void)enc.UseResource(cnt_buf);

  MOSAIC_TRY(ClearDrawCounts(enc, cnt_buf, scratch_bucket_infos_.size() * sizeof(u32)));
  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  const u32 groups_x = (total_objects + 63u) / 64u;
  GpuCullPush push{};
  push.commands_slot = commands_ring_.BindlessSlot(next);
  push.draws_slot = indirect_slots_[next];
  push.batch_count = total_objects;
  push.use_hzb = 2u | ((draw_count_slots_[next] & 0xFFFFu) << 16u);
  push.hzb_sampler_slot = (hzb_info_ring_.BindlessSlot(next) & 0xFFFFu) << 16u;

  constexpr std::array<f32, 4> kCascadeScale{1.5f, 2.5f, 4.5f, 7.0f};
  const u32 hzb_info_hi = (hzb_info_ring_.BindlessSlot(next) & 0xFFFFu) << 16u;
  for (u32 c = 0u; c < 4u; ++c) {
    const u32 min_mm =
        std::min(static_cast<u32>(
                     std::max(cascades.texel_sizes[c], 0.0f) * kCascadeScale[c] * 1000.0f + 0.5f),
                 65535u);
    push.hzb_sampler_slot = hzb_info_hi | min_mm;
    push.planes = ExtractFrustumPlanesReverseZ(cascades.light_vp[c]);
    push.frame_slot = c * num_buckets;
    if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
      return std::unexpected(pc_res.error());
    }
    if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
      return std::unexpected(disp_res.error());
    }
  }

  const std::array<rhi::BufferBarrier, 2> post_bars = {
      rhi::BufferBarrier{
          .buffer = ind_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
      rhi::BufferBarrier{
          .buffer = cnt_buf,
          .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
          .after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead},
          .offset = 0u,
          .size = rhi::WholeSize,
      },
  };
  rhi::Barriers barriers{};
  barriers.buffers = post_bars;
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }

  frame_cursor_ = next;
  last_batch_count_ = total_objects * 4u;
  compacted_active_ = false;
  cascade_active_ = true;
  return total_objects * 4u;
}

VoidResult GpuCullPass::DispatchCommands(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                         std::span<const GpuCullCommand> commands,
                                         const glm::mat4 &view_proj, bool record_timestamp) {
  if (!IsValid()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuCullPass::DispatchCommands: pass is not initialized",
    });
  }

  if (commands.empty()) {
    last_batch_count_ = 0u;
    compacted_active_ = false;
    return {};
  }

  const u32 batch_count = static_cast<u32>(commands.size());
  if (auto grow_res = EnsureCapacity(device, batch_count); !grow_res) {
    return std::unexpected(grow_res.error());
  }

  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle cmd_buf = commands_ring_.Buffer(next);
  const rhi::BufferHandle ind_buf = indirect_buffers_[next].Get();
  const u32 cmd_slot = commands_ring_.BindlessSlot(next);
  const u32 ind_slot = indirect_slots_[next];

  if (auto write_res = commands_ring_.WriteSlot(device, next, commands.first(batch_count));
      !write_res) {
    return std::unexpected(write_res.error());
  }

  gfx::ScopedGpuTimestamp cull_ts(enc, "GpuCullPass", record_timestamp);

  if (auto use_res = enc.UseResource(cmd_buf); !use_res) {
    return std::unexpected(use_res.error());
  }
  if (auto use_res = enc.UseResource(ind_buf); !use_res) {
    return std::unexpected(use_res.error());
  }

  if (auto bind_res = enc.BindPipeline(Pipeline()); !bind_res) {
    return std::unexpected(bind_res.error());
  }

  GpuCullPush push{};
  push.planes = ExtractFrustumPlanesReverseZ(view_proj);
  push.commands_slot = cmd_slot;
  push.draws_slot = ind_slot;
  push.batch_count = batch_count;
  push.use_hzb = 0u;
  push.hzb_sampler_slot = 0u;
  push.frame_slot = 0u;

  if (auto pc_res = gfx::PushConstants(enc, push); !pc_res) {
    return std::unexpected(pc_res.error());
  }

  const u32 groups_x = (batch_count + 63u) / 64u;
  if (auto disp_res = enc.Dispatch(groups_x, 1u, 1u); !disp_res) {
    return std::unexpected(disp_res.error());
  }

  rhi::BufferBarrier barrier{};
  barrier.buffer = ind_buf;
  barrier.before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite};
  barrier.after = {rhi::PipelineStage::Indirect, rhi::AccessFlags::IndirectRead};
  barrier.offset = 0u;
  barrier.size = rhi::WholeSize;

  rhi::Barriers barriers{};
  barriers.buffers = std::span<const rhi::BufferBarrier, 1>{&barrier, 1u};
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    return std::unexpected(bar_res.error());
  }
  frame_cursor_ = next;
  last_batch_count_ = batch_count;
  compacted_active_ = false;
  return {};
}

VoidResult GpuCullPass::Reserve(const GpuScene &scene, u32 views) {
  std::size_t draws = scene.Queue().size();
  for (const InstancedBatch &batch : scene.InstancedBatches()) {
    draws += batch.transforms.size();
  }
  return EnsureCapacity(*device_, static_cast<u32>(std::min<std::size_t>(draws * views, U32_MAX)));
}

gfx::GraphHandle GpuCullPass::AddToGraph(gfx::FrameBuilder &frame, const GpuCullInput &input) {
  if (frame.IsSkipped() || !IsValid()) {
    return {};
  }
  if (input.scene == nullptr) {
    /* Grow now: the indirect buffer imported below must be the one the dispatch writes. */
    if (auto r = EnsureCapacity(*device_, static_cast<u32>(input.commands.size())); !r) {
      frame.Fail(r.error());
      return {};
    }
    graph_commands_.assign(input.commands.begin(), input.commands.end());
  } else {
    if (auto r = Reserve(*input.scene, 1u); !r) {
      frame.Fail(r.error());
      return {};
    }
  }
  const u64 indirect_bytes =
      static_cast<u64>(max_commands_) * static_cast<u64>(sizeof(GpuIndirectDrawCommand));
  const gfx::GraphHandle indirect_res = frame.ImportBuffer(
      "GpuCullIndirectBuffers", NextIndirectBuffer(), indirect_bytes, true, false);
  gfx::PassBuilder pass = frame.AddPass("GpuCull", rhi::QueueType::Graphics);
  for (const gfx::GraphHandle r : input.reads) {
    if (r.IsValid()) {
      pass.ReadBuffer(r, rhi::PipelineStage::Compute);
    }
  }
  pass.WriteBuffer(indirect_res, rhi::PipelineStage::Compute)
      .Execute([this, scene = input.scene, view_proj = input.view_proj, cam_pos = input.camera_pos,
                fovy_rad = input.fovy_rad, hzb = input.hzb, layer_mask = input.layer_mask,
                out_submitted = input.out_submitted](gfx::RenderPassCtx &ctx) -> VoidResult {
        u32 submitted = 0u;
        if (scene != nullptr) {
          auto res = DispatchGpuDriven(ctx.device, ctx.encoder, *scene, view_proj, cam_pos,
                                       fovy_rad, hzb, layer_mask, ctx.gpu_profiler_enabled);
          if (!res) {
            return std::unexpected(res.error());
          }
          submitted = *res;
        } else {
          if (auto res = DispatchCommands(ctx.device, ctx.encoder, graph_commands_, view_proj,
                                          ctx.gpu_profiler_enabled);
              !res) {
            return res;
          }
          submitted = last_batch_count_;
        }
        if (out_submitted != nullptr) {
          *out_submitted = submitted;
        }
        return {};
      });
  return indirect_res;
}

} /* namespace mosaic::gfx_3d */
