#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::editor {

/// A reversible change to the edited world.
class EditCommand {
public:
  virtual ~EditCommand() = default;

  /// Shown in the UI, such as "Move Cube". Valid while the command lives.
  [[nodiscard]] virtual std::string_view Label() const noexcept = 0;
  /// Makes the change, first time and redo. On an error the world must be as before the call.
  [[nodiscard]] virtual VoidResult Apply() = 0;
  /// Takes the change back, under the same condition.
  [[nodiscard]] virtual VoidResult Revert() = 0;

  /// Commands with equal nonzero keys may be merged. The key must identify the concrete type as
  /// well as what is edited, because MergeWith casts on the strength of it.
  [[nodiscard]] virtual u64 MergeKey() const noexcept { return 0u; }
  /// Absorbs `next`, which was applied right after this command and has the same key, so that one
  /// Revert undoes both. False keeps them apart.
  [[nodiscard]] virtual bool MergeWith(const EditCommand &next) {
    (void)next;
    return false;
  }
};

/// Several commands as one step, applied in order and taken back in reverse. When one fails, those
/// that ran before it are undone. A group never merges.
[[nodiscard]] std::unique_ptr<EditCommand>
MakeGroup(std::string label, std::vector<std::unique_ptr<EditCommand>> steps);

/// Linear undo history. Main thread only. Commands must not use the stack from Apply or Revert.
class UndoStack {
public:
  static constexpr size_t kDefaultLimit = 512u;

  explicit UndoStack(size_t limit = kDefaultLimit) noexcept : limit_(limit > 0u ? limit : 1u) {}
  UndoStack(const UndoStack &) = delete;
  UndoStack &operator=(const UndoStack &) = delete;

  /// Applies the command and records it, dropping what could be redone. On an error nothing is
  /// recorded and the redo history stays.
  [[nodiscard]] VoidResult Execute(std::unique_ptr<EditCommand> command);
  /// Records a change that has already been made live, without applying it.
  void Record(std::unique_ptr<EditCommand> command);
  /// Ends the current merge run: the next command starts a new step. Call when a drag or a slider
  /// scrub ends.
  void Seal() noexcept;

  /// Fails with InvalidArgument when there is nothing to do. When the command fails, the history
  /// stays where it was.
  [[nodiscard]] VoidResult Undo();
  [[nodiscard]] VoidResult Redo();

  [[nodiscard]] bool CanUndo() const noexcept { return position_ > 0u; }
  [[nodiscard]] bool CanRedo() const noexcept { return position_ < commands_.size(); }
  /// Empty when there is nothing to undo or redo.
  [[nodiscard]] std::string_view UndoLabel() const noexcept;
  [[nodiscard]] std::string_view RedoLabel() const noexcept;

  /// Steps recorded and still held, and how many of them are applied.
  [[nodiscard]] size_t Count() const noexcept { return commands_.size(); }
  [[nodiscard]] size_t Position() const noexcept { return position_; }
  /// Changes with every step recorded, undone or redone, and with Clear. An edit that merges into
  /// the latest step leaves it as it was.
  [[nodiscard]] u64 Revision() const noexcept { return revision_; }
  /// Revision, but it also changes with an edit that merges.
  [[nodiscard]] u64 Changes() const noexcept { return revision_ + merges_; }

  /// The document differs from when MarkSaved was last called. Undoing back to that point makes it
  /// clean again, unless the point has left the history.
  [[nodiscard]] bool IsDirty() const noexcept;
  void MarkSaved() noexcept;
  /// The document has changes that no step of the history stands for.
  void MarkUnsaved() noexcept { saved_at_ = kNoSavePoint; }

  void Clear() noexcept;

  /// Puts the history out of reach and goes on with an empty one, for changes that will not be
  /// kept. IsDirty still answers for the history set aside. Does nothing when there already is one.
  void SetAside();
  /// Forgets what was recorded since SetAside and brings its history back.
  void PutBack() noexcept;

private:
  void Push(std::unique_ptr<EditCommand> command);

  static constexpr size_t kNoSavePoint = ~size_t{0};

  struct History {
    std::vector<std::unique_ptr<EditCommand>> commands{};
    size_t position = 0u;
    size_t saved_at = 0u;
  };
  std::optional<History> aside_{};

  std::vector<std::unique_ptr<EditCommand>> commands_{};
  size_t position_ = 0u;
  size_t saved_at_ = 0u;
  size_t limit_ = kDefaultLimit;
  u64 revision_ = 0u;
  u64 merges_ = 0u;
  bool sealed_ = true;
};

} // namespace mosaic::editor
