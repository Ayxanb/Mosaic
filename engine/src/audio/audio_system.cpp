#include <mosaic/audio/audio_system.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/ecs/components_core.hpp>

#include <algorithm>
#include <cctype>
#include <string_view>

/* Scheduler adapter for an injected audio mixer. */

namespace mosaic::audio {

namespace {

[[nodiscard]] bool ContainsIgnoreCase(std::string_view haystack, std::string_view needle) noexcept {
  const auto lower = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
  return !std::ranges::search(haystack, needle, {}, lower, lower).empty();
}

/* Priority order for resolving the 3D audio listener without coupling audio to
   the graphics module: explicit AudioListener > Listener > Camera. */
[[nodiscard]] int ListenerEntityPriority(std::string_view name) noexcept {
  if (ContainsIgnoreCase(name, "audiolistener")) {
    return 3;
  }
  if (ContainsIgnoreCase(name, "listener")) {
    return 2;
  }
  if (ContainsIgnoreCase(name, "camera")) {
    return 1;
  }
  return 0;
}

/* Keeps `direction` where `value` has no length. */
void SetDirection(glm::vec3 &direction, const glm::vec3 &value) noexcept {
  if (glm::dot(value, value) > 1e-8f)
    direction = glm::normalize(value);
}

void ExtractEntityPose(ecs::World &world, ecs::Entity entity, glm::vec3 &pos, glm::vec3 &fwd,
                       glm::vec3 &up) {
  const auto *wt = world.TryGet<ecs::WorldTransformComponent>(entity);
  const auto *tr = wt ? nullptr : world.TryGet<ecs::TransformComponent>(entity);
  if (tr && !tr->use_local_matrix) {
    pos = tr->position;
    SetDirection(fwd, tr->rotation * glm::vec3(0.0f, 0.0f, -1.0f));
    SetDirection(up, tr->rotation * glm::vec3(0.0f, 1.0f, 0.0f));
    return;
  }
  const glm::mat4 &matrix = wt ? wt->world : tr->local_matrix;
  pos = glm::vec3(matrix[3]);
  SetDirection(fwd, -glm::vec3(matrix[2]));
  SetDirection(up, glm::vec3(matrix[1]));
}

/* Returns the listener's gain, 1 without an AudioListenerComponent. */
f32 ResolveListenerPose(ecs::World &world, glm::vec3 &pos, glm::vec3 &fwd, glm::vec3 &up) {
  const auto has_pose = [&world](ecs::Entity entity) {
    return world.Has<ecs::WorldTransformComponent>(entity) ||
           world.Has<ecs::TransformComponent>(entity);
  };
  /* Prefer the first active AudioListenerComponent with a transform. */
  for (auto [entity, listener] : world.View<const ecs::AudioListenerComponent>()) {
    if (!listener.active || !has_pose(entity))
      continue;
    ExtractEntityPose(world, entity, pos, fwd, up);
    return listener.gain;
  }

  /* Fallback to name-matching only when no active AudioListenerComponent
     exists. */
  ecs::Entity best_entity = ecs::InvalidEntity;
  int best_priority = 0;

  for (auto [entity, name] : world.View<const ecs::NameComponent>()) {
    const int prio = ListenerEntityPriority(name.Get());
    if (prio <= best_priority || !has_pose(entity))
      continue;
    best_priority = prio;
    best_entity = entity;
  }

  if (best_entity.IsValid())
    ExtractEntityPose(world, best_entity, pos, fwd, up);
  return 1.0f;
}

} /* namespace */

ecs::SystemDescription AudioUpdateSystem::Describe() const {
  /* Snapshot source components, listener identity, and world/local poses before
     submitting audio work. */
  return ecs::SystemDescription{
      .name = "mosaic.audio.update",
      .phase = ecs::SystemPhase::PrepareRender,
      .reads = {ecs::ComponentIdFor<ecs::AudioSourceComponent>(),
                ecs::ComponentIdFor<ecs::AudioListenerComponent>(),
                ecs::ComponentIdFor<ecs::WorldTransformComponent>(),
                ecs::ComponentIdFor<ecs::TransformComponent>(),
                ecs::ComponentIdFor<ecs::NameComponent>()},
      .writes = {},
      .read_resources = {ecs::ResourceIdFor<SpatialOcclusion>()},
      .write_resources = {ecs::ResourceIdFor<audio::Runtime>()},
      .before = {},
      .after = {},
  };
}

void AudioUpdateSystem::Execute(ecs::SystemContext &ctx) {
  auto *rt = ctx.resources.TryGet<audio::Runtime>();
  if (!rt)
    return;
  auto &world = *ctx.world;
  glm::vec3 pos(0.0f), fwd(0.0f, 0.0f, -1.0f), up(0.0f, 1.0f, 0.0f);
  rt->SetListenerGain(ResolveListenerPose(world, pos, fwd, up));
  rt->Update(world, pos, fwd, up, ctx.resources.TryGet<SpatialOcclusion>());
}

} /* namespace mosaic::audio */
