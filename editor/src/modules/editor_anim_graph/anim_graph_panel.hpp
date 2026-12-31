#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>
#include <imgui.h>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_rename.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "node_graph/graph_canvas.hpp"
#include "modules/editor_anim_graph/graph_document.hpp"
#include "modules/editor_anim_graph/graph_fields.hpp"
#include "modules/editor_anim_graph/graph_live.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Edits the animation graphs of the project, one at a time, and shows what the graph does in the
/// selected entity while it runs.
class AnimGraphPanel {
public:
  /// `app` needs the services of editor.core and a ThemeService, and must outlive the panel.
  explicit AnimGraphPanel(App &app);

  void Draw();
  /// Call in every frame after the panels, whether this one was drawn or not.
  void Update();

  /// Opens a graph of the project, after asking about unsaved changes of the open one.
  void Open(std::string path);
  /// GraphDocument::RestoreCopy for the open project.
  [[nodiscard]] VoidResult RestoreCopy(const std::string &file, const std::string &path);
  /// Also makes the entities of the scene that use the file read it again.
  [[nodiscard]] VoidResult Save();
  /// Follows the open graph to its new name.
  void Renamed(const AssetRename &rename);

  [[nodiscard]] GraphDocument &Document() noexcept { return document_; }
  [[nodiscard]] GraphCanvas &Canvas() noexcept { return canvas_; }

private:
  void Reopen(const std::string &path);
  void DrawFileBar();
  void DrawFileList();
  void DrawPath();
  void DrawNothingOpen();
  void DrawNodes();
  void DrawStates();
  void DrawStatusLine();
  void DrawAddList();
  void DrawJumpPopup();
  void AcceptDrop();

  void HandleEvents(const GraphCanvas::Events &events);
  void HandleKeys();
  /// Shows what is inside of a state machine, or of a state with a graph of its own.
  void Enter(u32 item);
  void OpenAddList(glm::vec2 position, std::optional<GraphCanvas::Pin> from);
  void AddFromList(animation::NodeKind kind);
  void AddStateAt(glm::vec2 position, std::optional<GraphCanvas::Pin> from);

  void DeleteSelection();
  void Duplicate();
  void CopySelection();
  void PasteAt(glm::vec2 offset);
  void SelectAll();
  void ShowProblem(const GraphProblem &problem);
  void Report(const VoidResult &result) const;
  void FollowFile();
  void ReloadEntities(std::string_view path);
  /// The graph component of the selected entity, or null.
  [[nodiscard]] ecs::AnimationGraphComponent *Selected() const;
  /// Finds out what runs, for this frame.
  void FindLive();
  [[nodiscard]] const LiveLevel *Live() const noexcept { return live_ ? &*live_ : nullptr; }
  [[nodiscard]] f32 Px(f32 length) const noexcept { return length * scale_; }

  App &app_;
  GraphDocument document_{};
  GraphCanvas canvas_{};
  GraphFields fields_;
  std::vector<FocusedCommand> focused_commands_{};
  f32 scale_ = 1.0f;
  bool drawn_ = false;   // since the last Update
  bool focused_ = false; // the panel or a popup opened from it

  std::string root_{}; // of the project that the document belongs to
  std::string shown_path_{};
  GraphPath shown_level_{};
  u64 shown_layout_ = 0u;
  u64 change_count_ = 0u; ///< AssetList::change_count as last seen.
  std::vector<std::string> reload_after_play_{};

  GraphClip clip_{};
  std::array<char, 256> new_path_{};

  struct AddList {
    bool open = false; // requested; the popup keeps itself open afterwards
    glm::vec2 position{0.0f};
    std::optional<GraphCanvas::Pin> from{};
    std::array<char, 64> query{};
    u32 picked = 0u;
  } add_{};
  struct JumpList {
    bool open = false;
    std::array<char, 64> query{};
    u32 picked = 0u;
  } jump_{};

  CompiledNodes compiled_{};
  u64 compiled_of_ = 0u;
  std::shared_ptr<const animation::AnimGraphDef> matched_{};
  bool matches_ = false;
  std::optional<LiveLevel> live_{};
  ecs::AnimationGraphComponent *running_ = nullptr; // for one frame
  std::vector<std::string> clips_{};
  std::span<const std::string> joints_{};
};

} // namespace mosaic::editor
