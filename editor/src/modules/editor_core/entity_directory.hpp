#pragma once

#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::editor {

/// Names an entity of the edited world for as long as the document is open, across deletion, undo
/// and play mode, all of which change its ecs::Entity. 0 is "none".
enum class EditId : u64 { None = 0u };

/// The name of the entity, empty when it has none. Valid while the component is not changed.
[[nodiscard]] std::string_view EntityName(const ecs::World &world, ecs::Entity entity) noexcept;

/// What a list shows for the entity: its name, or "Entity" and its index.
[[nodiscard]] std::string EntityLabel(const ecs::World &world, ecs::Entity entity);

/// The two-way map between EditId and live entities of one world. Main thread only.
class EntityDirectory {
public:
  /// The id of a live entity, assigned on first use. None for InvalidEntity.
  [[nodiscard]] EditId IdOf(ecs::Entity entity);
  /// The live entity, or InvalidEntity while it does not exist.
  [[nodiscard]] ecs::Entity Resolve(EditId id) const noexcept;

  /// Points an id at a recreated entity, replacing what either was bound to.
  void Bind(EditId id, ecs::Entity entity);
  /// The entity is gone; the id stays reserved so that Bind can revive it.
  void Unbind(EditId id) noexcept;

  /// Ids of all entities of the world in ascending entity index order, the order in which
  /// serialize::SaveWorldToBlob numbers them.
  [[nodiscard]] std::vector<EditId> Order(const ecs::World &world);
  /// After the world was replaced by a load of that blob: binds the ids to its entities in the same
  /// order, and unbinds every other id. Returns false, changing nothing, when the counts differ.
  [[nodiscard]] bool Rebind(const ecs::World &world, std::span<const EditId> order);

  /// Forgets everything. Ids are not reused afterwards.
  void Clear() noexcept;

private:
  [[nodiscard]] static u64 Key(ecs::Entity entity) noexcept;

  std::unordered_map<EditId, ecs::Entity> to_entity_{};
  std::unordered_map<u64, EditId> to_id_{};
  u64 next_ = 1u;
};

} // namespace mosaic::editor
