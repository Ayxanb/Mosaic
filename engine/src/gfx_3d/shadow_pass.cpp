#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace mosaic::gfx_3d {

namespace {

struct ShadowPush {
  glm::mat4 light_mvp{1.0f};
  u32 albedo_slot = 0u;
  u32 sampler_slot = 0u;
  f32 alpha_cutoff = 0.0f;
  f32 uv_scale = 1.0f;
  u32 object_buffer_slot = 0u;
  u32 flags = 0u;
  u32 vertex_buffer_slot = 0u;
  u32 instances_slot = 0u;
};
static_assert(sizeof(ShadowPush) == 96u, "ShadowPush must match shadow_depth.slang layout.");

[[nodiscard]] bool HasValidLocalAabb(const glm::vec3 &local_min,
                                     const glm::vec3 &local_max) noexcept {
  const glm::vec3 extent = local_max - local_min;
  return (extent.x >= 0.0f && extent.y >= 0.0f && extent.z >= 0.0f) &&
         ((extent.x + extent.y + extent.z) > 1e-6f);
}

} /* namespace */

/* FrameUniformBuffer */

FrameUniformBuffer::FrameUniformBuffer(FrameUniformBuffer &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), buffers_(std::exchange(other.buffers_, {})),
      slots_(std::exchange(other.slots_, {})), slot_fences_(std::exchange(other.slot_fences_, {})),
      frame_cursor_(std::exchange(other.frame_cursor_, 0u)) {}

FrameUniformBuffer &FrameUniformBuffer::operator=(FrameUniformBuffer &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    buffers_ = std::exchange(other.buffers_, {});
    slots_ = std::exchange(other.slots_, {});
    slot_fences_ = std::exchange(other.slot_fences_, {});
    frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
  }
  return *this;
}

FrameUniformBuffer::~FrameUniformBuffer() noexcept { Destroy(); }

Result<FrameUniformBuffer> FrameUniformBuffer::Create(rhi::RhiDevice &device) {
  FrameUniformBuffer ubo;
  ubo.device_ = &device;

  rhi::BufferDesc desc{};
  desc.size = sizeof(FrameUniforms);
  desc.usage = rhi::BufferUsage::Uniform;
  desc.memory = rhi::MemoryAccess::Upload;
  desc.debug_name = "FrameUniformBuffer";

  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    auto buf_res = device.CreateBuffer(desc);
    if (!buf_res) {
      return std::unexpected(buf_res.error());
    }
    ubo.buffers_[i] = *buf_res;

    auto slot_res = device.GetBindlessIndex(ubo.buffers_[i], rhi::DescriptorTable::UniformBuffer);
    if (!slot_res) {
      return std::unexpected(slot_res.error());
    }
    ubo.slots_[i] = *slot_res;
  }

  return ubo;
}

VoidResult FrameUniformBuffer::Update(gfx::FrameBuilder &frame, const FrameUniforms &uniforms) {
  if (frame.IsSkipped()) {
    return {};
  }
  if (device_ == nullptr) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "FrameUniformBuffer::Update: buffer is not initialized",
    });
  }
  rhi::RhiDevice &device = *device_;
  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const rhi::BufferHandle target = buffers_[next];
  if (!target) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "FrameUniformBuffer::Update: buffer is not initialized",
    });
  }

  if (slot_fences_[next].value > 0u) {
    auto wait_res = device.Wait(slot_fences_[next]);
    if (!wait_res) {
      return std::unexpected(wait_res.error());
    }
    slot_fences_[next] = {};
  }

  auto map_res = device.MapBuffer(target);
  if (!map_res) {
    return std::unexpected(map_res.error());
  }
  if (map_res->size() < sizeof(FrameUniforms)) {
    return std::unexpected(Error{
        ErrorCategory::DeviceFailure,
        "FrameUniformBuffer::Update: mapped span smaller than FrameUniforms",
    });
  }

  std::memcpy(map_res->data(), &uniforms, sizeof(FrameUniforms));
  if (auto flush_res = device.FlushMappedBuffer(target, 0u, sizeof(FrameUniforms)); !flush_res) {
    return std::unexpected(flush_res.error());
  }

  frame_cursor_ = next;
  frame.OnSubmitted([this, next](rhi::TimelinePoint point) { slot_fences_[next] = point; });
  return {};
}

