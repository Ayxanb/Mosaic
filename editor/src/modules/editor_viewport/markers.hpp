#pragma once

#include <optional>
#include <span>
#include <vector>

#include <glm/vec2.hpp>
#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>

#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

/// The stand-in of an entity that draws no mesh: an icon or a ring of constant size at its
/// projected position.
struct Marker {
  EditId id = EditId::None;
  glm::vec2 pixel{0.0f};       ///< From the picture's top left.
  f32 distance = 0.0f;         ///< From the camera.
  f32 opacity = 1.0f;          ///< Lower behind something and close to the camera.
  const char *glyph = nullptr; ///< Of the icon font; null for a ring.
};

/// The mesh that shows for the entity, or null.
[[nodiscard]] const gfx_3d::GpuMesh *MeshOf(const ecs::World &world, ecs::Entity entity,
                                            const gfx_3d::GpuScene &scene);

inline constexpr size_t kMaxMarkers = 500;

/// The markers within the picture, the farthest first; of more than kMaxMarkers the nearest. An
/// entity is behind something when a bounding box of `scene` is between it and the camera.
[[nodiscard]] std::vector<Marker> CollectMarkers(ecs::World &world, EntityDirectory &directory,
                                                 const gfx_3d::GpuScene &scene,
                                                 const gfx_3d::RenderCameraDesc &camera,
                                                 const glm::vec2 &size);

/// The marker drawn on top, the one nearest to the camera, among those within `radius` pixels.
[[nodiscard]] std::optional<EditId> PickMarker(std::span<const Marker> markers,
                                               const glm::vec2 &pixel, f32 radius) noexcept;

void DrawMarkers(ImDrawList &draw_list, std::span<const Marker> markers, ImVec2 origin,
                 const SelectionService &selection, const ThemeTokens &theme, f32 scale);

/// Thin lines showing what the lights and cameras among `entities` cover.
void DrawShapes(ImDrawList &draw_list, ecs::World &world, std::span<const ecs::Entity> entities,
                const gfx_3d::RenderCameraDesc &camera, ImVec2 origin, const glm::vec2 &size,
                ImU32 color, f32 thickness);

} // namespace mosaic::editor
