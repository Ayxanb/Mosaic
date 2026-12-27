#include "modules/editor_core/entity_snapshot.hpp"

#include <algorithm>
#include <cstring>
#include <ranges>
#include <unordered_set>
#include <utility>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/reflect_codec.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#include "modules/editor_core/scene_document.hpp"

namespace mosaic::editor::detail {

namespace {

using serialize::ComponentFieldDesc;
using serialize::ComponentFieldType;
using serialize::ComponentTypeDesc;

using EntitySet = std::unordered_set<u64>;

[[nodiscard]] u64 Key(ecs::Entity entity) noexcept {
  return (static_cast<u64>(entity.index) << 32u) | entity.version;
}

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] bool IsHierarchy(const ComponentTypeDesc &type) {
  return type.type_id == ecs::ComponentIdFor<ecs::HierarchyComponent>();
}

// State of one encoding or decoding of entity references.
struct Remap {
  const EditContext *ctx = nullptr;
  Snapshot *out = nullptr;            // encoding
  const Snapshot *in = nullptr;       // decoding
  const EntitySet *watched = nullptr; // encoding: entities whose use sets `hit`
  mutable bool hit = false;
};

u32 ToSlot(const void *user, ecs::Entity entity) {
  const Remap &remap = *static_cast<const Remap *>(user);
  if (!remap.ctx->document.World().IsValid(entity)) {
    return kNoRef;
  }
  if (remap.watched && remap.watched->contains(Key(entity))) {
    remap.hit = true;
  }
  return remap.out->Ref(remap.ctx->directory.IdOf(entity));
}

ecs::Entity ToEntity(const void *user, u32 slot) {
  const Remap &remap = *static_cast<const Remap *>(user);
  return slot < remap.in->refs.size() ? remap.ctx->directory.Resolve(remap.in->refs[slot])
                                      : ecs::InvalidEntity;
}

[[nodiscard]] FieldData EncodeField(const ComponentFieldDesc &field, const u8 *component,
                                    const Remap &remap) {
  FieldData data{.name_hash = field.name_hash};
  const u8 *src = component + field.offset;
  switch (field.type) {
  case ComponentFieldType::String:
  case ComponentFieldType::Path: {
    const auto &text = *reinterpret_cast<const std::string *>(src);
    data.bytes.assign(text.begin(), text.end());
    break;
  }
  case ComponentFieldType::EntityRef: {
    ecs::codec::PutU32(data.bytes, ToSlot(&remap, *reinterpret_cast<const ecs::Entity *>(src)));
    break;
  }
  case ComponentFieldType::Array: {
    const ecs::codec::CodecEntityRemap codec{.to_slot = &ToSlot, .user = &remap};
    field.array_write(src, data.bytes, &codec);
    break;
  }
  default:
    data.bytes.assign(src, src + field.size);
  }
  return data;
}

[[nodiscard]] VoidResult DecodeField(const ComponentFieldDesc &field, const FieldData &data,
                                     u8 *component, const Remap &remap) {
  u8 *dst = component + field.offset;
  switch (field.type) {
  case ComponentFieldType::String:
  case ComponentFieldType::Path:
    reinterpret_cast<std::string *>(dst)->assign(data.bytes.begin(), data.bytes.end());
    break;
  case ComponentFieldType::EntityRef: {
    u32 slot = kNoRef;
    std::memcpy(&slot, data.bytes.data(), sizeof(slot));
    *reinterpret_cast<ecs::Entity *>(dst) = ToEntity(&remap, slot);
    break;
  }
  case ComponentFieldType::Array: {
    const ecs::codec::CodecEntityRemap codec{.to_entity = &ToEntity, .user = &remap};
    if (!field.array_read(dst, data.bytes.data(), data.bytes.size(), &codec)) {
      return std::unexpected(Invalid("cannot restore field '" + field.name + "'"));
    }
    break;
  }
  default:
    if (data.bytes.size() != field.size) {
      return std::unexpected(Invalid("field '" + field.name + "' changed its size"));
    }
    std::memcpy(dst, data.bytes.data(), field.size);
  }
  return {};
}

[[nodiscard]] Result<const ComponentTypeDesc *> TypeNamed(const EditContext &ctx,
                                                          const std::string &name) {
  const ComponentTypeDesc *type = ctx.registry.Find(name);
  if (!type) {
    return std::unexpected(Invalid("component type '" + name + "' is no longer registered"));
  }
  return type;
}

void CollectBackRefs(const EditContext &ctx, const EntitySet &set, Snapshot &snapshot) {
  const ecs::World &world = ctx.document.World();
  const Remap remap{.ctx = &ctx, .out = &snapshot, .watched = &set};
  for (const auto &type : ctx.registry.Types()) {
    if (IsHierarchy(*type) || !type->entities || !type->get_const) {
      continue;
    }
    std::vector<const ComponentFieldDesc *> referring;
    for (const ComponentFieldDesc &field : type->fields) {
      if (field.type == ComponentFieldType::EntityRef || field.type == ComponentFieldType::Array) {
        referring.push_back(&field);
      }
    }
    if (referring.empty()) {
      continue;
    }
    for (const ecs::Entity owner : type->entities(world)) {
      if (set.contains(Key(owner))) {
        continue;
      }
      const auto *component = static_cast<const u8 *>(type->get_const(world, owner));
      for (const ComponentFieldDesc *field : referring) {
        remap.hit = false;
        FieldData data = EncodeField(*field, component, remap);
        if (remap.hit) {
          snapshot.back_refs.push_back(
              {snapshot.Ref(ctx.directory.IdOf(owner)), type->stable_name, std::move(data)});
        }
      }
    }
  }
}

void CollectRelations(const EditContext &ctx, const EntitySet &set, Scope scope,
                      Snapshot &snapshot) {
  const ecs::World &world = ctx.document.World();
  for (const serialize::RelationTypeDesc &relation : ctx.registry.Relations()) {
    // ChildOf follows the hierarchy links.
    if (relation.relation_id == ecs::RelationIdFor<ecs::ChildOf>()) {
      continue;
    }
    for (const ecs::Entity source : world.Entities()) {
      const bool inside = set.contains(Key(source));
      for (const ecs::Entity target : world.TargetsById(relation.relation_id, source)) {
        if (inside || (scope == Scope::Delete && set.contains(Key(target)))) {
          snapshot.relations.push_back({relation.stable_name,
                                        snapshot.Ref(ctx.directory.IdOf(source)),
                                        snapshot.Ref(ctx.directory.IdOf(target))});
        }
      }
    }
  }
}

[[nodiscard]] ChildList ListChildren(const EditContext &ctx, ecs::Entity parent,
                                     std::span<const ecs::Entity> children, Snapshot &snapshot) {
  ChildList list{.parent = snapshot.Ref(ctx.directory.IdOf(parent))};
  for (const ecs::Entity child : children) {
    list.children.push_back(snapshot.Ref(ctx.directory.IdOf(child)));
  }
  return list;
}

} // namespace

