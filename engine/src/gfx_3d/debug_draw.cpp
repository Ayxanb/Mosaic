#include <mosaic/gfx_3d/debug_draw.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>

namespace mosaic::gfx_3d {

namespace {

constexpr u64 kInitialBufferBytes = u64{64} * u64{1024};
constexpr f32 kTwoPi = 6.28318530717958647692f;
constexpr f32 kEpsilonSq = 1.0e-12f;

} /* namespace */

DebugDraw::DebugDraw(DebugDraw &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), vertices_(std::move(other.vertices_)),
      vertex_ring_(std::move(other.vertex_ring_)),
      line_vs_(std::exchange(other.line_vs_, rhi::ShaderHandle{})),
      line_fs_(std::exchange(other.line_fs_, rhi::ShaderHandle{})),
      line_pipeline_(std::exchange(other.line_pipeline_, rhi::PipelineHandle{})),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      depth_format_(std::exchange(other.depth_format_, rhi::Format::D32_FLOAT)),
      samples_(std::exchange(other.samples_, 1u)) {}

DebugDraw &DebugDraw::operator=(DebugDraw &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vertices_ = std::move(other.vertices_);
    vertex_ring_ = std::move(other.vertex_ring_);
    line_vs_ = std::exchange(other.line_vs_, rhi::ShaderHandle{});
    line_fs_ = std::exchange(other.line_fs_, rhi::ShaderHandle{});
    line_pipeline_ = std::exchange(other.line_pipeline_, rhi::PipelineHandle{});
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    depth_format_ = std::exchange(other.depth_format_, rhi::Format::D32_FLOAT);
    samples_ = std::exchange(other.samples_, 1u);
  }
  return *this;
}

DebugDraw::~DebugDraw() noexcept { Destroy(); }

void DebugDraw::Clear() { vertices_.clear(); }

void DebugDraw::AddLine(const glm::vec3 &a, const glm::vec3 &b, const glm::vec4 &color) {
  const u32 packed_rgba = gfx::PackRGBA8(color);
  vertices_.push_back(DebugLineVertex{a.x, a.y, a.z, packed_rgba});
  vertices_.push_back(DebugLineVertex{b.x, b.y, b.z, packed_rgba});
}

void DebugDraw::AddRay(const glm::vec3 &origin, const glm::vec3 &dir, f32 length,
                       const glm::vec4 &color) {
  const f32 len_sq = glm::dot(dir, dir);
  if (len_sq <= kEpsilonSq) {
    return;
  }
  const glm::vec3 unit_dir = dir / std::sqrt(len_sq);
  AddLine(origin, origin + unit_dir * length, color);
}

void DebugDraw::AddAabb(const glm::vec3 &min_pt, const glm::vec3 &max_pt, const glm::vec4 &color) {
  const glm::vec3 c000{min_pt.x, min_pt.y, min_pt.z};
  const glm::vec3 c100{max_pt.x, min_pt.y, min_pt.z};
  const glm::vec3 c101{max_pt.x, min_pt.y, max_pt.z};
  const glm::vec3 c001{min_pt.x, min_pt.y, max_pt.z};

  const glm::vec3 c010{min_pt.x, max_pt.y, min_pt.z};
  const glm::vec3 c110{max_pt.x, max_pt.y, min_pt.z};
  const glm::vec3 c111{max_pt.x, max_pt.y, max_pt.z};
  const glm::vec3 c011{min_pt.x, max_pt.y, max_pt.z};

  /* Bottom face edges. */
  AddLine(c000, c100, color);
  AddLine(c100, c101, color);
  AddLine(c101, c001, color);
  AddLine(c001, c000, color);

  /* Top face edges. */
  AddLine(c010, c110, color);
  AddLine(c110, c111, color);
  AddLine(c111, c011, color);
  AddLine(c011, c010, color);

  /* Vertical edges. */
  AddLine(c000, c010, color);
  AddLine(c100, c110, color);
  AddLine(c101, c111, color);
  AddLine(c001, c011, color);
}