void FrameUniformBuffer::Release(rhi::RhiDevice &device) noexcept {
  for (u32 i = 0u; i < kFramesInFlight; ++i) {
    if (buffers_[i]) {
      (void)device.Destroy(buffers_[i]);
      buffers_[i] = rhi::BufferHandle{};
    }
    slots_[i] = 0u;
    slot_fences_[i] = {};
  }
  frame_cursor_ = 0u;
  device_ = nullptr;
}

void FrameUniformBuffer::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

/* CascadeShadowPass */

CascadeShadowPass::CascadeShadowPass(CascadeShadowPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      shadow_tex_(std::exchange(other.shadow_tex_, rhi::TextureHandle{})),
      shadow_sampler_(std::exchange(other.shadow_sampler_, rhi::SamplerHandle{})),
      shadow_vs_(std::exchange(other.shadow_vs_, rhi::ShaderHandle{})),
      shadow_fs_(std::exchange(other.shadow_fs_, rhi::ShaderHandle{})),
      default_pipeline_(std::exchange(other.default_pipeline_, rhi::PipelineHandle{})),
      alpha_clip_pipeline_(std::exchange(other.alpha_clip_pipeline_, rhi::PipelineHandle{})),
      alpha_clip_double_sided_pipeline_(
          std::exchange(other.alpha_clip_double_sided_pipeline_, rhi::PipelineHandle{})),
      custom_pipeline_(std::exchange(other.custom_pipeline_, rhi::PipelineHandle{})),
      texture_slot_(std::exchange(other.texture_slot_, 0u)),
      sampler_slot_(std::exchange(other.sampler_slot_, 0u)),
      cascade_res_(std::exchange(other.cascade_res_, 0u)),
      atlas_res_(std::exchange(other.atlas_res_, 0u)),
      scratch_candidates_(std::move(other.scratch_candidates_)) {
  other.scratch_candidates_.clear();
}

CascadeShadowPass &CascadeShadowPass::operator=(CascadeShadowPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    shadow_tex_ = std::exchange(other.shadow_tex_, rhi::TextureHandle{});
    shadow_sampler_ = std::exchange(other.shadow_sampler_, rhi::SamplerHandle{});
    shadow_vs_ = std::exchange(other.shadow_vs_, rhi::ShaderHandle{});
    shadow_fs_ = std::exchange(other.shadow_fs_, rhi::ShaderHandle{});
    default_pipeline_ = std::exchange(other.default_pipeline_, rhi::PipelineHandle{});
    alpha_clip_pipeline_ = std::exchange(other.alpha_clip_pipeline_, rhi::PipelineHandle{});
    alpha_clip_double_sided_pipeline_ =
        std::exchange(other.alpha_clip_double_sided_pipeline_, rhi::PipelineHandle{});
    custom_pipeline_ = std::exchange(other.custom_pipeline_, rhi::PipelineHandle{});
    texture_slot_ = std::exchange(other.texture_slot_, 0u);
    sampler_slot_ = std::exchange(other.sampler_slot_, 0u);
    cascade_res_ = std::exchange(other.cascade_res_, 0u);
    atlas_res_ = std::exchange(other.atlas_res_, 0u);
    scratch_candidates_ = std::move(other.scratch_candidates_);
    other.scratch_candidates_.clear();
  }
  return *this;
}

CascadeShadowPass::~CascadeShadowPass() noexcept { Destroy(); }

