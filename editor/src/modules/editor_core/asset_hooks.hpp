#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// What a panel can ask of the asset browser, and the browser of the panels, so that neither knows
/// the other. An empty function means that nobody answers. Main thread only.
struct AssetHooks {
  /// A picture as the UI draws it: a bindless slot with its size in pixels.
  struct Image {
    u32 slot = 0u;
    u32 width = 0u;
    u32 height = 0u;
  };
  /// Of a texture or mesh file, once it has been read. Asking starts the reading; ask again in
  /// every frame in which it is shown.
  std::function<std::optional<Image>(std::string_view path)> thumbnail{};
  /// Opens a material file for editing.
  std::function<void(const std::string &path)> open_material{};
  /// Opens an animation graph file for editing.
  std::function<void(const std::string &path)> open_anim_graph{};
  /// Opens the New C++ File dialog, optionally targeting `directory` (virtual path).
  std::function<void(const std::string &directory)> open_new_cpp_file{};
  /// Opens the New Module dialog.
  std::function<void()> open_new_module{};
  /// Opens Project & Code Settings at `tab` (0=Assets, 1=Code & Editor, 2=Modules).
  std::function<void(int tab)> open_project_settings{};
  /// Triggers an immediate asset browser rescan.
  std::function<void()> refresh_assets{};
};

} // namespace mosaic::editor