void DebugDraw::AddBox(const glm::mat4 &transform, const glm::vec3 &half_extents,
                       const glm::vec4 &color) {
  const glm::vec3 &h = half_extents;
  const std::array<glm::vec3, 8> local_corners = {{
      {-h.x, -h.y, -h.z},
      {h.x, -h.y, -h.z},
      {h.x, -h.y, h.z},
      {-h.x, -h.y, h.z},
      {-h.x, h.y, -h.z},
      {h.x, h.y, -h.z},
      {h.x, h.y, h.z},
      {-h.x, h.y, h.z},
  }};

  std::array<glm::vec3, 8> c{};
  for (size_t i = 0u; i < 8u; ++i) {
    c[i] = glm::vec3(transform * glm::vec4(local_corners[i], 1.0f));
  }

  /* Bottom loop. */
  AddLine(c[0], c[1], color);
  AddLine(c[1], c[2], color);
  AddLine(c[2], c[3], color);
  AddLine(c[3], c[0], color);

  /* Top loop. */
  AddLine(c[4], c[5], color);
  AddLine(c[5], c[6], color);
  AddLine(c[6], c[7], color);
  AddLine(c[7], c[4], color);

  /* Vertical struts. */
  AddLine(c[0], c[4], color);
  AddLine(c[1], c[5], color);
  AddLine(c[2], c[6], color);
  AddLine(c[3], c[7], color);
}

void DebugDraw::AddSphere(const glm::vec3 &center, f32 radius, const glm::vec4 &color,
                          u32 segments) {
  if (radius <= 0.0f) {
    return;
  }
  const u32 segs = std::max(segments, 3u);
  const f32 step = kTwoPi / static_cast<f32>(segs);

  for (u32 i = 0u; i < segs; ++i) {
    const f32 a0 = step * static_cast<f32>(i);
    const f32 a1 = (i + 1u == segs) ? 0.0f : step * static_cast<f32>(i + 1u);

    const f32 c0 = std::cos(a0) * radius;
    const f32 s0 = std::sin(a0) * radius;
    const f32 c1 = std::cos(a1) * radius;
    const f32 s1 = std::sin(a1) * radius;

    /* XY great circle. */
    AddLine(center + glm::vec3{c0, s0, 0.0f}, center + glm::vec3{c1, s1, 0.0f}, color);
    /* XZ great circle. */
    AddLine(center + glm::vec3{c0, 0.0f, s0}, center + glm::vec3{c1, 0.0f, s1}, color);
    /* YZ great circle. */
    AddLine(center + glm::vec3{0.0f, c0, s0}, center + glm::vec3{0.0f, c1, s1}, color);
  }
}

void DebugDraw::AddAxes(const glm::mat4 &transform, f32 size) {
  const glm::vec3 origin = glm::vec3(transform * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f});
  const glm::vec3 x_end = glm::vec3(transform * glm::vec4{size, 0.0f, 0.0f, 1.0f});
  const glm::vec3 y_end = glm::vec3(transform * glm::vec4{0.0f, size, 0.0f, 1.0f});
  const glm::vec3 z_end = glm::vec3(transform * glm::vec4{0.0f, 0.0f, size, 1.0f});

  AddLine(origin, x_end, glm::vec4{1.0f, 0.0f, 0.0f, 1.0f});
  AddLine(origin, y_end, glm::vec4{0.0f, 1.0f, 0.0f, 1.0f});
  AddLine(origin, z_end, glm::vec4{0.0f, 0.0f, 1.0f, 1.0f});
}

std::span<const DebugLineVertex> DebugDraw::Vertices() const {
  return std::span<const DebugLineVertex>(vertices_);
}

u32 DebugDraw::LineCount() const { return static_cast<u32>(vertices_.size() / 2u); }

