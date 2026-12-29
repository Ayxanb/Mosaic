#include <mosaic/assets/assets.hpp>
#include <mosaic/anim_gfx/gpu_skinning_runtime.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <mosaic/gfx/rhi_pass_utils.hpp>

namespace mosaic::anim_gfx {

static_assert(sizeof(assets::MeshVertex) == 48u);

namespace {

[[nodiscard]] constexpr u64 AlignUp(u64 value, u64 alignment) noexcept {
  return (value + (alignment - 1u)) & ~(alignment - 1u);
}

[[nodiscard]] Result<rhi::BufferHandle> CreateDeviceLocalBuffer(rhi::RhiDevice &device,
                                                                rhi::BufferUsage usage,
                                                                u64 byte_size,
                                                                std::string_view debug_name) {
  rhi::BufferDesc desc{};
  desc.size = byte_size;
  desc.usage = usage | rhi::BufferUsage::TransferDestination;
  desc.memory = rhi::MemoryAccess::Device;
  desc.debug_name = debug_name;
  return device.CreateBuffer(desc);
}

[[nodiscard]] Result<GpuSkinWeights> PackSkinWeight(const assets::MeshSkinWeight &sw,
                                                    u32 max_bones) {
  const u32 raw[4]{
      static_cast<u32>(sw.weights[0]),
      static_cast<u32>(sw.weights[1]),
      static_cast<u32>(sw.weights[2]),
      static_cast<u32>(sw.weights[3]),
  };
  const u32 sum = raw[0] + raw[1] + raw[2] + raw[3];

  u8 q[4]{0u, 0u, 0u, 0u};
  if (sum > 0u) {
    if (sum == 255u) {
      for (u32 i = 0u; i < 4u; ++i) {
        q[i] = sw.weights[i];
      }
    } else {
      i32 q_sum = 0;
      u32 max_idx = 0u;
      for (u32 i = 0u; i < 4u; ++i) {
        if (raw[i] > raw[max_idx]) {
          max_idx = i;
        }
        const f32 scaled = (static_cast<f32>(raw[i]) / static_cast<f32>(sum)) * 255.0f;
        const i32 rounded = std::clamp(static_cast<i32>(std::lround(scaled)), 0, 255);
        q[i] = static_cast<u8>(rounded);
        q_sum += rounded;
      }
      const i32 diff = 255 - q_sum;
      q[max_idx] = static_cast<u8>(std::clamp(static_cast<i32>(q[max_idx]) + diff, 0, 255));
    }
  }

  GpuSkinWeights out{};
  for (u32 i = 0u; i < 4u; ++i) {
    const u32 joint = static_cast<u32>(sw.joints[i]);
    if (q[i] > 0u && joint >= max_bones) {
      return std::unexpected(Error{
          ErrorCategory::InvalidArgument,
          "GpuSkinnedMesh::Create: joint index exceeds max_bones",
      });
    }
    /* Keep inactive joint indices in-bounds because skinning.slang reads all
     * four bone slots unconditionally. */
    out.joints[i] = (joint < max_bones) ? joint : 0u;
  }

  out.packed_weights = static_cast<u32>(q[0]) | (static_cast<u32>(q[1]) << 8u) |
                       (static_cast<u32>(q[2]) << 16u) | (static_cast<u32>(q[3]) << 24u);
  return out;
}

[[nodiscard]] VoidResult EmitBarrier(rhi::CommandEncoder &encoder, rhi::BarrierScope before,
                                     rhi::BarrierScope after) {
  const rhi::MemoryBarrier memory{.before = before, .after = after};
  rhi::Barriers barriers{};
  barriers.memory = std::span<const rhi::MemoryBarrier, 1>{&memory, 1u};
  return encoder.Barrier(barriers);
}

} /* namespace */

GpuSkinnedMesh::GpuSkinnedMesh(GpuSkinnedMesh &&other) noexcept { *this = std::move(other); }

GpuSkinnedMesh &GpuSkinnedMesh::operator=(GpuSkinnedMesh &&other) noexcept {
  if (this != &other) {
    scene_ = std::exchange(other.scene_, nullptr);
    parts_ = std::exchange(other.parts_, {});
    src_vb_ = std::exchange(other.src_vb_, {});
    weights_buf_ = std::exchange(other.weights_buf_, {});
    ib_ = std::exchange(other.ib_, {});
    bones_bufs_ = std::exchange(other.bones_bufs_, {});
    dst_vbs_ = std::exchange(other.dst_vbs_, {});
    slot_fences_ = std::exchange(other.slot_fences_, {});
    src_vb_slot_ = std::exchange(other.src_vb_slot_, {});
    weights_buf_slot_ = std::exchange(other.weights_buf_slot_, {});
    bones_buf_slots_ = std::exchange(other.bones_buf_slots_, {});
    dst_vb_slots_ = std::exchange(other.dst_vb_slots_, {});
    frame_cursor_ = std::exchange(other.frame_cursor_, {});
    write_ = std::exchange(other.write_, {});
    submitted_ = std::exchange(other.submitted_, {});
    previous_slot_ = std::exchange(other.previous_slot_, {});
    has_history_ = std::exchange(other.has_history_, {});
    vertex_count_ = std::exchange(other.vertex_count_, {});
    index_count_ = std::exchange(other.index_count_, {});
    max_bones_ = std::exchange(other.max_bones_, {});
  }
  return *this;
}

Result<void> GpuSkinnedMesh::Create(rhi::RhiDevice &device,
                                    std::span<const assets::MeshVertex> bind_vertices,
                                    std::span<const assets::MeshSkinWeight> skin_weights,
                                    std::span<const u32> indices, u32 max_bones) {
  if (bind_vertices.empty() || indices.empty() || max_bones == 0u ||
      skin_weights.size() != bind_vertices.size()) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "GpuSkinnedMesh::Create: invalid mesh spans or max_bones",
    });
  }

  Destroy(device);

  std::vector<GpuSkinWeights> packed_weights;
  packed_weights.reserve(skin_weights.size());
  for (const assets::MeshSkinWeight &sw : skin_weights) {
    auto packed = PackSkinWeight(sw, max_bones);
    if (!packed) {
      return std::unexpected(packed.error());
    }
    packed_weights.push_back(*packed);
  }

  const rhi::BufferUsage storage_usage = rhi::BufferUsage::Storage;

  const u64 vb_bytes = static_cast<u64>(bind_vertices.size()) * sizeof(assets::MeshVertex);
  const u64 weights_bytes = static_cast<u64>(packed_weights.size()) * sizeof(GpuSkinWeights);
  const u64 ib_bytes = static_cast<u64>(indices.size()) * sizeof(u32);

  /* Allocate static rest-pose geometry in device-local VRAM so compute skinning
   * and vertex fetch never stream static meshes over PCIe. */
  auto src_vb_res = CreateDeviceLocalBuffer(device, storage_usage, vb_bytes, "SkinBindPoseVB");
  if (!src_vb_res) {
    return std::unexpected(src_vb_res.error());
  }
  src_vb_ = *src_vb_res;

  auto weights_res =
      CreateDeviceLocalBuffer(device, storage_usage, weights_bytes, "SkinWeightsBuf");
  if (!weights_res) {
    Destroy(device);
    return std::unexpected(weights_res.error());
  }
  weights_buf_ = *weights_res;

  auto ib_res = CreateDeviceLocalBuffer(device, rhi::BufferUsage::Index, ib_bytes, "SkinMeshIB");
  if (!ib_res) {
    Destroy(device);
    return std::unexpected(ib_res.error());
  }
  ib_ = *ib_res;

  /* Stage all three static payloads in one temporary upload buffer and copy
   * them into device-local VRAM with a single batched transfer barrier. */
  const u64 vb_offset = 0u;
  const u64 weights_offset = AlignUp(vb_offset + vb_bytes, 16u);
  const u64 ib_offset = AlignUp(weights_offset + weights_bytes, 16u);
  const u64 staging_bytes = ib_offset + ib_bytes;

  rhi::BufferDesc stage_desc{};
  stage_desc.size = staging_bytes;
  stage_desc.usage = rhi::BufferUsage::TransferSource;
  stage_desc.memory = rhi::MemoryAccess::Upload;
  stage_desc.debug_name = "SkinStaticUploadStaging";

  auto stage_res = device.CreateBuffer(stage_desc);
  if (!stage_res) {
    Destroy(device);
    return std::unexpected(stage_res.error());
  }
  const rhi::BufferHandle staging_buf = *stage_res;

  auto cleanup_staging = [&]() noexcept { (void)device.Destroy(staging_buf); };

  auto stage_map = device.MapBuffer(staging_buf);
  if (!stage_map) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(stage_map.error());
  }
  if (stage_map->size() < staging_bytes) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "GpuSkinnedMesh::Create: staging buffer span smaller than payload",
    });
  }

  std::byte *stage_ptr = stage_map->data();
  std::memcpy(stage_ptr + vb_offset, bind_vertices.data(), static_cast<std::size_t>(vb_bytes));
  std::memcpy(stage_ptr + weights_offset, packed_weights.data(),
              static_cast<std::size_t>(weights_bytes));
  std::memcpy(stage_ptr + ib_offset, indices.data(), static_cast<std::size_t>(ib_bytes));

  if (auto flush_res = device.FlushMappedBuffer(staging_buf, 0u, staging_bytes); !flush_res) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(flush_res.error());
  }

  auto enc_res = device.BeginCommands(rhi::QueueType::Graphics);
  if (!enc_res) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(enc_res.error());
  }
  auto enc = std::move(*enc_res);

  if (auto c1 =
          enc.CopyBuffer(staging_buf, src_vb_,
                         {.source_offset = vb_offset, .destination_offset = 0u, .size = vb_bytes});
      !c1) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(c1.error());
  }
  if (auto c2 = enc.CopyBuffer(
          staging_buf, weights_buf_,
          {.source_offset = weights_offset, .destination_offset = 0u, .size = weights_bytes});
      !c2) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(c2.error());
  }
  if (auto c3 =
          enc.CopyBuffer(staging_buf, ib_,
                         {.source_offset = ib_offset, .destination_offset = 0u, .size = ib_bytes});
      !c3) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(c3.error());
  }

  std::array<rhi::BufferBarrier, 3> upload_barriers{};
  upload_barriers[0].buffer = src_vb_;
  upload_barriers[0].before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
  upload_barriers[0].after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderRead};
  upload_barriers[0].offset = 0u;
  upload_barriers[0].size = rhi::WholeSize;

  upload_barriers[1].buffer = weights_buf_;
  upload_barriers[1].before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
  upload_barriers[1].after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderRead};
  upload_barriers[1].offset = 0u;
  upload_barriers[1].size = rhi::WholeSize;

  upload_barriers[2].buffer = ib_;
  upload_barriers[2].before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite};
  upload_barriers[2].after = {rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexRead};
  upload_barriers[2].offset = 0u;
  upload_barriers[2].size = rhi::WholeSize;

  rhi::Barriers barriers{};
  barriers.buffers = upload_barriers;
  if (auto bar_res = enc.Barrier(barriers); !bar_res) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(bar_res.error());
  }

  auto pt_res = device.Submit(std::move(enc), {});
  if (!pt_res) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(pt_res.error());
  }
  if (auto wait_res = device.Wait(*pt_res); !wait_res) {
    cleanup_staging();
    Destroy(device);
    return std::unexpected(wait_res.error());
  }
  cleanup_staging();

  /* Per-frame bone palettes remain ring-buffered in Upload memory. */
  std::vector<glm::mat4> identity_bones(max_bones, glm::mat4(1.0f));
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto bones_res = gfx::CreateUploadBuffer(
        device, storage_usage, std::as_bytes(std::span{identity_bones}), "SkinBonePalette");
    if (!bones_res) {
      Destroy(device);
      return std::unexpected(bones_res.error());
    }
    bones_bufs_[i] = *bones_res;
  }

  rhi::BufferDesc dst_desc{};
  dst_desc.size = vb_bytes;
  dst_desc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::Storage;
  dst_desc.memory = rhi::MemoryAccess::Device;
  dst_desc.debug_name = "SkinnedOutputVB";

  for (u32 i = 0u; i < kSkinnedBuffers; ++i) {
    auto dst_vb_res = device.CreateBuffer(dst_desc);
    if (!dst_vb_res) {
      Destroy(device);
      return std::unexpected(dst_vb_res.error());
    }
    dst_vbs_[i] = *dst_vb_res;
    auto dst_slot_res = device.GetBindlessIndex(dst_vbs_[i], rhi::DescriptorTable::StorageBuffer);
    if (!dst_slot_res) {
      Destroy(device);
      return std::unexpected(dst_slot_res.error());
    }
    dst_vb_slots_[i] = *dst_slot_res;
  }

  auto src_slot_res = device.GetBindlessIndex(src_vb_, rhi::DescriptorTable::StorageBuffer);
  if (!src_slot_res) {
    Destroy(device);
    return std::unexpected(src_slot_res.error());
  }
  auto weights_slot_res =
      device.GetBindlessIndex(weights_buf_, rhi::DescriptorTable::StorageBuffer);
  if (!weights_slot_res) {
    Destroy(device);
    return std::unexpected(weights_slot_res.error());
  }
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto bones_slot_res =
        device.GetBindlessIndex(bones_bufs_[i], rhi::DescriptorTable::StorageBuffer);
    if (!bones_slot_res) {
      Destroy(device);
      return std::unexpected(bones_slot_res.error());
    }
    bones_buf_slots_[i] = *bones_slot_res;
  }
  src_vb_slot_ = *src_slot_res;
  weights_buf_slot_ = *weights_slot_res;
  vertex_count_ = static_cast<u32>(bind_vertices.size());
  index_count_ = static_cast<u32>(indices.size());
  max_bones_ = max_bones;

  return {};
}

