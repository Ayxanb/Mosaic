#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/vec2.hpp>

#include <mosaic/gfx/shader_pipeline.hpp>

#include "modules/editor_assets/asset_library.hpp"
#include "modules/editor_assets/mesh_view.hpp"
#include "modules/editor_assets/shader_service.hpp"

struct ImFont;

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

struct ThemeTokens;
class UiFrame;

/// What the preview read of its file, on a job.
struct PreviewData;

/// The card that shows one asset large, over the dimmed editor. Main thread only.
class Preview {
public:
  /// All arguments must outlive the object; `content` holds the engine's and the editor's content.
  [[nodiscard]] static Result<std::unique_ptr<Preview>>
  Create(const Assets &content, gfx::ShaderHotReloader &reloader, TextureUploads &uploads,
         MeshStudio &studio, ShaderService &shaders);
  Preview(const Preview &) = delete;
  Preview &operator=(const Preview &) = delete;
  ~Preview();

  /// Follows `path`: draws the card for it, or nothing when it is empty. `changed` are the files
  /// that changed on disk since the last call. Returns false when the user closed the card; what it
  /// shows is kept until the next call, because the frame being built still reads it.
  [[nodiscard]] bool Draw(UiFrame &frame, const std::shared_ptr<const AssetSnapshot> &snapshot,
                          const std::string &path, std::span<const std::string> changed,
                          const ThemeTokens &theme);
  /// Call once per frame, outside BeginFrame and EndFrame.
  void Age(f32 delta_seconds) noexcept;

private:
  struct Loads; // what the jobs write

  Preview(TextureUploads &uploads, MeshStudio &studio, ShaderService &shaders);

  void Open(const std::shared_ptr<const AssetSnapshot> &snapshot, const std::string &path);
  void Load(const std::shared_ptr<const AssetSnapshot> &snapshot);
  void Collect();
  void Close();
  void Release();
  void DrawHeader(App &app, const AssetSnapshot &snapshot, const ThemeTokens &theme, bool &open);
  void DrawBody(UiFrame &frame, const std::shared_ptr<const AssetSnapshot> &snapshot,
                const ThemeTokens &theme);
  void DrawComparison(const AssetSnapshot &snapshot, const ThemeTokens &theme);
  void DrawText(const ThemeTokens &theme, std::span<const CompileError> marks);
  void DrawTexture(UiFrame &frame, const ThemeTokens &theme);
  void DrawMesh(UiFrame &frame, const ThemeTokens &theme);
  void DrawSound(const ThemeTokens &theme);
  void DrawShader(UiFrame &frame, const std::shared_ptr<const AssetSnapshot> &snapshot,
                  const ThemeTokens &theme);

  TextureUploads &uploads_;
  MeshStudio &studio_;
  ShaderService &shaders_;
  std::unique_ptr<Loads> loads_;
  gfx::ShaderPipeline texture_view_{};
  rhi::BoundSampler sampler_{};

  ImFont *mono_ = nullptr; // of the frame being drawn
  std::string path_{};
  std::vector<u32> owners_{}; // the packs that have the file, as last read
  std::unique_ptr<PreviewData> data_{};
  u64 ticket_ = 0u; // of the load that is wanted

  rhi::BoundTexture texture_{};
  std::unique_ptr<MeshModel> model_{};
  std::optional<SceneView> view_{};
  std::string failure_{}; // of the upload

  Orbit orbit_{};
  bool turned_ = false; // by hand, which ends the slow turn
  u32 channels_ = 0u;
  u32 level_ = 0u;
  bool actual_size_ = false;
  glm::vec2 pan_{0.0f};
};

} // namespace mosaic::editor
