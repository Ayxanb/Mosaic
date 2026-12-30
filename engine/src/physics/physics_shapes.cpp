#include <mosaic/assets/mesh_component.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/physics_system.hpp>

#include "physics_internal.hpp"

/* clang-format off */
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
/* clang-format on */

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <vector>

#include "physics_log.hpp"

/* Shape cooking (collider -> Jolt shape), split out of physics_system.cpp. */

namespace mosaic::physics::detail {

namespace {

/* Bake a mesh shape (ConvexHull or Triangle Mesh) with optional per-scene
   shape caching when a MeshComponent identity is present. Returns an empty
   ShapeRefC when CPU mesh data is missing or invalid so the body stays pending
   instead of silently spawning a bogus fallback box. */
JPH::ShapeRefC CookMeshShape(State &state, ecs::World &world, ecs::Entity e,
                             ecs::ColliderShape kind, const glm::vec3 &scl) {
  const auto *mc = world.TryGet<ecs::MeshComponent>(e);
  const bool has_cache_key =
      mc != nullptr && !mc->source_path.empty() && mc->source_mesh_index != U32_MAX;
  u64 key = 0u;
  if (has_cache_key) {
    /* Build cache key: path, mesh index, shape kind, quantized scale */
    key = base::Fnv1a64(mc->source_path);
    key ^= (static_cast<u64>(mc->source_mesh_index) << 8) ^ static_cast<u64>(kind);

    const auto q = [](f32 s) { return static_cast<u64>(static_cast<i64>(s * 1024.0f)); };
    key = base::HashCombine64(key, q(scl.x));
    key = base::HashCombine64(key, q(scl.y));
    key = base::HashCombine64(key, q(scl.z));

    if (auto it = state.shape_cache.find(key); it != state.shape_cache.end()) {
      state.pending_mesh_errors.erase(PackEntity(e));
      return it->second;
    }
  }

  const u64 entity_key = PackEntity(e);
  const char *kind_name = kind == ecs::ColliderShape::Mesh ? "Mesh" : "ConvexHull";
  const auto *cpu_mesh = world.TryGet<ecs::MeshColliderComponent>(e);
  if (!cpu_mesh || cpu_mesh->vertices.empty()) {
    if (state.pending_mesh_errors.insert(entity_key).second) {
      MOSAIC_LOG_WARN(logcat::LogPhysics,
                      "Entity {}v{}: {} collider has no MeshColliderComponent data; body creation "
                      "deferred until mesh data is attached",
                      e.index, e.version, kind_name);
    }
    return {};
  }

  JPH::ShapeRefC shape;
  if (kind == ecs::ColliderShape::ConvexHull) {
    JPH::Array<JPH::Vec3> points;
    points.reserve(cpu_mesh->vertices.size());
    for (const glm::vec3 &v : cpu_mesh->vertices)
      points.push_back(ToJph(v * scl));
    auto result = JPH::ConvexHullShapeSettings(points).Create();
    if (result.IsValid())
      shape = result.Get();
  } else { /* Mesh (triangle) */
    if (!cpu_mesh->indices.empty() && cpu_mesh->indices.size() % 3 == 0 &&
        std::ranges::all_of(cpu_mesh->indices,
                            [&](u32 idx) { return idx < cpu_mesh->vertices.size(); })) {
      JPH::VertexList vl;
      vl.reserve(cpu_mesh->vertices.size());
      for (const glm::vec3 &v : cpu_mesh->vertices) {
        const glm::vec3 p = v * scl;
        vl.push_back(JPH::Float3(p.x, p.y, p.z));
      }
      JPH::IndexedTriangleList tl;
      tl.reserve(cpu_mesh->indices.size() / 3);
      for (u64 i = 0; i + 2 < cpu_mesh->indices.size(); i += 3)
        tl.push_back(JPH::IndexedTriangle(cpu_mesh->indices[i], cpu_mesh->indices[i + 1],
                                          cpu_mesh->indices[i + 2]));
      auto result = JPH::MeshShapeSettings(vl, tl).Create();
      if (result.IsValid())
        shape = result.Get();
    }
  }

  if (!shape) {
    if (state.pending_mesh_errors.insert(entity_key).second) {
      MOSAIC_LOG_WARN(logcat::LogPhysics,
                      "Entity {}v{}: cooking {} collider failed (invalid or degenerate geometry); "
                      "entity has no physics body",
                      e.index, e.version, kind_name);
    }
    return {};
  }

  state.pending_mesh_errors.erase(entity_key);
  if (has_cache_key)
    state.shape_cache.emplace(key, shape);
  return shape;
}

} /* anonymous namespace */

JPH::ShapeRefC CookColliderGeometry(const ecs::MeshColliderComponent &geometry,
                                    const glm::vec3 &scl) {
  const auto *mc = &geometry;

  /* Prefer box compound (ideal for block/voxel data) */
  if (!mc->box_centers.empty() && mc->box_centers.size() == mc->box_half_extents.size()) {
    JPH::StaticCompoundShapeSettings cs;
    u32 added = 0;
    for (u64 i = 0; i < mc->box_centers.size(); ++i) {
      const glm::vec3 he = glm::max(mc->box_half_extents[i] * scl, glm::vec3(0.001f));
      auto box = JPH::BoxShapeSettings(ToJph(he)).Create();
      if (!box.IsValid())
        continue;
      cs.AddShape(ToJph(mc->box_centers[i] * scl), JPH::Quat::sIdentity(), box.Get());
      ++added;
    }
    if (added > 0) {
      auto result = cs.Create();
      if (result.IsValid())
        return result.Get();
    }
  }

  /* Fall back to convex hull / triangle mesh from vertex list */
  if (!mc->vertices.empty()) {
    if (mc->convex) {
      JPH::Array<JPH::Vec3> points;
      points.reserve(mc->vertices.size());
      for (const glm::vec3 &v : mc->vertices)
        points.push_back(ToJph(v * scl));
      auto result = JPH::ConvexHullShapeSettings(points).Create();
      if (result.IsValid())
        return result.Get();
    } else if (!mc->indices.empty() && mc->indices.size() % 3 == 0 &&
               std::ranges::all_of(mc->indices, [&](u32 i) { return i < mc->vertices.size(); })) {
      JPH::VertexList vl;
      vl.reserve(mc->vertices.size());
      for (const glm::vec3 &v : mc->vertices) {
        const glm::vec3 p = v * scl;
        vl.push_back(JPH::Float3(p.x, p.y, p.z));
      }
      JPH::IndexedTriangleList tl;
      tl.reserve(mc->indices.size() / 3);
      for (u64 i = 0; i + 2 < mc->indices.size(); i += 3)
        tl.push_back(JPH::IndexedTriangle(mc->indices[i], mc->indices[i + 1], mc->indices[i + 2]));
      auto result = JPH::MeshShapeSettings(vl, tl).Create();
      if (result.IsValid())
        return result.Get();
    }
  }

  return {};
}

/* Wrap a shape with a local offset / rotation. Identity transforms return the
 * inner shape directly. */
JPH::ShapeRefC PlaceShape(JPH::ShapeRefC inner, const glm::vec3 &offset,
                          const glm::vec3 &rotation_euler) {
  if (!inner)
    return inner;
  if (offset == glm::vec3(0.0f) && rotation_euler == glm::vec3(0.0f))
    return inner;

  const glm::quat q(rotation_euler);
  auto result =
      JPH::RotatedTranslatedShapeSettings(ToJph(offset), JPH::Quat(q.x, q.y, q.z, q.w), inner)
          .Create();
  return result.IsValid() ? result.Get() : inner;
}

/* Create Jolt shape from a ColliderComponent. */
JPH::ShapeRefC MakeShape(State &state, ecs::World &world, ecs::Entity e,
                         const ecs::ColliderComponent &col) {
  using namespace JPH;

  glm::vec3 scl(1.0f);
  if (const auto *tr = world.TryGet<ecs::TransformComponent>(e))
    scl = tr->scale;

  const glm::vec3 abs_scl = glm::max(glm::abs(scl), glm::vec3(1e-4f));
  const f32 max_xyz = std::max({abs_scl.x, abs_scl.y, abs_scl.z});
  const f32 max_xz = std::max(abs_scl.x, abs_scl.z);

  ShapeRefC inner;
  switch (col.shape) {
  case ecs::ColliderShape::Sphere: {
    const f32 r = std::max(col.radius * max_xyz, 1e-4f);
    const auto res = SphereShapeSettings(r).Create();
    inner = res.IsValid() ? res.Get() : ShapeRefC{};
    break;
  }
  case ecs::ColliderShape::Capsule: {
    const f32 hh = std::max(col.half_height * abs_scl.y, 1e-4f);
    const f32 r = std::max(col.radius * max_xz, 1e-4f);
    const auto res = CapsuleShapeSettings(hh, r).Create();
    inner = res.IsValid() ? res.Get() : ShapeRefC{};
    break;
  }
  case ecs::ColliderShape::Cylinder: {
    const f32 hh = std::max(col.half_height * abs_scl.y, 1e-4f);
    const f32 r = std::max(col.radius * max_xz, 1e-4f);
    const f32 cr = std::min(JPH::cDefaultConvexRadius, 0.5f * std::min(hh, r));
    const auto res = CylinderShapeSettings(hh, r, cr).Create();
    inner = res.IsValid() ? res.Get() : ShapeRefC{};
    break;
  }
  case ecs::ColliderShape::ConvexHull:
  case ecs::ColliderShape::Mesh:
    inner = CookMeshShape(state, world, e, col.shape, scl);
    break;
  case ecs::ColliderShape::InMemory:
    if (const auto *mesh = world.TryGet<ecs::MeshColliderComponent>(e))
      inner = CookColliderGeometry(*mesh, scl);
    if (!inner) {
      MOSAIC_LOG_WARN(logcat::LogPhysics,
                      "Entity {}v{}: in-memory collider has no usable geometry; using a 1 m box",
                      e.index, e.version);
      inner = BoxShapeSettings(Vec3::sReplicate(0.5f)).Create().Get();
    }
    break;
  default: {
    const glm::vec3 he = glm::max(col.half_extents * abs_scl, glm::vec3(1e-4f));
    const f32 cr = std::min(JPH::cDefaultConvexRadius, 0.5f * std::min({he.x, he.y, he.z}));
    const auto res = BoxShapeSettings(Vec3(he.x, he.y, he.z), cr).Create();
    inner = res.IsValid() ? res.Get() : ShapeRefC{};
    break;
  }
  }
  if (!inner) {
    if (col.shape == ecs::ColliderShape::Mesh || col.shape == ecs::ColliderShape::ConvexHull)
      return {};
    MOSAIC_LOG_WARN(logcat::LogPhysics,
                    "Entity {}v{}: collider shape creation failed; using a 1 m box", e.index,
                    e.version);
    inner = BoxShapeSettings(Vec3::sReplicate(0.5f)).Create().Get();
  }

  /* Local placement offset is in entity-local units -> scale with the visual
   * mesh */
  return PlaceShape(inner, col.offset * scl, col.rotation_euler);
}

} /* namespace mosaic::physics::detail */
