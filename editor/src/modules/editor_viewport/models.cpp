#include "modules/editor_viewport/models.hpp"

#include <array>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <span>
#include <utility>

#include <glm/geometric.hpp>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>
#include <mosaic/physics/components.hpp>

#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/undo_stack.hpp"

namespace mosaic::editor {

namespace {

// Farther than this, a ray that barely meets the ground would put the entity out of sight.
constexpr f32 kGroundReach = 500.0f;
// The scene file holds the triangles as text.
constexpr size_t kMostColliderTriangles = 20000u;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] std::string Stem(std::string_view path) {
  const std::string_view name = path.substr(path.rfind('/') + 1u);
  return std::string(name.substr(0u, name.rfind('.')));
}

[[nodiscard]] Result<NewEntity> MeshEntity(const serialize::TypeRegistry &types, std::string name,
                                           std::string_view path, u32 submesh) {
  MOSAIC_TRY_ASSIGN(
      JsonValue data,
      ComponentJson(types, "mesh", ecs::MeshAssetComponent{.mesh = path, .submesh = submesh}));
  return NewEntity{.name = std::move(name), .components = {{"mesh", std::move(data)}}};
}

[[nodiscard]] Result<std::vector<std::string>> ReadParts(const Assets &content,
                                                         std::string_view path) {
  MOSAIC_TRY_ASSIGN(const assets::LoadedMesh mesh, assets::LoadMesh(content, path));
  std::vector<std::string> names;
  for (const assets::SubMesh &part : mesh.submeshes) {
    names.push_back(part.name.empty() ? std::format("{} {}", Stem(path), names.size()) : part.name);
  }
  if (names.empty()) {
    names.push_back(Stem(path));
  }
  return names;
}

} // namespace

glm::vec3 DropPoint(const EditorCamera &camera, glm::vec2 uv, f32 aspect,
                    std::optional<glm::vec3> hit) noexcept {
  if (hit) {
    return *hit;
  }
  const f32 half = std::tan(0.5f * EditorCamera::kFovY);
  const glm::vec3 up = glm::cross(camera.Right(), camera.Forward());
  const glm::vec3 ray =
      glm::normalize(camera.Forward() + camera.Right() * ((2.0f * uv.x - 1.0f) * half * aspect) +
                     up * ((1.0f - 2.0f * uv.y) * half));
  const f32 distance = -camera.Position().y / ray.y;
  // Also false for a level ray, whose distance is infinite or not a number.
  if (distance > 0.0f && distance < kGroundReach) {
    glm::vec3 point = camera.Position() + ray * distance;
    point.y = 0.0f;
    return point;
  }
  return camera.FocusPoint();
}

Result<std::unique_ptr<EditCommand>> MakeModel(EditContext ctx, std::string_view path,
                                               const std::vector<std::string> &parts,
                                               const glm::vec3 &position) {
  const std::string name = Stem(path);
  if (parts.size() < 2u) {
    MOSAIC_TRY_ASSIGN(NewEntity entity, MeshEntity(ctx.registry, name, path, 0u));
    entity.pose.position = position;
    return MakeCreateEntity(ctx, std::move(entity));
  }
  std::vector<NewEntity> children;
  for (u32 i = 0u; i < parts.size(); ++i) {
    MOSAIC_TRY_ASSIGN(NewEntity child, MeshEntity(ctx.registry, parts[i], path, i));
    children.push_back(std::move(child));
  }
  return MakeCreateTree(ctx, {.name = name, .pose = {.position = position}}, std::move(children));
}

VoidResult AssignMaterial(EditContext ctx, UndoStack &undo, EditId id, std::string_view material) {
  const serialize::ComponentTypeDesc *type = ctx.registry.Find("mesh");
  const ecs::Entity entity = ctx.directory.Resolve(id);
  ecs::World &world = ctx.document.World();
  if (type == nullptr || !world.IsValid(entity) || !type->has(world, entity)) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The entity has no Mesh component"});
  }
  MOSAIC_TRY_ASSIGN(const JsonValue before, type->write_json(world, entity));
  ecs::MeshAssetComponent changed = world.GetConst<ecs::MeshAssetComponent>(entity);
  changed.material = material;
  MOSAIC_TRY_ASSIGN(JsonValue after, ComponentJson(ctx.registry, "mesh", changed));
  std::vector<ComponentEdit> edits;
  edits.push_back({.id = id, .before = before, .after = std::move(after)});
  undo.Seal();
  MOSAIC_TRY(undo.Execute(MakeSetComponentJson(ctx, "mesh", "material", std::move(edits))));
  undo.Seal();
  return {};
}

