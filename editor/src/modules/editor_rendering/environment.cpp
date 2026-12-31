#include "modules/editor_rendering/environment.hpp"

#include <algorithm>
#include <cmath>

#include <glm/common.hpp>
#include <glm/gtc/constants.hpp>

namespace mosaic::editor {

namespace {

constexpr f32 kNoonElevation = 60.0f;
// The sky is that of noon from this elevation of the sun up, and fully dark this far below.
constexpr f32 kDayElevation = 25.0f;
constexpr f32 kNightElevation = -12.0f;

struct SkyColors {
  glm::vec3 zenith;
  glm::vec3 horizon;
  glm::vec3 ground;
};

constexpr SkyColors kNoon{{0.18f, 0.42f, 0.85f}, {0.76f, 0.82f, 0.90f}, {0.22f, 0.20f, 0.17f}};
constexpr SkyColors kLow{{0.16f, 0.24f, 0.52f}, {0.95f, 0.52f, 0.25f}, {0.16f, 0.12f, 0.09f}};
constexpr SkyColors kNight{
    {0.004f, 0.008f, 0.025f}, {0.020f, 0.030f, 0.070f}, {0.008f, 0.008f, 0.012f}};

[[nodiscard]] SkyColors Mix(const SkyColors &a, const SkyColors &b, f32 t) noexcept {
  return {glm::mix(a.zenith, b.zenith, t), glm::mix(a.horizon, b.horizon, t),
          glm::mix(a.ground, b.ground, t)};
}

} // namespace

EnvironmentSettings TimeOfDay(f32 hour) noexcept {
  hour = std::clamp(hour, 0.0f, 24.0f);
  const f32 elevation = kNoonElevation * std::sin((hour - 6.0f) / 12.0f * glm::pi<f32>());

  EnvironmentSettings out{};
  out.hour = hour;
  const SkyColors sky = elevation >= 0.0f
                            ? Mix(kLow, kNoon, std::min(elevation / kDayElevation, 1.0f))
                            : Mix(kLow, kNight, std::min(elevation / kNightElevation, 1.0f));
  out.zenith = sky.zenith;
  out.horizon = sky.horizon;
  out.ground = sky.ground;

  out.sun.azimuth_degrees = (hour - 12.0f) * 15.0f;
  if (elevation >= 0.0f) {
    out.sun.elevation_degrees = elevation;
    out.sun.color = glm::mix(glm::vec3(1.0f, 0.45f, 0.18f), glm::vec3(1.0f, 0.95f, 0.88f),
                             std::min(elevation / kDayElevation, 1.0f));
    out.sun.intensity = 3.2f * std::clamp(elevation / 12.0f, 0.15f, 1.0f);
  } else {
    // The moon is up opposite to the sun.
    out.sun.azimuth_degrees += out.sun.azimuth_degrees > 0.0f ? -180.0f : 180.0f;
    out.sun.elevation_degrees = std::max(-elevation, 15.0f);
    out.sun.color = {0.55f, 0.65f, 0.95f};
    out.sun.intensity = 0.35f;
  }
  return out;
}

EnvironmentSettings Overcast() noexcept {
  EnvironmentSettings out{};
  out.zenith = {0.42f, 0.45f, 0.50f};
  out.horizon = {0.62f, 0.64f, 0.67f};
  out.ground = {0.18f, 0.18f, 0.18f};
  out.sun = {.azimuth_degrees = 0.0f,
             .elevation_degrees = 55.0f,
             .color = {0.90f, 0.92f, 0.95f},
             .intensity = 0.8f};
  return out;
}

} // namespace mosaic::editor
