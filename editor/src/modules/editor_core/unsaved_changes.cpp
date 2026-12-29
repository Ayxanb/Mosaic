#include "modules/editor_core/unsaved_changes.hpp"

#include <algorithm>
#include <utility>

namespace mosaic::editor {

VoidResult UnsavedChanges::Add(UnsavedDocument document) {
  if (document.id.empty() || !document.title || !document.is_dirty || !document.save ||
      std::ranges::contains(documents_, document.id, &UnsavedDocument::id)) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "document '" + document.id + "' is incomplete or already known"});
  }
  documents_.push_back(std::move(document));
  return {};
}

bool UnsavedChanges::Remove(std::string_view id) noexcept {
  return std::erase_if(documents_, [&](const UnsavedDocument &d) { return d.id == id; }) > 0u;
}

std::vector<const UnsavedDocument *> UnsavedChanges::Dirty() const {
  std::vector<const UnsavedDocument *> dirty;
  for (const UnsavedDocument &document : documents_) {
    if ((ids_.empty() || std::ranges::contains(ids_, document.id)) && document.is_dirty()) {
      dirty.push_back(&document);
    }
  }
  return dirty;
}

void UnsavedChanges::Guard(std::vector<std::string> ids, std::function<void()> then) {
  ids_ = std::move(ids);
  then_ = nullptr;
  if (Dirty().empty()) {
    then();
  } else {
    then_ = std::move(then);
  }
}

void UnsavedChanges::GuardRename(std::function<void()> then) {
  std::vector<std::string> ids;
  for (const UnsavedDocument &document : documents_) {
    if (document.renamed) {
      ids.push_back(document.id);
    }
  }
  if (ids.empty()) {
    then();
  } else {
    Guard(std::move(ids), std::move(then));
  }
}

void UnsavedChanges::Renamed(const AssetRename &rename) const {
  for (const UnsavedDocument &document : documents_) {
    if (document.renamed) {
      document.renamed(rename);
    }
  }
}

std::vector<std::string> UnsavedChanges::Titles() const {
  std::vector<std::string> titles;
  if (IsAsking()) {
    for (const UnsavedDocument *document : Dirty()) {
      titles.push_back(document->title());
    }
  }
  return titles;
}

VoidResult UnsavedChanges::Answer(UnsavedAnswer answer) {
  if (!IsAsking()) {
    return {};
  }
  if (answer == UnsavedAnswer::Save) {
    for (const UnsavedDocument *document : Dirty()) {
      MOSAIC_TRY_ASSIGN(const bool saved, document->save());
      if (!saved) {
        return {};
      }
    }
  }
  // Taken out first: the action may ask again.
  const std::function<void()> then = std::exchange(then_, nullptr);
  if (answer != UnsavedAnswer::Cancel) {
    then();
  }
  return {};
}

} // namespace mosaic::editor
