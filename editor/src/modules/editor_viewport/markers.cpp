#include "modules/editor_viewport/markers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include <IconsLucide.h>
#include <imgui_internal.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/gfx_3d/components.hpp>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_viewport/editor_camera.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kChipRadius = 12.0f; // pixels at a UI scale of 1
constexpr f32 kRingRadius = 5.0f;
constexpr f32 kHiddenOpacity = 0.35f;
constexpr int kCircleSegments = 48;
// The drawn length of a camera frustum and of the arrows of a directional light, in world units.
constexpr f32 kFrustumDepth = 2.0f;
constexpr f32 kArrowLength = 2.0f;

[[nodiscard]] const char *Glyph(const ecs::World &world, ecs::Entity entity) {
  if (const auto *light = world.TryGetConst<ecs::LightComponent>(entity)) {
    switch (light->type) {
    case rhi::LightType::DIRECTIONAL:
      return ICON_LC_SUN;
    case rhi::LightType::SPOT:
      return ICON_LC_SPOTLIGHT;
    default:
      return ICON_LC_LIGHTBULB;
    }
  }
  return world.Has<ecs::CameraComponent>(entity) ? ICON_LC_VIDEO : nullptr;
}

/// The bounding box of something drawn, and a sphere around it.
struct Occluder {
  glm::mat4 to_box;
  glm::vec3 lo;
  glm::vec3 hi;
  glm::vec3 center; ///< From the camera.
  f32 radius;
  f32 center_squared; ///< The squared length of `center`.
};

[[nodiscard]] std::vector<Occluder> CollectOccluders(const gfx_3d::GpuScene &scene,
                                                     const glm::vec3 &eye) {
  std::vector<Occluder> occluders;
  occluders.reserve(scene.Queue().size());
  for (const gfx_3d::RenderObject &object : scene.Queue()) {
    const gfx_3d::GpuMesh *mesh = scene.GetMesh(object.mesh);
    if (mesh == nullptr) {
      continue;
    }
    const glm::vec3 half = (mesh->aabb_max - mesh->aabb_min) * 0.5f;
    const glm::vec3 center = glm::vec3(object.model * glm::vec4(mesh->aabb_min + half, 1.0f)) - eye;
    const f32 radius = glm::length(glm::abs(glm::vec3(object.model[0])) * half.x +
                                   glm::abs(glm::vec3(object.model[1])) * half.y +
                                   glm::abs(glm::vec3(object.model[2])) * half.z);
    occluders.push_back({glm::inverse(object.model), mesh->aabb_min, mesh->aabb_max, center, radius,
                         glm::dot(center, center)});
  }
  return occluders;
}

[[nodiscard]] bool IsHidden(std::span<const Occluder> occluders, const glm::vec3 &eye,
                            const glm::vec3 &point) {
  const f32 distance = glm::distance(eye, point);
  const glm::vec3 direction = (point - eye) / distance;
  for (const Occluder &box : occluders) {
    // Nearly all are ruled out by how far the ray passes from the sphere's center.
    const f32 along =
        box.center.x * direction.x + box.center.y * direction.y + box.center.z * direction.z;
    if (along - box.radius > distance ||
        box.center_squared - along * along > box.radius * box.radius) {
      continue;
    }
    const std::optional<f32> hit = RayBoxDistance(eye, direction, box.to_box, box.lo, box.hi);
    // A box around the camera, such as a room, hides nothing.
    if (hit && *hit > 0.0f && *hit < distance - 0.01f) {
      return true;
    }
  }
  return false;
}

/// Draws world-space lines into one picture.
struct Lines {
  ImDrawList &draw_list;
  const gfx_3d::RenderCameraDesc &camera;
  ImVec2 origin;
  glm::vec2 size;
  ImU32 color;
  f32 thickness;

  void Segment(const glm::vec3 &from, const glm::vec3 &to) const {
    if (const auto ends = ProjectSegment(camera, size, from, to)) {
      const auto &[a, b] = *ends;
      draw_list.AddLine({origin.x + a.x, origin.y + a.y}, {origin.x + b.x, origin.y + b.y}, color,
                        thickness);
    }
  }

  void Circle(const glm::vec3 &center, const glm::vec3 &x, const glm::vec3 &y, f32 radius) const {
    glm::vec3 previous = center + x * radius;
    for (int i = 1; i <= kCircleSegments; ++i) {
      const f32 angle = glm::radians(360.0f * static_cast<f32>(i) / kCircleSegments);
      const glm::vec3 next = center + (x * std::cos(angle) + y * std::sin(angle)) * radius;
      Segment(previous, next);
      previous = next;
    }
  }
};

