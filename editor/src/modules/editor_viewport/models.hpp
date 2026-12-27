#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_viewport/editor_camera.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::ecs {
struct MeshAssetComponent;
} // namespace mosaic::ecs

namespace mosaic::editor {

/// The JSON form of a component with the given value, as NewEntity takes it. `name` is registered.
template <typename T>
[[nodiscard]] Result<JsonValue> ComponentJson(const serialize::TypeRegistry &types,
                                              const char *name, const T &value) {
  ecs::World scratch;
  const ecs::Entity entity = scratch.Create();
  scratch.Add<T>(entity, value);
  return types.Find(name)->write_json(scratch, entity);
}

/// Where a file dropped at `uv` of a view goes: on the mesh hit there, else on the ground plane
/// y = 0 under the pointer, else at the camera's focus point.
[[nodiscard]] glm::vec3 DropPoint(const EditorCamera &camera, glm::vec2 uv, f32 aspect,
                                  std::optional<glm::vec3> hit) noexcept;

/// The step that adds a mesh file, named after it: one entity, or for several submeshes a parent
/// with a child each, named as in `parts`. The component "mesh" must be registered.
[[nodiscard]] Result<std::unique_ptr<EditCommand>> MakeModel(EditContext ctx, std::string_view path,
                                                             const std::vector<std::string> &parts,
                                                             const glm::vec3 &position);

/// Sets the material of an entity's "mesh" component, as one step.
[[nodiscard]] VoidResult AssignMaterial(EditContext ctx, UndoStack &undo, EditId id,
                                        std::string_view material);

/// Triangles to collide with, in the space of the entity.
struct ColliderGeometry {
  std::vector<glm::vec3> vertices{};
  std::vector<u32> indices{};
};
/// The shape that a mesh component shows, a unit shape or one submesh of a file, with equal corners
/// joined. Reads the file.
[[nodiscard]] Result<ColliderGeometry> ReadCollider(const Assets &content,
                                                    const ecs::MeshAssetComponent &mesh);
/// The step that lets an entity collide as `geometry`, in place of the shape it had: as its convex
/// hull, which may move, or by its triangles, which must not. Components that are missing are
/// added, the body as one that stands still.
[[nodiscard]] Result<std::unique_ptr<EditCommand>>
MakeMeshCollider(EditContext ctx, EditId id, ColliderGeometry geometry, bool convex);

/// A dropped mesh file that has been read.
struct ModelRead {
  std::string path{};
  glm::vec3 position{0.0f};
  u64 world_revision = 0u;                  ///< As given to Start.
  Result<std::vector<std::string>> parts{}; ///< A name for each submesh, at least one.
};

/// Reads mesh files on background jobs to learn their submeshes. Main thread only.
class ModelReads {
public:
  ModelReads();
  ModelReads(const ModelReads &) = delete;
  ModelReads &operator=(const ModelReads &) = delete;
  ~ModelReads();

  /// `content` is read from a worker until the read is taken or cancelled.
  void Start(const Assets &content, std::string path, const glm::vec3 &position,
             u64 world_revision);
  /// Those finished since the last call.
  [[nodiscard]] std::vector<ModelRead> Take();
  /// Waits for the reads under way and drops them all.
  void Cancel();

private:
  struct Shared; // what the jobs write
  std::unique_ptr<Shared> shared_;
};

} // namespace mosaic::editor
