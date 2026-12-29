#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include <glm/vec2.hpp>
#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_rename.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "node_graph/graph_canvas.hpp"
#include "modules/editor_material/material_document.hpp"
#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Edits the materials of the project, one at a time, as a graph of their textures with the values
/// beside it. What is edited is drawn at once on every entity that uses the material.
class MaterialPanel {
public:
  static constexpr const char *kId = "material_graph";

  /// `app` needs the services of editor.core and a ThemeService, and must outlive the panel.
  explicit MaterialPanel(App &app);

  void Draw();
  /// Call in every frame after the panels, whether this one was drawn or not.
  void Update();

  /// Opens a material, after asking about unsaved changes of the open one, and shows the panel.
  void Open(std::string path);
  /// MaterialDocument::RestoreCopy for the open project.
  [[nodiscard]] VoidResult RestoreCopy(const std::string &file, const std::string &path);
  /// Makes a material under a name that is free, and opens it.
  void New();
  [[nodiscard]] VoidResult Save();
  /// Follows the open material to its new name, and reads it again if it has changed on disk.
  void Renamed(const AssetRename &rename);
  /// The material of the selected entity; empty when it names none.
  [[nodiscard]] std::string OfSelected() const;

  [[nodiscard]] MaterialDocument &Document() noexcept { return document_; }
  [[nodiscard]] GraphCanvas &Canvas() noexcept { return canvas_; }

private:
  void DrawEmptyState();
  void DrawFileBar();
  void DrawFileList();
  void DrawAddTexturePopup();
  void OpenAddTexturePopup(glm::vec2 position, std::optional<u32> target_slot);
  void DrawGraph(const ThemeTokens &theme);
  void DrawValues(const ThemeTokens &theme);
  void AcceptDrop();
  void HandleEvents(const GraphCanvas::Events &events);
  void DeleteSelection();
  void Start(std::string path, bool create);
  void Edit(const char *label, const std::function<VoidResult(MaterialContent &)> &change,
            u64 merge_key = 0u);
  /// Draws the entities with the edited values, or lets them read the file again.
  void Preview();
  void FollowFile();
  void ShowPanel();
  void Report(const char *title, const VoidResult &result) const;
  [[nodiscard]] f32 Px(f32 length) const noexcept { return length * scale_; }

  App &app_;
  MaterialDocument document_{};
  GraphCanvas canvas_{};
  std::vector<FocusedCommand> focused_commands_{};
  f32 scale_ = 1.0f;
  bool drawn_ = false;   // since the last Update
  bool visible_ = false; // as of the last Update
  bool focused_ = false; // the panel or a popup opened from it
  bool holds_commands_ = false;

  std::string root_{}; // of the project that the document belongs to
  std::string shown_path_{};
  u64 shown_layout_ = 0u;
  std::string previewed_{}; // whose values the entities are drawn with
  u64 previewed_rev_ = 0u;
  u64 previewed_changes_ = 0u;
  u64 change_count_ = 0u;
  std::array<char, 256> new_path_{};
  std::array<char, 128> file_filter_{};
  std::array<char, 128> tex_filter_{};
  glm::vec2 add_pos_{0.0f};
  std::optional<u32> add_slot_{};
  bool focus_tex_search_ = false;
  bool focus_file_search_ = false;
};

} // namespace mosaic::editor
