#pragma once

// Owns one Jolt world and its simulation/query interface.

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/ecs.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/physics/physics_events.hpp> // ContactEvent, TriggerEvent - span of incomplete type is invalid

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include <memory>
#include <span>
#include <string_view>

namespace mosaic::physics {
inline constexpr u32 kMaxLayers = 8;

/// num_threads 0 means all job system workers.
struct PhysicsConfig {
  u32 max_bodies = 16384u;
  u32 max_body_pairs = 65536u;
  u32 max_contact_constraints = 16384u;
  u32 temp_allocator_bytes = 16u * 1024u * 1024u;
  i32 num_threads = 0;
};

/// Query filter. Bit i of layer_mask includes layer i.
struct QueryFilter {
  bool include_sensors = false;
  ecs::Entity ignore_entity = ecs::InvalidEntity;
  u32 layer_mask = 0xFFFFFFFFu;
};

/// Closest hit of a ray or sweep. distance is in metres from the origin.
struct RayHit {
  ecs::Entity entity;           // entity owning the hit body
  glm::vec3 point = {0, 0, 0};  // world-space hit position
  glm::vec3 normal = {0, 0, 0}; // world-space surface normal
  f32 distance = 0.0f;          // metres from origin
};

/// One Jolt world bound to ECS bodies. Step, mutate and destroy it from one thread; queries and
/// body accessors must not overlap a step. Calls on an uninitialized scene, or on an entity without
/// a body, do nothing and return empty results.
class MOSAIC_PHYSICS_API Scene {
public:
  Scene(); // defined out-of-line: impl_ is unique_ptr<Impl> (incomplete here)
  ~Scene();
  Scene(const Scene &) = delete;
  Scene &operator=(const Scene &) = delete;
  Scene(Scene &&) = delete;
  Scene &operator=(Scene &&) = delete;

  /// Creates the world; a no-op when already initialized. Fails with InvalidArgument for too many
  /// bodies and DeviceFailure on a Jolt build mismatch.
  [[nodiscard]] VoidResult Initialize(const PhysicsConfig &config);

  /// Initialize with default limits apart from the body count and thread count.
  [[nodiscard]] VoidResult Initialize(u32 max_bodies = 16384u, i32 num_threads = 0);
  void Shutdown();
  [[nodiscard]] bool IsInitialized() const noexcept;

  /// Registers new and retired bodies, joints and kinematic targets, then advances by `dt` seconds
  /// in `collision_steps` sub-steps and publishes events. Ignored for dt <= 0.
  void StepSimulation(ecs::World &world, f32 dt, int collision_steps = 1);
  /// Cooks a replacement for a registered in-memory collider on a background job; it takes effect
  /// in a later step. A newer request for the entity supersedes a pending one. Fails with
  /// InvalidArgument without such a collider and DeviceFailure when 256 cooks are pending.
  [[nodiscard]] VoidResult QueueColliderUpdate(const ecs::World &world, ecs::Entity entity);

  /// Integrate character controllers (gravity, slopes, stairs). Call right after StepSimulation.
  void UpdateCharacters(ecs::World &world, f32 dt);

  /// BeginFixedStep undoes the previous frame's interpolated blend so gameplay always sees the true
  /// simulated pose. Wrap each fixed tick as: BeginFixedStep -> StepSimulation -> UpdateCharacters
  /// -> EndFixedStep.
  void BeginFixedStep(ecs::World &world);
  void EndFixedStep(ecs::World &world);

  /// One fixed tick: BeginFixedStep, StepSimulation, UpdateCharacters, EndFixedStep.
  /// `deterministic` first waits for queued cooks.
  void StepFixed(ecs::World &world, f32 dt, int collision_steps = 1, bool deterministic = false);

  /// Rebuild broad-phase trees after bulk static or chunk insertions.
  void OptimizeBroadPhase();

  /// Drop all body and character registrations; they re-register next step.
  void ResetWorld(ecs::World &world);

  /// Number of live character controllers (diagnostic).
  [[nodiscard]] u32 CharacterCount() const;

  /// There are 8 layers; layer 0 is the static broad-phase tree and 1-7 moving ones.
  /// ColliderComponent::layer 0 resolves to 0 for static bodies and 1 otherwise. All pairs collide
  /// by default; out-of-range layers are ignored.
  void SetLayerCollision(u8 layer_a, u8 layer_b, bool enabled);
  void SetLayerName(u8 layer, std::string_view name);
  [[nodiscard]] std::string_view LayerName(u8 layer) const;

  /// Closest hit along a ray; `direction` need not be normalized.
  [[nodiscard]] bool RayCast(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                             RayHit &out_hit, u32 layer_mask = ~0u) const;