bool DebugDraw::UploadAndDraw(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                              const glm::mat4 &view_proj) {
  if (vertices_.empty()) {
    return true;
  }
  if (!line_pipeline_) {
    return false;
  }

  auto vb_res =
      vertex_ring_.Upload(device, std::as_bytes(std::span<const DebugLineVertex>(vertices_)),
                          "DebugDrawVertexBuffer", kInitialBufferBytes);
  if (!vb_res || !(*vb_res)) {
    return false;
  }
  device_ = &device;

  if (!enc.BindPipeline(line_pipeline_)) {
    return false;
  }
  if (!enc.BindVertexBuffer(0u, *vb_res, 0u)) {
    return false;
  }

  if (!gfx::PushConstants(enc, view_proj)) {
    return false;
  }

  if (!enc.Draw(static_cast<u32>(vertices_.size()), 1u, 0u, 0u)) {
    return false;
  }

  return true;
}

void DebugDraw::Release(rhi::RhiDevice &device) noexcept {
  vertex_ring_.Shutdown(device);
  vertices_.clear();
  gfx::DestroyHandle(device, line_pipeline_);
  gfx::DestroyHandle(device, line_vs_);
  gfx::DestroyHandle(device, line_fs_);
  color_format_ = rhi::Format::UNKNOWN;
  depth_format_ = rhi::Format::D32_FLOAT;
  samples_ = 1u;
  device_ = nullptr;
}

void DebugDraw::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

VoidResult DebugDraw::RebuildPipeline(rhi::RhiDevice &device, rhi::Format color_format,
                                      rhi::Format depth_format, u32 samples) {
  gfx::DestroyHandle(device, line_pipeline_);
  if (!line_vs_ || !line_fs_ || color_format == rhi::Format::UNKNOWN) {
    return {};
  }

  const std::array<rhi::Format, 1> color_fmts = {color_format};
  rhi::InputLayout layout{};
  layout.stride = sizeof(DebugLineVertex);
  layout.elements = {
      {.semantic_name = "POSITION", .aligned_offset = 0u, .format = rhi::Format::R32G32B32_FLOAT},
      {.semantic_name = "COLOR", .aligned_offset = 12u, .format = rhi::Format::R8G8B8A8_UNORM},
  };
  const std::array<u32, 1> strides = {sizeof(DebugLineVertex)};

  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = line_vs_;
  pdesc.fragment = line_fs_;
  pdesc.vertex_entry = "vertexMain";
  pdesc.fragment_entry = "fragmentMain";
  pdesc.color_formats = color_fmts;
  pdesc.depth_format = depth_format;
  pdesc.samples = std::max(samples, 1u);
  pdesc.topology = rhi::PrimitiveTopology::LINELIST;
  pdesc.input_layout = layout;
  pdesc.vertex_binding_strides = strides;
  pdesc.rasterizer.cull_mode = rhi::CullMode::NONE;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = (depth_format != rhi::Format::UNKNOWN);
  pdesc.depth_stencil.depth_write_mask = false;
  pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;
  pdesc.debug_name = "DebugDrawLines";

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  line_pipeline_ = *pipe_res;
  color_format_ = color_format;
  depth_format_ = depth_format;
  samples_ = std::max(samples, 1u);
  return {};
}

Result<DebugDraw> DebugDraw::Create(rhi::RhiDevice &device, const Assets &assets,
                                    const DebugDrawDesc &desc) {
  DebugDraw draw;
  if (auto r = draw.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return draw;
}

VoidResult DebugDraw::Init(rhi::RhiDevice &device, const Assets &assets,
                           const DebugDrawDesc &desc) {
  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/debug_line.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(glm::mat4));
  if (!vs_res) {
    return std::unexpected(vs_res.error());
  }
  auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/debug_line.fragment.spv",
                                      rhi::ShaderStage::Fragment, sizeof(glm::mat4));
  if (!fs_res) {
    (void)device.Destroy(*vs_res);
    return std::unexpected(fs_res.error());
  }
  line_vs_ = *vs_res;
  line_fs_ = *fs_res;
  device_ = &device;
  return RebuildPipeline(device, desc.color_format, desc.depth_format, 1u);
}

