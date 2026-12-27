#include <mosaic/gfx_3d/water_surface_pass.hpp>

#include <algorithm>
#include <array>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>

namespace mosaic::gfx_3d {

PlanarReflectionCamera ComputePlanarReflectionViewProj(const glm::mat4 &camera_view,
                                                       const glm::mat4 &camera_proj,
                                                       const glm::vec3 &camera_pos,
                                                       f32 plane_height, f32 clip_bias) noexcept {
  glm::mat4 reflect_y(1.0f);
  reflect_y[1][1] = -1.0f;
  reflect_y[3][1] = 2.0f * plane_height;

  PlanarReflectionCamera out{};
  out.view = camera_view * reflect_y;
  out.view_proj = camera_proj * out.view;
  out.position = glm::vec3(camera_pos.x, 2.0f * plane_height - camera_pos.y, camera_pos.z);
  out.clip_plane = glm::vec4(0.0f, 1.0f, 0.0f, -plane_height + clip_bias);
  return out;
}

WaterSurfacePass::WaterSurfacePass(WaterSurfacePass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), desc_(std::exchange(other.desc_, {})),
      vertex_shader_(std::move(other.vertex_shader_)),
      fragment_shader_(std::move(other.fragment_shader_)), pipeline_(std::move(other.pipeline_)),
      linear_clamp_sampler_(std::move(other.linear_clamp_sampler_)),
      linear_clamp_sampler_slot_(std::exchange(other.linear_clamp_sampler_slot_, 0u)),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      depth_format_(std::exchange(other.depth_format_, rhi::Format::UNKNOWN)) {}

WaterSurfacePass &WaterSurfacePass::operator=(WaterSurfacePass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    desc_ = std::exchange(other.desc_, {});
    vertex_shader_ = std::move(other.vertex_shader_);
    fragment_shader_ = std::move(other.fragment_shader_);
    pipeline_ = std::move(other.pipeline_);
    linear_clamp_sampler_ = std::move(other.linear_clamp_sampler_);
    linear_clamp_sampler_slot_ = std::exchange(other.linear_clamp_sampler_slot_, 0u);
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    depth_format_ = std::exchange(other.depth_format_, rhi::Format::UNKNOWN);
  }
  return *this;
}

WaterSurfacePass::~WaterSurfacePass() noexcept { Destroy(); }

Result<WaterSurfacePass> WaterSurfacePass::Create(rhi::RhiDevice &device, const Assets &assets,
                                                  const WaterSurfaceDesc &desc) {
  WaterSurfacePass pass;
  if (auto r = pass.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult WaterSurfacePass::Init(rhi::RhiDevice &device, const Assets &assets,
                                  const WaterSurfaceDesc &desc) {
  device_ = &device;
  desc_ = desc;
  desc_.grid_subdivs = std::max(1u, desc_.grid_subdivs);

  auto vs_res = gfx::LoadShaderModule(device, assets, desc_.vert_path, rhi::ShaderStage::Vertex,
                                      sizeof(WaterSurfacePush));
  if (!vs_res) {
    Release(device);
    return std::unexpected(vs_res.error());
  }
  vertex_shader_ = *vs_res;

  auto fs_res = gfx::LoadShaderModule(device, assets, desc_.frag_path, rhi::ShaderStage::Fragment,
                                      sizeof(WaterSurfacePush));
  if (!fs_res) {
    Release(device);
    return std::unexpected(fs_res.error());
  }
  fragment_shader_ = *fs_res;

  rhi::SamplerDesc sdesc{};
  sdesc.debug_name = "WaterSurfaceLinearClamp";
  sdesc.filter = rhi::FilterMode::BILINEAR;
  sdesc.address_u = rhi::TextureAddressMode::CLAMP;
  sdesc.address_v = rhi::TextureAddressMode::CLAMP;
  sdesc.address_w = rhi::TextureAddressMode::CLAMP;
  auto samp_res = device.CreateSampler(sdesc);
  if (!samp_res) {
    Release(device);
    return std::unexpected(samp_res.error());
  }
  linear_clamp_sampler_ = *samp_res;

  auto slot_res =
      device.GetBindlessIndex(linear_clamp_sampler_.Get(), rhi::DescriptorTable::Sampler);
  if (!slot_res) {
    Release(device);
    return std::unexpected(slot_res.error());
  }
  linear_clamp_sampler_slot_ = *slot_res;
  return {};
}

VoidResult WaterSurfacePass::EnsurePipeline(rhi::RhiDevice &device, rhi::Format color_format,
                                            rhi::Format depth_format) {
  if (!vertex_shader_ || !fragment_shader_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "WaterSurfacePass::EnsurePipeline: shaders are not initialized",
    });
  }
  if (color_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "WaterSurfacePass::EnsurePipeline: color_format must be valid",
    });
  }
  if (pipeline_ && color_format_ == color_format && depth_format_ == depth_format) {
    return {};
  }

  const std::array<rhi::Format, 1> color_formats = {color_format};
  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = vertex_shader_.Get();
  pdesc.fragment = fragment_shader_.Get();
  pdesc.vertex_entry = "vertexMain";
  pdesc.fragment_entry = "fragmentMain";
  pdesc.color_formats = color_formats;
  pdesc.depth_format = depth_format;
  pdesc.samples = 1u;
  pdesc.rasterizer.cull_mode = rhi::CullMode::NONE;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = (depth_format != rhi::Format::UNKNOWN);
  pdesc.depth_stencil.depth_write_mask = (depth_format != rhi::Format::UNKNOWN);
  pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;
  pdesc.debug_name = "WaterSurfacePass";

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  pipeline_.Destroy(device);
  pipeline_ = *pipe_res;
  color_format_ = color_format;
  depth_format_ = depth_format;
  return {};
}

