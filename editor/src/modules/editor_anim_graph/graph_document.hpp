#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/undo_stack.hpp"
#include "modules/editor_anim_graph/graph_model.hpp"

namespace mosaic::editor {

class ProjectManager;

/// The animation graph that is open in the editor, with a history of its own: undoing in a graph
/// does not touch the scene, and closing the graph ends its history. Main thread only.
class GraphDocument {
public:
  GraphDocument() = default;
  GraphDocument(const GraphDocument &) = delete;
  GraphDocument &operator=(const GraphDocument &) = delete;

  /// Reads the graph and the places of its nodes from the project. On an error the open graph
  /// stays; otherwise its unsaved changes are gone.
  [[nodiscard]] VoidResult Open(const ProjectManager &project, std::string_view virtual_path);
  /// Writes an empty graph to a new file of the project, and opens it. Fails when there is such a
  /// file, or when the path does not end in ".animgraph".
  [[nodiscard]] VoidResult Create(const ProjectManager &project, std::string_view virtual_path);
  void Close() noexcept;
  /// Writes the graph over its file, and the places to a hidden file of the project. The old file
  /// stays as it was when writing fails. Fails once, as CheckUnchanged does, when another program
  /// has changed the file.
  [[nodiscard]] VoidResult Save(const ProjectManager &project);

  /// Writes the graph and its places, as they are, to a file outside of the project and to one with
  /// ".places" behind its name.
  [[nodiscard]] VoidResult WriteCopy(std::string_view file) const;
  /// Opens the graph at `virtual_path` and makes such a copy its unsaved state.
  [[nodiscard]] VoidResult RestoreCopy(const ProjectManager &project, std::string_view file,
                                       std::string_view virtual_path);

  [[nodiscard]] bool IsOpen() const noexcept { return !path_.empty(); }
  /// Virtual path of the file; empty when none is open.
  [[nodiscard]] const std::string &Path() const noexcept { return path_; }
  [[nodiscard]] bool IsDirty() const noexcept { return IsOpen() && undo_.IsDirty(); }
  /// Whether the file has other contents than when it was opened or saved. Reads it.
  [[nodiscard]] bool IsOutdated(const ProjectManager &project) const;

  [[nodiscard]] const animation::AnimGraphAsset &Asset() const noexcept { return *state_.asset; }
  [[nodiscard]] const GraphPlaces &Places() const noexcept { return *state_.places; }
  /// The level that is shown, which always exists. Undoing goes to the level of the edit.
  [[nodiscard]] const GraphPath &Level() const noexcept { return level_; }
  void SetLevel(const GraphPath &level);

  /// Makes `change` on a copy and records it as one step. When it fails nothing is changed. Edits
  /// with the same nonzero key that follow each other without a Seal are one step.
  [[nodiscard]] VoidResult Edit(std::string label,
                                const std::function<VoidResult(GraphContent &)> &change,
                                u64 merge_key = 0u);
  /// The same for places only.
  void Move(std::string label, const std::function<void(GraphPlaces &)> &change);
  [[nodiscard]] UndoStack &History() noexcept { return undo_; }

  /// Changes with every change of the asset, and with Open and Close.
  [[nodiscard]] u64 AssetRevision() const noexcept { return asset_revision_; }
  /// Changes with whatever moves indices or shows another level, so that selections end.
  [[nodiscard]] u64 LayoutRevision() const noexcept { return layout_revision_; }
  [[nodiscard]] const std::vector<GraphProblem> &Problems();

private:
  /// Steps share what they do not change.
  struct State {
    std::shared_ptr<const animation::AnimGraphAsset> asset{};
    std::shared_ptr<const GraphPlaces> places{};
  };

  void Show(const State &state, const GraphPath &level);
  [[nodiscard]] std::unique_ptr<EditCommand> MakeStep(std::string label, State after, u64 key);
  void Start(std::string path, GraphContent content);

  std::string path_{};
  u64 on_disk_ = 0u; ///< HashFile of the file as last read or written.
  State state_{};
  GraphPath level_{};
  UndoStack undo_{};
  u64 asset_revision_ = 0u;
  u64 layout_revision_ = 0u;
  std::vector<GraphProblem> problems_{};
  u64 problems_of_ = 0u;
};

} // namespace mosaic::editor
