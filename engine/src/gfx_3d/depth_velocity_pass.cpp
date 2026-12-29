#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>

#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <utility>

namespace mosaic::gfx_3d {

namespace {

struct DepthVelocityPush {
  u32 frame_params_slot = 0u;
  u32 object_buffer_slot = 0u;
  u32 flags = 0u;
  u32 base_instance = 0u;
  u32 instances_slot = 0u;
  u32 vertex_buffer_slot = 0u;
  u32 pad0 = 0u;
  u32 pad1 = 0u;
};
static_assert(sizeof(DepthVelocityPush) == 32u);

} /* namespace */

/* DepthVelocityPass */

DepthVelocityPass::DepthVelocityPass(DepthVelocityPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      vs_(std::exchange(other.vs_, rhi::ShaderHandle{})),
      fs_(std::exchange(other.fs_, rhi::ShaderHandle{})),
      fs_depth_only_(std::exchange(other.fs_depth_only_, rhi::ShaderHandle{})),
      pipes_(std::exchange(other.pipes_, {})),
      velocity_tex_(std::exchange(other.velocity_tex_, rhi::TextureHandle{})),
      velocity_slot_(std::exchange(other.velocity_slot_, 0u)),
      width_(std::exchange(other.width_, 0u)), height_(std::exchange(other.height_, 0u)),
      frame_ring_(std::move(other.frame_ring_)),
      frame_cursor_(std::exchange(other.frame_cursor_, 0u)) {}

DepthVelocityPass &DepthVelocityPass::operator=(DepthVelocityPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vs_ = std::exchange(other.vs_, rhi::ShaderHandle{});
    fs_ = std::exchange(other.fs_, rhi::ShaderHandle{});
    fs_depth_only_ = std::exchange(other.fs_depth_only_, rhi::ShaderHandle{});
    pipes_ = std::exchange(other.pipes_, {});
    velocity_tex_ = std::exchange(other.velocity_tex_, rhi::TextureHandle{});
    velocity_slot_ = std::exchange(other.velocity_slot_, 0u);
    width_ = std::exchange(other.width_, 0u);
    height_ = std::exchange(other.height_, 0u);
    frame_ring_ = std::move(other.frame_ring_);
    frame_cursor_ = std::exchange(other.frame_cursor_, 0u);
  }
  return *this;
}

DepthVelocityPass::~DepthVelocityPass() noexcept { Destroy(); }

Result<DepthVelocityPass> DepthVelocityPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                                    const DepthVelocityDesc &) {
  DepthVelocityPass pass;
  if (auto r = pass.Init(device, assets); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult DepthVelocityPass::Init(rhi::RhiDevice &device, const Assets &assets) {
  device_ = &device;

  MOSAIC_TRY([&]() -> VoidResult {
    auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/depth_velocity.vertex",
                                        rhi::ShaderStage::Vertex, sizeof(DepthVelocityPush));
    if (!vs_res)
      return std::unexpected(vs_res.error());
    vs_ = *vs_res;
    auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/depth_velocity.fragment",
                                        rhi::ShaderStage::Fragment, sizeof(DepthVelocityPush));
    if (!fs_res)
      return std::unexpected(fs_res.error());
    fs_ = *fs_res;
    if (auto dfs_res = gfx::LoadShaderModule(device, assets,
                                             "assets/shaders/depth_velocity_depth_only.fragment",
                                             rhi::ShaderStage::Fragment, sizeof(DepthVelocityPush));
        dfs_res) {
      fs_depth_only_ = *dfs_res;
    }
    return frame_ring_.Create(device, 1u, "DepthVelocityFrameData");
  }());

  const std::array<rhi::Format, 1> color_formats = {kVelocityFormat};

  auto make_pipe = [&](u32 idx, rhi::CullMode cull, bool write_vel, bool with_fs, bool tess_bias,
                       std::string_view name) -> VoidResult {
    rhi::GraphicsPipelineDesc pdesc{};
    const bool use_depth_only_fs = with_fs && !write_vel && static_cast<bool>(fs_depth_only_);
    pdesc.vertex = vs_;
    pdesc.fragment = use_depth_only_fs ? fs_depth_only_ : (with_fs ? fs_ : rhi::ShaderHandle{});
    pdesc.vertex_entry = "vertexMain";
    pdesc.fragment_entry = use_depth_only_fs ? "fragmentMainDepthOnly" : "fragmentMain";
    pdesc.color_formats =
        write_vel ? std::span<const rhi::Format>{color_formats} : std::span<const rhi::Format>{};
    pdesc.depth_format = rhi::Format::D32_FLOAT;
    pdesc.rasterizer.cull_mode = cull;
    if (tess_bias) {
      pdesc.rasterizer.depth_bias = -4;
      pdesc.rasterizer.slope_scaled_depth_bias = -1.0f;
    }
    pdesc.front_face = rhi::FrontFace::CounterClockwise;
    pdesc.depth_stencil.depth_enable = true;
    pdesc.depth_stencil.depth_write_mask = true;
    pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;
    pdesc.debug_name = name;
    auto pr = device.CreateGraphicsPipeline(pdesc);
    if (!pr)
      return std::unexpected(pr.error());
    pipes_[idx] = *pr;
    return {};
  };

  MOSAIC_TRY(make_pipe(0u, rhi::CullMode::BACK, true, true, false, "DepthVelocity_CullBack"));
  MOSAIC_TRY(make_pipe(1u, rhi::CullMode::NONE, true, true, false, "DepthVelocity_DoubleSided"));
  MOSAIC_TRY(make_pipe(2u, rhi::CullMode::BACK, true, true, true, "DepthVelocity_TessBiased"));
  MOSAIC_TRY(make_pipe(3u, rhi::CullMode::BACK, false, false, false, "DepthOnly_CullBack"));
  MOSAIC_TRY(make_pipe(4u, rhi::CullMode::NONE, false, false, false, "DepthOnly_DoubleSided"));
  MOSAIC_TRY(make_pipe(5u, rhi::CullMode::BACK, false, false, true, "DepthOnly_TessBiased"));
  MOSAIC_TRY(make_pipe(6u, rhi::CullMode::BACK, false, true, false, "DepthOnly_AlphaCullBack"));
  MOSAIC_TRY(make_pipe(7u, rhi::CullMode::NONE, false, true, false, "DepthOnly_AlphaDoubleSided"));
  return {};
}

