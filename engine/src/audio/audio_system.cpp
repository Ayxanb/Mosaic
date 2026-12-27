#include <mosaic/audio/audio_system.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/ecs/components_core.hpp>

#include <cctype>
#include <string_view>

/* Scheduler adapter for an injected audio mixer. */

namespace mosaic::audio {

namespace {

[[nodiscard]] bool ContainsIgnoreCase(std::string_view haystack, std::string_view needle) noexcept {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  const std::size_t limit = haystack.size() - needle.size();
  for (std::size_t i = 0; i <= limit; ++i) {
    bool match = true;
    for (std::size_t j = 0; j < needle.size(); ++j) {
      const auto a = static_cast<unsigned char>(haystack[i + j]);
      const auto b = static_cast<unsigned char>(needle[j]);
      if (std::tolower(a) != std::tolower(b)) {
        match = false;
        break;
      }
    }
    if (match) {
      return true;
    }
  }
  return false;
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

void ExtractPoseFromMatrix(const glm::mat4 &m, glm::vec3 &pos, glm::vec3 &fwd,
                           glm::vec3 &up) noexcept {
  pos = glm::vec3(m[3]);
  const glm::vec3 raw_fwd = -glm::vec3(m[2]);
  const glm::vec3 raw_up = glm::vec3(m[1]);
  if (glm::dot(raw_fwd, raw_fwd) > 1e-8f) {
    fwd = glm::normalize(raw_fwd);
  }
  if (glm::dot(raw_up, raw_up) > 1e-8f) {
    up = glm::normalize(raw_up);
  }
}

void ExtractEntityPose(ecs::World &world, ecs::Entity entity, glm::vec3 &pos, glm::vec3 &fwd,
                       glm::vec3 &up) {
  if (const auto *wt = world.TryGet<ecs::WorldTransformComponent>(entity)) {
    ExtractPoseFromMatrix(wt->world, pos, fwd, up);
    return;
  }

  if (const auto *tr = world.TryGet<ecs::TransformComponent>(entity)) {
    if (tr->use_local_matrix) {
      ExtractPoseFromMatrix(tr->local_matrix, pos, fwd, up);
    } else {
      pos = tr->position;
      const glm::vec3 raw_fwd = tr->rotation * glm::vec3(0.0f, 0.0f, -1.0f);
      const glm::vec3 raw_up = tr->rotation * glm::vec3(0.0f, 1.0f, 0.0f);
      if (glm::dot(raw_fwd, raw_fwd) > 1e-8f) {
        fwd = glm::normalize(raw_fwd);
      }
      if (glm::dot(raw_up, raw_up) > 1e-8f) {
        up = glm::normalize(raw_up);
      }
    }
  }
}

/* Returns the listener's gain, 1 without an AudioListenerComponent. */
f32 ResolveListenerPose(ecs::World &world, glm::vec3 &pos, glm::vec3 &fwd, glm::vec3 &up) {
  /* Prefer the first active AudioListenerComponent with a transform. */
  for (auto [entity, listener] : world.View<const ecs::AudioListenerComponent>()) {
    if (!listener.active) {
      continue;
    }
    if (!world.Has<ecs::WorldTransformComponent>(entity) &&
        !world.Has<ecs::TransformComponent>(entity)) {
      continue;
    }
    ExtractEntityPose(world, entity, pos, fwd, up);
    return listener.gain;
  }

  /* Fallback to name-matching only when no active AudioListenerComponent
     exists. */
  ecs::Entity best_entity = ecs::InvalidEntity;
  int best_priority = 0;

  for (auto [entity, name] : world.View<const ecs::NameComponent>()) {
    const int prio = ListenerEntityPriority(name.Get());
    if (prio <= best_priority) {
      continue;
    }
    if (!world.Has<ecs::WorldTransformComponent>(entity) &&
        !world.Has<ecs::TransformComponent>(entity)) {
      continue;
    }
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
