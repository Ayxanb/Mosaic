#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_move.hpp"

namespace mosaic::editor {

/// Something the user edits that can differ from its file.
struct UnsavedDocument {
  std::string id{}; ///< Such as "scene".
  std::function<std::string()> title{};
  std::function<bool()> is_dirty{};
  /// Returns false when the user chose not to save after all, such as in a file dialog.
  std::function<Result<bool>()> save{};
  /// Optional: files were renamed, and what other files say about them was rewritten. Follows its
  /// own file, and reads it again when it is another now. What is not saved is lost.
  std::function<void(const AssetMove &)> moved{};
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

  [[nodiscard]] bool IsAsking() const noexcept { return static_cast<bool>(then_); }
  /// Titles of the documents that the question is about.
  [[nodiscard]] std::vector<std::string> Titles() const;
  /// Decides the question. When saving fails or is called off, the question stays.
  [[nodiscard]] VoidResult Answer(UnsavedAnswer answer);

  /// Tells every document of a rename. Guard comes first.
  void Moved(const AssetMove &move) const;

private:
  [[nodiscard]] std::vector<const UnsavedDocument *> Dirty() const;

  std::vector<UnsavedDocument> documents_{};
  std::vector<std::string> ids_{};
  std::function<void()> then_{};
};

} // namespace mosaic::editor