u32 Snapshot::Ref(EditId id) {
  const auto [it, added] = index_.try_emplace(id, static_cast<u32>(refs.size()));
  if (added) {
    refs.push_back(id);
  }
  return it->second;
}

ecs::Entity ParentOf(const ecs::World &world, ecs::Entity entity) {
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  return links ? links->parent : ecs::InvalidEntity;
}

std::vector<ecs::Entity> ChildrenOf(const ecs::World &world, ecs::Entity entity) {
  std::vector<ecs::Entity> children;
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  ecs::Entity child = links ? links->first_child : ecs::InvalidEntity;
  while (world.IsValid(child) && children.size() < world.EntityCount()) {
    children.push_back(child);
    const auto *next = world.TryGetConst<ecs::HierarchyComponent>(child);
    child = next ? next->next_sibling : ecs::InvalidEntity;
  }
  return children;
}

void OrderChildren(ecs::World &world, ecs::Entity parent, std::span<const ecs::Entity> children) {
  // TrySetParent puts the child at the head of the list.
  for (const ecs::Entity child : std::views::reverse(children)) {
    [[maybe_unused]] const bool linked = world::TrySetParent(world, child, parent);
    MOSAIC_ASSERT(linked, "ordering the children of an entity cannot make a cycle");
  }
}

