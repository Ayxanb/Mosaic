#pragma once

/* Tunables the sample reads from its content packs. arena_config.json is merged
   across the mounted packs, so a mod patches single fields; every other file is
   replaced whole by the highest pack that carries it. */

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

namespace fps_sample {

/* The points a sentinel patrols, on the ground. */
using SentinelRoute = std::array<glm::vec3, 3>;

struct ArenaConfig {
  std::string title;
  f32 walk_speed = 0.0f; /* m/s */
  f32 sprint_speed = 0.0f;
  f32 jump_speed = 0.0f;
  std::vector<SentinelRoute> sentinel_routes; /* one per sentinel */
  f32 patrol_speed = 0.0f;
  f32 chase_speed = 0.0f;
  f32 standoff = 0.0f; /* m kept from a detected target */
  glm::vec3 patrol_color{0.0f};
  glm::vec3 alert_color{0.0f};
};

/* The core of the target_pedestal prefab. */
struct TargetLook {
  f32 core_radius = 0.0f;
  glm::vec3 core_emissive{0.0f};
};

namespace config_detail {

[[nodiscard]] inline mosaic::Result<mosaic::JsonView> Member(mosaic::JsonView object,
                                                             std::string_view key) {
  if (const auto found = object.Find(key)) {
    return *found;
  }
  return std::unexpected(mosaic::Error{mosaic::ErrorCategory::ParseFailure,
                                       "Missing config field '" + std::string(key) + "'"});
}

[[nodiscard]] inline mosaic::VoidResult Read(mosaic::JsonView object, std::string_view key,
                                             f32 &out) {
  MOSAIC_TRY_ASSIGN(const mosaic::JsonView value, Member(object, key));
  MOSAIC_TRY_ASSIGN(const f64 number, value.AsF64());
  out = static_cast<f32>(number);
  return {};
}

[[nodiscard]] inline mosaic::VoidResult Read(mosaic::JsonView object, std::string_view key,
                                             glm::vec3 &out) {
  MOSAIC_TRY_ASSIGN(const mosaic::JsonView value, Member(object, key));
  for (u32 i = 0u; i < 3u; ++i) {
    MOSAIC_TRY_ASSIGN(const f64 number, value.At(i).AsF64());
    out[static_cast<glm::length_t>(i)] = static_cast<f32>(number);
  }
  return {};
}

} /* namespace config_detail */

[[nodiscard]] inline mosaic::Result<ArenaConfig> LoadArenaConfig(const mosaic::Assets &assets) {
  using config_detail::Member;
  using config_detail::Read;
  MOSAIC_TRY_ASSIGN(const mosaic::PatchedJsonResult merged,
                    assets.ResolvePatchedJson("arena_config.json"));
  const mosaic::JsonView root = merged.value.View();

  ArenaConfig config;
  MOSAIC_TRY_ASSIGN(const mosaic::JsonView title, Member(root, "title"));
  MOSAIC_TRY_ASSIGN(const std::string_view title_text, title.AsString());
  config.title = title_text;
  MOSAIC_TRY(Read(root, "player_move_speed", config.walk_speed));
  MOSAIC_TRY(Read(root, "player_sprint_speed", config.sprint_speed));
  MOSAIC_TRY(Read(root, "player_jump_speed", config.jump_speed));

  MOSAIC_TRY_ASSIGN(const mosaic::JsonView sentinels, Member(root, "sentinels"));
  MOSAIC_TRY_ASSIGN(const mosaic::JsonView routes, Member(sentinels, "routes"));
  for (std::size_t i = 0u; i < routes.Size(); ++i) {
    SentinelRoute &route = config.sentinel_routes.emplace_back();
    for (std::size_t point = 0u; point < route.size(); ++point) {
      const mosaic::JsonView xz = routes.At(i).At(point);
      MOSAIC_TRY_ASSIGN(const f64 x, xz.At(0u).AsF64());
      MOSAIC_TRY_ASSIGN(const f64 z, xz.At(1u).AsF64());
      route[point] = {static_cast<f32>(x), 0.0f, static_cast<f32>(z)};
    }
  }
  MOSAIC_TRY(Read(sentinels, "patrol_speed", config.patrol_speed));
  MOSAIC_TRY(Read(sentinels, "chase_speed", config.chase_speed));
  MOSAIC_TRY(Read(sentinels, "standoff", config.standoff));
  MOSAIC_TRY(Read(sentinels, "patrol_color", config.patrol_color));
  MOSAIC_TRY(Read(sentinels, "alert_color", config.alert_color));
  return config;
}

[[nodiscard]] inline mosaic::Result<TargetLook> LoadTargetLook(const mosaic::Assets &assets) {
  MOSAIC_TRY_ASSIGN(const std::vector<u8> bytes, assets.ReadBytes("prefabs/target_pedestal.json"));
  MOSAIC_TRY_ASSIGN(const mosaic::JsonValue json,
                    mosaic::JsonValue::Parse(std::string_view(
                        reinterpret_cast<const char *>(bytes.data()), bytes.size())));
  TargetLook look;
  MOSAIC_TRY(config_detail::Read(json.View(), "core_radius", look.core_radius));
  MOSAIC_TRY(config_detail::Read(json.View(), "core_emissive", look.core_emissive));
  return look;
}

} /* namespace fps_sample */
