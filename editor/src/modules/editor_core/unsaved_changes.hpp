#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_rename.hpp"

namespace mosaic::editor {

/// Something the user edits that can differ from its file.
struct UnsavedDocument {
  std::string id{}; ///< Such as "scene".
  std::function<std::string()> title{};
  std::function<bool()> is_dirty{};
  /// Returns false when the user chose not to save after all, such as in a file dialog.
  std::function<Result<bool>()> save{};
  /// Set by a document that is a file of the project or names some: goes on with the new path, and
  /// reads its file again if that was rewritten or the user discarded the changes.
  std::function<void(const AssetRename &)> renamed{};
  /// Optional, all or none: how Recovery keeps the unsaved changes and brings them back.
  struct Copy {
    std::function<std::string()> path{}; ///< Of the document's file; empty without one.
    std::function<u64()> revision{};     ///< Changes with every edit.
    std::function<VoidResult(const std::string &file)> write{};
    /// Opens the document as `path`, with the changes that `file` has unsaved.
    std::function<VoidResult(const std::string &file, const std::string &path)> restore{};
  } copy{};
};

enum class UnsavedAnswer : u8 { Save, Discard, Cancel };

/// Holds back an action that would lose unsaved changes until the user has decided. The shell shows
/// the question. Main thread only.
class UnsavedChanges {
public:
  /// Fails with InvalidArgument on an empty or used id or a missing function.
  [[nodiscard]] VoidResult Add(UnsavedDocument document);
  bool Remove(std::string_view id) noexcept;
  [[nodiscard]] const std::vector<UnsavedDocument> &Documents() const noexcept {
    return documents_;
  }

  /// Runs `then` at once when none of the documents in `ids` has unsaved changes, and otherwise
  /// when the user has saved or discarded them. No ids stand for every document. A later call
  /// replaces one that still waits.
  void Guard(std::vector<std::string> ids, std::function<void()> then);

  /// Guard for all documents that a rename may touch. `then` should end with a call of Renamed.
  void GuardRename(std::function<void()> then);
  void Renamed(const AssetRename &rename) const;

  [[nodiscard]] bool IsAsking() const noexcept { return static_cast<bool>(then_); }
  /// Titles of the documents that the question is about.
  [[nodiscard]] std::vector<std::string> Titles() const;
  /// Decides the question. When saving fails or is called off, the question stays.
  [[nodiscard]] VoidResult Answer(UnsavedAnswer answer);

private:
  [[nodiscard]] std::vector<const UnsavedDocument *> Dirty() const;

  std::vector<UnsavedDocument> documents_{};
  std::vector<std::string> ids_{};
  std::function<void()> then_{};
};

} // namespace mosaic::editor
