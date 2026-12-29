#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::cvar {
struct CVarRegistry;
} // namespace mosaic::cvar

namespace mosaic::editor {

class ProjectManager;
class SceneDocument;
class SelectionService;

/// Where the palette finds what it lists.
struct PaletteSources {
  std::span<const Workspace> workspaces{};
  SceneDocument &scene;
  EntityDirectory &directory;
  SelectionService &selection;
  const ProjectManager &project;
  cvar::CVarRegistry *cvars = nullptr; ///< May be null.
};

/// A modal search field over commands, workspaces, recent projects, entities, assets and CVars.
class CommandPalette {
public:
  /// Toggles the palette: opens with an empty query when closed, closes when open.
  void Open() noexcept {
    if (open_) {
      close_requested_ = true;
    } else {
      open_requested_ = true;
    }
  }
  [[nodiscard]] bool IsOpen() const noexcept { return open_ || open_requested_; }

  /// Call outside any window. Runs what the user picked.
  void Draw(const ShellContext &context, const PaletteSources &sources);

private:
  enum class Kind : u8 { Command, Workspace, Project, Entity, Asset, CVar };

  struct Entry {
    Kind kind = Kind::Command;
    std::string label{};
    /// Command id, project directory or asset path; the label serves a CVar.
    std::string id{};
    EditId entity = EditId::None;
  };

  /// The palette in the current window. Returns what Enter or a click chose; `active` is false
  /// while it fades away.
  [[nodiscard]] const Entry *DrawContents(const ShellContext &context,
                                          const PaletteSources &sources, f32 presence, bool active);
  void Collect(const ShellContext &context, const PaletteSources &sources);
  void Search();
  void DrawResults(const ShellContext &context, const PaletteSources &sources,
                   const Entry *&picked);
  /// Whether Enter or a click does something with the entry.
  [[nodiscard]] static bool Actionable(const ShellContext &context, const PaletteSources &sources,
                                       const Entry &entry);
  static void Pick(const ShellContext &context, const PaletteSources &sources, const Entry &entry);

  std::vector<Entry> entries_{};
  std::vector<std::string_view> labels_{}; // of entries_, in their order
  std::vector<u32> results_{};
  std::array<char, 128> query_{};
  u32 selected_ = 0u;
  f32 highlight_y_ = 0.0f;
  bool highlight_valid_ = false;
  bool scroll_to_selected_ = false;
  bool open_requested_ = false;
  bool close_requested_ = false;
  bool open_ = false;
  bool leaving_ = false;
};

} // namespace mosaic::editor
