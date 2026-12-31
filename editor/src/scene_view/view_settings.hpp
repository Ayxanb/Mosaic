#pragma once

#include <cmath>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/gfx_3d/post_process_pass.hpp>

namespace mosaic::editor {

/// How a SceneView draws lit scenes. The defaults are those of the engine's pipeline, apart from
/// the anti-aliasing: FXAA keeps no history to smear while things are dragged.
struct RenderSettings {
  bool shadows = true;
  u32 shadow_resolution = 1024u; ///< Texels along one side of a cascade.
  f32 shadow_distance = 90.0f;   ///< World units from the camera.
  bool ambient_occlusion = true;
  f32 occlusion_radius = 0.65f; ///< World units.
  f32 occlusion_strength = 0.85f;
  bool bloom = true;
  f32 bloom_intensity = 0.08f;
  f32 bloom_threshold = 1.15f;
  gfx_3d::AntiAliasingMode anti_aliasing = gfx_3d::AntiAliasingMode::Fxaa;
  bool operator==(const RenderSettings &) const = default;
};

/// A sun by its place in the sky. The azimuth turns from +Z toward +X.
struct SunSettings {
  f32 azimuth_degrees = 40.9f;
  f32 elevation_degrees = 46.3f;
  glm::vec3 color{1.0f, 0.95f, 0.88f}; ///< Linear.
  f32 intensity = 3.2f;
  bool operator==(const SunSettings &) const = default;
};

/// The surroundings of a lit scene. Colors are linear.
struct EnvironmentSettings {
  glm::vec3 zenith{0.18f, 0.42f, 0.85f};
  glm::vec3 horizon{0.76f, 0.82f, 0.90f};
  glm::vec3 ground{0.22f, 0.20f, 0.17f};
  f32 exposure = 1.0f;
  f32 hour = 12.0f;  ///< Of the last time of day that was chosen.
  SunSettings sun{}; ///< Lights a scene that has no light of its own.
  bool operator==(const EnvironmentSettings &) const = default;
};

struct ViewSettings {
  RenderSettings render{};
  EnvironmentSettings environment{};
  bool operator==(const ViewSettings &) const = default;
};

/// The unit vector toward the sun.
[[nodiscard]] inline glm::vec3 SunDirection(f32 azimuth_degrees, f32 elevation_degrees) noexcept {
  const f32 azimuth = glm::radians(azimuth_degrees);
  const f32 elevation = glm::radians(elevation_degrees);
  const f32 level = std::cos(elevation);
  return {level * std::sin(azimuth), std::sin(elevation), level * std::cos(azimuth)};
}

/// The azimuth and elevation, in degrees, of a direction toward the sun.
[[nodiscard]] inline glm::vec2 SunAngles(const glm::vec3 &toward_sun) noexcept {
  const glm::vec3 unit = glm::normalize(toward_sun);
  return {glm::degrees(std::atan2(unit.x, unit.z)),
          glm::degrees(std::asin(glm::clamp(unit.y, -1.0f, 1.0f)))};
}

} // namespace mosaic::editor