Result<CascadeShadowPass> CascadeShadowPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                                    const CascadeShadowDesc &desc) {
  CascadeShadowPass pass;
  if (auto r = pass.Init(device, assets, desc.cascade_resolution); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult CascadeShadowPass::Init(rhi::RhiDevice &device, const Assets &assets, u32 cascade_res) {
  if (cascade_res == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "CascadeShadowPass::Initialize: cascade_res must be non-zero",
    });
  }

  device_ = &device;

  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/shadow_depth.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(ShadowPush));
  if (!vs_res) {
    return std::unexpected(vs_res.error());
  }
  shadow_vs_ = *vs_res;

  const u32 atlas_res = cascade_res * 2u;

  rhi::TextureDesc tex_desc{};
  tex_desc.format = rhi::Format::D32_FLOAT;
  tex_desc.width = atlas_res;
  tex_desc.height = atlas_res;
  tex_desc.usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled;

  auto tex_res = device.CreateTexture(tex_desc);
  if (!tex_res) {
    Release(device);
    return std::unexpected(tex_res.error());
  }
  shadow_tex_ = *tex_res;

  rhi::SamplerDesc samp_desc{};
  samp_desc.filter = rhi::FilterMode::COMPARISON_BILINEAR;
  samp_desc.address_u = rhi::TextureAddressMode::CLAMP;
  samp_desc.address_v = rhi::TextureAddressMode::CLAMP;
  samp_desc.address_w = rhi::TextureAddressMode::CLAMP;
  samp_desc.comparison = rhi::ComparisonFunc::GREATER_EQUAL;

  auto samp_res = device.CreateSampler(samp_desc);
  if (!samp_res) {
    Release(device);
    return std::unexpected(samp_res.error());
  }
  shadow_sampler_ = *samp_res;

  auto tex_slot_res = device.GetBindlessIndex(shadow_tex_, rhi::DescriptorTable::SampledImage);
  if (!tex_slot_res) {
    Release(device);
    return std::unexpected(tex_slot_res.error());
  }
  auto samp_slot_res = device.GetBindlessIndex(shadow_sampler_, rhi::DescriptorTable::Sampler);
  if (!samp_slot_res) {
    Release(device);
    return std::unexpected(samp_slot_res.error());
  }

  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = shadow_vs_;
  pdesc.vertex_entry = "vertexMain";
  pdesc.depth_format = rhi::Format::D32_FLOAT;
  pdesc.rasterizer.cull_mode = rhi::CullMode::BACK;
  pdesc.rasterizer.depth_bias = -1;
  pdesc.rasterizer.slope_scaled_depth_bias = -1.25f;
  pdesc.rasterizer.depth_clip_enable = !device.GetCaps().depth_clamp;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = true;
  pdesc.depth_stencil.depth_write_mask = true;
  pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    Release(device);
    return std::unexpected(pipe_res.error());
  }
  default_pipeline_ = *pipe_res;

  /* Optional alpha-clipped shadow pipelines (single-sided and double-sided). */
  if (auto fs_res =
          gfx::LoadShaderModule(device, assets, "assets/shaders/shadow_depth.fragment.spv",
                                rhi::ShaderStage::Fragment, sizeof(ShadowPush));
      fs_res) {
    shadow_fs_ = *fs_res;
    rhi::GraphicsPipelineDesc ac_desc = pdesc;
    ac_desc.fragment = shadow_fs_;
    ac_desc.fragment_entry = "fragmentMain";
    ac_desc.debug_name = "ShadowCSM_AlphaClip";
    if (auto ac_pipe = device.CreateGraphicsPipeline(ac_desc); ac_pipe) {
      alpha_clip_pipeline_ = *ac_pipe;
    }
    ac_desc.rasterizer.cull_mode = rhi::CullMode::NONE;
    ac_desc.debug_name = "ShadowCSM_AlphaClipDoubleSided";
    if (auto ac_ds = device.CreateGraphicsPipeline(ac_desc); ac_ds) {
      alpha_clip_double_sided_pipeline_ = *ac_ds;
    }
  }
  texture_slot_ = *tex_slot_res;
  sampler_slot_ = *samp_slot_res;
  cascade_res_ = cascade_res;
  atlas_res_ = atlas_res;
  return {};
}

void CascadeShadowPass::SetCustomPipeline(rhi::PipelineHandle pipeline) noexcept {
  custom_pipeline_ = pipeline;
}

bool CascadeShadowPass::IsValid() const noexcept {
  return device_ != nullptr && static_cast<bool>(shadow_tex_) && atlas_res_ > 0u;
}

