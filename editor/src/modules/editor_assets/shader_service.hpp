#pragma once

#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>

#include "modules/editor_assets/asset_library.hpp"
#include "shader_tools/shader_build.hpp"
#include "modules/editor_core/notifications.hpp"

namespace mosaic::editor {

/// What is known of one shader of the project.
struct ShaderState {
  bool building = false;
  bool built = false;                 ///< A build has finished, with or without errors.
  std::vector<CompileError> errors{}; ///< Of the last finished build.
  /// Draws the shader over a full picture, as of the last build that worked; invalid for a shader
  /// that cannot be shown this way, and then `picture_note` says why.
  gfx::ShaderPipeline pipeline{};
  std::string picture_note{};
};

/// Compiles the project's shaders with mosaic-cook on background jobs, the stages of a shader side
/// by side, and hands the results to the pipelines through the ShaderHotReloader. A failed build
/// keeps the last good pipeline and is reported as a notice that the next good one takes back.
/// Main thread only.
class ShaderService {
public:
  struct Setup {
    std::string cook{};                      ///< mosaic-cook executable.
    std::vector<std::string> include_dirs{}; ///< Of the engine's shader sources.
    std::string cache{};                     ///< Where the compiled files go.
  };

  /// `device` and `reloader` must outlive the object.
  ShaderService(rhi::RhiDevice &device, gfx::ShaderHotReloader &reloader, Setup setup);
  ShaderService(const ShaderService &) = delete;
  ShaderService &operator=(const ShaderService &) = delete;
  /// Waits for running compilers.
  ~ShaderService();

  /// Forgets every shader and takes the notices back. Does not wait: compilers that run end
  /// unheard, and those that have not started never do.
  void Reset(Notifications *notices);
  /// Compiles the shaders among `changed`, and those that include one of them. Files that the
  /// snapshot does not list yet are compiled once a later one does.
  void Changed(const std::shared_ptr<const AssetSnapshot> &snapshot,
               std::span<const std::string> changed);
  /// Compiles the shader unless it is already known.
  void Want(const std::shared_ptr<const AssetSnapshot> &snapshot, std::string_view path);
  void Update(const std::shared_ptr<const AssetSnapshot> &snapshot, Notifications *notices);
  /// Null before the first build of the shader starts.
  [[nodiscard]] const ShaderState *Find(std::string_view path) const;

private:
  struct Jobs; // what the jobs write
  struct Shader;

  void Analyze(const std::shared_ptr<const AssetSnapshot> &snapshot,
               std::vector<std::string> changed, std::string wanted);
  void Start(Shader &shader, Notifications *notices);
  void Finish(const std::string &path, Shader &shader, Notifications *notices);
  [[nodiscard]] VoidResult Load(Shader &shader);
  void Release(Shader &shader);

  rhi::RhiDevice &device_;
  gfx::ShaderHotReloader &reloader_;
  Setup setup_;
  Assets cache_{}; // the cache directory, for the pipelines to read
  std::unique_ptr<Jobs> jobs_;
  // These two without {}, for which GCC would need the complete types here.
  std::vector<std::unique_ptr<Jobs>> abandoned_; // that still run for a project that was closed
  std::map<std::string, std::unique_ptr<Shader>, std::less<>> shaders_;
  std::vector<std::string> unlisted_{};                   // changed, but new to the listing
  std::shared_ptr<const AssetSnapshot> unlisted_since_{}; // the snapshot that lacked them
};

} // namespace mosaic::editor