WaterSurfacePass::ReflectionTargets
WaterSurfacePass::AcquireReflectionTargets(gfx::FrameBuilder &frame, u32 main_width,
                                           u32 main_height, const WaterSurfaceInstance &surface,
                                           rhi::Format color_format) const {
  if (!surface.reflection_enabled || frame.IsSkipped() || main_width == 0u || main_height == 0u ||
      color_format == rhi::Format::UNKNOWN) {
    return {};
  }
  const f32 scale = std::clamp(surface.reflection_res_scale, 0.125f, 1.0f);
  const u32 rw = std::max(1u, static_cast<u32>(static_cast<f32>(main_width) * scale));
  const u32 rh = std::max(1u, static_cast<u32>(static_cast<f32>(main_height) * scale));
  ReflectionTargets out{};
  out.color = frame.Target("WaterPlanarReflectionColor", color_format, rw, rh);
  out.depth = frame.Target("WaterPlanarReflectionDepth", rhi::Format::D32_FLOAT, rw, rh);
  return out;
}

gfx::GraphHandle WaterSurfacePass::AddToGraph(gfx::FrameBuilder &frame,
                                              const WaterSurfaceInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.surface == nullptr ||
      !input.color_target.IsValid() || !input.depth_target.IsValid()) {
    return input.color_target;
  }

  const WaterSurfaceInstance surface = *input.surface;
  const gfx::GraphHandle color_target = input.color_target;
  const gfx::GraphHandle depth_target = input.depth_target;
  const gfx::GraphHandle color_snapshot = input.color_snapshot;
  const gfx::GraphHandle depth_snapshot = input.depth_snapshot;
  const gfx::GraphHandle reflection_color = input.reflection_color;
  const u32 grid_subdivs = std::max(1u, desc_.grid_subdivs);

  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  if (color_snapshot.IsValid()) {
    pass.Read(color_snapshot, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader);
  }
  if (depth_snapshot.IsValid()) {
    pass.Read(depth_snapshot, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader);
  }
  if (reflection_color.IsValid()) {
    pass.Read(reflection_color, rhi::ImageLayout::ShaderReadOnly,
              rhi::PipelineStage::FragmentShader);
  }
  pass.Write(color_target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Write(depth_target, rhi::ImageLayout::DepthStencilAttachment,
             rhi::PipelineStage::DepthStencil)
      .Execute([this, surface, color_target, depth_target, color_snapshot, depth_snapshot,
                reflection_color, grid_subdivs, time_sec = input.time_sec,
                frame_ubo_slot = input.frame_ubo.slot,
                frame_ubo_handle = input.frame_ubo.handle](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::Format col_fmt = ctx.TextureFormat(color_target);
        const rhi::Format dep_fmt = ctx.TextureFormat(depth_target);
        if (auto r = EnsurePipeline(ctx.device,
                                    col_fmt != rhi::Format::UNKNOWN ? col_fmt : desc_.color_format,
                                    dep_fmt != rhi::Format::UNKNOWN ? dep_fmt : desc_.depth_format);
            !r) {
          return r;
        }

        const rhi::RenderingAttachment col_att{
            .texture = ctx.Texture(color_target),
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const rhi::RenderingAttachment dep_att{
            .texture = ctx.Texture(depth_target),
            .layout = rhi::ImageLayout::DepthStencilAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const std::array<rhi::RenderingAttachment, 1> colors = {col_att};
        if (auto r = ctx.encoder.BeginRendering({.width = ctx.width,
                                                 .height = ctx.height,
                                                 .colors = colors,
                                                 .depth_stencil = &dep_att});
            !r) {
          return r;
        }

        (void)ctx.encoder.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
        (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
        if (frame_ubo_handle) {
          (void)ctx.encoder.UseResource(frame_ubo_handle);
        }

        const u32 color_snap_slot =
            color_snapshot.IsValid() ? ctx.BindlessSlot(color_snapshot) : 0u;
        const u32 depth_snap_slot =
            depth_snapshot.IsValid() ? ctx.BindlessSlot(depth_snapshot) : 0u;
        const u32 refl_slot =
            reflection_color.IsValid() ? ctx.BindlessSlot(reflection_color) : 0u;

        u32 flags = 0u;
        if (refl_slot != 0u) {
          flags |= kWaterFlagHasReflection;
        }
        if (color_snap_slot != 0u && depth_snap_slot != 0u) {
          flags |= kWaterFlagHasRefraction;
        }

        WaterSurfacePush pc{};
        pc.world_pos_half_x = glm::vec4(surface.center_xz.x, surface.plane_height,
                                        surface.center_xz.y, surface.half_extents.x);
        pc.wave_params = glm::vec4(surface.half_extents.y, time_sec, surface.wave_amplitude,
                                   surface.wave_frequency);
        pc.foam_params = glm::vec4(surface.wave_speed, surface.normal_strength, surface.foam_depth,
                                   surface.foam_intensity);
        pc.shallow_color_rough = glm::vec4(surface.shallow_color, surface.roughness);
        pc.deep_color_abs = glm::vec4(surface.deep_color, surface.absorption_rate);
        pc.optical_params =
            glm::vec4(surface.refraction_strength, surface.reflection_strength, surface.fresnel_f0,
                      1.0f / static_cast<f32>(grid_subdivs));
        pc.slots0 = glm::uvec4(frame_ubo_slot, color_snap_slot, depth_snap_slot, refl_slot);
        pc.slots1 = glm::uvec4(linear_clamp_sampler_slot_, grid_subdivs, flags, 0u);

        if (auto r = ctx.encoder.BindPipeline(pipeline_.Get()); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }
        if (auto r = gfx::PushConstants(ctx.encoder, pc); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }
        const u32 vertex_count = grid_subdivs * grid_subdivs * 6u;
        (void)ctx.encoder.Draw(vertex_count, 1u, 0u, 0u);
        return ctx.encoder.EndRendering();
      });

  return color_target;
}

void WaterSurfacePass::Release(rhi::RhiDevice &device) noexcept {
  pipeline_.Destroy(device);
  linear_clamp_sampler_.Destroy(device);
  vertex_shader_.Destroy(device);
  fragment_shader_.Destroy(device);
  linear_clamp_sampler_slot_ = 0u;
  color_format_ = rhi::Format::UNKNOWN;
  depth_format_ = rhi::Format::UNKNOWN;
  device_ = nullptr;
}

void WaterSurfacePass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} // namespace mosaic::gfx_3d