GpuScene::FrameStats CascadeShadowPass::Record(rhi::CommandEncoder &enc, const GpuScene &scene,
                                               const CascadeShadowData &cascades,
                                               u32 layer_mask) const {
  GpuScene::FrameStats stats{};
  const rhi::PipelineHandle active_pipeline =
      custom_pipeline_ ? custom_pipeline_ : default_pipeline_;
  if (!shadow_tex_ || !active_pipeline || cascade_res_ == 0u || atlas_res_ == 0u) {
    return stats;
  }

  rhi::RenderingAttachment depth_att{};
  depth_att.texture = shadow_tex_;
  depth_att.layout = rhi::ImageLayout::DepthStencilAttachment;
  depth_att.load = rhi::LoadOp::CLEAR;
  depth_att.store = rhi::StoreOp::STORE;
  depth_att.clear_depth = kDepthClearFar;

  rhi::RenderingDesc render_desc{};
  render_desc.width = atlas_res_;
  render_desc.height = atlas_res_;
  render_desc.depth_stencil = &depth_att;
  if (!enc.BeginRendering(render_desc)) {
    return stats;
  }

  constexpr glm::vec3 kCascadeCullEpsilon{0.05f, 0.05f, 0.05f};
  const f32 min_c0_radius = cascades.texel_sizes[0] * 1.5f;

  /* Precompute world AABBs and filter transparent/sub-texel casters once. */
  const auto &queue = scene.Queue();
  scratch_candidates_.clear();
  if (scratch_candidates_.capacity() < queue.size())
    scratch_candidates_.reserve(queue.size());

  u32 matched_objects = 0u;
  for (const RenderObject &obj : queue) {
    if (!obj.casts_shadow || (obj.layer_mask & layer_mask) == 0u)
      continue;
    ++matched_objects;
    const GpuMesh *mesh =
        scene.GetMesh(SelectLodMesh(obj, scene, cascades.camera_pos, cascades.fovy_rad));
    if (!mesh || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u)
      continue;
    const GpuMaterial *mat = scene.GetMaterial(obj.material);
    if (mat != nullptr && (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
                           mat->blend_mode == gfx::MaterialBlendMode::Additive))
      continue;

    ShadowCandidate cand{};
    cand.obj = &obj;
    cand.mesh = mesh;
    cand.mat = mat;
    if (HasValidLocalAabb(mesh->aabb_min, mesh->aabb_max)) {
      const auto [world_min, world_max] = TransformAabb(mesh->aabb_min, mesh->aabb_max, obj.model);
      cand.world_radius = 0.5f * glm::length(world_max - world_min);
      if (cand.world_radius < min_c0_radius)
        continue;
      cand.world_min = world_min - kCascadeCullEpsilon;
      cand.world_max = world_max + kCascadeCullEpsilon;
      cand.has_valid_aabb = true;
    }
    cand.alpha_clip =
        (mat != nullptr && mat->blend_mode == gfx::MaterialBlendMode::AlphaClip &&
         mat->alpha_cutoff > 0.0f && mat->albedo_bindless != 0u && mat->sampler_bindless != 0u);
    cand.double_sided = (mat != nullptr && mat->double_sided);
    if (custom_pipeline_)
      cand.pipeline = custom_pipeline_;
    else if (cand.alpha_clip && cand.double_sided && alpha_clip_double_sided_pipeline_)
      cand.pipeline = alpha_clip_double_sided_pipeline_;
    else if (cand.alpha_clip && alpha_clip_pipeline_)
      cand.pipeline = alpha_clip_pipeline_;
    else
      cand.pipeline = default_pipeline_;
    scratch_candidates_.push_back(cand);
  }

  /* Group by pipeline, VB, IB, and mesh_id to minimize GPU state binds. */
  std::sort(scratch_candidates_.begin(), scratch_candidates_.end(),
            [](const ShadowCandidate &a, const ShadowCandidate &b) noexcept {
              if (a.pipeline.Bits() != b.pipeline.Bits())
                return a.pipeline.Bits() < b.pipeline.Bits();
              if (a.mesh->vertex_buffer.Bits() != b.mesh->vertex_buffer.Bits())
                return a.mesh->vertex_buffer.Bits() < b.mesh->vertex_buffer.Bits();
              if (a.mesh->index_buffer.Bits() != b.mesh->index_buffer.Bits())
                return a.mesh->index_buffer.Bits() < b.mesh->index_buffer.Bits();
              return a.obj->mesh.index < b.obj->mesh.index;
            });

  stats.submitted_objects = matched_objects * 4u;
  rhi::PipelineHandle bound_pipeline{};
  rhi::BufferHandle bound_vb{};
  rhi::BufferHandle bound_ib{};

  if (!scratch_candidates_.empty()) {
    for (u32 c = 0u; c < 4u; ++c) {
      const u32 qx = (c & 1u) * cascade_res_;
      const u32 qy = (c >> 1u) * cascade_res_;
      (void)enc.SetViewport({static_cast<f32>(qx), static_cast<f32>(qy),
                             static_cast<f32>(cascade_res_), static_cast<f32>(cascade_res_), 0.0f,
                             1.0f});
      (void)enc.SetScissor(
          {static_cast<i32>(qx), static_cast<i32>(qy), qx + cascade_res_, qy + cascade_res_});

      const std::array<glm::vec4, 6> cascade_planes =
          ExtractFrustumPlanesReverseZ(cascades.light_vp[c]);
      const f32 min_caster_radius = (c == 0u)   ? min_c0_radius
                                    : (c == 1u) ? (cascades.texel_sizes[1] * 2.5f)
                                    : (c == 2u) ? (cascades.texel_sizes[2] * 4.5f)
                                                : (cascades.texel_sizes[3] * 7.0f);
      const f32 min_alpha_radius = cascades.texel_sizes[c] * 10.0f;

      for (const ShadowCandidate &cand : scratch_candidates_) {
        if (cand.has_valid_aabb &&
            (cand.world_radius < min_caster_radius ||
             !IsAabbVisible(cascade_planes, cand.world_min, cand.world_max))) {
          continue;
        }
        /* Cull small alpha-clip foliage in far cascades and render remaining
         * far alpha-clip casters with the vertex-only pipeline for Early-Z. */
        if (c >= 2u && cand.alpha_clip && cand.has_valid_aabb &&
            cand.world_radius < min_alpha_radius) {
          continue;
        }
        const rhi::PipelineHandle target_pipe =
            (c >= 2u && cand.alpha_clip && !custom_pipeline_) ? default_pipeline_ : cand.pipeline;
        if (target_pipe != bound_pipeline) {
          if (!enc.BindPipeline(target_pipe)) {
            bound_pipeline = rhi::PipelineHandle{};
            continue;
          }
          bound_pipeline = target_pipe;
        }
        const GpuMesh *mesh = cand.mesh;
        if (mesh->vertex_buffer != bound_vb) {
          (void)enc.UseResource(mesh->vertex_buffer);
          bound_vb = mesh->vertex_buffer;
        }
        if (mesh->index_buffer != bound_ib) {
          if (!enc.BindIndexBuffer(mesh->index_buffer, rhi::IndexFormat::UINT32, 0u)) {
            bound_ib = rhi::BufferHandle{};
            continue;
          }
          bound_ib = mesh->index_buffer;
        }
        ShadowPush spc{};
        spc.light_mvp = cascades.light_vp[c] * cand.obj->model;
        spc.vertex_buffer_slot = mesh->vertex_buffer_slot;
        if (target_pipe != default_pipeline_ && cand.alpha_clip && cand.mat != nullptr) {
          spc.albedo_slot = cand.mat->albedo_bindless;
          spc.sampler_slot = cand.mat->sampler_bindless;
          spc.alpha_cutoff = cand.mat->alpha_cutoff;
          spc.uv_scale = cand.mat->uv_scale;
        }
        if (!gfx::PushConstants(enc, spc) ||
            !enc.DrawIndexed(mesh->index_count, 1u, mesh->first_index, mesh->vertex_offset, 0u)) {
          continue;
        }
        ++stats.draw_calls;
        stats.triangles += mesh->index_count / 3u;
      }
    }
  }

  /* CPU fallback for instanced shadow casters. */
  const auto &instanced = scene.InstancedBatches();
  if (!instanced.empty()) {
    for (u32 c = 0u; c < 4u; ++c) {
      const u32 qx = (c & 1u) * cascade_res_;
      const u32 qy = (c >> 1u) * cascade_res_;
      (void)enc.SetViewport({static_cast<f32>(qx), static_cast<f32>(qy),
                             static_cast<f32>(cascade_res_), static_cast<f32>(cascade_res_), 0.0f,
                             1.0f});
      (void)enc.SetScissor(
          {static_cast<i32>(qx), static_cast<i32>(qy), qx + cascade_res_, qy + cascade_res_});
      for (const InstancedBatch &batch : instanced) {
        if (!batch.casts_shadow || (batch.layer_mask & layer_mask) == 0u ||
            batch.transforms.empty()) {
          continue;
        }
        const GpuMesh *mesh = scene.GetMesh(batch.mesh);
        if (!mesh || !mesh->vertex_buffer || !mesh->index_buffer || mesh->index_count == 0u) {
          continue;
        }
        const GpuMaterial *mat = scene.GetMaterial(batch.material);
        if (mat != nullptr && (mat->blend_mode == gfx::MaterialBlendMode::AlphaBlend ||
                               mat->blend_mode == gfx::MaterialBlendMode::Additive)) {
          continue;
        }
        const bool alpha_clip =
            (mat != nullptr && mat->blend_mode == gfx::MaterialBlendMode::AlphaClip &&
             mat->alpha_cutoff > 0.0f && mat->albedo_bindless != 0u && mat->sampler_bindless != 0u);
        rhi::PipelineHandle target_pipe = default_pipeline_;
        if (custom_pipeline_) {
          target_pipe = custom_pipeline_;
        } else if (c < 2u && alpha_clip) {
          target_pipe = (mat->double_sided && alpha_clip_double_sided_pipeline_)
                            ? alpha_clip_double_sided_pipeline_
                            : (alpha_clip_pipeline_ ? alpha_clip_pipeline_ : default_pipeline_);
        }
        if (target_pipe != bound_pipeline) {
          if (!enc.BindPipeline(target_pipe)) {
            bound_pipeline = rhi::PipelineHandle{};
            continue;
          }
          bound_pipeline = target_pipe;
        }
        if (mesh->vertex_buffer != bound_vb) {
          (void)enc.UseResource(mesh->vertex_buffer);
          bound_vb = mesh->vertex_buffer;
        }
        if (mesh->index_buffer != bound_ib) {
          if (!enc.BindIndexBuffer(mesh->index_buffer, rhi::IndexFormat::UINT32, 0u)) {
            bound_ib = rhi::BufferHandle{};
            continue;
          }
          bound_ib = mesh->index_buffer;
        }
        for (const glm::mat4 &xform : batch.transforms) {
          ++stats.submitted_objects;
          ShadowPush spc{};
          spc.light_mvp = cascades.light_vp[c] * xform;
          spc.vertex_buffer_slot = mesh->vertex_buffer_slot;
          if (target_pipe != default_pipeline_ && alpha_clip && mat != nullptr) {
            spc.albedo_slot = mat->albedo_bindless;
            spc.sampler_slot = mat->sampler_bindless;
            spc.alpha_cutoff = mat->alpha_cutoff;
            spc.uv_scale = mat->uv_scale;
          }
          if (gfx::PushConstants(enc, spc) &&
              enc.DrawIndexed(mesh->index_count, 1u, mesh->first_index, mesh->vertex_offset, 0u)) {
            ++stats.draw_calls;
            stats.triangles += mesh->index_count / 3u;
          }
        }
      }
    }
  }

  (void)enc.EndRendering();

  (void)enc.UseResource(shadow_tex_);
  if (shadow_sampler_) {
    (void)enc.UseResource(shadow_sampler_);
  }

  return stats;
}