VoidResult GpuSkinnedMesh::RegisterWith(gfx_3d::GpuScene &scene,
                                        std::span<const assets::SubMesh> submeshes,
                                        const glm::vec3 &aabb_min, const glm::vec3 &aabb_max) {
  if (!IsValid() || scene_ != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "GpuSkinnedMesh::RegisterWith: needs a created mesh that is in no scene yet"});
  }
  const std::array whole = {assets::SubMesh{.index_count = index_count_}};
  if (submeshes.empty()) {
    submeshes = whole;
  }
  for (const assets::SubMesh &submesh : submeshes) {
    if (submesh.first_index > index_count_ ||
        submesh.index_count > index_count_ - submesh.first_index) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "GpuSkinnedMesh::RegisterWith: submesh '" + submesh.name +
                                       "' is outside of the index buffer"});
    }
  }
  scene_ = &scene;
  for (const assets::SubMesh &submesh : submeshes) {
    if (submesh.index_count == 0u) {
      continue;
    }
    MOSAIC_TRY_ASSIGN(const gfx_3d::MeshHandle handle,
                      scene.RegisterExternalMesh({.vertex_buffer = SkinnedVertexBuffer(),
                                                  .index_buffer = ib_,
                                                  .vertex_count = vertex_count_,
                                                  .index_count = submesh.index_count,
                                                  .first_index = submesh.first_index,
                                                  .vertex_buffer_slot = SkinnedVertexBufferSlot(),
                                                  .aabb_min = aabb_min,
                                                  .aabb_max = aabb_max,
                                                  .owns_buffers = false}));
    parts_.push_back({.mesh = handle, .material_index = submesh.material_index});
  }
  return {};
}

