#pragma once

#include <memory>
#include <span>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/platform/window.hpp>

#include "modules/editor_shell/workspace.hpp"

namespace mosaic {
class App;
class Assets;
} // namespace mosaic

namespace mosaic::editor {

class UiFrame;

struct EditorShellDesc {
  App &app; ///< Must outlive the shell and hold the services of editor.core and the theme.
  const Assets &content;
  window::WindowHandle window{};
  /// UTF-8 directory for what the user changed: the layout of each workspace and the active one.
  /// Empty keeps nothing.
  std::string_view user_directory{};
};

/// The window around the panels: title bar, sidebar, dock space, overlays, command palette and
/// notices. Registers Notifications on the App, and the commands of its own actions:
/// workspace.<id>, sidebar.compact, sidebar.toggle, palette.open and layout.reset. Main thread
/// only.
class EditorShell {
public:
  [[nodiscard]] static Result<std::unique_ptr<EditorShell>> Create(const EditorShellDesc &desc);
  EditorShell(const EditorShell &) = delete;
  EditorShell &operator=(const EditorShell &) = delete;
  /// Saves the layouts and takes back what it registered.
  ~EditorShell();

  /// Draws everything between ImGui::NewFrame and ImGui::Render, including the registered panels
  /// and overlays, and runs the command whose shortcut was pressed. `ui_scale` is the factor the
  /// style was applied with.
  void Draw(UiFrame &ui, f32 ui_scale);

  [[nodiscard]] std::span<const Workspace> Workspaces() const noexcept;
  [[nodiscard]] const Workspace &Active() const noexcept;
  /// Restores the layout the workspace was left with. Fails with InvalidArgument for an unknown id.
  [[nodiscard]] VoidResult SetWorkspace(std::string_view id);

private:
  struct Impl;
  explicit EditorShell(std::unique_ptr<Impl> impl) noexcept;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::editor
