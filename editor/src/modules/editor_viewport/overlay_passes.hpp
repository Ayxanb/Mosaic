#pragma once

#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx {
class ShaderHotReloader;
} // namespace mosaic::gfx

namespace mosaic::editor {

/// Colors are sRGB-encoded with straight alpha.
struct GridStyle {
  glm::vec4 line{};
  glm::vec4 x_axis{};
  glm::vec4 z_axis{};
};

/// Fills the picture where the scene has nothing, from its top to its bottom. sRGB-encoded.
struct BackgroundStyle {
  glm::vec3 top{};
  glm::vec3 bottom{};
};

struct SelectedMesh {
  gfx_3d::MeshHandle mesh{};
  glm::mat4 model{1.0f};
};

/// One of the eight corners of the mesh's bounding box, in the mesh's space.
[[nodiscard]] glm::vec3 BoxCorner(const gfx_3d::GpuMesh &mesh, int corner) noexcept;

struct OutlineStyle {
  glm::vec4 color{};
  f32 width = 2.0f; ///< Pixels.
};

/// The passes a viewport draws over a finished picture, from the overlay hook of its SceneView.
class OverlayPasses {
public:
  [[nodiscard]] static Result<std::unique_ptr<OverlayPasses>>
  Create(rhi::RhiDevice &device, const Assets &assets, gfx::ShaderHotReloader &reloader);
  OverlayPasses(const OverlayPasses &) = delete;
  OverlayPasses &operator=(const OverlayPasses &) = delete;
  ~OverlayPasses();

  /// The background and the ground grid as `camera` sees it. Without a background what the
  /// picture holds stays; without a grid only the background is drawn.
  void AddGround(gfx::FrameBuilder &frame, const gfx_3d::Forward3DTargets &targets,
                 const gfx_3d::RenderCameraDesc &camera, const std::optional<GridStyle> &grid,
                 const std::optional<BackgroundStyle> &background) const;
  /// An outline around the meshes, fainter where they are behind something. `scene` must live
  /// until EndFrame returns.
  void AddOutline(gfx::FrameBuilder &frame, const gfx_3d::Forward3DTargets &targets,
                  const gfx_3d::GpuScene &scene, const gfx_3d::RenderCameraDesc &camera,
                  std::span<const SelectedMesh> meshes, const OutlineStyle &style) const;

private:
  explicit OverlayPasses(rhi::RhiDevice &device) noexcept : device_(device) {}

  rhi::RhiDevice &device_;
  gfx::ShaderPipeline ground_{};
  gfx::ShaderPipeline outline_{};
  rhi::PipelineHandle mask_{};
};

} // namespace mosaic::editor
