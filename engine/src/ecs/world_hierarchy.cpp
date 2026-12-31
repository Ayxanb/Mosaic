#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#include <mosaic_internal/hierarchy_links.hpp>

namespace mosaic::world {

namespace detail {

void OnHierarchyEntityDestroy(ecs::World &world, ecs::Entity e, void *) {
  UnlinkEntityHierarchy(world, e);
}

void OnHierarchyComponentRemoved(ecs::World &world, ecs::Entity e, void *) {
  UnlinkEntityHierarchy(world, e);
}

} /* namespace detail */

void EnsureHierarchyHooks(ecs::World &world) {
  world.RegisterOnDestroy(&detail::OnHierarchyEntityDestroy, nullptr);
  world.RegisterOnComponentRemoved<ecs::HierarchyComponent>(&detail::OnHierarchyComponentRemoved,
                                                            nullptr);
}

void SetParent(ecs::World &world, ecs::Entity child, ecs::Entity parent) {
  MOSAIC_CHECK(TrySetParent(world, child, parent),
               "SetParent requires live entities and an acyclic hierarchy");
}

bool TrySetParent(ecs::World &world, ecs::Entity child, ecs::Entity parent) {
  if (!world.IsValid(child) || child == parent)
    return false;
  if (parent.IsValid() && !world.IsValid(parent))
    return false;

  u64 remaining = world.EntityCount();
  for (ecs::Entity ancestor = parent; ancestor.IsValid();) {
    if (ancestor == child || !world.IsValid(ancestor) || remaining-- == 0)
      return false;
    const auto *link = world.TryGet<ecs::HierarchyComponent>(ancestor);
    ancestor = link ? link->parent : ecs::InvalidEntity;
  }

  mosaic::detail::LinkParent(world, child, parent);
  return true;
}

void DestroyEntity(ecs::World &world, ecs::Entity e) {
  if (!world.IsValid(e))
    return;
  EnsureHierarchyHooks(world);
  world.Destroy(e);
}

} /* namespace mosaic::world */

namespace mosaic::detail {

void LinkParent(ecs::World &world, ecs::Entity child, ecs::Entity parent) {
  world::EnsureHierarchyHooks(world);
  if (!world.Has<ecs::HierarchyComponent>(child))
    world.Add<ecs::HierarchyComponent>(child);
  if (parent.IsValid() && !world.Has<ecs::HierarchyComponent>(parent))
    world.Add<ecs::HierarchyComponent>(parent);

  /* Acquire pointers after all additions: both live in the same dense storage. */
  auto *ch = world.TryGet<ecs::HierarchyComponent>(child);

  if (ch->parent.IsValid()) {
    world.RemoveRelation<ecs::ChildOf>(child, ch->parent);
    world::detail::SpliceFromParent(world, child, *ch);
    ch->next_sibling = ecs::InvalidEntity;
  }

  ch->parent = parent;
  world::detail::InvalidateWorldTransform(world, child);
  ch->next_sibling = ecs::InvalidEntity;

  if (parent.IsValid()) {
    world.AddRelation<ecs::ChildOf>(child, parent);
    auto *ph = world.TryGet<ecs::HierarchyComponent>(parent);
    /* Push at the head of the child list - O(1). */
    ch->next_sibling = ph->first_child;
    ph->first_child = child;
  }
  world.Hierarchy().NotifyDirty();
}

} /* namespace mosaic::detail */