GpuScene::FrameStats CascadeShadowPass::RecordIndirect(rhi::CommandEncoder &enc,
                                                       const GpuCullPass &shadow_cull,
                                                       const CascadeShadowData &cascades) const {
  GpuScene::FrameStats stats{};
  const rhi::PipelineHandle active_pipeline =
      custom_pipeline_ ? custom_pipeline_ : default_pipeline_;
  if (!shadow_tex_ || !active_pipeline || cascade_res_ == 0u || atlas_res_ == 0u) {
    return stats;
  }

  rhi::RenderingAttachment depth_att{};
  depth_att.texture = shadow_tex_;
  depth_att.layout = rhi::ImageLayout::DepthStencilAttachment;
  depth_att.load = rhi::LoadOp::CLEAR;
  depth_att.store = rhi::StoreOp::STORE;
  depth_att.clear_depth = kDepthClearFar;

  rhi::RenderingDesc render_desc{};
  render_desc.width = atlas_res_;
  render_desc.height = atlas_res_;
  render_desc.depth_stencil = &depth_att;
  if (!enc.BeginRendering(render_desc)) {
    return stats;
  }

  const rhi::BufferHandle indirect_buf = shadow_cull.IndirectBuffer();
  const rhi::BufferHandle count_buf = shadow_cull.DrawCountBuffer();
  const u32 objects_slot = shadow_cull.ObjectsBindlessSlot();
  const rhi::BufferHandle instances_buf = shadow_cull.InstancesBuffer();
  const u32 instances_slot = shadow_cull.InstancesBindlessSlot();
  const u32 stride = shadow_cull.IndirectStride();
  if (shadow_cull.HasCascadeDraws() && indirect_buf && count_buf && objects_slot != 0u) {
    (void)enc.UseResource(indirect_buf);
    (void)enc.UseResource(count_buf);
    (void)enc.UseResource(shadow_cull.ObjectsBuffer());
    if (instances_buf) {
      (void)enc.UseResource(instances_buf);
    }

    const auto &cascade_buckets = shadow_cull.CascadeBuckets();
    rhi::PipelineHandle bound_pipeline{};
    rhi::BufferHandle bound_vb{};
    rhi::BufferHandle bound_ib{};

    auto resolve_pipe = [&](u32 cascade_idx, u8 variant) noexcept -> rhi::PipelineHandle {
      if (custom_pipeline_) {
        return custom_pipeline_;
      }
      if (cascade_idx >= 2u || variant == 0u) {
        return default_pipeline_;
      }
      if (variant == 2u && alpha_clip_double_sided_pipeline_) {
        return alpha_clip_double_sided_pipeline_;
      }
      return alpha_clip_pipeline_ ? alpha_clip_pipeline_ : default_pipeline_;
    };

    for (u32 c = 0u; c < 4u; ++c) {
      const u32 qx = (c & 1u) * cascade_res_;
      const u32 qy = (c >> 1u) * cascade_res_;
      (void)enc.SetViewport({static_cast<f32>(qx), static_cast<f32>(qy),
                             static_cast<f32>(cascade_res_), static_cast<f32>(cascade_res_), 0.0f,
                             1.0f});
      (void)enc.SetScissor(
          {static_cast<i32>(qx), static_cast<i32>(qy), qx + cascade_res_, qy + cascade_res_});

      ShadowPush spc{};
      spc.light_mvp = cascades.light_vp[c];
      spc.object_buffer_slot = objects_slot;
      spc.flags = 1u;
      spc.instances_slot = instances_slot;
      bool pushed_for_cascade = false;
      u32 pushed_vb_slot = 0u;

      for (const GpuDrawBucket &b : cascade_buckets[c]) {
        if (b.max_draws == 0u || !b.vertex_buffer || !b.index_buffer) {
          continue;
        }
        stats.submitted_objects += b.max_draws;
        const rhi::PipelineHandle target_pipe = resolve_pipe(c, b.pipeline_variant);
        if (target_pipe != bound_pipeline) {
          if (!enc.BindPipeline(target_pipe)) {
            bound_pipeline = rhi::PipelineHandle{};
            continue;
          }
          bound_pipeline = target_pipe;
          pushed_for_cascade = false;
        }
        if (!pushed_for_cascade || b.vertex_buffer_slot != pushed_vb_slot) {
          spc.vertex_buffer_slot = b.vertex_buffer_slot;
          if (!gfx::PushConstants(enc, spc)) {
            continue;
          }
          pushed_for_cascade = true;
          pushed_vb_slot = b.vertex_buffer_slot;
        }
        if (b.vertex_buffer != bound_vb) {
          (void)enc.UseResource(b.vertex_buffer);
          bound_vb = b.vertex_buffer;
        }
        if (b.index_buffer != bound_ib) {
          if (!enc.BindIndexBuffer(b.index_buffer, rhi::IndexFormat::UINT32, 0u)) {
            bound_ib = rhi::BufferHandle{};
            continue;
          }
          bound_ib = b.index_buffer;
        }
        const u64 ind_off = static_cast<u64>(b.indirect_base) * static_cast<u64>(stride);
        const u64 cnt_off = static_cast<u64>(b.draw_count_index) * sizeof(u32);
        if (enc.DrawIndexedIndirectCount(indirect_buf, ind_off, count_buf, cnt_off, b.max_draws,
                                         stride)) {
          ++stats.draw_calls;
          stats.triangles += static_cast<u32>(
              (b.total_indices > 0ull) ? (b.total_indices / 3ull)
                                       : (static_cast<u64>(b.index_count / 3u) * b.max_draws));
        }
      }
    }
  }

  (void)enc.EndRendering();

  (void)enc.UseResource(shadow_tex_);
  if (shadow_sampler_) {
    (void)enc.UseResource(shadow_sampler_);
  }
  return stats;
}

