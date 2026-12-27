#include "modules/editor_viewport/gizmo_math.hpp"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/matrix.hpp>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/transforms.hpp>

namespace mosaic::editor {

namespace {

// Below this a change is rounding noise, which would otherwise disturb every value of a drag.
constexpr f32 kUnchanged = 1e-5f;

struct Parts {
  glm::vec3 position;
  glm::quat rotation;
  glm::vec3 scale;
};

[[nodiscard]] Parts Split(const glm::mat4 &matrix) noexcept {
  Parts parts;
  world::DecomposeTRS(matrix, parts.position, parts.rotation, parts.scale);
  return parts;
}

[[nodiscard]] ecs::Entity ParentOf(ecs::World &world, ecs::Entity entity) {
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  return links != nullptr && world.IsValid(links->parent) ? links->parent : ecs::InvalidEntity;
}

} // namespace

GizmoMatrices MakeGizmoMatrices(const gfx_3d::RenderCameraDesc &camera) noexcept {
  const f32 aspect = camera.proj[1][1] / camera.proj[0][0];
  return {camera.view, glm::perspectiveRH_ZO(camera.fovy_rad, aspect, camera.near_z, camera.far_z)};
}

std::vector<DragEntity> GatherDragEntities(ecs::World &world, EntityDirectory &directory,
                                           std::span<const EditId> selection) {
  std::vector<DragEntity> gathered;
  for (const EditId id : selection) {
    const ecs::Entity entity = directory.Resolve(id);
    const auto *transform =
        world.IsValid(entity) ? world.TryGetConst<ecs::TransformComponent>(entity) : nullptr;
    if (transform == nullptr) {
      continue;
    }
    bool follows = false;
    glm::mat4 parent_world(1.0f);
    bool placed = false;
    for (ecs::Entity above = ParentOf(world, entity); above.IsValid() && !follows;
         above = ParentOf(world, above)) {
      follows = world.Has<ecs::TransformComponent>(above) &&
                std::ranges::find(selection, directory.IdOf(above)) != selection.end();
      const auto *matrices = world.TryGetConst<ecs::WorldTransformComponent>(above);
      if (!placed && matrices != nullptr) {
        parent_world = matrices->world;
        placed = true;
      }
    }
    if (!follows) {
      gathered.push_back(
          {id, {transform->position, transform->rotation, transform->scale}, parent_world});
    }
  }
  return gathered;
}

std::vector<PoseEdit> MoveSelection(std::span<const DragEntity> entities, const glm::mat4 &from,
                                    const glm::mat4 &to) {
  const Parts before = Split(from);
  const Parts after = Split(to);
  const glm::vec3 shift = after.position - before.position;
  glm::quat turn = glm::normalize(after.rotation * glm::inverse(before.rotation));
  const bool turns = std::abs(turn.w) < 1.0f - 1e-7f;
  if (!turns) {
    turn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  }
  glm::vec3 factor = after.scale / before.scale;
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(factor[axis] - 1.0f) < kUnchanged) {
      factor[axis] = 1.0f;
    }
  }
  const bool scales = factor != glm::vec3(1.0f);

  std::vector<PoseEdit> edits;
  edits.reserve(entities.size());
  for (const DragEntity &entity : entities) {
    PoseEdit edit{entity.id, entity.start, entity.start};
    const glm::vec3 world_position(entity.parent_world * glm::vec4(entity.start.position, 1.0f));
    glm::vec3 offset = world_position - before.position;
    if (scales) {
      offset = before.rotation * (factor * (glm::inverse(before.rotation) * offset));
    }
    const glm::vec3 moved = before.position + turn * offset + shift;
    if (glm::distance(moved, world_position) > kUnchanged) {
      edit.after.position = glm::vec3(glm::inverse(entity.parent_world) * glm::vec4(moved, 1.0f));
    }
    if (turns) {
      const glm::quat parent = Split(entity.parent_world).rotation;
      edit.after.rotation =
          glm::normalize(glm::inverse(parent) * turn * parent * entity.start.rotation);
    }
    edit.after.scale *= factor;
    edits.push_back(edit);
  }
  return edits;
}

} // namespace mosaic::editor
