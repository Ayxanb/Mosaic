#include "modules/editor_rendering/view_file.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include <mosaic/base/json.hpp>

namespace mosaic::editor {

namespace {

using gfx_3d::AntiAliasingMode;

constexpr std::array<std::pair<AntiAliasingMode, std::string_view>, 4> kModes{{
    {AntiAliasingMode::None, "none"},
    {AntiAliasingMode::Fxaa, "fxaa"},
    {AntiAliasingMode::Taa, "taa"},
    {AntiAliasingMode::Msaa4x, "msaa4x"},
}};

// Both directions share one list of members, so that neither can miss one.
template <typename Settings, typename Visit> void RenderMembers(Settings &render, Visit &&visit) {
  visit.Flag("shadows", render.shadows);
  visit.Number("shadow_distance", render.shadow_distance, 10.0f, 300.0f);
  visit.Flag("ambient_occlusion", render.ambient_occlusion);
  visit.Number("occlusion_radius", render.occlusion_radius, 0.1f, 3.0f);
  visit.Number("occlusion_strength", render.occlusion_strength, 0.0f, 1.0f);
  visit.Flag("bloom", render.bloom);
  visit.Number("bloom_intensity", render.bloom_intensity, 0.0f, 0.5f);
  visit.Number("bloom_threshold", render.bloom_threshold, 0.5f, 5.0f);
}

template <typename Settings, typename Visit>
void EnvironmentMembers(Settings &environment, Visit &&visit) {
  visit.Color("zenith", environment.zenith);
  visit.Color("horizon", environment.horizon);
  visit.Color("ground", environment.ground);
  visit.Number("exposure", environment.exposure, 0.05f, 8.0f);
  visit.Number("hour", environment.hour, 0.0f, 24.0f);
  visit.Number("sun_azimuth", environment.sun.azimuth_degrees, -180.0f, 180.0f);
  visit.Number("sun_elevation", environment.sun.elevation_degrees, -90.0f, 90.0f);
  visit.Color("sun_color", environment.sun.color);
  visit.Number("sun_intensity", environment.sun.intensity, 0.0f, 20.0f);
}

struct Writer {
  JsonValue object = JsonValue::Object();

  void Put(std::string_view key, JsonValue value) {
    (void)object.Set(key, std::move(value)); // fails only for what is no object
  }
  void Flag(std::string_view key, bool value) { Put(key, JsonValue(value)); }
  void Number(std::string_view key, f32 value, f32, f32) { Put(key, JsonValue(value)); }
  void Color(std::string_view key, const glm::vec3 &value) {
    JsonValue array = JsonValue::Array();
    for (int i = 0; i < 3; ++i) {
      (void)array.Push(JsonValue(value[i]));
    }
    Put(key, std::move(array));
  }
};

struct Reader {
  JsonView object;

  void Flag(std::string_view key, bool &value) const {
    if (const auto member = object.Find(key)) {
      value = member->AsBool().value_or(value);
    }
  }
  void Number(std::string_view key, f32 &value, f32 low, f32 high) const {
    if (const auto member = object.Find(key); member && member->IsNumber()) {
      value = std::clamp(static_cast<f32>(member->AsF64().value_or(value)), low, high);
    }
  }
  void Color(std::string_view key, glm::vec3 &value) const {
    const auto member = object.Find(key);
    if (!member || !member->IsArray() || member->Size() != 3u) {
      return;
    }
    for (int i = 0; i < 3; ++i) {
      const f64 channel = member->At(static_cast<u64>(i)).AsF64().value_or(value[i]);
      value[i] = std::clamp(static_cast<f32>(channel), 0.0f, 1.0f);
    }
  }
};

} // namespace

std::string WriteViewSettings(const ViewSettings &settings) {
  Writer render;
  RenderMembers(settings.render, render);
  render.Put("shadow_resolution", JsonValue(settings.render.shadow_resolution));
  for (const auto &[mode, name] : kModes) {
    if (mode == settings.render.anti_aliasing) {
      render.Put("anti_aliasing", JsonValue(name));
    }
  }
  Writer environment;
  EnvironmentMembers(settings.environment, environment);
  Writer root;
  root.Put("schema_version", JsonValue(1));
  root.Put("render", std::move(render.object));
  root.Put("environment", std::move(environment.object));
  return root.object.Dump(2) + "\n";
}

Result<ViewSettings> ReadViewSettings(std::string_view text) {
  MOSAIC_TRY_ASSIGN(const JsonValue document, JsonValue::Parse(text));
  if (!document.IsObject()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "The view settings must be a JSON object"});
  }
  ViewSettings settings{};
  if (const auto render = document.Find("render"); render && render->IsObject()) {
    const Reader reader{*render};
    RenderMembers(settings.render, reader);
    if (const auto size = render->Find("shadow_resolution")) {
      const u64 wanted = size->AsU64().value_or(0u);
      if (wanted == 512u || wanted == 1024u || wanted == 2048u) {
        settings.render.shadow_resolution = static_cast<u32>(wanted);
      }
    }
    if (const auto mode = render->Find("anti_aliasing")) {
      const std::string_view wanted = mode->AsString().value_or("");
      for (const auto &[value, name] : kModes) {
        if (name == wanted) {
          settings.render.anti_aliasing = value;
        }
      }
    }
  }
  if (const auto environment = document.Find("environment");
      environment && environment->IsObject()) {
    EnvironmentMembers(settings.environment, Reader{*environment});
  }
  return settings;
}

} // namespace mosaic::editor
