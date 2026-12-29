#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/undo_stack.hpp"

namespace mosaic::editor {

/// Whether the document's world is the edited one or a copy that runs.
enum class PlayMode : u8 { Editing, Playing, Paused };

/// The scene being edited: its world, and the file it came from. Opening or creating a scene
/// empties the world and clears the directory, the selection and the undo history, all of which it
/// borrows and which must outlive it. Main thread only.
class SceneDocument {
public:
  SceneDocument(const serialize::TypeRegistry &registry, EntityDirectory &directory,
                SelectionService &selection, UndoStack &undo) noexcept;
  SceneDocument(const SceneDocument &) = delete;
  SceneDocument &operator=(const SceneDocument &) = delete;

  [[nodiscard]] ecs::EcsRuntime &Runtime() noexcept { return runtime_; }
  [[nodiscard]] ecs::World &World() noexcept { return runtime_.GetWorld(); }
  [[nodiscard]] const ecs::World &World() const noexcept { return runtime_.GetWorld(); }

  /// An empty, unsaved scene.
  void New();
  /// Replaces the document with a scene file, given as a UTF-8 path. On an error the current
  /// document is unchanged. This and all that follows up to SaveAs first call EndPlay.
  [[nodiscard]] VoidResult Open(std::string_view path);
  /// Writes the scene to Path(), or to `path` and makes that the document's path. The file is
  /// replaced atomically. Fails with InvalidArgument for a document without a path, and once, as
  /// CheckUnchanged does, when another program has changed the document's file.
  [[nodiscard]] VoidResult Save();
  [[nodiscard]] VoidResult SaveAs(std::string_view path);
  /// The file of the scene has another name now; nothing else changes.
  void SetPath(std::string path) { path_ = std::move(path); }
  /// The titles of the component types in use that a scene file cannot hold, because they have no
  /// JSON form. Saving leaves them out.
  [[nodiscard]] std::vector<std::string> LeftOutOfFiles() const;

  /// Empty for a scene that was never saved.
  [[nodiscard]] const std::string &Path() const noexcept { return path_; }
  /// File name without ".scene.json" or its extension, or "Untitled".
  [[nodiscard]] std::string Title() const;
  [[nodiscard]] bool IsDirty() const noexcept { return undo_.IsDirty(); }
  /// Writes the edited scene to another file, as it is, and changes nothing else.
  [[nodiscard]] VoidResult WriteCopy(std::string_view file) const;
  /// Opens such a copy as the unsaved state of the scene at `path`, which may be empty.
  [[nodiscard]] VoidResult RestoreCopy(std::string_view file, std::string_view path);
  /// Whether the file has other contents than when it was opened or saved. Reads it.
  [[nodiscard]] bool IsOutdated() const;
  /// Changes when New or Open replaces the world.
  [[nodiscard]] u64 Generation() const noexcept { return generation_; }

  /// Changes whenever World() became another world as a whole, also by BeginPlay and EndPlay, and
  /// with TypesChanged. Views cache by it.
  [[nodiscard]] u64 WorldRevision() const noexcept { return world_revision_; }
  /// Component types were registered or removed, so nothing may hold on to their descriptions.
  void TypesChanged() noexcept { ++world_revision_; }

  [[nodiscard]] PlayMode Play() const noexcept { return play_; }
  /// Sets the edited world and its undo history aside and goes on with a copy of the world, whose
  /// entities have the same handles. `on_end` is called while the copy is still in place. Fails,
  /// changing nothing, when a component cannot be copied.
  [[nodiscard]] VoidResult BeginPlay(std::function<void()> on_end);
  /// Throws the copy away and puts back what BeginPlay set aside. Entities that only the copy had
  /// leave the selection. Does nothing while editing.
  void EndPlay();
  /// Between Playing and Paused; does nothing while editing. Only names the state.
  void SetPaused(bool paused) noexcept;

  /// Entities without a parent, in ascending index order.
  [[nodiscard]] std::vector<ecs::Entity> Roots() const;

private:
  struct Edited {
    ecs::World world{};
    std::vector<EditId> order{};
    std::function<void()> on_end{};
  };

  void Reset();

  const serialize::TypeRegistry &registry_;
  EntityDirectory &directory_;
  SelectionService &selection_;
  UndoStack &undo_;
  ecs::EcsRuntime runtime_{};
  std::string path_{};
  u64 on_disk_ = 0u; ///< HashFile of the file as last read or written.
  u64 generation_ = 0u;
  u64 world_revision_ = 0u;
  PlayMode play_ = PlayMode::Editing;
  std::optional<Edited> edited_{};
};

} // namespace mosaic::editor
