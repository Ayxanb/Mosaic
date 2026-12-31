#include "modules/editor_core/entity_directory.hpp"

#include <algorithm>

#include <mosaic/ecs/components_core.hpp>
#include "modules/editor_core/util.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] std::vector<ecs::Entity> ByIndex(const ecs::World &world) {
  std::vector<ecs::Entity> entities(world.Entities().begin(), world.Entities().end());
  std::ranges::sort(entities, {}, &ecs::Entity::index);
  return entities;
}

} // namespace

std::string_view EntityName(const ecs::World &world, ecs::Entity entity) noexcept {
  const auto *name = world.TryGetConst<ecs::NameComponent>(entity);
  return name != nullptr ? name->Get() : std::string_view();
}

std::string EntityLabel(const ecs::World &world, ecs::Entity entity) {
  const std::string_view name = EntityName(world, entity);
  return name.empty() ? "Entity " + std::to_string(entity.index) : std::string(name);
}

EditId EntityDirectory::IdOf(ecs::Entity entity) {
  if (!entity.IsValid()) {
    return EditId::None;
  }
  if (const auto it = to_id_.find(EntityKey(entity)); it != to_id_.end()) {
    return it->second;
  }
  const EditId id{next_++};
  to_id_.emplace(EntityKey(entity), id);
  to_entity_.emplace(id, entity);
  return id;
}

ecs::Entity EntityDirectory::Resolve(EditId id) const noexcept {
  const auto it = to_entity_.find(id);
  return it == to_entity_.end() ? ecs::InvalidEntity : it->second;
}

void EntityDirectory::Bind(EditId id, ecs::Entity entity) {
  if (id == EditId::None || !entity.IsValid()) {
    return;
  }
  Unbind(id);
  if (const auto it = to_id_.find(EntityKey(entity)); it != to_id_.end()) {
    to_entity_.erase(it->second);
    to_id_.erase(it);
  }
  to_entity_.emplace(id, entity);
  to_id_.emplace(EntityKey(entity), id);
  next_ = std::max(next_, static_cast<u64>(id) + 1u);
}

void EntityDirectory::Unbind(EditId id) noexcept {
  if (const auto it = to_entity_.find(id); it != to_entity_.end()) {
    to_id_.erase(EntityKey(it->second));
    to_entity_.erase(it);
  }
}

std::vector<EditId> EntityDirectory::Order(const ecs::World &world) {
  const std::vector<ecs::Entity> entities = ByIndex(world);
  std::vector<EditId> order;
  order.reserve(entities.size());
  for (const ecs::Entity entity : entities) {
    order.push_back(IdOf(entity));
  }
  return order;
}

bool EntityDirectory::Rebind(const ecs::World &world, std::span<const EditId> order) {
  const std::vector<ecs::Entity> entities = ByIndex(world);
  if (entities.size() != order.size()) {
    return false;
  }
  to_entity_.clear();
  to_id_.clear();
  for (size_t i = 0u; i < entities.size(); ++i) {
    Bind(order[i], entities[i]);
  }
  return true;
}

void EntityDirectory::Clear() noexcept {
  to_entity_.clear();
  to_id_.clear();
}

} // namespace mosaic::editor