void DrawLight(const Lines &lines, const ecs::LightComponent &light, const glm::vec3 &position,
               const glm::vec3 &x, const glm::vec3 &y, const glm::vec3 &forward) {
  if (light.type == rhi::LightType::DIRECTIONAL) {
    lines.Circle(position, x, y, 0.35f);
    for (int i = 0; i < 4; ++i) {
      const f32 angle = glm::radians(90.0f * static_cast<f32>(i));
      const glm::vec3 side = x * std::cos(angle) + y * std::sin(angle);
      const glm::vec3 from = position + side * 0.35f;
      const glm::vec3 to = from + forward * kArrowLength;
      lines.Segment(from, to);
      lines.Segment(to, to - forward * 0.25f + side * 0.1f);
      lines.Segment(to, to - forward * 0.25f - side * 0.1f);
    }
  } else if (light.type == rhi::LightType::SPOT) {
    const glm::vec3 end = position + forward * (light.range * std::cos(light.outer_cone_angle));
    const f32 outer = light.range * std::sin(light.outer_cone_angle);
    lines.Circle(end, x, y, outer);
    lines.Circle(end, x, y,
                 light.range * std::cos(light.outer_cone_angle) * std::tan(light.inner_cone_angle));
    for (const glm::vec3 &side : {x, -x, y, -y}) {
      lines.Segment(position, end + side * outer);
    }
    lines.Segment(position, position + forward * light.range);
  } else {
    lines.Circle(position, x, y, light.range);
    lines.Circle(position, x, forward, light.range);
    lines.Circle(position, y, forward, light.range);
  }
}

void DrawFrustum(const Lines &lines, const ecs::CameraComponent &view, const glm::vec3 &position,
                 const glm::vec3 &x, const glm::vec3 &y, const glm::vec3 &forward) {
  const bool parallel = view.projection == ecs::CameraComponent::Projection::Orthographic;
  const f32 depth = std::min(view.far_plane, kFrustumDepth);
  const f32 slope = std::tan(0.5f * view.fov);
  const auto corners = [&](f32 at) {
    const f32 up = parallel ? view.ortho_size : at * slope;
    const f32 side = up * 16.0f / 9.0f;
    const glm::vec3 center = position + forward * at;
    return std::array<glm::vec3, 4>{center - x * side - y * up, center + x * side - y * up,
                                    center + x * side + y * up, center - x * side + y * up};
  };
  const auto near = corners(std::min(view.near_plane, depth));
  const auto far = corners(depth);
  for (size_t i = 0; i < 4; ++i) {
    lines.Segment(near[i], near[(i + 1) % 4]);
    lines.Segment(far[i], far[(i + 1) % 4]);
    lines.Segment(parallel ? near[i] : position, far[i]);
  }
  // Marks which side is up.
  const glm::vec3 top = (far[2] + far[3]) * 0.5f;
  const f32 tick = 0.15f * glm::distance(far[1], far[2]);
  lines.Segment(glm::mix(far[3], far[2], 0.35f), top + y * tick);
  lines.Segment(glm::mix(far[3], far[2], 0.65f), top + y * tick);
}

} // namespace

const gfx_3d::GpuMesh *MeshOf(const ecs::World &world, ecs::Entity entity,
                              const gfx_3d::GpuScene &scene) {
  const auto *reference = world.TryGetConst<ecs::RenderMeshRefComponent>(entity);
  return reference != nullptr && reference->visible ? scene.GetMesh(reference->mesh) : nullptr;
}
std::vector<Marker> CollectMarkers(ecs::World &world, EntityDirectory &directory,
                                   const gfx_3d::GpuScene &scene,
                                   const gfx_3d::RenderCameraDesc &camera, const glm::vec2 &size) {
  struct Seen {
    f32 distance;
    ecs::Entity entity;
    glm::vec3 position;
    glm::vec2 pixel;
  };
  std::vector<Seen> seen;
  for (auto [entity, transform, matrices] :
       world.View<const ecs::TransformComponent, const ecs::WorldTransformComponent>()) {
    const glm::vec3 position(matrices.world[3]);
    const std::optional<glm::vec2> pixel = ProjectPoint(camera, size, position);
    // An icon whose center is just outside still shows its edge.
    if (!pixel || pixel->x < -kChipRadius || pixel->y < -kChipRadius ||
        pixel->x > size.x + kChipRadius || pixel->y > size.y + kChipRadius ||
        MeshOf(world, entity, scene) != nullptr) {
      continue;
    }
    seen.push_back({glm::distance(camera.position, position), entity, position, *pixel});
  }
  // Of equally distant ones always the same is on top.
  const auto nearer = [](const Seen &a, const Seen &b) {
    return std::pair(a.distance, a.entity.index) < std::pair(b.distance, b.entity.index);
  };
  if (seen.size() > kMaxMarkers) {
    std::ranges::nth_element(seen, seen.begin() + kMaxMarkers, nearer);
    seen.resize(kMaxMarkers);
  }
  std::ranges::sort(seen, [&](const Seen &a, const Seen &b) { return nearer(b, a); });

  std::vector<Marker> markers;
  markers.reserve(seen.size());
  const std::vector<Occluder> occluders = CollectOccluders(scene, camera.position);
  for (const Seen &one : seen) {
    f32 opacity = std::clamp((one.distance - 0.4f) / 1.1f, 0.0f, 1.0f);
    if (opacity > 0.0f && IsHidden(occluders, camera.position, one.position)) {
      opacity *= kHiddenOpacity;
    }
    markers.push_back(
        {directory.IdOf(one.entity), one.pixel, one.distance, opacity, Glyph(world, one.entity)});
  }
  return markers;
}