  /// Closest hit along a ray with explicit QueryFilter (sensors, ignore_entity, layer_mask).
  [[nodiscard]] bool RayCast(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                             RayHit &out_hit, const QueryFilter &filter) const;

  /// All hits along a ray (direction need not be normalized), sorted closest-first by distance;
  /// returns count written (<= out_hits.size()).
  [[nodiscard]] u32 RayCastAll(const glm::vec3 &origin, const glm::vec3 &direction,
                               f32 max_distance, std::span<RayHit> out_hits,
                               u32 layer_mask = ~0u) const;

  /// All hits along a ray with explicit QueryFilter, sorted closest-first by distance; returns
  /// count written (<= out_hits.size()).
  [[nodiscard]] u32 RayCastAll(const glm::vec3 &origin, const glm::vec3 &direction,
                               f32 max_distance, std::span<RayHit> out_hits,
                               const QueryFilter &filter) const;

  /// Closest hit along a swept sphere (direction is normalized internally). layer_mask: bit i =
  /// include layer i.
  [[nodiscard]] bool SweepSphere(const glm::vec3 &origin, f32 radius, const glm::vec3 &direction,
                                 f32 max_distance, RayHit &out_hit, u32 layer_mask = ~0u) const;

  /// Closest hit along a swept sphere with explicit QueryFilter (sensors, ignore_entity,
  /// layer_mask).
  [[nodiscard]] bool SweepSphere(const glm::vec3 &origin, f32 radius, const glm::vec3 &direction,
                                 f32 max_distance, RayHit &out_hit,
                                 const QueryFilter &filter) const;

  /// Entities overlapping a sphere; returns count written (<= out.size()).
  [[nodiscard]] u32 OverlapSphere(const glm::vec3 &center, f32 radius, std::span<ecs::Entity> out,
                                  u32 layer_mask = ~0u) const;

  /// Entities overlapping a sphere with explicit QueryFilter (sensors, ignore_entity, layer_mask).
  [[nodiscard]] u32 OverlapSphere(const glm::vec3 &center, f32 radius, std::span<ecs::Entity> out,
                                  const QueryFilter &filter) const;

  /// Entities overlapping an oriented box; returns count written (<= out.size()).
  [[nodiscard]] u32 OverlapBox(const glm::vec3 &center, const glm::vec3 &half_extents,
                               const glm::quat &rotation, std::span<ecs::Entity> out,
                               u32 layer_mask = ~0u) const;

  /// Entities overlapping an oriented box with explicit QueryFilter (sensors, ignore_entity,
  /// layer_mask).
  [[nodiscard]] u32 OverlapBox(const glm::vec3 &center, const glm::vec3 &half_extents,
                               const glm::quat &rotation, std::span<ecs::Entity> out,
                               const QueryFilter &filter) const;

  void SetLinearVelocity(ecs::World &world, ecs::Entity e, const glm::vec3 &v);
  [[nodiscard]] glm::vec3 LinearVelocity(const ecs::World &world, ecs::Entity e) const;
  void AddImpulse(ecs::World &world, ecs::Entity e, const glm::vec3 &impulse);
  void AddForce(ecs::World &world, ecs::Entity e, const glm::vec3 &force);
  void AddTorque(ecs::World &world, ecs::Entity e, const glm::vec3 &torque);
  void SetAngularVelocity(ecs::World &world, ecs::Entity e, const glm::vec3 &omega);
  [[nodiscard]] glm::vec3 AngularVelocity(const ecs::World &world, ecs::Entity e) const;

  /// Sets the velocity that reaches the pose in `dt` seconds. StepSimulation retargets every
  /// kinematic body at its TransformComponent, so move the transform for the motion to survive a
  /// step.
  void MoveKinematic(ecs::World &world, ecs::Entity e, const glm::vec3 &target_pos,
                     const glm::quat &target_rot, f32 dt);

  /// Moves a body or character instantly, zeroing velocity and interpolation history. Writing
  /// TransformComponent directly is reverted by BeginFixedStep for simulated bodies.
  void Teleport(ecs::World &world, ecs::Entity e, const glm::vec3 &position,
                const glm::quat &rotation);

  /// Translates all bodies, characters, world joint anchors and interpolation history by -offset,
  /// keeping velocities. The caller must also run scene::RebaseOrigin at the same fixed-step
  /// boundary.
  void ShiftOrigin(ecs::World &world, const glm::vec3 &offset);

  /// Events of the last step, sorted by entity pair; valid until the next step or ResetWorld.
  [[nodiscard]] std::span<const ContactEvent> ContactEvents() const;

  /// Sensor Enter, Stay and Exit events of the last step, with the same lifetime.
  [[nodiscard]] std::span<const TriggerEvent> TriggerEvents() const;

private:
  struct Impl; // detail::State (the Jolt world + bookkeeping)
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::physics