VoidResult DepthVelocityPass::EnsureSize(rhi::RhiDevice &device, u32 width, u32 height) {
  if (width == 0u || height == 0u) {
    return {};
  }
  if (velocity_tex_ && width_ == width && height_ == height) {
    return {};
  }
  if (velocity_tex_) {
    (void)device.Destroy(velocity_tex_);
    velocity_tex_ = rhi::TextureHandle{};
  }
  velocity_slot_ = 0u;
  width_ = 0u;
  height_ = 0u;

  auto tres = device.CreateTexture({
      .format = kVelocityFormat,
      .width = width,
      .height = height,
      .usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
      .debug_name = "DepthVelocityBuffer",
  });
  if (!tres) {
    return std::unexpected(tres.error());
  }
  velocity_tex_ = *tres;

  auto sres = device.GetBindlessIndex(velocity_tex_, rhi::DescriptorTable::SampledImage);
  if (!sres) {
    (void)device.Destroy(velocity_tex_);
    velocity_tex_ = rhi::TextureHandle{};
    return std::unexpected(sres.error());
  }
  velocity_slot_ = *sres;
  width_ = width;
  height_ = height;
  return {};
}

VoidResult DepthVelocityPass::RecordGpuDriven(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                              const DepthVelocityInput &input,
                                              rhi::TextureHandle depth_tex, u32 width, u32 height,
                                              bool record_timestamp) {
  if (!depth_tex || (input.write_velocity && !velocity_tex_)) {
    return {};
  }
  const GpuCullPass &cull_pass = *input.cull_pass;
  const u32 next = (frame_cursor_ + 1u) % kFramesInFlight;
  const DepthVelocityFrameData fd{input.curr_vp_jittered, input.curr_vp_unjittered,
                                  input.prev_vp_unjittered, input.clip_plane};
  MOSAIC_TRY(
      frame_ring_.WriteSlot(device, next, std::span<const DepthVelocityFrameData, 1>{&fd, 1u}));
  const rhi::BufferHandle fbuf = frame_ring_.Buffer(next);
  const u32 fslot = frame_ring_.BindlessSlot(next);
  frame_cursor_ = next;

  gfx::ScopedGpuTimestamp ts(enc, "DepthVelocityPrePass", record_timestamp);

  rhi::RenderingAttachment vel_att{};
  vel_att.texture = velocity_tex_;
  vel_att.layout = rhi::ImageLayout::ColorAttachment;
  vel_att.load = rhi::LoadOp::CLEAR;
  vel_att.store = rhi::StoreOp::STORE;
  vel_att.clear_color = {0.0f, 0.0f, 0.0f, 0.0f};

  rhi::RenderingAttachment depth_att{};
  depth_att.texture = depth_tex;
  depth_att.layout = rhi::ImageLayout::DepthStencilAttachment;
  depth_att.load = rhi::LoadOp::CLEAR;
  depth_att.store = rhi::StoreOp::STORE;
  depth_att.clear_depth = kDepthClearFar;

  const std::array<rhi::RenderingAttachment, 1> color_arr = {vel_att};
  const std::span<const rhi::RenderingAttachment> colors =
      input.write_velocity ? std::span<const rhi::RenderingAttachment>{color_arr}
                           : std::span<const rhi::RenderingAttachment>{};
  MOSAIC_TRY(enc.BeginRendering(
      {.width = width, .height = height, .colors = colors, .depth_stencil = &depth_att}));

  (void)enc.SetViewport(
      {0.0f, 0.0f, static_cast<f32>(width), static_cast<f32>(height), 0.0f, 1.0f});
  (void)enc.SetScissor({0, 0, width, height});
  (void)enc.UseResource(fbuf);

  const rhi::BufferHandle ind_buf = cull_pass.IndirectBuffer();
  const rhi::BufferHandle cnt_buf = cull_pass.DrawCountBuffer();
  const rhi::BufferHandle obj_buf = cull_pass.ObjectsBuffer();
  const u32 obj_slot = cull_pass.ObjectsBindlessSlot();
  const rhi::BufferHandle inst_buf = cull_pass.InstancesBuffer();
  const u32 inst_slot = cull_pass.InstancesBindlessSlot();
  const u32 stride = cull_pass.IndirectStride();

  if (ind_buf && cnt_buf && obj_buf && obj_slot != 0u && cull_pass.HasCompactedDraws()) {
    (void)enc.UseResource(ind_buf);
    (void)enc.UseResource(cnt_buf);
    (void)enc.UseResource(obj_buf);
    if (inst_buf) {
      (void)enc.UseResource(inst_buf);
    }

    DepthVelocityPush pc{fslot, obj_slot, 0u, 0u, inst_slot, 0u, 0u, 0u};
    rhi::PipelineHandle bound_pipe{};
    rhi::BufferHandle bound_vb{};
    rhi::BufferHandle bound_ib{};
    bool pushed_pc = false;
    u32 pushed_vb_slot = 0u;

    for (const GpuDrawBucket &b : cull_pass.OpaqueBuckets()) {
      if (b.max_draws == 0u || !b.vertex_buffer || !b.index_buffer)
        continue;
      u32 pidx = 0u;
      if (input.write_velocity) {
        pidx = (b.pipeline_variant == 4u) ? 2u : (b.pipeline_variant == 1u ? 1u : 0u);
      } else if (b.pipeline_variant == 4u) {
        pidx = 5u;
      } else if (b.has_alpha_clip) {
        pidx = (b.pipeline_variant == 1u) ? 7u : 6u;
      } else {
        pidx = (b.pipeline_variant == 1u) ? 4u : 3u;
      }
      const rhi::PipelineHandle target_pipe = pipes_[pidx];
      if (target_pipe != bound_pipe) {
        if (!enc.BindPipeline(target_pipe)) {
          bound_pipe = rhi::PipelineHandle{};
          continue;
        }
        bound_pipe = target_pipe;
        pushed_pc = false;
      }
      if (!pushed_pc || b.vertex_buffer_slot != pushed_vb_slot) {
        pc.vertex_buffer_slot = b.vertex_buffer_slot;
        if (!gfx::PushConstants(enc, pc))
          continue;
        pushed_pc = true;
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
      (void)enc.DrawIndexedIndirectCount(ind_buf, ind_off, cnt_buf, cnt_off, b.max_draws, stride);
    }
  }

  (void)enc.EndRendering();
  if (input.write_velocity) {
    (void)enc.UseResource(velocity_tex_);
  }
  return {};
}

gfx::GraphHandle DepthVelocityPass::AddToGraph(gfx::FrameBuilder &frame,
                                               const DepthVelocityInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.cull_pass == nullptr ||
      !input.cull_indirect.IsValid() || !input.depth_target.IsValid()) {
    return {};
  }
  gfx::GraphHandle velocity_res{};
  if (input.write_velocity) {
    if (auto r = EnsureSize(*device_, frame.Width(), frame.Height()); !r) {
      frame.Fail(r.error());
      return {};
    }
    velocity_res = frame.ImportTexture("SceneVelocityRG16F", velocity_tex_, kVelocityFormat, width_,
                                       height_, velocity_slot_, 0u, false);
  }
  gfx::PassBuilder pass = frame.AddPass("DepthVelocityPrePass", rhi::QueueType::Graphics);
  pass.ReadBuffer(input.cull_indirect, rhi::PipelineStage::VertexShader)
      .Write(input.depth_target, rhi::ImageLayout::DepthStencilAttachment,
             rhi::PipelineStage::DepthStencil);
  if (input.write_velocity) {
    pass.Write(velocity_res, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput);
  }
  pass.Execute([this, input](gfx::RenderPassCtx &ctx) -> VoidResult {
    const rhi::TextureHandle depth_tex = ctx.Texture(input.depth_target);
    return depth_tex ? RecordGpuDriven(ctx.device, ctx.encoder, input, depth_tex, ctx.width,
                                       ctx.height, ctx.gpu_profiler_enabled)
                     : VoidResult{};
  });
  return velocity_res;
}

void DepthVelocityPass::Release(rhi::RhiDevice &device) noexcept {
  for (auto &p : pipes_) {
    gfx::DestroyHandle(device, p);
  }
  gfx::DestroyHandle(device, fs_depth_only_);
  gfx::DestroyHandle(device, fs_);
  gfx::DestroyHandle(device, vs_);
  gfx::DestroyHandle(device, velocity_tex_);
  frame_ring_.Destroy(device);
  velocity_slot_ = 0u;
  width_ = 0u;
  height_ = 0u;
  frame_cursor_ = 0u;
  device_ = nullptr;
}

void DepthVelocityPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} /* namespace mosaic::gfx_3d */
