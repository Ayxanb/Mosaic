#pragma once

// Parenting operations over the HierarchyComponent links. Each marks the
// world's derived ecs::HierarchyCache dirty; the transform system rebuilds it
// (see transforms.cpp).

#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/relations.hpp>
#include <mosaic/ecs/world.hpp>

namespace mosaic::world {

namespace detail {

/// Removes `child` from its parent's child list, leaving its own links to the caller. A torn list
/// is left unchanged.
inline void SpliceFromParent(ecs::World &world, ecs::Entity child,
                             const ecs::HierarchyComponent &child_hi) {
  if (!child_hi.parent.IsValid())
    return;
  auto *phi = world.TryGet<ecs::HierarchyComponent>(child_hi.parent);
  if (!phi)
    return;

  ecs::Entity *cur = &phi->first_child;
  u64 remaining = world.EntityCount();
  while (cur->IsValid() && *cur != child && remaining-- > 0) {
    auto *sib = world.TryGet<ecs::HierarchyComponent>(*cur);
    cur = sib ? &sib->next_sibling : nullptr;
    if (!cur)
      break;
  }
  if (cur && *cur == child)
    *cur = child_hi.next_sibling;
}

/// Detaches `e` from its parent and orphans its children. Idempotent.
inline void UnlinkEntityHierarchy(ecs::World &world, ecs::Entity e) {
  auto *hi = world.TryGet<ecs::HierarchyComponent>(e);
  if (!hi)
    return;

  if (hi->parent.IsValid()) {
    world.RemoveRelation<ecs::ChildOf>(e, hi->parent);
    SpliceFromParent(world, e, *hi);
  }
  if (auto *self_tr = world.TryGet<ecs::TransformComponent>(e)) {
    self_tr->dirty = true;
  }

  u64 remaining = world.EntityCount();
  for (ecs::Entity child = hi->first_child; child.IsValid() && remaining-- > 0;) {
    auto *chi = world.TryGet<ecs::HierarchyComponent>(child);
    ecs::Entity next = chi ? chi->next_sibling : ecs::InvalidEntity;
    if (chi) {
      chi->parent = ecs::InvalidEntity;
      chi->next_sibling = ecs::InvalidEntity;
    }
    world.RemoveRelation<ecs::ChildOf>(child, e);
    if (auto *child_tr = world.TryGet<ecs::TransformComponent>(child)) {
      child_tr->dirty = true;
    }
    child = next;
  }
  hi->parent = ecs::InvalidEntity;
  hi->first_child = ecs::InvalidEntity;
  hi->next_sibling = ecs::InvalidEntity;
  world.Hierarchy().NotifyDirty();
}

inline void OnHierarchyEntityDestroy(ecs::World &world, ecs::Entity e, void *) {
  UnlinkEntityHierarchy(world, e);
}

inline void OnHierarchyComponentRemoved(ecs::World &world, ecs::Entity e, void *) {
  UnlinkEntityHierarchy(world, e);
}

} // namespace detail

/// Registers, once per world, the destroy and component-removal hooks that keep the links
/// consistent. The parenting functions here call it; code that fills HierarchyComponent directly
/// must call it itself.
inline void EnsureHierarchyHooks(ecs::World &world) {
  world.RegisterOnDestroy(&detail::OnHierarchyEntityDestroy, nullptr);
  world.RegisterOnComponentRemoved<ecs::HierarchyComponent>(&detail::OnHierarchyComponentRemoved,
                                                            nullptr);
}

/// TrySetParent() that treats failure as fatal. InvalidEntity makes `child` a root.
MOSAIC_ECS_API void SetParent(ecs::World &world, ecs::Entity child, ecs::Entity parent);

/// Parents `child` under `parent`, keeping the links and ecs::ChildOf in step. Returns false
/// without changes for dead entities, self-parenting or a cycle. The local transform is not
/// adjusted, so the world pose moves with the new parent.
[[nodiscard]] MOSAIC_ECS_API bool TrySetParent(ecs::World &world, ecs::Entity child,
                                               ecs::Entity parent);

/// World::Destroy() with the hierarchy hooks installed: children become roots and are not
/// destroyed. Dead entities are ignored.
MOSAIC_ECS_API void DestroyEntity(ecs::World &world, ecs::Entity e);

} // namespace mosaic::world