void DropHierarchy(ecs::World &world, ecs::Entity entity, bool had) {
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  if (!had && links && !links->parent.IsValid() && !links->first_child.IsValid()) {
    world.Remove<ecs::HierarchyComponent>(entity);
  }
}

Result<std::vector<ecs::Entity>> TopLevel(const EditContext &ctx, std::span<const EditId> ids) {
  const ecs::World &world = ctx.document.World();
  std::vector<ecs::Entity> given;
  EntitySet set;
  for (const EditId id : ids) {
    const ecs::Entity entity = ctx.directory.Resolve(id);
    if (!world.IsValid(entity)) {
      return std::unexpected(Invalid("the entity does not exist"));
    }
    if (set.insert(Key(entity)).second) {
      given.push_back(entity);
    }
  }
  if (given.empty()) {
    return std::unexpected(Invalid("no entities given"));
  }
  std::vector<ecs::Entity> top;
  for (const ecs::Entity entity : given) {
    ecs::Entity above = ParentOf(world, entity);
    while (world.IsValid(above) && !set.contains(Key(above))) {
      above = ParentOf(world, above);
    }
    if (!world.IsValid(above)) {
      top.push_back(entity);
    }
  }
  return top;
}

Result<ComponentData> CaptureComponent(const EditContext &ctx, Snapshot &snapshot,
                                       const ComponentTypeDesc &type, ecs::Entity entity) {
  const ecs::World &world = ctx.document.World();
  ComponentData data{.type = type.stable_name};
  if (!type.fields.empty() && type.get_const) {
    const auto *component = static_cast<const u8 *>(type.get_const(world, entity));
    const Remap remap{.ctx = &ctx, .out = &snapshot};
    for (const ComponentFieldDesc &field : type.fields) {
      data.fields.push_back(EncodeField(field, component, remap));
    }
  } else if (type.write_json) {
    MOSAIC_TRY_ASSIGN(data.json, type.write_json(world, entity));
  }
  return data;
}

VoidResult RestoreComponent(const EditContext &ctx, const Snapshot &snapshot,
                            const ComponentData &data, ecs::Entity entity) {
  MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, TypeNamed(ctx, data.type));
  ecs::World &world = ctx.document.World();
  if (!data.json.IsNull() && type->read_json) {
    return type->read_json(world, entity, data.json.View());
  }
  auto *component = static_cast<u8 *>(type->add(world, entity));
  const Remap remap{.ctx = &ctx, .in = &snapshot};
  for (const FieldData &field : data.fields) {
    if (const ComponentFieldDesc *target = type->FindField(field.name_hash)) {
      MOSAIC_TRY(DecodeField(*target, field, component, remap));
    }
  }
  return {};
}

Result<Snapshot> Capture(const EditContext &ctx, std::span<const ecs::Entity> top, Scope scope) {
  ecs::World &world = ctx.document.World();

  // Parents first here, reversed below into the order of destruction.
  std::vector<ecs::Entity> entities(top.begin(), top.end());
  for (size_t i = 0u; i < entities.size(); ++i) {
    for (const ecs::Entity child : ChildrenOf(world, entities[i])) {
      entities.push_back(child);
    }
  }
  std::ranges::reverse(entities);
  EntitySet set;
  for (const ecs::Entity entity : entities) {
    set.insert(Key(entity));
  }

  Snapshot snapshot;
  for (const ecs::Entity entity : entities) {
    EntityData data{.self = snapshot.Ref(ctx.directory.IdOf(entity)),
                    .hierarchy = world.Has<ecs::HierarchyComponent>(entity)};
    for (const auto &type : ctx.registry.Types()) {
      if (IsHierarchy(*type) || !type->add || !type->has || !type->has(world, entity)) {
        continue;
      }
      MOSAIC_TRY_ASSIGN(ComponentData component, CaptureComponent(ctx, snapshot, *type, entity));
      data.components.push_back(std::move(component));
    }
    snapshot.entities.push_back(std::move(data));
    if (const auto children = ChildrenOf(world, entity); !children.empty()) {
      snapshot.inner.push_back(ListChildren(ctx, entity, children, snapshot));
    }
  }

  CollectRelations(ctx, set, scope, snapshot);
  if (scope == Scope::Delete) {
    EntitySet listed;
    for (const ecs::Entity entity : top) {
      const ecs::Entity parent = ParentOf(world, entity);
      if (world.IsValid(parent) && listed.insert(Key(parent)).second) {
        snapshot.outer.push_back(ListChildren(ctx, parent, ChildrenOf(world, parent), snapshot));
      }
    }
    CollectBackRefs(ctx, set, snapshot);
  }
  return snapshot;
}

