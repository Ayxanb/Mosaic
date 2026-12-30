#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_3d {

/// Per-object selection outline entry.
struct OutlineObject {
  MeshHandle mesh{};
  glm::mat4 model{1.0f};
  glm::vec4 color{1.0f, 0.55f, 0.05f, 1.0f}; /// Linear RGBA outline color.
  f32 thickness = 0.03f;                     /// World-space extrusion distance along normal.
};

/// Target formats of OutlinePass, which its pipelines are built for.
struct OutlineDesc {
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
};

/// Per-frame inputs of OutlinePass.
struct OutlineInput {
  const GpuScene *scene = nullptr;
  gfx::GraphHandle color_target{};
  /// Existing Reverse-Z D32_FLOAT scene depth (read-only depth test, no depth writes).
  gfx::GraphHandle depth_target{};
  rhi::BoundBuffer frame_ubo{};
  std::span<const OutlineObject> objects{};
  std::string_view pass_name = "OutlinePass";
  std::string_view after_pass{};
};

/// Opt-in selection outline pass using inverted-hull extrusion with bindless vertex pulling.
/// Compatible with D32_FLOAT (no stencil required). Skips AddToGraph when objects is empty.
class MOSAIC_GFX_3D_API OutlinePass {
public:
  OutlinePass() = default;
  OutlinePass(const OutlinePass &) = delete;
  OutlinePass &operator=(const OutlinePass &) = delete;
  OutlinePass(OutlinePass &&other) noexcept;
  OutlinePass &operator=(OutlinePass &&other) noexcept;
  ~OutlinePass() noexcept;

  [[nodiscard]] static Result<OutlinePass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                  const OutlineDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Returns color_target unchanged (and adds no pass) when objects is empty or frame is skipped.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const OutlineInput &input);

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                rhi::Format color_format, rhi::Format depth_format);
  [[nodiscard]] VoidResult EnsurePipeline(rhi::RhiDevice &device, rhi::Format color_format,
                                          rhi::Format depth_format);
  void Release(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  gfx::MovableHandle<rhi::ShaderHandle> vs_{};
  gfx::MovableHandle<rhi::ShaderHandle> fs_{};
  gfx::MovableHandle<rhi::PipelineHandle> pipeline_{};
  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  rhi::Format depth_format_ = rhi::Format::UNKNOWN;
  std::vector<OutlineObject> scratch_{};
};

} // namespace mosaic::gfx_3d
