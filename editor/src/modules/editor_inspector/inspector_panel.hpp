#pragma once

#include <array>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/components_core.hpp>

#include "modules/editor_inspector/inspector_model.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class UiFrame;
struct ThemeTokens;

/// The components of the selected entities. Main thread only.
class InspectorPanel {
public:
  InspectorPanel(EditContext context, UndoStack &undo) noexcept
      : ctx_(context), model_(context, undo) {}

  void Draw(UiFrame &ui);
  /// Opens the list of components to add at the next Draw.
  void RequestAddComponent() noexcept { add_requested_ = true; }

private:
  struct Columns {
    f32 left = 0.0f; ///< Screen position of the labels.
    f32 label = 0.0f;
    f32 control = 0.0f;
  };

  void DrawHeader();
  void DrawSection(const Section &section, const Columns &columns);
  void DrawRow(const Section &section, const FieldRow &row, const Columns &columns);
  void DrawNumber(const Section &section, const FieldRow &row, f32 width);
  void DrawVector(const Section &section, const FieldRow &row, f32 width);
  void DrawColor(const Section &section, const FieldRow &row, f32 width);
  void DrawEnum(const Section &section, const FieldRow &row, f32 width);
  void DrawText(const Section &section, const FieldRow &row, f32 width);
  void DrawPathPill(const Section &section, const FieldRow &row, f32 width);
  void DrawEntity(const Section &section, const FieldRow &row, f32 width);
  void DrawList(const Section &section, const FieldRow &row, f32 width);
  void DrawAddComponent();
  void DropAsset(const Section &section, const FieldRow &row);
  void CommitText(const Section &section, const FieldRow &row, std::string_view text);
  /// Ends the merge run when the item drawn last was let go.
  void SealWhenReleased();
  void Report(const VoidResult &result);

  EditContext ctx_;
  InspectorModel model_;
  App *app_ = nullptr; // of the frame being drawn
  const ThemeTokens *theme_ = nullptr;
  std::set<std::string, std::less<>> folded_{};      // by component
  std::unordered_map<u64, EulerAngles> rotations_{}; // by component and field
  std::array<char, ecs::NameComponent::MAX_NAME> name_{};
  u64 editing_ = 0u; // the pill that is a text field, by component and field
  bool focus_editing_ = false;
  glm::vec4 picked_{}; // what the open color picker holds, as shown
  std::array<char, 64> add_query_{};
  std::array<char, 64> entity_query_{};
  std::vector<const serialize::ComponentTypeDesc *> addable_{};
  std::vector<std::pair<std::string, EditId>> choices_{}; // of the open entity picker
  std::vector<u32> choice_order_{};
  bool add_requested_ = false;
  bool add_scrolled_ = false;
  u64 seen_selection_ = 0u;
  std::string error_{};
};

} // namespace mosaic::editor