gfx::GraphHandle CascadeShadowPass::AddToGraph(gfx::FrameBuilder &frame,
                                               const CascadeShadowInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.scene == nullptr) {
    return {};
  }
  if (input.cull != nullptr) {
    return AddIndirect(frame, input);
  }
  const gfx::GraphHandle shadow_res =
      frame.ImportTexture("ShadowCsmAtlas", shadow_tex_, rhi::Format::D32_FLOAT, atlas_res_,
                          atlas_res_, texture_slot_, 0u, false);
  gfx::PassBuilder pass = frame.AddPass("ShadowCSM", rhi::QueueType::Graphics);
  for (const gfx::GraphHandle r : input.reads) {
    if (r.IsValid()) {
      pass.ReadBuffer(r, rhi::PipelineStage::VertexShader);
    }
  }
  pass.Write(shadow_res, rhi::ImageLayout::DepthStencilAttachment, rhi::PipelineStage::DepthStencil)
      .Execute([this, scene = input.scene, cascades = input.cascades, layer_mask = input.layer_mask,
                out_stats = input.out_stats](gfx::RenderPassCtx &ctx) -> VoidResult {
        gfx::ScopedGpuTimestamp ts(ctx.encoder, "ShadowCSM", ctx.gpu_profiler_enabled);
        const GpuScene::FrameStats stats = Record(ctx.encoder, *scene, cascades, layer_mask);
        if (out_stats != nullptr) {
          *out_stats = stats;
        }
        return {};
      });
  return shadow_res;
}

