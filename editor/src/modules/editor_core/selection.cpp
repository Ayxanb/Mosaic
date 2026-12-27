#include "modules/editor_core/selection.hpp"

#include <algorithm>

namespace mosaic::editor {

void SelectionService::Set(EditId id) {
  if (id != EditId::None) {
    Set(std::span<const EditId>(&id, 1u));
  }
}

void SelectionService::Set(std::span<const EditId> ids) {
  std::vector<EditId> next;
  next.reserve(ids.size());
  for (const EditId id : ids) {
    if (id != EditId::None) {
      std::erase(next, id);
      next.push_back(id);
    }
  }
  if (next != ids_) {
    ids_ = std::move(next);
    ++revision_;
  }
}

void SelectionService::Add(EditId id) {
  if (id == EditId::None || Primary() == id) {
    return;
  }
  std::erase(ids_, id);
  ids_.push_back(id);
  ++revision_;
}

void SelectionService::Remove(EditId id) noexcept {
  if (std::erase(ids_, id) > 0u) {
    ++revision_;
  }
}

void SelectionService::Toggle(EditId id) {
  if (Contains(id)) {
    Remove(id);
  } else {
    Add(id);
  }
}

void SelectionService::Clear() noexcept {
  if (!ids_.empty()) {
    ids_.clear();
    ++revision_;
  }
}

bool SelectionService::Contains(EditId id) const noexcept {
  return std::ranges::find(ids_, id) != ids_.end();
}

std::vector<ecs::Entity> SelectionService::Entities(const EntityDirectory &directory) const {
  std::vector<ecs::Entity> out;
  out.reserve(ids_.size());
  for (const EditId id : ids_) {
    if (const ecs::Entity entity = directory.Resolve(id); entity.IsValid()) {
      out.push_back(entity);
    }
  }
  return out;
}

} // namespace mosaic::editor
