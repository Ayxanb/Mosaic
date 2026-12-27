#pragma once

#include <array>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/components_core.hpp>

#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_outliner/outliner_model.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class CommandRegistry;
class UiFrame;

/// The hierarchy of the edited scene. Main thread only.
class OutlinerPanel {
public:
  OutlinerPanel(EditContext context, UndoStack &undo, CommandRegistry &commands) noexcept
      : ctx_(context), undo_(undo), commands_(commands) {}

  void Draw(UiFrame &ui);
  /// Turns the line of the primary selection into a text field at the next Draw.
  void RequestRename() noexcept { rename_requested_ = true; }
  /// Creates an entity under `parent` (None for the top level), shows it and asks for its name.
  [[nodiscard]] VoidResult Create(EditId parent);

private:
  // What the list was built from.
  struct Stamp {
    u64 generation = 0u;
    u64 hierarchy = 0u;
    u64 entities = 0u;
    u64 history = 0u;
    u64 open_state = 0u;
    bool operator==(const Stamp &) const = default;
  };

  [[nodiscard]] Stamp Now() const;
  void Rebuild();
  void RebuildWhenStale();
  void Reveal(EditId id);
  void DrawRow(const OutlinerRow &row);
  void DrawRename(const OutlinerRow &row, f32 left, f32 width);
  void DrawContextMenu();
  void Click(const OutlinerRow &row);
  void DragSource(const OutlinerRow &row);
  void DropTarget(EditId target);
  void Select(std::span<const EditId> ids);
  void Run(const char *command);
  void Execute(std::unique_ptr<EditCommand> command);
  void Report(const VoidResult &result);

  EditContext ctx_;
  App *app_ = nullptr; // of the frame being drawn, for running commands
  UndoStack &undo_;
  CommandRegistry &commands_;
  OutlinerRows rows_{};
  std::unordered_set<EditId> closed_{};
  std::array<char, 128> search_{};
  std::string searched_{}; // as the list was built
  std::optional<Stamp> stamp_{};
  u64 open_revision_ = 0u;
  u64 seen_selection_ = 0u;
  EditId anchor_ = EditId::None;
  std::optional<u32> scroll_to_{};
  EditId renaming_ = EditId::None;
  std::array<char, ecs::NameComponent::MAX_NAME> name_{};
  bool focus_rename_ = false;
  bool rename_requested_ = false;
  EditId pressed_alone_ = EditId::None; // was the only selection when the mouse went down on it
  EditId pressed_in_group_ = EditId::None;
  std::vector<EditId> dragged_{};
};

} // namespace mosaic::editor