gfx::GraphHandle CascadeShadowPass::AddIndirect(gfx::FrameBuilder &frame,
                                                const CascadeShadowInput &input) {
  GpuCullPass &shadow_cull = *input.cull;
  if (!shadow_cull.IsValid()) {
    return {};
  }
  if (auto r = shadow_cull.Reserve(*input.scene, 4u); !r) {
    frame.Fail(r.error());
    return {};
  }
  const u64 ind_bytes = static_cast<u64>(std::max(shadow_cull.MaxCommands(), 1u)) *
                        static_cast<u64>(sizeof(GpuIndirectDrawCommand));
  const gfx::GraphHandle cull_res = frame.ImportBuffer(
      "ShadowCsmIndirect", shadow_cull.NextIndirectBuffer(), ind_bytes, true, false);
  gfx::PassBuilder cull_pass = frame.AddPass("ShadowCsmCull", rhi::QueueType::Graphics);
  for (const gfx::GraphHandle r : input.reads) {
    if (r.IsValid()) {
      cull_pass.ReadBuffer(r, rhi::PipelineStage::Compute);
    }
  }
  cull_pass.WriteBuffer(cull_res, rhi::PipelineStage::Compute)
      .Execute([&shadow_cull, scene = input.scene, cascades = input.cascades,
                layer_mask = input.layer_mask](gfx::RenderPassCtx &ctx) -> VoidResult {
        auto r = shadow_cull.DispatchShadowCascades(ctx.device, ctx.encoder, *scene, cascades,
                                                    layer_mask, ctx.gpu_profiler_enabled);
        if (!r) {
          return std::unexpected(r.error());
        }
        return {};
      });

  const gfx::GraphHandle shadow_res =
      frame.ImportTexture("ShadowCsmAtlas", shadow_tex_, rhi::Format::D32_FLOAT, atlas_res_,
                          atlas_res_, texture_slot_, 0u, false);
  frame.AddPass("ShadowCSM", rhi::QueueType::Graphics)
      .ReadBuffer(cull_res, rhi::PipelineStage::VertexShader)
      .Write(shadow_res, rhi::ImageLayout::DepthStencilAttachment, rhi::PipelineStage::DepthStencil)
      .Execute([this, &shadow_cull, cascades = input.cascades,
                out_stats = input.out_stats](gfx::RenderPassCtx &ctx) -> VoidResult {
        gfx::ScopedGpuTimestamp ts(ctx.encoder, "ShadowCSM", ctx.gpu_profiler_enabled);
        const GpuScene::FrameStats stats = RecordIndirect(ctx.encoder, shadow_cull, cascades);
        if (out_stats != nullptr) {
          *out_stats = stats;
        }
        return {};
      });
  return shadow_res;
}

void CascadeShadowPass::Release(rhi::RhiDevice &device) noexcept {
  gfx::DestroyHandle(device, alpha_clip_double_sided_pipeline_);
  gfx::DestroyHandle(device, alpha_clip_pipeline_);
  gfx::DestroyHandle(device, default_pipeline_);
  gfx::DestroyHandle(device, shadow_fs_);
  gfx::DestroyHandle(device, shadow_vs_);
  gfx::DestroyHandle(device, shadow_sampler_);
  gfx::DestroyHandle(device, shadow_tex_);
  custom_pipeline_ = rhi::PipelineHandle{};
  texture_slot_ = 0u;
  sampler_slot_ = 0u;
  cascade_res_ = 0u;
  atlas_res_ = 0u;
  scratch_candidates_.clear();
  device_ = nullptr;
}

void CascadeShadowPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} /* namespace mosaic::gfx_3d */
