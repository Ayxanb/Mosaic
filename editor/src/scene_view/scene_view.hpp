#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>
#include <mosaic/gfx/texture_utils.hpp>

#include "scene_view/view_settings.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx {
class ShaderHotReloader;
} // namespace mosaic::gfx

namespace mosaic::editor {

enum class ShadingMode : u8 { Lit, Unlit, AmbientOcclusion, Wireframe };

inline constexpr std::array<ShadingMode, 4> kShadingModes{
    ShadingMode::Lit, ShadingMode::Unlit, ShadingMode::AmbientOcclusion, ShadingMode::Wireframe};

[[nodiscard]] std::string_view ShadingModeName(ShadingMode mode) noexcept;

/// What the SceneViews of a program share: the procedural sky that lights their scenes and the
/// shaders of the shading modes. It must outlive the views that use it, and the device must outlive
/// it.
class SceneViewShared {
public:
  /// `assets` must hold the engine's and the editor's content, and must outlive the object.
  [[nodiscard]] static Result<std::unique_ptr<SceneViewShared>>
  Create(rhi::RhiDevice &device, const Assets &assets, gfx::ShaderHotReloader &reloader);
  SceneViewShared(const SceneViewShared &) = delete;
  SceneViewShared &operator=(const SceneViewShared &) = delete;
  ~SceneViewShared();

  /// False for wireframe on a device that draws no lines; every other mode always works.
  [[nodiscard]] bool Supports(ShadingMode mode) const noexcept;

private:
  friend class SceneView;
  SceneViewShared(rhi::RhiDevice &device, const Assets &assets) noexcept
      : device_(device), assets_(assets) {}
  [[nodiscard]] VoidResult Init(gfx::ShaderHotReloader &reloader);

  rhi::RhiDevice &device_;
  const Assets &assets_;
  gfx::ProceduralIblResources sky_{};
  rhi::PipelineHandle unlit_{};
  rhi::PipelineHandle wireframe_{};
  gfx::ShaderPipeline occlusion_{};
};

struct SceneViewInput {
  /// Required. Leave its queue unchanged until EndFrame returns.
  const gfx_3d::GpuScene *scene = nullptr;
  /// The aspect of its projection is that of the picture.
  gfx_3d::RenderCameraDesc camera{};
  gfx_3d::DirectionalSunDesc sun{};
  /// Point and spot lights, copied by AddToGraph.
  std::span<const gfx_3d::GpuLight> lights{};
  ShadingMode shading = ShadingMode::Lit;
  bool shadows = true; ///< Of the sun.
  /// Whether the sky that lights the scene shows behind it; if not, and always in wireframe,
  /// `background` does, a linear color before tone mapping.
  bool sky = true;
  glm::vec3 background{0.018f};
  /// Adds passes over the finished picture, with the scene depth to test against. It runs after
  /// tone mapping, so a color written here appears as it is.
  gfx_3d::Forward3DHook overlay{};
  /// Unlit and wireframe ignore them. Null is the same as the defaults.
  const ViewSettings *settings = nullptr;
  /// Lights the scene instead of the sky that the views share.
  std::optional<gfx_3d::IblInput> ibl{};
};

/// Renders a GpuScene from a camera into a texture of the current frame graph. It knows nothing of
/// where the scene comes from. The picture is R8G8B8A8_UNORM holding sRGB-encoded color, which is
/// what the UI samples.
class SceneView {
public:
  /// A view that was not drawn for this long gives up its pipeline and the memory that goes with
  /// it.
  static constexpr f32 kKeepSeconds = 15.0f;

  /// `prefix` differs between all views alive in one frame and names the view's graph resources.
  SceneView(const SceneViewShared &shared, std::string prefix)
      : shared_(&shared), prefix_(std::move(prefix)) {}

  /// The picture of this frame. Declare it to show it, then render into it with AddToGraph.
  [[nodiscard]] gfx::GraphHandle Picture(gfx::FrameBuilder &frame, u32 width, u32 height) const;
  /// Adds the passes that render into `picture`. Call once per frame at most.
  [[nodiscard]] VoidResult AddToGraph(gfx::FrameBuilder &frame, gfx::GraphHandle picture,
                                      const SceneViewInput &input);
  /// Call once per frame, outside BeginFrame and EndFrame.
  void Age(f32 delta_seconds) noexcept;
  [[nodiscard]] bool HasPipeline() const noexcept { return pipeline_.IsValid(); }
  /// Counters of the last AddToGraph, complete once its frame has ended.
  [[nodiscard]] const gfx_3d::Forward3DStats &Stats() const noexcept { return pipeline_.Stats(); }
  /// What the shadow map takes on the GPU; 0 without a pipeline that draws shadows.
  [[nodiscard]] u64 ShadowMapBytes() noexcept {
    const auto *shadows = pipeline_.Shadows();
    const u64 side = shadows != nullptr ? shadows->AtlasResolution() : 0u;
    return side * side * sizeof(f32); // D32_FLOAT
  }

private:
  void AddOcclusion(gfx::FrameBuilder &frame, const gfx_3d::Forward3DTargets &targets) const;

  const SceneViewShared *shared_ = nullptr;
  std::string prefix_{};
  gfx_3d::Forward3DPipeline pipeline_{};
  f32 idle_seconds_ = 0.0f;
};

} // namespace mosaic::editor