Result<ColliderGeometry> ReadCollider(const Assets &content, const ecs::MeshAssetComponent &mesh) {
  const std::string &path = mesh.mesh.path;
  assets::LoadedMesh loaded;
  if (path == "shape:box") {
    loaded = assets::MakeBoxMesh();
  } else if (path == "shape:sphere") {
    loaded = assets::MakeSphereMesh();
  } else if (path == "shape:cylinder") {
    loaded = assets::MakeCylinderMesh();
  } else if (path == "shape:plane") {
    loaded = assets::MakePlaneMesh(1.0f, 1.0f);
  } else {
    MOSAIC_TRY_ASSIGN(loaded, assets::LoadMesh(content, path));
  }
  std::span<const u32> indices(loaded.indices);
  if (!loaded.submeshes.empty()) {
    if (mesh.submesh >= loaded.submeshes.size()) {
      return std::unexpected(Invalid("The mesh has no such submesh"));
    }
    const assets::SubMesh &part = loaded.submeshes[mesh.submesh];
    if (part.first_index > indices.size() || part.index_count > indices.size() - part.first_index) {
      return std::unexpected(Invalid("The submesh is outside of the mesh"));
    }
    indices = indices.subspan(part.first_index, part.index_count);
  }
  if (indices.size() / 3u > kMostColliderTriangles) {
    return std::unexpected(
        Invalid(std::format("The mesh has {} triangles, and a collider may have {}. Use a simpler "
                            "mesh for it",
                            indices.size() / 3u, kMostColliderTriangles)));
  }
  ColliderGeometry geometry;
  std::map<std::array<f32, 3>, u32> known;
  for (const u32 index : indices) {
    if (index >= loaded.vertices.size()) {
      return std::unexpected(Invalid("The mesh has an index without a vertex"));
    }
    const assets::MeshVertex &vertex = loaded.vertices[index];
    if (!std::isfinite(vertex.px) || !std::isfinite(vertex.py) || !std::isfinite(vertex.pz)) {
      return std::unexpected(Invalid("The mesh has a corner without a position"));
    }
    const auto [entry, added] = known.try_emplace({vertex.px, vertex.py, vertex.pz},
                                                  static_cast<u32>(geometry.vertices.size()));
    if (added) {
      geometry.vertices.emplace_back(vertex.px, vertex.py, vertex.pz);
    }
    geometry.indices.push_back(entry->second);
  }
  if (geometry.vertices.size() < 3u) {
    return std::unexpected(Invalid("The mesh has no triangles"));
  }
  return geometry;
}

Result<std::unique_ptr<EditCommand>> MakeMeshCollider(EditContext ctx, EditId id,
                                                      ColliderGeometry geometry, bool convex) {
  const ecs::Entity entity = ctx.directory.Resolve(id);
  ecs::World &world = ctx.document.World();
  if (!world.IsValid(entity)) {
    return std::unexpected(Invalid("The entity does not exist"));
  }
  const auto *body = world.TryGetConst<ecs::RigidbodyComponent>(entity);
  if (!convex && body != nullptr && body->motion_type != ecs::MotionType::Static) {
    return std::unexpected(
        Invalid("A body that moves cannot collide by its triangles. Use a convex collider"));
  }
  std::vector<std::unique_ptr<EditCommand>> steps;
  const auto set = [&]<typename T>(const char *name, const T &value) -> VoidResult {
    const serialize::ComponentTypeDesc *type = ctx.registry.Find(name);
    if (type == nullptr || !type->write_json) {
      return std::unexpected(Invalid("The physics components are not available"));
    }
    std::vector<ComponentEdit> edits;
    MOSAIC_TRY_ASSIGN(JsonValue after, ComponentJson(ctx.registry, name, value));
    if (type->has(world, entity)) {
      MOSAIC_TRY_ASSIGN(JsonValue before, type->write_json(world, entity));
      edits.push_back({.id = id, .before = std::move(before), .after = std::move(after)});
    } else {
      steps.push_back(MakeAddComponent(ctx, id, name));
      MOSAIC_TRY_ASSIGN(JsonValue before, ComponentJson(ctx.registry, name, T{}));
      edits.push_back({.id = id, .before = std::move(before), .after = std::move(after)});
    }
    steps.push_back(MakeSetComponentJson(ctx, name, {}, std::move(edits)));
    return {};
  };
  const auto *old = world.TryGetConst<ecs::ColliderComponent>(entity);
  ecs::ColliderComponent collider = old != nullptr ? *old : ecs::ColliderComponent{};
  collider.shape = convex ? ecs::ColliderShape::ConvexHull : ecs::ColliderShape::Mesh;
  // What placed the shape before does not fit this one, which lies where the mesh is.
  collider.offset = glm::vec3(0.0f);
  collider.rotation_euler = glm::vec3(0.0f);
  MOSAIC_TRY(set("collider", collider));
  MOSAIC_TRY(
      set("mesh_collider", ecs::MeshColliderComponent{.vertices = std::move(geometry.vertices),
                                                      .indices = std::move(geometry.indices),
                                                      .convex = convex}));
  if (body == nullptr) {
    // Without one the engine ignores the collider, and the default one moves.
    MOSAIC_TRY(set("rigidbody", ecs::RigidbodyComponent{.motion_type = ecs::MotionType::Static}));
  }
  return MakeGroup(convex ? "Add Convex Collider" : "Add Mesh Collider", std::move(steps));
}

struct ModelReads::Shared {
  std::mutex mutex{};
  std::vector<ModelRead> done{};
  jobsystem::Counter jobs{};
};

ModelReads::ModelReads() : shared_(std::make_unique<Shared>()) {}

ModelReads::~ModelReads() { Cancel(); }

void ModelReads::Start(const Assets &content, std::string path, const glm::vec3 &position,
                       u64 world_revision) {
  Shared *shared = shared_.get();
  shared_->jobs.Submit(
      [shared, &content, path = std::move(path), position,
       world_revision](const jobsystem::JobArgs &) {
        ModelRead read{path, position, world_revision, ReadParts(content, path)};
        const std::scoped_lock lock(shared->mutex);
        shared->done.push_back(std::move(read));
      },
      jobsystem::Priority::Background);
}

std::vector<ModelRead> ModelReads::Take() {
  const std::scoped_lock lock(shared_->mutex);
  return std::exchange(shared_->done, {});
}

void ModelReads::Cancel() {
  shared_->jobs.Wait();
  (void)Take();
}

} // namespace mosaic::editor