VoidResult Restore(const EditContext &ctx, Snapshot &snapshot) {
  ecs::World &world = ctx.document.World();
  const auto resolve = [&](u32 ref) { return ctx.directory.Resolve(snapshot.refs[ref]); };
  for (const ChildList &list : snapshot.outer) {
    if (!world.IsValid(resolve(list.parent))) {
      return std::unexpected(Invalid("the parent of a restored entity does not exist"));
    }
  }

  // The reverse of the destruction order, so that the world hands out the same indices again and
  // the order of roots and of saved entities stays.
  std::vector<ecs::Entity> created;
  for (const EntityData &data : std::views::reverse(snapshot.entities)) {
    const ecs::Entity entity = world.Create();
    created.push_back(entity);
    if (snapshot.refs[data.self] == EditId::None) {
      snapshot.refs[data.self] = ctx.directory.IdOf(entity);
    } else {
      ctx.directory.Bind(snapshot.refs[data.self], entity);
    }
  }

  const auto roll_back = [&](Error error) {
    for (const EntityData &data : snapshot.entities) {
      ctx.directory.Unbind(snapshot.refs[data.self]);
    }
    for (const ecs::Entity entity : std::views::reverse(created)) {
      world::DestroyEntity(world, entity);
    }
    return std::unexpected(std::move(error));
  };

  for (const EntityData &data : std::views::reverse(snapshot.entities)) {
    for (const ComponentData &component : data.components) {
      if (auto restored = RestoreComponent(ctx, snapshot, component, resolve(data.self));
          !restored) {
        return roll_back(std::move(restored.error()));
      }
    }
  }

  // Nothing below can fail, and only from here on are entities outside the snapshot touched.
  world::EnsureHierarchyHooks(world);
  for (const auto *lists : {&snapshot.inner, &snapshot.outer}) {
    for (const ChildList &list : *lists) {
      std::vector<ecs::Entity> children;
      for (const u32 ref : list.children) {
        children.push_back(resolve(ref));
      }
      OrderChildren(world, resolve(list.parent), children);
    }
  }
  for (const EntityData &data : snapshot.entities) {
    if (data.hierarchy && !world.Has<ecs::HierarchyComponent>(resolve(data.self))) {
      world.Add<ecs::HierarchyComponent>(resolve(data.self));
    }
  }
  for (const RelationData &relation : snapshot.relations) {
    if (const auto *type = ctx.registry.FindRelation(relation.name)) {
      world.AddRelationById(type->relation_id, resolve(relation.source), resolve(relation.target));
    }
  }
  const Remap remap{.ctx = &ctx, .in = &snapshot};
  for (const BackRef &back : snapshot.back_refs) {
    const ecs::Entity owner = resolve(back.owner);
    const ComponentTypeDesc *type = ctx.registry.Find(back.type);
    if (!type || !world.IsValid(owner) || !type->has(world, owner)) {
      continue;
    }
    if (const ComponentFieldDesc *field = type->FindField(back.field.name_hash)) {
      // Decodes what was encoded from this very field, which cannot fail.
      (void)DecodeField(*field, back.field, static_cast<u8 *>(type->get(world, owner)), remap);
    }
  }
  return {};
}

void Destroy(const EditContext &ctx, const Snapshot &snapshot) {
  ecs::World &world = ctx.document.World();
  for (const EntityData &data : snapshot.entities) {
    const EditId id = snapshot.refs[data.self];
    world::DestroyEntity(world, ctx.directory.Resolve(id));
    ctx.directory.Unbind(id);
  }
}

} // namespace mosaic::editor::detail