std::optional<EditId> PickMarker(std::span<const Marker> markers, const glm::vec2 &pixel,
                                 f32 radius) noexcept {
  for (auto marker = markers.rbegin(); marker != markers.rend(); ++marker) {
    if (marker->opacity > 0.0f && glm::distance(marker->pixel, pixel) <= radius) {
      return marker->id;
    }
  }
  return std::nullopt;
}

void DrawMarkers(ImDrawList &draw_list, std::span<const Marker> markers, ImVec2 origin,
                 const SelectionService &selection, const ThemeTokens &theme, f32 scale) {
  ImFont *const font = ImGui::GetFont();
  const f32 glyph_size = ImGui::GetFontSize();
  for (const Marker &marker : markers) {
    if (marker.opacity <= 0.0f) {
      continue;
    }
    const ImVec2 center(origin.x + marker.pixel.x, origin.y + marker.pixel.y);
    const bool selected = selection.Contains(marker.id);
    glm::vec4 chip = theme.glass_overlays.surface;
    chip.a = 0.82f * marker.opacity;
    glm::vec4 ink = selected ? theme.colors.accent : theme.colors.text_primary;
    ink.a *= marker.opacity;
    glm::vec4 rim = selected ? theme.colors.accent : theme.glass_overlays.border;
    rim.a = selected ? marker.opacity : rim.a * marker.opacity;
    if (marker.glyph == nullptr) {
      draw_list.AddCircle(center, kRingRadius * scale, ToImU32(chip), 0, 3.5f * scale);
      draw_list.AddCircle(center, kRingRadius * scale, ToImU32(ink), 0, 1.5f * scale);
      continue;
    }
    draw_list.AddCircleFilled(center, kChipRadius * scale, ToImU32(chip));
    draw_list.AddCircle(center, kChipRadius * scale, ToImU32(rim), 0,
                        (selected ? 2.0f : 1.0f) * scale);
    // The icon font sits on the text's baseline; its glyph box is what gets centered.
    ImFontBaked *const baked = font->GetFontBaked(glyph_size);
    unsigned int codepoint = 0;
    ImTextCharFromUtf8(&codepoint, marker.glyph, nullptr);
    const ImFontGlyph *glyph = baked->FindGlyph(static_cast<ImWchar>(codepoint));
    const ImVec2 corner(std::round(center.x - 0.5f * (glyph->X0 + glyph->X1)),
                        std::round(center.y - 0.5f * (glyph->Y0 + glyph->Y1)));
    draw_list.AddText(font, glyph_size, corner, ToImU32(ink), marker.glyph);
  }
}

void DrawShapes(ImDrawList &draw_list, ecs::World &world, std::span<const ecs::Entity> entities,
                const gfx_3d::RenderCameraDesc &camera, ImVec2 origin, const glm::vec2 &size,
                ImU32 color, f32 thickness) {
  const Lines lines{draw_list, camera, origin, size, color, thickness};
  for (const ecs::Entity entity : entities) {
    const auto *matrices = world.TryGetConst<ecs::WorldTransformComponent>(entity);
    if (matrices == nullptr) {
      continue;
    }
    const glm::vec3 position(matrices->world[3]);
    const glm::vec3 x = glm::normalize(glm::vec3(matrices->world[0]));
    const glm::vec3 y = glm::normalize(glm::vec3(matrices->world[1]));
    const glm::vec3 forward = -glm::normalize(glm::vec3(matrices->world[2]));
    if (const auto *light = world.TryGetConst<ecs::LightComponent>(entity)) {
      DrawLight(lines, *light, position, x, y, forward);
    }
    if (const auto *view = world.TryGetConst<ecs::CameraComponent>(entity)) {
      DrawFrustum(lines, *view, position, x, y, forward);
    }
  }
}

} // namespace mosaic::editor