VoidResult DebugDraw::ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                   rhi::ShaderHandle new_shader) {
  if (!new_shader) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "DebugDraw::ReloadShader: empty shader"});
  }
  if (stage == rhi::ShaderStage::Vertex) {
    const rhi::ShaderHandle old = line_vs_;
    line_vs_ = new_shader;
    if (auto r = RebuildPipeline(device, color_format_, depth_format_, samples_); !r) {
      line_vs_ = old;
      (void)RebuildPipeline(device, color_format_, depth_format_, samples_);
      return r;
    }
    if (old) {
      (void)device.Destroy(old);
    }
    return {};
  }
  if (stage == rhi::ShaderStage::Fragment) {
    const rhi::ShaderHandle old = line_fs_;
    line_fs_ = new_shader;
    if (auto r = RebuildPipeline(device, color_format_, depth_format_, samples_); !r) {
      line_fs_ = old;
      (void)RebuildPipeline(device, color_format_, depth_format_, samples_);
      return r;
    }
    if (old) {
      (void)device.Destroy(old);
    }
    return {};
  }
  return std::unexpected(
      Error{ErrorCategory::InvalidArgument, "DebugDraw::ReloadShader: unsupported stage"});
}

gfx::GraphHandle DebugDraw::AddToGraph(gfx::FrameBuilder &frame, const DebugDrawInput &input) {
  const gfx::GraphHandle color_target = input.color_target;
  const gfx::GraphHandle depth_target = input.depth_target;
  if (frame.IsSkipped() || !IsValid() || !color_target.IsValid()) {
    return {};
  }
  if (LineCount() == 0u) {
    return color_target;
  }
  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Write(color_target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput);
  if (depth_target.IsValid()) {
    pass.Read(depth_target, rhi::ImageLayout::DepthStencilAttachment,
              rhi::PipelineStage::DepthStencil);
  }
  const u32 samples = frame.SampleCount(color_target);
  pass.Execute([this, color_target, depth_target, samples,
                view_proj = input.view_proj](gfx::RenderPassCtx &ctx) -> VoidResult {
    const rhi::TextureHandle col_tex = ctx.Texture(color_target);
    const rhi::TextureHandle dep_tex =
        depth_target.IsValid() ? ctx.Texture(depth_target) : rhi::TextureHandle{};
    if (!col_tex) {
      return {};
    }
    const rhi::Format depth_format =
        dep_tex ? ctx.TextureFormat(depth_target) : rhi::Format::UNKNOWN;
    const rhi::Format color_format = ctx.TextureFormat(color_target);
    if (!line_pipeline_ || color_format != color_format_ || depth_format != depth_format_ ||
        samples != samples_) {
      MOSAIC_TRY(RebuildPipeline(ctx.device, color_format, depth_format, samples));
    }
    const rhi::RenderingAttachment col_att{
        .texture = col_tex,
        .layout = rhi::ImageLayout::ColorAttachment,
        .load = rhi::LoadOp::LOAD,
        .store = rhi::StoreOp::STORE,
    };
    const rhi::RenderingAttachment dep_att{
        .texture = dep_tex,
        .layout = rhi::ImageLayout::DepthStencilAttachment,
        .load = rhi::LoadOp::LOAD,
        .store = rhi::StoreOp::STORE,
    };
    const std::array<rhi::RenderingAttachment, 1> colors = {col_att};
    if (auto r = ctx.encoder.BeginRendering({.width = ctx.width,
                                             .height = ctx.height,
                                             .colors = colors,
                                             .depth_stencil = dep_tex ? &dep_att : nullptr});
        !r) {
      return r;
    }
    (void)ctx.encoder.SetViewport(
        {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
    (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
    const bool drawn = UploadAndDraw(ctx.device, ctx.encoder, view_proj);
    MOSAIC_TRY(ctx.encoder.EndRendering());
    return drawn ? VoidResult{}
                 : std::unexpected(
                       Error{ErrorCategory::DeviceFailure, "DebugDraw: recording the draw failed"});
  });
  return color_target;
}

} /* namespace mosaic::gfx_3d */
