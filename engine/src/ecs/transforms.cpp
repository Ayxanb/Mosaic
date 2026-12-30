#include <algorithm>
#include <array>
#include <cstring>
#include <vector>
#include <glm/gtc/quaternion.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/core/simd.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#include "ecs_log.hpp"

namespace mosaic::world {
void DecomposeTRS(const glm::mat4 &m, glm::vec3 &pos, glm::quat &rot, glm::vec3 &scale) noexcept {
  pos = glm::vec3(m[3]);

  glm::vec3 c0(m[0]), c1(m[1]), c2(m[2]);
  scale = {glm::length(c0), glm::length(c1), glm::length(c2)};

  /* Mirrored basis: fold the flip into one scale axis so the remaining rotation
   * is proper (det > 0). Negative scale is unsupported for physics. */
  if (glm::determinant(glm::mat3(m)) < 0.0f)
    scale.x = -scale.x;

  /* Gram-Schmidt orthonormalize to strip scale/shear before quat extraction */
  c0 = scale.x != 0.0f ? c0 / scale.x : glm::vec3(1, 0, 0);
  c1 -= c0 * glm::dot(c0, c1);
  f32 l1 = glm::length(c1);
  c1 = l1 > 1e-8f ? c1 / l1 : glm::vec3(0, 1, 0);
  c2 = glm::cross(c0, c1);

  rot = glm::quat_cast(glm::mat3(c0, c1, c2));
}

bool GetWorldPose(ecs::World &world, ecs::Entity e, glm::vec3 &pos, glm::quat &rot) {
  glm::mat4 composed(1.0f);
  bool found = false;
  for (u32 depth = 0; depth < ecs::HierarchyCache::MAX_DEPTH; ++depth) {
    const auto *tr = world.TryGetConst<ecs::TransformComponent>(e);
    if (!tr) {
      if (const auto *wt = world.TryGetConst<ecs::WorldTransformComponent>(e)) {
        composed = wt->world * composed;
        found = true;
      }
      break;
    }
    glm::mat4 local = tr->local_matrix;
    if (!tr->use_local_matrix) {
      local = glm::mat4_cast(tr->rotation);
      local[0] *= tr->scale.x;
      local[1] *= tr->scale.y;
      local[2] *= tr->scale.z;
      local[3] = glm::vec4(tr->position, 1.0f);
    }
    composed = local * composed;
    found = true;
    auto *hi = world.TryGetConst<ecs::HierarchyComponent>(e);
    if (!hi || !hi->parent.IsValid() || !world.IsValid(hi->parent))
      break;
    if (depth + 1 == ecs::HierarchyCache::MAX_DEPTH)
      return false;
    e = hi->parent;
  }
  if (!found)
    return false;
  glm::vec3 scale;
  DecomposeTRS(composed, pos, rot, scale);
  return true;
}

void SetWorldPose(ecs::World &world, ecs::Entity e, const glm::vec3 &pos, const glm::quat &rot) {
  auto *tr = world.TryGet<ecs::TransformComponent>(e);
  if (!tr)
    return;

  glm::vec3 local_pos = pos;
  glm::quat local_rot = rot;

  if (const auto *hi = world.TryGetConst<ecs::HierarchyComponent>(e);
      hi && hi->parent.IsValid() && world.IsValid(hi->parent)) {
    if (const auto *p_wt = world.TryGetConst<ecs::WorldTransformComponent>(hi->parent)) {
      glm::vec3 p_pos, p_scale;
      glm::quat p_rot;
      DecomposeTRS(p_wt->world, p_pos, p_rot, p_scale);

      const glm::quat inv_rot = glm::inverse(p_rot);
      const glm::vec3 inv_scale = {
          p_scale.x != 0.0f ? 1.0f / p_scale.x : 0.0f,
          p_scale.y != 0.0f ? 1.0f / p_scale.y : 0.0f,
          p_scale.z != 0.0f ? 1.0f / p_scale.z : 0.0f,
      };
      local_pos = (inv_rot * (pos - p_pos)) * inv_scale;
      local_rot = inv_rot * rot;
    }
  }

  tr->position = local_pos;
  tr->rotation = local_rot;
  tr->use_local_matrix = false;
}

void RebuildHierarchyDepthLevels(ecs::World &world) {
  auto &h = world.Hierarchy();
  const u64 rebuilding_version = h.dirty_version;

  h.depth_entity_storage.clear();
  h.parent_storage.clear();
  h.depth_level_count = 0;
  h.depth_offsets[0] = 0;

  /* Level 0 = roots (no valid parent). */
  std::vector<u8> visited;
  const auto mark_visited = [&visited](ecs::Entity e) -> bool {
    if (e.index >= visited.size())
      visited.resize(static_cast<size_t>(e.index) + 1u, 0u);
    if (visited[e.index] != 0u)
      return false;
    visited[e.index] = 1u;
    return true;
  };

  u64 hierarchy_count = 0u;
  for (auto [e, hi] : world.View<const ecs::HierarchyComponent>()) {
    ++hierarchy_count;
    if (!hi.parent.IsValid() || !world.IsValid(hi.parent)) {
      if (mark_visited(e)) {
        h.depth_entity_storage.push_back(e);
        h.parent_storage.push_back(ecs::InvalidEntity);
      }
    }
  }
  h.depth_level_count = 1;
  h.depth_offsets[1] = static_cast<u32>(h.depth_entity_storage.size());

  /* An entity has one slot in a sound hierarchy, so revisiting an entity or
     running out of slots means the sibling or parent links are cyclic or shared. */
  const u64 max_slots = world.EntityCount();
  bool corrupt = false;
  bool truncated = false;
  while (h.depth_level_count < ecs::HierarchyCache::MAX_DEPTH) {
    const u32 d = h.depth_level_count - 1;
    const u32 start = h.depth_offsets[d];
    const u32 end = h.depth_offsets[d + 1];
    if (start == end)
      break;

    /* Append each parent's children as the next level; every node here already
       carries a HierarchyComponent (roots come from the level-0 pass, children
       from a parent's chain), so the flat arrays stay 1:1. */
    for (u32 i = start; i < end; ++i) {
      const ecs::Entity parent_e = h.depth_entity_storage[i];
      const auto *hi = world.TryGetConst<ecs::HierarchyComponent>(parent_e);
      if (!hi)
        continue;
      for (ecs::Entity child = hi->first_child; child.IsValid();) {
        const auto *chi = world.TryGetConst<ecs::HierarchyComponent>(child);
        ecs::Entity next = chi ? chi->next_sibling : ecs::InvalidEntity;
        if (world.IsValid(child)) {
          if (h.depth_entity_storage.size() >= max_slots || !mark_visited(child)) {
            corrupt = true;
            break;
          }
          h.depth_entity_storage.push_back(child);
          h.parent_storage.push_back(parent_e);
        }
        child = next;
      }
    }
    h.depth_offsets[++h.depth_level_count] = static_cast<u32>(h.depth_entity_storage.size());

    if (h.depth_level_count == ecs::HierarchyCache::MAX_DEPTH &&
        h.depth_offsets[h.depth_level_count] != h.depth_offsets[h.depth_level_count - 1])
      truncated = true;
  }
  if (!truncated && h.depth_entity_storage.size() < hierarchy_count)
    corrupt = true;
  if (corrupt)
    MOSAIC_LOG_EVERY_SEC(
        logcat::LogECS, ::mosaic::logging::Priority::Error, 10u,
        "Transform hierarchy has cyclic or shared sibling links; some entities keep "
        "stale world transforms");
  if (truncated)
    MOSAIC_LOG_EVERY_SEC(logcat::LogECS, ::mosaic::logging::Priority::Warning, 10u,
                         "Transform hierarchy deeper than {} levels; deeper descendants keep stale "
                         "world transforms",
                         ecs::HierarchyCache::MAX_DEPTH);

  h.rebuilt_version = rebuilding_version;
}

/* Composes every local matrix and keeps those that differ from the last update, so a plain write to
   TransformComponent is enough to move an entity. */
void UpdateLocalTransforms(ecs::World &world, u64 frame_index) {
  using Local = ecs::TransformComponent;
  using Computed = ecs::WorldTransformComponent;
  std::vector<u8> changed;
  world.View<const Local, const Computed>().ForEachTable(
      [&](std::span<const ecs::Entity> entities, std::span<const Local> local,
          std::span<const Computed> computed_ro) {
        /* Unmarked, so that rows that stay the same do not count as changed. */
        Computed *computed_ptr = world.TryGetUnmarked<Computed>(entities[0]);
        if (!computed_ptr)
          return;
        const std::span<Computed> computed(computed_ptr, computed_ro.size());
        changed.assign(local.size(), 0u);

        constexpr size_t rows_per_block = 64;
        constexpr size_t rows_per_job = 4 * rows_per_block;
        const auto process = [&](u32 job) {
          std::array<glm::mat4, rows_per_block> composed;
          const size_t first = static_cast<size_t>(job) * rows_per_job;
          const size_t last = std::min(first + rows_per_job, local.size());
          for (size_t block = first; block < last; block += rows_per_block) {
            const size_t count = std::min(rows_per_block, last - block);
            core::simd::ComposeTrs(
                {std::as_bytes(local.subspan(block, count)), sizeof(Local),
                 offsetof(Local, position), offsetof(Local, rotation), offsetof(Local, scale)},
                {std::as_writable_bytes(std::span(composed).first(count)), sizeof(glm::mat4), 0u});
            for (size_t i = 0; i < count; ++i) {
              const Local &source = local[block + i];
              Computed &target = computed[block + i];
              const glm::mat4 &matrix = source.use_local_matrix ? source.local_matrix : composed[i];
              /* Bitwise, so that a NaN does not differ from itself on every update. */
              if (target.last_update_frame != Computed::kNeverUpdated &&
                  std::memcmp(&target.local, &matrix, sizeof(matrix)) == 0)
                continue;
              target.local = matrix;
              target.last_update_frame = frame_index;
              if (!world.Has<ecs::HierarchyComponent>(entities[block + i]))
                target.world = matrix;
              changed[block + i] = 1u;
            }
          }
        };
        const auto jobs = static_cast<u32>(1 + (local.size() - 1) / rows_per_job);
        if (jobs == 1)
          process(0);
        else
          jobsystem::ParallelFor(0, jobs, 1, process);

        /* On the calling thread, because the ticks are not atomic. */
        for (size_t row = 0; row < changed.size(); ++row) {
          if (changed[row] == 0u)
            continue;
          world.MarkChanged<Local>(entities[row]);
          world.MarkChanged<Computed>(entities[row]);
        }
      });

  world.View<const Local, ecs::Without<Computed>>().ForEachTable(
      [&](std::span<const ecs::Entity> entities, std::span<const Local>) {
        MOSAIC_LOG_EVERY_SEC(logcat::LogECS, ::mosaic::logging::Priority::Warning, 10u,
                             "Entity {}v{} has TransformComponent but no WorldTransformComponent; "
                             "it will not render",
                             entities[0].index, entities[0].version);
      });
}

void PropagateWorldTransforms(ecs::World &world, u64 frame_index) {
  auto &h = world.Hierarchy();

  /* Level-by-level: a level's parents were finalized by the previous iteration,
     so each level runs in parallel with no cross-dependencies. The parent link
     comes from parent_storage (built during rebuild), not a per-node sparse-set
     lookup. */
  for (u32 d = 0; d < h.depth_level_count; ++d) {
    const u32 start = h.depth_offsets[d];
    const u32 end = h.depth_offsets[d + 1];
    if (start == end)
      continue;

    const auto propagate_node = [&](u32 i) {
      auto *wt = world.TryGetUnmarked<ecs::WorldTransformComponent>(h.depth_entity_storage[i]);
      if (!wt)
        return;

      const ecs::Entity parent = h.parent_storage[i];
      const ecs::WorldTransformComponent *p_wt =
          parent.IsValid() ? world.TryGetConst<ecs::WorldTransformComponent>(parent) : nullptr;

      if (p_wt) {
        /* kNeverUpdated is left only without a TransformComponent, after the parent changed. */
        if (wt->last_update_frame == frame_index || p_wt->last_update_frame == frame_index ||
            wt->last_update_frame == ecs::WorldTransformComponent::kNeverUpdated) {
          wt->world = p_wt->world * wt->local;
          wt->last_update_frame = frame_index;
        }
      } else if (wt->last_update_frame == frame_index) {
        wt->world = wt->local;
      } else if (parent.IsValid() &&
                 world.Has<ecs::TransformComponent>(h.depth_entity_storage[i]) &&
                 std::memcmp(&wt->world, &wt->local, sizeof(wt->world)) != 0) {
        /* The parent lost its transform, which leaves no mark on the child. */
        wt->world = wt->local;
        wt->last_update_frame = frame_index;
      }
    };

    if (end - start < 256u) {
      for (u32 i = start; i < end; ++i)
        propagate_node(i);
    } else {
      jobsystem::ParallelFor(start, end, 128, propagate_node);
    }

    /* Record change-detection ticks on the calling thread for propagated nodes
       so workers never race on non-atomic changed_ticks_ metadata. */
    for (u32 i = start; i < end; ++i) {
      const ecs::Entity entity = h.depth_entity_storage[i];
      const auto *wt = world.TryGetConst<ecs::WorldTransformComponent>(entity);
      if (wt && wt->last_update_frame == frame_index)
        world.MarkChanged<ecs::WorldTransformComponent>(entity);
    }
  }
}

void UpdateTransforms(ecs::World &world, u64 frame_index, bool capture_previous) {
  if (auto &h = world.Hierarchy(); h.dirty_version != h.rebuilt_version)
    RebuildHierarchyDepthLevels(world);

  if (capture_previous) {
    world.View<const ecs::WorldTransformComponent>().ForEachTable(
        [&world](std::span<const ecs::Entity> entities,
                 std::span<const ecs::WorldTransformComponent> wt_ro) {
          auto *wt_ptr = world.TryGetUnmarked<ecs::WorldTransformComponent>(entities[0]);
          if (!wt_ptr)
            return;
          std::span<ecs::WorldTransformComponent> wts(wt_ptr, wt_ro.size());
          const u32 count = static_cast<u32>(wts.size());
          if (count < 256u) {
            for (u32 i = 0u; i < count; ++i)
              wts[i].prev_world = wts[i].world;
          } else {
            jobsystem::ParallelFor(0u, count, 256u,
                                   [wts](u32 i) { wts[i].prev_world = wts[i].world; });
          }
        });
  }

  UpdateLocalTransforms(world, frame_index);
  PropagateWorldTransforms(world, frame_index);
}

ecs::SystemDescription TransformSystem::Describe() const {
  return ecs::SystemDescription{
      .name = "mosaic.world.transform",
      .phase = ecs::SystemPhase::Update,
      .reads = {ecs::ComponentIdFor<ecs::HierarchyComponent>()},
      .writes = {ecs::ComponentIdFor<ecs::TransformComponent>(),
                 ecs::ComponentIdFor<ecs::WorldTransformComponent>()},
      .read_resources = {},
      .write_resources = {ecs::ResourceIdFor<ecs::HierarchyCache>()},
      .before = {},
      .after = {},
  };
}

void TransformSystem::Execute(ecs::SystemContext &ctx) {
  auto &world = *ctx.world;
  UpdateTransforms(world, ctx.frame);
}

} /* namespace mosaic::world */