void GpuSkinnedMesh::PointPartsAtOutput() {
  for (const Part &part : parts_) {
    /* Fails only for a part that the scene has destroyed, which nothing can draw. */
    (void)scene_->SetExternalMeshVertexBuffer(part.mesh, SkinnedVertexBuffer(),
                                              SkinnedVertexBufferSlot());
  }
}

void GpuSkinnedMesh::Destroy(rhi::RhiDevice &device) {
  for (const Part &part : parts_) {
    (void)scene_->DestroyMesh(device, part.mesh); /* already gone after GpuScene::DestroyAll */
  }
  auto release = [&device](rhi::BufferHandle &buffer) {
    if (buffer) {
      (void)device.Destroy(buffer);
      buffer = rhi::BufferHandle{};
    }
  };
  release(ib_);
  release(src_vb_);
  release(weights_buf_);
  for (rhi::BufferHandle &buffer : bones_bufs_) {
    release(buffer);
  }
  for (rhi::BufferHandle &buffer : dst_vbs_) {
    release(buffer);
  }
  *this = GpuSkinnedMesh{};
}

GpuSkinningPass::GpuSkinningPass(GpuSkinningPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      shader_(std::exchange(other.shader_, rhi::ShaderHandle{})),
      pipeline_(std::exchange(other.pipeline_, rhi::PipelineHandle{})),
      outputs_(std::move(other.outputs_)) {}

GpuSkinningPass &GpuSkinningPass::operator=(GpuSkinningPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    shader_ = std::exchange(other.shader_, rhi::ShaderHandle{});
    pipeline_ = std::exchange(other.pipeline_, rhi::PipelineHandle{});
    outputs_ = std::move(other.outputs_);
  }
  return *this;
}

