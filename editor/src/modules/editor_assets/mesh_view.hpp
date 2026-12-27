#pragma once

#include <memory>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>

#include "modules/editor_assets/picture.hpp"
#include "scene_view/scene_view.hpp"

namespace mosaic::editor {

/// A mesh file as read on a job: what is drawn and what is listed.
struct MeshData {
  assets::LoadedMesh mesh{};
  /// One for each submesh, with its own vertices; empty when the mesh is drawn as a whole.
  std::vector<assets::LoadedMesh> parts{};
  glm::vec3 center{0.0f};
  f32 radius = 1.0f; ///< Of the sphere around `center` that holds every vertex.
  /// The albedo levels of each material, at most 1024 wide; empty for a material without one.
  std::vector<std::vector<assets::TextureMipLevel>> albedo{};
};

/// Runs on any thread.
[[nodiscard]] Result<std::shared_ptr<const MeshData>> LoadMeshData(const Assets &assets,
                                                                   std::string_view path);

/// The camera of a mesh picture, around the middle of the mesh. Angles in radians.
struct Orbit {
  f32 yaw = 0.6f;
  f32 pitch = 0.35f;
  f32 zoom = 1.0f; ///< Below 1 is closer.
};

/// A mesh on the GPU, scaled into the unit sphere at the origin.
class MeshModel {
public:
  MeshModel(const MeshModel &) = delete;
  MeshModel &operator=(const MeshModel &) = delete;
  ~MeshModel();

private:
  friend class MeshStudio;
  explicit MeshModel(rhi::RhiDevice &device) noexcept : device_(device) {}

  rhi::RhiDevice &device_;
  gfx_3d::GpuScene scene_{};
  std::vector<rhi::TextureHandle> textures_{};
};

/// What mesh thumbnails and the mesh preview share to draw with a SceneView. It costs a sky and
/// shaders, which are made with the first mesh. Main thread only.
class MeshStudio {
public:
  /// `content` holds the engine's and the editor's content. All arguments must outlive the object.
  MeshStudio(const Assets &content, gfx::ShaderHotReloader &reloader, TextureUploads &uploads,
             const SceneViewShared *shared = nullptr) noexcept
      : content_(content), reloader_(reloader), uploads_(uploads), external_shared_(shared) {}
  MeshStudio(const MeshStudio &) = delete;
  MeshStudio &operator=(const MeshStudio &) = delete;
  ~MeshStudio();

  /// Uploads the mesh. It can be drawn in work submitted after the next flush of the uploads.
  [[nodiscard]] Result<std::unique_ptr<MeshModel>> Build(const MeshData &data);
  /// Makes the shared resources if there are none yet. Views must not outlive the studio.
  [[nodiscard]] Result<const SceneViewShared *> Shared();
  /// Adds the passes that render the model into `picture`. `background` is a color of the UI.
  [[nodiscard]] static VoidResult Render(gfx::FrameBuilder &frame, SceneView &view,
                                         gfx::GraphHandle picture, const MeshModel &model,
                                         const Orbit &orbit, const glm::vec3 &background);

private:
  const Assets &content_;
  gfx::ShaderHotReloader &reloader_;
  TextureUploads &uploads_;
  const SceneViewShared *external_shared_ = nullptr;
  std::unique_ptr<SceneViewShared> shared_{};
  rhi::BoundSampler sampler_{};
};

} // namespace mosaic::editor
