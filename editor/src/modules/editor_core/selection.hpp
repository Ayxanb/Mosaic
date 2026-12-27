#pragma once

#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/entity_directory.hpp"

namespace mosaic::editor {

/// The selected entities, in the order they were selected. The last one is the primary: the gizmo
/// sits on it and the inspector shows it. Main thread only.
class SelectionService {
public:
  void Set(EditId id);
  void Set(std::span<const EditId> ids);
  /// Adding a selected id makes it the primary. None is ignored by every call.
  void Add(EditId id);
  void Remove(EditId id) noexcept;
  void Toggle(EditId id);
  void Clear() noexcept;

  [[nodiscard]] bool Contains(EditId id) const noexcept;
  [[nodiscard]] bool IsEmpty() const noexcept { return ids_.empty(); }
  [[nodiscard]] EditId Primary() const noexcept {
    return ids_.empty() ? EditId::None : ids_.back();
  }
  [[nodiscard]] std::span<const EditId> Ids() const noexcept { return ids_; }
  /// The selected entities that currently exist, primary last.
  [[nodiscard]] std::vector<ecs::Entity> Entities(const EntityDirectory &directory) const;

  /// Changes with every change of the selection, so that views can cache what they derive from it.
  [[nodiscard]] u64 Revision() const noexcept { return revision_; }

private:
  std::vector<EditId> ids_{};
  u64 revision_ = 0u;
};

} // namespace mosaic::editor
