#pragma once

#include <span>
#include <vector>

#include <glm/mat4x4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>

#include "modules/editor_core/entity_commands.hpp"

namespace mosaic::editor {

/// What ImGuizmo is given in place of the renderer's matrices: the same view and a right-handed
/// projection with the usual depth, 0 at the near and 1 at the far plane. ImGuizmo cannot tell what
/// is in front of the camera from a Reverse-Z projection.
struct GizmoMatrices {
  glm::mat4 view{1.0f};
  glm::mat4 projection{1.0f};
};

[[nodiscard]] GizmoMatrices MakeGizmoMatrices(const gfx_3d::RenderCameraDesc &camera) noexcept;

/// An entity that a gizmo drag moves, as the drag found it.
struct DragEntity {
  EditId id = EditId::None;
  LocalPose start{};
  glm::mat4 parent_world{1.0f}; ///< Identity for a root.
};

/// The entities of `selection` to move: those with a transform and no selected ancestor, since the
/// others follow their ancestor. World matrices must be up to date.
[[nodiscard]] std::vector<DragEntity> GatherDragEntities(ecs::World &world,
                                                         EntityDirectory &directory,
                                                         std::span<const EditId> selection);

/// The poses after a gizmo moved from `from` to `to`, its position being the pivot: every entity
/// moves along, turns around the pivot and scales about it, always from its start pose. The scale
/// is that of the gizmo's own axes. What the gizmo did not change stays exactly as it was.
[[nodiscard]] std::vector<PoseEdit> MoveSelection(std::span<const DragEntity> entities,
                                                  const glm::mat4 &from, const glm::mat4 &to);

} // namespace mosaic::editor
