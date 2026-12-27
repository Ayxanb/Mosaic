#pragma once

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

#include "modules/editor_core/entity_commands.hpp"

// Copies of entities that outlive them, private to the entity commands. Every entity a snapshot
// mentions is an index into Snapshot::refs, so that the ids can be exchanged when copying.
namespace mosaic::editor::detail {

inline constexpr u32 kNoRef = U32_MAX;

struct FieldData {
  u64 name_hash = 0u;
  std::vector<u8> bytes{};
};

/// One component: its reflected fields, or the JSON form of a type that has none.
struct ComponentData {
  std::string type{};
  std::vector<FieldData> fields{};
  JsonValue json{};
};

struct EntityData {
  u32 self = kNoRef;
  bool hierarchy = false; ///< Had a HierarchyComponent.
  std::vector<ComponentData> components{};
};

/// The children of one entity, first to last.
struct ChildList {
  u32 parent = kNoRef;
  std::vector<u32> children{};
};

struct RelationData {
  std::string name{};
  u32 source = kNoRef;
  u32 target = kNoRef;
};

/// A field of an entity outside the snapshot that pointed into it.
struct BackRef {
  u32 owner = kNoRef;
  std::string type{};
  FieldData field{};
};

struct Snapshot {
  std::vector<EditId> refs{};
  std::vector<EntityData> entities{}; ///< In destruction order: children before parents.
  std::vector<ChildList> inner{};     ///< Child lists of entities in the snapshot.
  std::vector<ChildList> outer{};     ///< Child lists of outside parents that lose a child.
  std::vector<RelationData> relations{};
  std::vector<BackRef> back_refs{};

  /// The index of `id` in refs, added when missing. Not valid once refs have been exchanged.
  [[nodiscard]] u32 Ref(EditId id);

private:
  std::unordered_map<EditId, u32> index_{};
};

/// What beyond the entities themselves a snapshot holds: deleting takes what outside entities have
/// to do with them as well, copying does not.
enum class Scope { Copy, Delete };

/// The entities of `ids` that no other of them contains, in the order given. Fails with
/// InvalidArgument when `ids` is empty or one of them does not exist.
[[nodiscard]] Result<std::vector<ecs::Entity>> TopLevel(const EditContext &ctx,
                                                        std::span<const EditId> ids);
[[nodiscard]] ecs::Entity ParentOf(const ecs::World &world, ecs::Entity entity);
[[nodiscard]] std::vector<ecs::Entity> ChildrenOf(const ecs::World &world, ecs::Entity entity);
/// Makes `children`, in this order, the head of the child list of `parent`.
void OrderChildren(ecs::World &world, ecs::Entity parent, std::span<const ecs::Entity> children);
/// Removes a HierarchyComponent that `had` says was not there, once it links nothing.
void DropHierarchy(ecs::World &world, ecs::Entity entity, bool had);

[[nodiscard]] Result<ComponentData> CaptureComponent(const EditContext &ctx, Snapshot &snapshot,
                                                     const serialize::ComponentTypeDesc &type,
                                                     ecs::Entity entity);
/// Adds the component to `entity`, which must not have it. May leave it added on an error.
[[nodiscard]] VoidResult RestoreComponent(const EditContext &ctx, const Snapshot &snapshot,
                                          const ComponentData &data, ecs::Entity entity);

/// The entities of `top` and everything below them.
[[nodiscard]] Result<Snapshot> Capture(const EditContext &ctx, std::span<const ecs::Entity> top,
                                       Scope scope);
/// Recreates the entities and binds their ids, assigning one to every ref of an entity that has
/// none. On an error the world is as before the call.
[[nodiscard]] VoidResult Restore(const EditContext &ctx, Snapshot &snapshot);
void Destroy(const EditContext &ctx, const Snapshot &snapshot);

} // namespace mosaic::editor::detail
