#pragma once

#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <mosaic/base/error.hpp>

#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/entity_snapshot.hpp"

namespace mosaic::editor {

/// Holds a snapshot of copied entities and their subtrees for Copy / Cut / Paste. Main thread only.
class EntityClipboard {
public:
  EntityClipboard() = default;
  EntityClipboard(const EntityClipboard &) = delete;
  EntityClipboard &operator=(const EntityClipboard &) = delete;

  [[nodiscard]] bool HasEntities() const noexcept { return snapshot_.has_value(); }
  void Clear() noexcept { snapshot_.reset(); }

  /// Captures `ids` (and their subtrees) as a copy snapshot.
  [[nodiscard]] VoidResult Copy(const EditContext &ctx, std::span<const EditId> ids);

  [[nodiscard]] const detail::Snapshot *Snapshot() const noexcept {
    return snapshot_ ? &*snapshot_ : nullptr;
  }
  [[nodiscard]] std::span<const u32> TopRefs() const noexcept { return top_refs_; }

private:
  std::optional<detail::Snapshot> snapshot_{};
  std::vector<u32> top_refs_{};
};

/// Creates fresh copies of the entities currently in `clipboard` under the primary selection's
/// parent (or as roots when none is selected), and selects them.
[[nodiscard]] std::unique_ptr<EditCommand> MakePasteEntities(EditContext ctx,
                                                             const EntityClipboard &clipboard);

} // namespace mosaic::editor
