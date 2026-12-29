#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/undo_stack.hpp"
#include "modules/editor_material/material_model.hpp"

namespace mosaic::editor {

class ProjectManager;

/// The material that is open in the editor, with a history of its own, as GraphDocument has one.
/// Main thread only.
class MaterialDocument {
public:
  static constexpr std::string_view kExtension = ".mat.json";

  MaterialDocument() = default;
  MaterialDocument(const MaterialDocument &) = delete;
  MaterialDocument &operator=(const MaterialDocument &) = delete;

  /// Reads the material and the places of its nodes. On an error the open material stays;
  /// otherwise its unsaved changes are gone.
  [[nodiscard]] VoidResult Open(const ProjectManager &project, std::string_view virtual_path);
  /// Writes a material with the engine's values to a new file, and opens it. Fails when there is
  /// such a file, or when the path does not end in ".mat.json".
  [[nodiscard]] VoidResult Create(const ProjectManager &project, std::string_view virtual_path);
  /// Goes back to what the file holds, as a step that can be undone.
  [[nodiscard]] VoidResult Revert(const ProjectManager &project);
  void Close() noexcept;
  /// Writes what was changed since Open or the last Save into the file, and the places to a hidden
  /// file of the project.
  [[nodiscard]] VoidResult Save(const ProjectManager &project);

  /// Writes the material and its places, as they are, to a file outside of the project.
  [[nodiscard]] VoidResult WriteCopy(std::string_view file) const;
  /// Opens the material at `virtual_path` and makes such a copy its unsaved state.
  [[nodiscard]] VoidResult RestoreCopy(const ProjectManager &project, std::string_view file,
                                       std::string_view virtual_path);

  [[nodiscard]] bool IsOpen() const noexcept { return !path_.empty(); }
  /// Virtual path of the file; empty when none is open.
  [[nodiscard]] const std::string &Path() const noexcept { return path_; }
  [[nodiscard]] bool IsDirty() const noexcept { return IsOpen() && undo_.IsDirty(); }
  [[nodiscard]] const MaterialContent &Content() const noexcept { return *state_; }

  /// Makes `change` on a copy and records it as one step, unless it changes nothing. When it fails
  /// nothing is changed. Edits with the same nonzero key that follow each other without a Seal are
  /// one step.
  [[nodiscard]] VoidResult Edit(std::string label,
                                const std::function<VoidResult(MaterialContent &)> &change,
                                u64 merge_key = 0u);
  [[nodiscard]] UndoStack &History() noexcept { return undo_; }
  /// Changes when the texture nodes are others, so that selections end.
  [[nodiscard]] u64 LayoutRevision() const noexcept { return layout_revision_; }

private:
  using State = std::shared_ptr<const MaterialContent>;

  void Show(const State &state);
  void Start(std::string path, MaterialContent content);

  std::string path_{};
  State state_ = std::make_shared<const MaterialContent>();
  gfx_3d::MaterialAsset opened_{}; ///< As of Open or the last Save, with the patches of mods.
  UndoStack undo_{};
  u64 layout_revision_ = 0u;
};

} // namespace mosaic::editor
