#pragma once

// Physics contact + sensor events. The step buffers them and publishes a batch
// you can read between steps; sensor (trigger) overlaps arrive both as contacts
// with either_sensor and as dedicated TriggerEvent entries.

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/ecs.hpp>

#include <glm/vec3.hpp>

namespace mosaic::physics {

// Jolt fires contacts on worker threads mid-step; the listener stages them
// behind a mutex and StepSimulation publishes the batch after Update, so the
// spans ContactEvents and TriggerEvents return are safe to read until
// the next StepSimulation.

enum class ContactType : u8 {
  Begin = 0, // pair started touching this step
  End = 1,   // pair stopped touching this step (point/normal are zero)
};

struct ContactEvent {
  ecs::Entity a;                // entity owning the first body
  ecs::Entity b;                // entity owning the second body
  glm::vec3 point = {0, 0, 0};  // world-space contact point (Begin only)
  glm::vec3 normal = {0, 0, 0}; // world normal, points from a to b (Begin only)
  ContactType type = ContactType::Begin;
  bool either_sensor = false; // one of the bodies is a sensor/trigger
  /// How fast the bodies met along the normal in m/s, for impact sounds and damage (Begin only).
  f32 speed = 0.0f;
};

enum class TriggerPhase : u8 {
  Enter = 0u,
  Stay = 1u,
  Exit = 2u,
};

/// Overlap change seen from the sensor's side.
struct TriggerEvent {
  ecs::Entity trigger_entity = ecs::InvalidEntity;
  ecs::Entity other_entity = ecs::InvalidEntity;
  TriggerPhase phase = TriggerPhase::Enter;
};

} // namespace mosaic::physics
