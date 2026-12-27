#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace mosaic {
class Assets;
} // namespace mosaic

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_3d {

/// Tightly packed line vertex: world position and RGBA8 color.
struct DebugLineVertex {
  f32 px = 0.0f;
  f32 py = 0.0f;
  f32 pz = 0.0f;
  u32 rgba = 0xFFFFFFFFu;
};
static_assert(sizeof(DebugLineVertex) == 16);

/// The formats pre-build the pipeline; AddToGraph rebuilds it when its targets differ.
struct DebugDrawDesc {
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
};

/// Per-frame inputs of DebugDraw.
struct DebugDrawInput {
  gfx::GraphHandle color_target{};
  /// Optional; tested against (Reverse-Z), not written.
  gfx::GraphHandle depth_target{};
  /// World to clip.
  glm::mat4 view_proj{1.0f};
  std::string_view pass_name = "DebugDraw";
  std::string_view after_pass{};
};

/// Immediate-mode 3D debug line batcher, drawn as one line list. Primitives are in world space,
/// colors are RGBA in [0, 1], and they stay queued until Clear. The device must outlive a created
/// batcher.
class MOSAIC_GFX_3D_API DebugDraw {
public:
  static constexpr u32 kFramesInFlight = 3u;

  DebugDraw() = default;
  DebugDraw(const DebugDraw &) = delete;
  DebugDraw &operator=(const DebugDraw &) = delete;
  DebugDraw(DebugDraw &&other) noexcept;
  DebugDraw &operator=(DebugDraw &&other) noexcept;
  ~DebugDraw() noexcept;

  /// A default-constructed batcher collects lines but cannot draw them.
  [[nodiscard]] static Result<DebugDraw> Create(rhi::RhiDevice &device, const Assets &assets,
                                                const DebugDrawDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(line_vs_); }

  /// Drops the queued lines; call once per frame before adding.
  void Clear();

  void AddLine(const glm::vec3 &a, const glm::vec3 &b, const glm::vec4 &color);
  /// A line of `length` world units along dir, which need not be normalized; a zero dir adds
  /// nothing.
  void AddRay(const glm::vec3 &origin, const glm::vec3 &dir, f32 length, const glm::vec4 &color);
  void AddAabb(const glm::vec3 &min_pt, const glm::vec3 &max_pt, const glm::vec4 &color);
  /// Box of half_extents in the local space of `transform`.
  void AddBox(const glm::mat4 &transform, const glm::vec3 &half_extents, const glm::vec4 &color);
  /// Three great circles of at least 3 segments; a non-positive radius adds nothing.
  void AddSphere(const glm::vec3 &center, f32 radius, const glm::vec4 &color, u32 segments = 16u);
  /// The local X, Y and Z axes of `transform` in red, green and blue.
  void AddAxes(const glm::mat4 &transform, f32 size = 1.0f);

  /// Two vertices per line; invalidated by Clear and the Add functions.
  [[nodiscard]] std::span<const DebugLineVertex> Vertices() const;
  [[nodiscard]] u32 LineCount() const;

  /// Replaces the vertex or fragment shader and rebuilds the pipeline. On success the batcher owns
  /// new_shader; on failure the old shader stays and new_shader is still the caller's.
  [[nodiscard]] VoidResult ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                        rhi::ShaderHandle new_shader);
  [[nodiscard]] rhi::PipelineHandle Pipeline() const noexcept { return line_pipeline_; }

  /// Draws the queued lines over color_target and returns it; adds no pass when nothing is queued.
  /// The lines are read when the graph executes. Returns an invalid handle on a skipped frame, an
  /// invalid batcher or without color_target.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const DebugDrawInput &input);

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                const DebugDrawDesc &desc);
  void Release(rhi::RhiDevice &device) noexcept;
  [[nodiscard]] bool UploadAndDraw(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                   const glm::mat4 &view_proj);
  [[nodiscard]] VoidResult RebuildPipeline(rhi::RhiDevice &device, rhi::Format color_format,
                                           rhi::Format depth_format, u32 samples);

  rhi::RhiDevice *device_ = nullptr;
  std::vector<DebugLineVertex> vertices_;
  gfx::DynamicVertexRing<kFramesInFlight> vertex_ring_{};
  rhi::ShaderHandle line_vs_{};
  rhi::ShaderHandle line_fs_{};
  rhi::PipelineHandle line_pipeline_{};
  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  rhi::Format depth_format_ = rhi::Format::D32_FLOAT;
  u32 samples_ = 1u;
};

} // namespace mosaic::gfx_3d