GpuSkinningPass::~GpuSkinningPass() noexcept { Destroy(); }

Result<GpuSkinningPass> GpuSkinningPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                                const GpuSkinningDesc &desc) {
  auto shader_res = gfx::LoadShaderModule(device, assets, desc.shader_path,
                                          rhi::ShaderStage::Compute, sizeof(SkinningPush));
  if (!shader_res) {
    return std::unexpected(shader_res.error());
  }

  GpuSkinningPass pass;
  pass.device_ = &device;
  pass.shader_ = *shader_res;

  rhi::ComputePipelineDesc pipe_desc{};
  pipe_desc.shader = pass.shader_;
  pipe_desc.entry = "computeMain";

  auto pipe_res = device.CreateComputePipeline(pipe_desc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  pass.pipeline_ = *pipe_res;
  return pass;
}

void GpuSkinningPass::Destroy() noexcept {
  if (device_ == nullptr) {
    return;
  }
  if (pipeline_) {
    (void)device_->Destroy(pipeline_);
    pipeline_ = rhi::PipelineHandle{};
  }
  if (shader_) {
    (void)device_->Destroy(shader_);
    shader_ = rhi::ShaderHandle{};
  }
  device_ = nullptr;
}

std::span<const gfx::GraphHandle> GpuSkinningPass::AddToGraph(gfx::FrameBuilder &frame,
                                                              const GpuSkinningInput &input) {
  outputs_.clear();
  if (frame.IsSkipped() || !IsValid() || input.entries.empty()) {
    return {};
  }

  struct Job {
    GpuSkinnedMesh *mesh = nullptr;
    SkinningPush push{};
    rhi::BufferHandle bones{};
  };
  std::vector<Job> jobs;
  jobs.reserve(input.entries.size());
  for (const GpuSkinningEntry &entry : input.entries) {
    GpuSkinnedMesh *mesh = entry.mesh;
    if (mesh == nullptr || !mesh->IsValid() || entry.bone_matrices.empty() ||
        entry.bone_matrices.size() > static_cast<std::size_t>(mesh->max_bones_)) {
      frame.Fail(Error{ErrorCategory::InvalidArgument,
                       "GpuSkinningPass::AddToGraph: invalid mesh or bone matrix count"});
      return {};
    }

    const u32 slot = (mesh->frame_cursor_ + 1u) % GpuSkinnedMesh::kFramesInFlight;
    const rhi::BufferHandle bones = mesh->bones_bufs_[slot];
    if (mesh->slot_fences_[slot].value > 0u) {
      if (auto waited = device_->Wait(mesh->slot_fences_[slot]); !waited) {
        frame.Fail(waited.error());
        return {};
      }
      mesh->slot_fences_[slot] = {};
    }
    const u64 bone_bytes = static_cast<u64>(entry.bone_matrices.size()) * sizeof(glm::mat4);
    auto mapped = device_->MapBuffer(bones);
    if (!mapped) {
      frame.Fail(mapped.error());
      return {};
    }
    if (mapped->size() < bone_bytes) {
      frame.Fail(Error{ErrorCategory::DeviceFailure,
                       "GpuSkinningPass::AddToGraph: bone buffer smaller than the pose"});
      return {};
    }
    std::memcpy(mapped->data(), entry.bone_matrices.data(), static_cast<std::size_t>(bone_bytes));
    if (auto flushed = device_->FlushMappedBuffer(bones, 0u, bone_bytes); !flushed) {
      frame.Fail(flushed.error());
      return {};
    }

    mesh->frame_cursor_ = slot;
    mesh->write_ = mesh->has_history_ ? (mesh->submitted_ + 1u) % GpuSkinnedMesh::kSkinnedBuffers
                                      : mesh->submitted_;
    mesh->previous_slot_ = mesh->has_history_ ? mesh->dst_vb_slots_[mesh->submitted_] : 0u;
    mesh->PointPartsAtOutput();

    jobs.push_back({.mesh = mesh,
                    .push = {.vertex_count = mesh->vertex_count_,
                             .bone_offset = 0u,
                             .src_vertices_slot = mesh->src_vb_slot_,
                             .skin_weights_slot = mesh->weights_buf_slot_,
                             .bone_matrices_slot = mesh->bones_buf_slots_[slot],
                             .dst_vertices_slot = mesh->dst_vb_slots_[mesh->write_]},
                    .bones = bones});

    const u64 vertex_bytes = static_cast<u64>(mesh->vertex_count_) * sizeof(assets::MeshVertex);
    outputs_.push_back(frame.ImportBuffer("SkinnedVB" + std::to_string(outputs_.size()),
                                          mesh->SkinnedVertexBuffer(), vertex_bytes, false, true));
    frame.OnSubmitted([mesh, slot, written = mesh->write_](rhi::TimelinePoint point) {
      mesh->slot_fences_[slot] = point;
      mesh->submitted_ = written;
      mesh->has_history_ = true;
    });
  }

  gfx::PassBuilder pass = frame.AddPass("GpuSkinning", rhi::QueueType::Graphics);
  for (const gfx::GraphHandle output : outputs_) {
    pass.WriteBuffer(output, rhi::PipelineStage::Compute);
  }
  pass.SideEffect(true).Execute([pipeline = pipeline_,
                                 jobs = std::move(jobs)](gfx::RenderPassCtx &ctx) -> VoidResult {
    gfx::ScopedGpuTimestamp timestamp(ctx.encoder, "Skin", ctx.gpu_profiler_enabled);

    /* Earlier frames may still fetch, or read as history, the buffers about to be written. */
    MOSAIC_TRY(EmitBarrier(ctx.encoder,
                           {rhi::PipelineStage::VertexInput | rhi::PipelineStage::VertexShader |
                                rhi::PipelineStage::Compute,
                            rhi::AccessFlags::VertexRead | rhi::AccessFlags::ShaderRead |
                                rhi::AccessFlags::ShaderWrite},
                           {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite}));
    MOSAIC_TRY(ctx.encoder.BindPipeline(pipeline));
    for (const Job &job : jobs) {
      MOSAIC_TRY(ctx.encoder.UseResource(job.mesh->src_vb_));
      MOSAIC_TRY(ctx.encoder.UseResource(job.mesh->weights_buf_));
      MOSAIC_TRY(ctx.encoder.UseResource(job.bones));
      for (const rhi::BufferHandle buffer : job.mesh->dst_vbs_) {
        MOSAIC_TRY(ctx.encoder.UseResource(buffer));
      }
      MOSAIC_TRY(gfx::PushConstants(ctx.encoder, job.push));
      MOSAIC_TRY(ctx.encoder.Dispatch((job.push.vertex_count + 63u) / 64u, 1u, 1u));
    }
    /* The vertex shader reads this output as history next frame. */
    return EmitBarrier(ctx.encoder, {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
                       {rhi::PipelineStage::VertexInput | rhi::PipelineStage::VertexShader,
                        rhi::AccessFlags::VertexRead | rhi::AccessFlags::ShaderRead});
  });
  return outputs_;
}

} /* namespace mosaic::anim_gfx */
