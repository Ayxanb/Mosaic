#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/ecs/transforms.hpp> /* Jolt world ownership, simulation and gameplay queries. */

#include "jolt_job_adapter.hpp"
#include "physics_internal.hpp"

/* clang-format off */
#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/ConfigurationString.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>
/* clang-format on */

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "physics_log.hpp"

/* The Scene implementation owns its own detail::State (physics_internal.hpp)
   and hosts all simulation entry points. Multiple Scene instances may coexist
   concurrently while sharing the reference-counted Jolt process runtime. */

namespace mosaic::physics {

using namespace detail;

/* Scene::Impl IS the Jolt world + bookkeeping (physics_internal.hpp). */
struct ColliderCook {
  ecs::Entity entity;
  u64 world = 0;
  JPH::BodyID body;
  ecs::MeshColliderComponent input;
  glm::vec3 scale, offset, rotation;
  JPH::ShapeRefC shape;
  bool empty_geometry = false;
  std::atomic<bool> ready{false};
};

/* Broad-phase layer constants */
namespace BPLayers {
static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
static constexpr JPH::BroadPhaseLayer MOVING(1);
static constexpr JPH::uint COUNT = 2;
} /* namespace BPLayers */

/* Dynamic object-vs-broad-phase layer filter whose bitmask is rebuilt whenever
   SetLayerCollision mutates the object layer pair matrix. */
struct DynamicObjectVsBroadPhaseLayerFilter final : JPH::ObjectVsBroadPhaseLayerFilter {
  std::atomic<u32> mask{0u};

  void Rebuild(const JPH::BroadPhaseLayerInterface &bp, const JPH::ObjectLayerPairFilter &pair) {
    u32 next = 0u;
    for (u32 o1 = 0; o1 < kMaxLayers; ++o1) {
      for (u32 o2 = 0; o2 < kMaxLayers; ++o2) {
        const auto l1 = static_cast<JPH::ObjectLayer>(o1);
        const auto l2 = static_cast<JPH::ObjectLayer>(o2);
        if (pair.ShouldCollide(l1, l2)) {
          const u32 bp_idx = static_cast<JPH::BroadPhaseLayer::Type>(bp.GetBroadPhaseLayer(l2));
          if (bp_idx < BPLayers::COUNT)
            next |= 1u << (o1 * BPLayers::COUNT + bp_idx);
        }
      }
    }
    mask.store(next, std::memory_order_release);
  }

  bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
    const u32 bp_idx = static_cast<JPH::BroadPhaseLayer::Type>(inLayer2);
    if (inLayer1 >= kMaxLayers || bp_idx >= BPLayers::COUNT)
      return false;
    const u32 bit = static_cast<u32>(inLayer1) * BPLayers::COUNT + bp_idx;
    return ((mask.load(std::memory_order_acquire) >> bit) & 1u) != 0u;
  }
};

struct Scene::Impl : detail::State {
  std::unique_ptr<DynamicObjectVsBroadPhaseLayerFilter> dynamic_obj_vs_bp;
  JPH::CharacterVsCharacterCollisionSimple char_vs_char;
  std::vector<std::shared_ptr<ColliderCook>> pending_cooks;
  jobsystem::Counter cooks;
  bool warned_character_rigidbody = false;

  /* Frees characters whose entity was destroyed, lost or disabled the component, or was registered
     into another slot. Slots are recycled, so that the character_id of the others stays valid. */
  void ReleaseStaleCharacters(const ecs::World &world) {
    for (u32 i = 0; i < characters.size(); ++i) {
      if (!characters[i])
        continue;
      const auto *owner = world.TryGetConst<ecs::CharacterControllerComponent>(character_owners[i]);
      if (owner && owner->character_id == i && owner->enabled)
        continue;
      const JPH::BodyID inner = characters[i]->GetInnerBodyID();
      if (!inner.IsInvalid())
        detail::ClearBodySlot(body_slots, inner);
      char_vs_char.Remove(characters[i].GetPtr());
      characters[i] = nullptr;
      character_owners[i] = ecs::InvalidEntity;
      free_characters.push_back(i);
    }
  }
};

namespace {

std::mutex g_jolt_mutex;
u32 g_jolt_ref_count = 0;
std::unique_ptr<JPH::Factory> g_factory;

/* Process-wide Jolt runtime lifecycle (first Scene initializes, last tears
 * down). */
void AcquireJoltRuntime() {
  std::scoped_lock lock(g_jolt_mutex);
  if (g_jolt_ref_count == 0) {
    JPH::RegisterDefaultAllocator();
    g_factory = std::make_unique<JPH::Factory>();
    JPH::Factory::sInstance = g_factory.get();
    JPH::RegisterTypes();
  }
  ++g_jolt_ref_count;
}

void ReleaseJoltRuntime() {
  std::scoped_lock lock(g_jolt_mutex);
  if (g_jolt_ref_count == 0)
    return;
  --g_jolt_ref_count;
  if (g_jolt_ref_count == 0) {
    JPH::UnregisterTypes();
    JPH::Factory::sInstance = nullptr;
    g_factory.reset();
  }
}

/* 2-bit broad-phase filter derived from an object-layer bitmask. */
struct MaskBroadPhaseLayerFilter final : JPH::BroadPhaseLayerFilter {
  u32 bp_mask = 0u;
  explicit MaskBroadPhaseLayerFilter(u32 obj_mask) {
    if ((obj_mask & 1u) != 0u)
      bp_mask |= 1u << static_cast<JPH::BroadPhaseLayer::Type>(BPLayers::NON_MOVING);
    constexpr u32 kMovingBits = ((1u << kMaxLayers) - 1u) & ~1u;
    if ((obj_mask & kMovingBits) != 0u)
      bp_mask |= 1u << static_cast<JPH::BroadPhaseLayer::Type>(BPLayers::MOVING);
  }
  bool ShouldCollide(JPH::BroadPhaseLayer l) const override {
    const u32 idx = static_cast<JPH::BroadPhaseLayer::Type>(l);
    return idx < BPLayers::COUNT && ((bp_mask >> idx) & 1u) != 0u;
  }
};

/* Per-body-object-layer filter (bitmask) */
struct MaskLayerFilter final : JPH::ObjectLayerFilter {
  u32 mask;
  explicit MaskLayerFilter(u32 m) : mask(m) {}
  bool ShouldCollide(JPH::ObjectLayer l) const override {
    return l < 32u && ((mask >> l) & 1u) != 0u;
  }
};

/* Per-body query filter supporting sensor exclusion and self/entity ignore. */
struct QueryBodyFilter final : JPH::BodyFilter {
  const std::vector<BodySlot> *body_slots = nullptr;
  ecs::Entity ignore_entity = ecs::InvalidEntity;
  bool include_sensors = false;

  QueryBodyFilter(const std::vector<BodySlot> *slots, ecs::Entity ignore, bool sensors)
      : body_slots(slots), ignore_entity(ignore), include_sensors(sensors) {}

  bool ShouldCollide(const JPH::BodyID &inBodyID) const override {
    if (ignore_entity.IsValid() && body_slots != nullptr) {
      if (LookupBodySlot(*body_slots, inBodyID) == ignore_entity)
        return false;
    }
    return true;
  }

  bool ShouldCollideLocked(const JPH::Body &inBody) const override {
    if (!include_sensors && inBody.IsSensor())
      return false;
    if (ignore_entity.IsValid() && UnpackEntity(inBody.GetUserData()) == ignore_entity)
      return false;
    return true;
  }
};

/* Motion/layer helpers */
inline JPH::EMotionType ToJph(ecs::MotionType mt) {
  switch (mt) {
  case ecs::MotionType::Static:
    return JPH::EMotionType::Static;
  case ecs::MotionType::Kinematic:
    return JPH::EMotionType::Kinematic;
  default:
    return JPH::EMotionType::Dynamic;
  }
}

/* Determine object layer: explicit 1-7 wins, 0 = auto (static -> 0, moving ->
 * 1). */
inline JPH::ObjectLayer EffectiveLayer(const ecs::ColliderComponent &col, ecs::MotionType motion) {
  u8 layer = col.layer < kMaxLayers ? col.layer : 0u;
  if (layer == 0 && motion != ecs::MotionType::Static)
    layer = 1;
  return static_cast<JPH::ObjectLayer>(layer);
}

ecs::Entity LookupEntity(const detail::State *state, JPH::BodyID bid) noexcept {
  return LookupBodySlot(state->body_slots, bid);
}

/* Helper to obtain a Jolt BodyID from an ECS entity */
bool BodyFor(const detail::State *state, const ecs::World &world, ecs::Entity e, JPH::BodyID &out) {
  if (!state || !state->initialized)
    return false;
  const auto *rb = world.TryGet<ecs::RigidbodyComponent>(e);
  if (!rb || rb->body_id == ~0u)
    return false;
  out = JPH::BodyID(rb->body_id);
  return state->physics->GetBodyInterface().IsAdded(out);
}

/* Whether the constraint can stay; the drive (motor, friction, break force) changes in place. */
bool SameConstraint(const ecs::JointComponent &a, const ecs::JointComponent &b) {
  return a.type == b.type && a.connected_entity == b.connected_entity && a.anchor_a == b.anchor_a &&
         a.anchor_b == b.anchor_b && a.hinge_axis == b.hinge_axis &&
         a.enable_limits == b.enable_limits && a.min_limit == b.min_limit &&
         a.max_limit == b.max_limit && a.swing_limit == b.swing_limit &&
         a.use_rest_rotation == b.use_rest_rotation && a.rest_rotation == b.rest_rotation;
}

bool SameDrive(const ecs::JointComponent &a, const ecs::JointComponent &b) {
  return a.motor == b.motor && a.motor_target == b.motor_target &&
         a.motor_rotation == b.motor_rotation && a.motor_frequency == b.motor_frequency &&
         a.motor_damping == b.motor_damping && a.motor_max_force == b.motor_max_force &&
         a.friction == b.friction;
}

/* A unit quaternion, or identity for one that has no direction. */
JPH::Quat UnitQuat(const glm::quat &q) {
  const f32 length_sq = glm::dot(q, q);
  if (!std::isfinite(length_sq) || length_sq < 1e-12f)
    return JPH::Quat::sIdentity();
  return JPH::Quat(q.x, q.y, q.z, q.w).Normalized();
}

/* Gives the constraint the joint's motor and friction. */
void ApplyDrive(JPH::TwoBodyConstraint &constraint, const ecs::JointComponent &jc) {
  const f32 force = std::max(0.0f, jc.motor_max_force);
  const f32 friction = std::max(0.0f, jc.friction);
  const auto configure = [&](JPH::MotorSettings &motor) {
    motor.mSpringSettings =
        JPH::SpringSettings(JPH::ESpringMode::FrequencyAndDamping,
                            std::max(0.0f, jc.motor_frequency), std::max(0.0f, jc.motor_damping));
    motor.SetForceLimit(force);
    motor.SetTorqueLimit(force);
  };
  const JPH::EMotorState state = jc.motor == ecs::JointMotor::Velocity ? JPH::EMotorState::Velocity
                                 : jc.motor == ecs::JointMotor::Position
                                     ? JPH::EMotorState::Position
                                     : JPH::EMotorState::Off;
  switch (jc.type) {
  case ecs::JointType::Hinge: {
    auto &hinge = static_cast<JPH::HingeConstraint &>(constraint);
    configure(hinge.GetMotorSettings());
    hinge.SetMaxFrictionTorque(friction);
    hinge.SetMotorState(state);
    hinge.SetTargetAngularVelocity(jc.motor_target);
    hinge.SetTargetAngle(jc.motor_target);
    break;
  }
  case ecs::JointType::Slider: {
    auto &slider = static_cast<JPH::SliderConstraint &>(constraint);
    configure(slider.GetMotorSettings());
    slider.SetMaxFrictionForce(friction);
    slider.SetMotorState(state);
    slider.SetTargetVelocity(jc.motor_target);
    slider.SetTargetPosition(jc.motor_target);
    break;
  }
  case ecs::JointType::SwingTwist: {
    auto &ball = static_cast<JPH::SwingTwistConstraint &>(constraint);
    configure(ball.GetSwingMotorSettings());
    configure(ball.GetTwistMotorSettings());
    ball.SetMaxFrictionTorque(friction);
    /* It has no single angle to drive at a speed, so only the Position motor works. */
    const JPH::EMotorState hold =
        state == JPH::EMotorState::Position ? state : JPH::EMotorState::Off;
    ball.SetSwingMotorState(hold);
    ball.SetTwistMotorState(hold);
    ball.SetTargetOrientationBS(UnitQuat(jc.motor_rotation));
    break;
  }
  case ecs::JointType::Fixed:
  case ecs::JointType::Distance:
  case ecs::JointType::Point:
    break;
  }
}

/* Impulse with which the last sub-step kept the anchors of a joint together. */
f32 JointImpulse(const JPH::TwoBodyConstraint &constraint, ecs::JointType type) {
  switch (type) {
  case ecs::JointType::Fixed:
    return static_cast<const JPH::FixedConstraint &>(constraint).GetTotalLambdaPosition().Length();
  case ecs::JointType::Hinge:
    return static_cast<const JPH::HingeConstraint &>(constraint).GetTotalLambdaPosition().Length();
  case ecs::JointType::Distance:
    return std::abs(
        static_cast<const JPH::DistanceConstraint &>(constraint).GetTotalLambdaPosition());
  case ecs::JointType::Point:
    return static_cast<const JPH::PointConstraint &>(constraint).GetTotalLambdaPosition().Length();
  case ecs::JointType::Slider: {
    const auto &slider = static_cast<const JPH::SliderConstraint &>(constraint);
    const auto across = slider.GetTotalLambdaPosition();
    return JPH::Vec3(across[0], across[1], slider.GetTotalLambdaPositionLimits()).Length();
  }
  case ecs::JointType::SwingTwist:
    return static_cast<const JPH::SwingTwistConstraint &>(constraint)
        .GetTotalLambdaPosition()
        .Length();
  }
  return 0.0f;
}

void RemoveJointsForBody(detail::State &state, JPH::BodyID bid) {
  for (auto it = state.joints.begin(); it != state.joints.end();) {
    if (it->second.body_a == bid || it->second.body_b == bid) {
      if (state.physics && it->second.constraint)
        state.physics->RemoveConstraint(it->second.constraint);
      it = state.joints.erase(it);
    } else {
      ++it;
    }
  }
}

void ClearAllJoints(detail::State &state) {
  if (state.physics) {
    for (auto &[key, active] : state.joints) {
      (void)key;
      if (active.constraint)
        state.physics->RemoveConstraint(active.constraint);
    }
  }
  state.joints.clear();
}

void SyncJoints(detail::State &state, ecs::World &world) {
  auto &bi = state.physics->GetBodyInterfaceNoLock();

  /* Prune constraints whose entities died, were disabled, lost bodies, or
     changed configuration. */
  for (auto it = state.joints.begin(); it != state.joints.end();) {
    const ecs::Entity e = UnpackEntity(it->first);
    const detail::ActiveJoint &active = it->second;
    const auto *jc = world.IsValid(e) ? world.TryGet<ecs::JointComponent>(e) : nullptr;
    const auto *rb_a = world.IsValid(e) ? world.TryGet<ecs::RigidbodyComponent>(e) : nullptr;

    bool valid = jc != nullptr && jc->enabled && SameConstraint(active.config, *jc) &&
                 rb_a != nullptr && rb_a->body_id == active.body_a.GetIndexAndSequenceNumber() &&
                 bi.IsAdded(active.body_a);

    if (valid && active.config.connected_entity.IsValid()) {
      const auto *rb_b = world.IsValid(active.config.connected_entity)
                             ? world.TryGet<ecs::RigidbodyComponent>(active.config.connected_entity)
                             : nullptr;
      valid = rb_b != nullptr && rb_b->body_id == active.body_b.GetIndexAndSequenceNumber() &&
              bi.IsAdded(active.body_b);
    }

    if (!valid) {
      if (active.constraint) {
        state.physics->RemoveConstraint(active.constraint);
        /* Wake bodies held motionless by the removed constraint so gravity
           and pending impulses act on them immediately on the next step. */
        if (bi.IsAdded(active.body_a))
          bi.ActivateBody(active.body_a);
        if (active.config.connected_entity.IsValid() && bi.IsAdded(active.body_b))
          bi.ActivateBody(active.body_b);
      }
      it = state.joints.erase(it);
    } else {
      ++it;
    }
  }

  /* Create Jolt constraints for newly enabled/added JointComponents. */
  for (auto [e, jc] : world.View<ecs::JointComponent>()) {
    if (!jc.enabled)
      continue;

    const u64 key = PackEntity(e);
    if (const auto known = state.joints.find(key); known != state.joints.end()) {
      detail::ActiveJoint &active = known->second;
      if (!SameDrive(active.config, jc)) {
        ApplyDrive(*active.constraint, jc);
        bi.ActivateConstraint(active.constraint);
      }
      active.config = jc;
      continue;
    }

    const auto *rb_a = world.TryGet<ecs::RigidbodyComponent>(e);
    if (!rb_a || rb_a->body_id == ~0u)
      continue;
    const JPH::BodyID bid_a(rb_a->body_id);
    if (!bi.IsAdded(bid_a))
      continue;

    JPH::BodyID bid_b;
    const bool has_b = jc.connected_entity.IsValid();
    if (has_b) {
      if (jc.connected_entity == e)
        continue;
      const auto *rb_b = world.IsValid(jc.connected_entity)
                             ? world.TryGet<ecs::RigidbodyComponent>(jc.connected_entity)
                             : nullptr;
      if (!rb_b || rb_b->body_id == ~0u)
        continue;
      bid_b = JPH::BodyID(rb_b->body_id);
      if (!bi.IsAdded(bid_b))
        continue;
      if (bi.GetMotionType(bid_a) == JPH::EMotionType::Static &&
          bi.GetMotionType(bid_b) == JPH::EMotionType::Static)
        continue;
    } else {
      if (bi.GetMotionType(bid_a) == JPH::EMotionType::Static)
        continue;
    }

    const JPH::RVec3 pos_a = bi.GetPosition(bid_a);
    const JPH::Quat rot_a = bi.GetRotation(bid_a);
    const JPH::RVec3 world_anchor_a = pos_a + JPH::RVec3(rot_a * detail::ToJph(jc.anchor_a));

    JPH::RVec3 world_anchor_b(jc.anchor_b.x, jc.anchor_b.y, jc.anchor_b.z);
    if (has_b) {
      const JPH::RVec3 pos_b = bi.GetPosition(bid_b);
      const JPH::Quat rot_b = bi.GetRotation(bid_b);
      world_anchor_b = pos_b + JPH::RVec3(rot_b * detail::ToJph(jc.anchor_b));
    }

    const f32 ax_len_sq = glm::dot(jc.hinge_axis, jc.hinge_axis);
    const JPH::Vec3 local_axis = (std::isfinite(ax_len_sq) && ax_len_sq > 1e-12f)
                                     ? detail::ToJph(jc.hinge_axis) / std::sqrt(ax_len_sq)
                                     : JPH::Vec3::sAxisY();
    const JPH::Vec3 axis_a = (rot_a * local_axis).Normalized();
    const JPH::Vec3 normal_a = axis_a.GetNormalizedPerpendicular();
    /* Turns directions fixed to this body into the ones that the connected body has to match for
       the joint to be at zero. */
    JPH::Quat a_to_b = JPH::Quat::sIdentity();
    if (jc.use_rest_rotation) {
      const JPH::Quat rot_b = has_b ? bi.GetRotation(bid_b) : JPH::Quat::sIdentity();
      a_to_b = (rot_b * (rot_a * UnitQuat(jc.rest_rotation)).Conjugated()).Normalized();
    }
    const JPH::Vec3 axis_b = a_to_b * axis_a;
    const JPH::Vec3 normal_b = a_to_b * normal_a;

    JPH::Ref<JPH::TwoBodyConstraint> constraint;
    switch (jc.type) {
    case ecs::JointType::Fixed: {
      JPH::FixedConstraintSettings s;
      s.mAxisX1 = axis_a;
      s.mAxisY1 = normal_a;
      s.mAxisX2 = axis_b;
      s.mAxisY2 = normal_b;
      s.mSpace = JPH::EConstraintSpace::WorldSpace;
      s.mAutoDetectPoint = false;
      s.mPoint1 = world_anchor_a;
      s.mPoint2 = world_anchor_b;
      constraint = bi.CreateConstraint(&s, bid_a, bid_b);
      break;
    }
    case ecs::JointType::Point: {
      JPH::PointConstraintSettings s;
      s.mSpace = JPH::EConstraintSpace::WorldSpace;
      s.mPoint1 = world_anchor_a;
      s.mPoint2 = world_anchor_b;
      constraint = bi.CreateConstraint(&s, bid_a, bid_b);
      break;
    }
    case ecs::JointType::Distance: {
      JPH::DistanceConstraintSettings s;
      s.mSpace = JPH::EConstraintSpace::WorldSpace;
      s.mPoint1 = world_anchor_a;
      s.mPoint2 = world_anchor_b;
      if (jc.enable_limits) {
        const f32 lo = std::max(0.0f, jc.min_limit);
        const f32 hi = std::max(lo, jc.max_limit);
        s.mMinDistance = lo;
        s.mMaxDistance = hi;
      } else {
        s.mMinDistance = -1.0f;
        s.mMaxDistance = -1.0f;
      }
      constraint = bi.CreateConstraint(&s, bid_a, bid_b);
      break;
    }
    case ecs::JointType::Hinge: {
      JPH::HingeConstraintSettings s;
      s.mSpace = JPH::EConstraintSpace::WorldSpace;
      s.mPoint1 = world_anchor_a;
      s.mPoint2 = world_anchor_b;

      s.mHingeAxis1 = axis_a;
      s.mHingeAxis2 = axis_b;
      s.mNormalAxis1 = normal_a;
      s.mNormalAxis2 = normal_b;

      if (jc.enable_limits) {
        f32 lo = std::clamp(jc.min_limit, -JPH::JPH_PI, 0.0f);
        f32 hi = std::clamp(jc.max_limit, 0.0f, JPH::JPH_PI);
        if (lo == hi) {
          lo = -1e-4f;
          hi = 1e-4f;
        }
        s.mLimitsMin = lo;
        s.mLimitsMax = hi;
      } else {
        s.mLimitsMin = -JPH::JPH_PI;
        s.mLimitsMax = JPH::JPH_PI;
      }
      constraint = bi.CreateConstraint(&s, bid_a, bid_b);
      break;
    }
    case ecs::JointType::Slider: {
      JPH::SliderConstraintSettings s;
      s.mSpace = JPH::EConstraintSpace::WorldSpace;
      s.mAutoDetectPoint = false;
      s.mPoint1 = world_anchor_a;
      s.mPoint2 = world_anchor_b;
      s.mSliderAxis1 = axis_a;
      s.mSliderAxis2 = axis_b;
      s.mNormalAxis1 = normal_a;
      s.mNormalAxis2 = normal_b;
      if (jc.enable_limits) {
        s.mLimitsMin = std::min(jc.min_limit, 0.0f);
        s.mLimitsMax = std::max(jc.max_limit, 0.0f);
      }
      constraint = bi.CreateConstraint(&s, bid_a, bid_b);
      break;
    }
    case ecs::JointType::SwingTwist: {
      JPH::SwingTwistConstraintSettings s;
      s.mSpace = JPH::EConstraintSpace::WorldSpace;
      s.mPosition1 = world_anchor_a;
      s.mPosition2 = world_anchor_b;
      s.mTwistAxis1 = axis_a;
      s.mTwistAxis2 = axis_b;
      s.mPlaneAxis1 = normal_a;
      s.mPlaneAxis2 = normal_b;
      const f32 cone =
          jc.enable_limits ? std::clamp(jc.swing_limit, 0.0f, JPH::JPH_PI) : JPH::JPH_PI;
      s.mNormalHalfConeAngle = cone;
      s.mPlaneHalfConeAngle = cone;
      s.mTwistMinAngle =
          jc.enable_limits ? std::clamp(jc.min_limit, -JPH::JPH_PI, 0.0f) : -JPH::JPH_PI;
      s.mTwistMaxAngle =
          jc.enable_limits ? std::clamp(jc.max_limit, 0.0f, JPH::JPH_PI) : JPH::JPH_PI;
      constraint = bi.CreateConstraint(&s, bid_a, bid_b);
      break;
    }
    }

    if (!constraint)
      continue;

    ApplyDrive(*constraint, jc);
    state.physics->AddConstraint(constraint);
    bi.ActivateConstraint(constraint);

    detail::ActiveJoint active;
    active.constraint = std::move(constraint);
    active.body_a = bid_a;
    active.body_b = bid_b;
    active.config = jc;
    state.joints.emplace(key, std::move(active));
  }
}

/* Removes the joints that the step just made pulled harder than their break force. */
void BreakJoints(detail::State &state, ecs::World &world, f32 sub_step) {
  for (auto it = state.joints.begin(); it != state.joints.end();) {
    const detail::ActiveJoint &active = it->second;
    if (!(active.config.break_force > 0.0f) ||
        JointImpulse(*active.constraint, active.config.type) <=
            active.config.break_force * sub_step) {
      ++it;
      continue;
    }
    if (auto *joint = world.TryGet<ecs::JointComponent>(UnpackEntity(it->first)))
      joint->enabled = false;
    state.physics->RemoveConstraint(active.constraint);
    it = state.joints.erase(it);
  }
}

} /* anonymous namespace */

/* Lifecycle */

Scene::Scene() = default;

Scene::~Scene() { Shutdown(); }

VoidResult Scene::Initialize(u32 max_bodies, i32 num_threads) {
  PhysicsConfig cfg{};
  cfg.max_bodies = max_bodies;
  cfg.num_threads = num_threads;
  return Initialize(cfg);
}

VoidResult Scene::Initialize(const PhysicsConfig &config) {
  if (impl_ && impl_->initialized)
    return {};
  if (config.max_bodies > JPH::BodyID::cMaxBodyIndex) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "PhysicsConfig::max_bodies " + std::to_string(config.max_bodies) +
                                     " exceeds Jolt's limit of " +
                                     std::to_string(JPH::BodyID::cMaxBodyIndex)});
  }
  Shutdown();

  const u32 max_bodies = std::max(1u, config.max_bodies);
  const u32 max_body_pairs = std::max(1u, config.max_body_pairs);
  const u32 max_contact_constraints = std::max(1u, config.max_contact_constraints);
  const u32 temp_allocator_bytes = std::max(1024u * 1024u, config.temp_allocator_bytes);

  /* Verify caller and vendor_jolt were compiled with matching Jolt ABI flags. */
  const std::string_view lib_cfg(GetJoltLibraryConfigurationString());
  const std::string_view caller_cfg(JPH::GetConfigurationString());
  if (lib_cfg != caller_cfg) {
    return std::unexpected(
        Error{ErrorCategory::DeviceFailure, "Jolt build configuration mismatch (library '" +
                                                std::string(lib_cfg) + "', engine '" +
                                                std::string(caller_cfg) + "')"});
  }

  /* Reference-counted Jolt allocator, factory & type registration */
  AcquireJoltRuntime();

  impl_ = std::make_unique<Impl>();

  /* Broad-phase layer mapping: 0 -> static tree, 1-7 -> moving tree */
  impl_->bp_iface =
      std::make_unique<JPH::BroadPhaseLayerInterfaceTable>(kMaxLayers, BPLayers::COUNT);
  impl_->bp_iface->MapObjectToBroadPhaseLayer(0, BPLayers::NON_MOVING);
  for (JPH::ObjectLayer l = 1; l < kMaxLayers; ++l)
    impl_->bp_iface->MapObjectToBroadPhaseLayer(l, BPLayers::MOVING);

  /* Default: all layer pairs collide */
  impl_->obj_pair = std::make_unique<JPH::ObjectLayerPairFilterTable>(kMaxLayers);
  for (JPH::ObjectLayer a = 0; a < kMaxLayers; ++a)
    for (JPH::ObjectLayer b = a; b < kMaxLayers; ++b)
      impl_->obj_pair->EnableCollision(a, b);

  impl_->dynamic_obj_vs_bp = std::make_unique<DynamicObjectVsBroadPhaseLayerFilter>();
  impl_->dynamic_obj_vs_bp->Rebuild(*impl_->bp_iface, *impl_->obj_pair);

  /* Temp allocator sized from PhysicsConfig (16 MiB default). */
  impl_->temp_alloc = std::make_unique<JPH::TempAllocatorImpl>(temp_allocator_bytes);

  /* Share the engine's central Chase-Lev job pool (zero extra physics threads).
   */
  impl_->job_system = std::make_unique<JoltJobSystemAdapter>(
      JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, config.num_threads);
  const int nw = impl_->job_system->GetMaxConcurrency();

  impl_->physics = std::make_unique<JPH::PhysicsSystem>();
  impl_->physics->Init(max_bodies, 0, max_body_pairs, max_contact_constraints, *impl_->bp_iface,
                       *impl_->dynamic_obj_vs_bp, *impl_->obj_pair);

  impl_->body_slots.assign(max_bodies, BodySlot{});
  impl_->unit_sphere = new JPH::SphereShape(1.0f);
  impl_->unit_box = new JPH::BoxShape(JPH::Vec3::sReplicate(1.0f), 0.0f);
  impl_->same_group = new JPH::GroupFilterTable(1u);

  impl_->contacts = std::make_unique<ContactListenerImpl>();
  impl_->contacts->body_slots = &impl_->body_slots;
  impl_->physics->SetContactListener(impl_->contacts.get());

  impl_->initialized = true;
  MOSAIC_LOG_INFO(logcat::LogPhysics, "Physics started: Jolt, {} bodies max, {} workers ({})",
                  max_bodies, nw, caller_cfg);
  return {};
}

void Scene::Shutdown() {
  if (!impl_)
    return;
  impl_->cooks.Wait();
  impl_->pending_cooks.clear();
  /* Destroy CharacterVirtual instances before JPH::PhysicsSystem because
     ~CharacterVirtual() removes and destroys its inner rigid body via mSystem. */
  for (auto &c : impl_->characters)
    if (c)
      impl_->char_vs_char.Remove(c.GetPtr());
  impl_->characters.clear();
  impl_->character_owners.clear();
  impl_->free_characters.clear();
  ClearAllJoints(*impl_);
  if (impl_->physics)
    impl_->physics->SetContactListener(nullptr);
  impl_->physics.reset();
  impl_->shape_cache.clear();
  impl_->pending_mesh_errors.clear();
  impl_->unit_sphere = nullptr;
  impl_->unit_box = nullptr;
  impl_.reset();
  ReleaseJoltRuntime();
}

bool Scene::IsInitialized() const noexcept { return impl_ && impl_->initialized; }

u32 Scene::CharacterCount() const {
  if (!impl_ || !impl_->initialized)
    return 0;
  u32 n = 0;
  for (const auto &c : impl_->characters)
    if (c)
      ++n;
  return n;
}

/* Layer management */

void Scene::SetLayerCollision(u8 a, u8 b, bool enabled) {
  if (!impl_ || !impl_->initialized)
    return;
  if (a >= kMaxLayers || b >= kMaxLayers)
    return;
  if (enabled)
    impl_->obj_pair->EnableCollision(a, b);
  else
    impl_->obj_pair->DisableCollision(a, b);
  impl_->dynamic_obj_vs_bp->Rebuild(*impl_->bp_iface, *impl_->obj_pair);
}

void Scene::SetLayerName(u8 layer, std::string_view name) {
  if (!impl_ || layer >= kMaxLayers)
    return;
  impl_->layer_names[layer] = std::string(name);
}

std::string_view Scene::LayerName(u8 layer) const {
  if (!impl_ || layer >= kMaxLayers)
    return {};
  return impl_->layer_names[layer];
}

/* Simulation stepping */

VoidResult Scene::QueueColliderUpdate(const ecs::World &world, ecs::Entity entity) {
  const auto *body = world.TryGet<ecs::RigidbodyComponent>(entity);
  const auto *collider = world.TryGet<ecs::ColliderComponent>(entity);
  const auto *geometry = world.TryGet<ecs::MeshColliderComponent>(entity);
  if (!IsInitialized() || !body || body->body_id == U32_MAX || !collider ||
      collider->shape != ecs::ColliderShape::InMemory || !geometry)
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "Collider update requires a registered in-memory collider"});
  if (impl_->cooks.PendingCount() >= 256)
    return std::unexpected(Error{ErrorCategory::DeviceFailure, "Collider work queue is full"});
  const auto *transform = world.TryGet<ecs::TransformComponent>(entity);
  auto pending = std::make_shared<ColliderCook>();
  pending->entity = entity;
  pending->world = world.InstanceId();
  pending->body = JPH::BodyID(body->body_id);
  const bool has_boxes = !geometry->box_centers.empty() &&
                         geometry->box_centers.size() == geometry->box_half_extents.size();
  const bool has_mesh =
      !geometry->vertices.empty() && (geometry->convex || geometry->indices.size() >= 3u);
  pending->empty_geometry = !has_boxes && !has_mesh;
  pending->scale = transform ? transform->scale : glm::vec3(1.0f);
  pending->offset = collider->offset * pending->scale;
  pending->rotation = collider->rotation_euler;
  impl_->pending_cooks.reserve(impl_->pending_cooks.size() + 1);
  if (pending->empty_geometry) {
    pending->ready.store(true, std::memory_order_release);
  } else {
    pending->input = *geometry;
    impl_->cooks.Submit(
        [pending](const jobsystem::JobArgs &) {
          auto shape = CookColliderGeometry(pending->input, pending->scale);
          pending->shape = PlaceShape(std::move(shape), pending->offset, pending->rotation);
          pending->ready.store(true, std::memory_order_release);
        },
        jobsystem::Priority::Background);
  }
  std::erase_if(impl_->pending_cooks, [&](const auto &prior) {
    return prior->entity == entity && prior->world == pending->world;
  });
  impl_->pending_cooks.push_back(std::move(pending));
  return {};
}

void Scene::StepSimulation(ecs::World &world, f32 dt, i32 collision_steps) {
  if (!impl_ || !impl_->initialized || dt <= 0.0f)
    return;

  /* The main thread owns the world exclusively for the whole step, so the
     no-lock interface is safe and skips Jolt's per-body mutex. The public
     query/manipulation API keeps the locking interface - it runs at arbitrary
     times from game code. */
  auto &bi = impl_->physics->GetBodyInterfaceNoLock();

  /* Before the step, so that the body of a character that was just switched off pushes nothing. */
  impl_->ReleaseStaleCharacters(world);

  impl_->retired_scratch.clear();
  /* Stale body cleanup: drop Jolt bodies whose entity died or whose body_id was
     reset (e.g. a collider remesh). Without this, dead bodies accumulate until
     max_bodies is exhausted and new chunks silently get no collision. */
  for (std::size_t i = 0; i < impl_->bodies.size();) {
    const JPH::BodyID bid = impl_->bodies[i];
    const u32 id = bid.GetIndexAndSequenceNumber();
    const ecs::Entity e = LookupBodySlot(impl_->body_slots, bid);
    if (!e.IsValid()) {
      ++i;
      continue;
    }
    const auto *rb = world.TryGet<ecs::RigidbodyComponent>(e);
    if (!rb || rb->body_id != id) {
      RemoveJointsForBody(*impl_, bid);
      if (bi.IsAdded(bid))
        bi.RemoveBody(bid);
      impl_->retired_scratch.push_back(bid);
      impl_->bodies[i] = impl_->bodies.back();
      impl_->bodies.pop_back();
    } else {
      ++i;
    }
  }

  std::erase_if(impl_->pending_cooks, [&](const auto &pending) {
    if (!pending->ready.load(std::memory_order_acquire))
      return false;
    if (world.InstanceId() != pending->world)
      return true;
    const auto *body =
        static_cast<const ecs::World &>(world).TryGet<ecs::RigidbodyComponent>(pending->entity);
    if (!body || body->body_id != pending->body.GetIndexAndSequenceNumber() ||
        LookupBodySlot(impl_->body_slots, pending->body) != pending->entity)
      return true;
    if (pending->empty_geometry) {
      /* Cleanly disable the body from broad-phase/narrow-phase when a chunk's
         geometry becomes empty so no ghost collider remains, while keeping the
         BodyID alive for future re-population without fallback-box respawn. */
      RemoveJointsForBody(*impl_, pending->body);
      if (bi.IsAdded(pending->body))
        bi.RemoveBody(pending->body);
      return true;
    }
    if (!pending->shape || (pending->shape->MustBeStatic() &&
                            bi.GetMotionType(pending->body) != JPH::EMotionType::Static)) {
      MOSAIC_LOG_WARN(logcat::LogPhysics,
                      "Invalid collider update rejected; keeping the previous collider");
      return true;
    }
    const bool dynamic = bi.GetMotionType(pending->body) == JPH::EMotionType::Dynamic;
    bi.SetShape(pending->body, pending->shape, dynamic, JPH::EActivation::Activate);
    if (!bi.IsAdded(pending->body))
      bi.AddBody(pending->body, JPH::EActivation::Activate);
    return true;
  });

  /* Registration: create rigid bodies for new ECS entities */
  impl_->add_scratch.clear();
  for (auto [e, rb] : world.View<ecs::RigidbodyComponent>()) {
    if (rb.body_id != ~0u)
      continue;

    /* A character controller owns its capsule - don't double-register. */
    if (world.Has<ecs::CharacterControllerComponent>(e)) {
      if (!impl_->warned_character_rigidbody) {
        MOSAIC_LOG_WARN(
            logcat::LogPhysics,
            "Entity {}v{}: Rigidbody/Collider ignored because its CharacterController owns "
            "the collision shape (reported once)",
            e.index, e.version);
        impl_->warned_character_rigidbody = true;
      }
      continue;
    }

    const auto *col = world.TryGet<ecs::ColliderComponent>(e);
    if (!col)
      continue;

    ecs::MotionType motion = rb.motion_type;

    /* Enforce Jolt constraints */
    if (col->shape == ecs::ColliderShape::Mesh && motion != ecs::MotionType::Static) {
      MOSAIC_LOG_WARN(logcat::LogPhysics,
                      "Entity {}v{}: mesh colliders must be Static; forcing Static", e.index,
                      e.version);
      motion = ecs::MotionType::Static;
    }
    if (col->shape == ecs::ColliderShape::InMemory && motion != ecs::MotionType::Static) {
      const auto *mcc = world.TryGet<ecs::MeshColliderComponent>(e);
      const bool tri_mesh =
          mcc && mcc->box_centers.empty() && !mcc->vertices.empty() && !mcc->convex;
      if (tri_mesh) {
        MOSAIC_LOG_WARN(
            logcat::LogPhysics,
            "Entity {}v{}: in-memory triangle-mesh colliders must be Static; forcing Static",
            e.index, e.version);
        motion = ecs::MotionType::Static;
      }
    }

    /* Decompose local matrix if necessary (e.g., after gizmo editing) */
    if (auto *tr = world.TryGet<ecs::TransformComponent>(e); tr && tr->use_local_matrix) {
      world::DecomposeTRS(tr->local_matrix, tr->position, tr->rotation, tr->scale);
      tr->use_local_matrix = false;
    }

    JPH::ShapeRefC shape = MakeShape(*impl_, world, e, *col);
    if (!shape)
      continue;

    /* World pose (hierarchy-aware) */
    JPH::RVec3 pos = JPH::RVec3::sZero();
    JPH::Quat rot = JPH::Quat::sIdentity();
    glm::vec3 wpos;
    glm::quat wrot;
    if (world::GetWorldPose(world, e, wpos, wrot)) {
      pos = JPH::RVec3(wpos.x, wpos.y, wpos.z);
      rot = JPH::Quat(wrot.x, wrot.y, wrot.z, wrot.w);
    }

    /* Build creation settings */
    JPH::BodyCreationSettings bcs(shape, pos, rot, ToJph(motion), EffectiveLayer(*col, motion));
    MOSAIC_ALLOW_DEPRECATED_BEGIN
    bcs.mIsSensor = col->is_trigger || rb.is_sensor;
    MOSAIC_ALLOW_DEPRECATED_END
    bcs.mGravityFactor = rb.gravity_factor;
    bcs.mLinearDamping = std::max(0.0f, rb.linear_damping);
    bcs.mAngularDamping = std::max(0.0f, rb.angular_damping);
    if (col->collision_group != 0u)
      bcs.mCollisionGroup = JPH::CollisionGroup(impl_->same_group, col->collision_group, 0u);
    bcs.mFriction = col->friction;
    bcs.mRestitution = col->restitution;
    bcs.mEnhancedInternalEdgeRemoval = rb.enhanced_internal_edge_removal;
    bcs.mUserData = PackEntity(e);

    if (rb.ccd)
      bcs.mMotionQuality = JPH::EMotionQuality::LinearCast;

    if (motion == ecs::MotionType::Dynamic) {
      bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      bcs.mMassPropertiesOverride.mMass = rb.mass > 0.0f ? rb.mass : 1.0f;
    }

    /* Create now, add to the broad-phase in one batch below. */
    JPH::Body *body = bi.CreateBody(bcs);
    if (!body) {
      MOSAIC_LOG_WARN(
          logcat::LogPhysics,
          "Entity {}v{}: creating physics body failed (body limit reached); entity has no "
          "physics body",
          e.index, e.version);
      continue;
    }

    const JPH::BodyID id = body->GetID();
    rb.body_id = id.GetIndexAndSequenceNumber();
    impl_->bodies.push_back(id);
    SetBodySlot(impl_->body_slots, id, e);
    impl_->add_scratch.push_back(id);
  }

  /* Batch broad-phase insertion: AddBodiesPrepare parallelizes the quadtree
     insert across Jolt's pool, far cheaper than per-body AddBody when a world
     load or streaming burst spawns many bodies at once. (Prepare may reorder
     add_scratch; the canonical ids already live in `bodies` and the map.) */
  if (const int n = static_cast<int>(impl_->add_scratch.size()); n == 1) {
    bi.AddBody(impl_->add_scratch[0], JPH::EActivation::Activate);
  } else if (n > 1) {
    JPH::BodyID *arr = impl_->add_scratch.data();
    JPH::BodyInterface::AddState st = bi.AddBodiesPrepare(arr, n);
    bi.AddBodiesFinalize(arr, n, st, JPH::EActivation::Activate);
  }

  /* Synchronize ECS JointComponents with Jolt constraints */
  SyncJoints(*impl_, world);

  /* Kinematic body pose update */
  for (auto [e, rb] : world.View<ecs::RigidbodyComponent>()) {
    if (rb.body_id == ~0u || rb.motion_type != ecs::MotionType::Kinematic)
      continue;

    JPH::BodyID bid(rb.body_id);
    if (!bi.IsAdded(bid))
      continue;

    glm::vec3 wpos;
    glm::quat wrot;
    if (!world::GetWorldPose(world, e, wpos, wrot))
      continue;

    bi.MoveKinematic(bid, JPH::RVec3(wpos.x, wpos.y, wpos.z),
                     JPH::Quat(wrot.x, wrot.y, wrot.z, wrot.w), dt);
  }

  impl_->physics->Update(dt, collision_steps, impl_->temp_alloc.get(), impl_->job_system.get());
  BreakJoints(*impl_, world, dt / static_cast<f32>(std::max(collision_steps, 1)));
  /* Destroy retired bodies and clear slots after Update so End-contact callbacks still resolve
     them without Jolt recycling the body index during registration. */
  for (const JPH::BodyID bid : impl_->retired_scratch) {
    bi.DestroyBody(bid);
    ClearBodySlot(impl_->body_slots, bid);
  }

  /* Double-buffer swap preserves vector capacities across ticks. */
  impl_->events.clear();
  impl_->trigger_events.clear();
  {
    std::scoped_lock lock(impl_->contacts->mutex);
    std::swap(impl_->events, impl_->contacts->staged);
    std::swap(impl_->trigger_events, impl_->contacts->staged_triggers);
    impl_->contacts->persisted_triggers_this_step.clear();
  }

  /* Deterministic sort so worker-thread contact callback order never leaks. */
  std::sort(impl_->events.begin(), impl_->events.end(),
            [](const ContactEvent &lhs, const ContactEvent &rhs) {
              const u64 la = PackEntity(lhs.a);
              const u64 ra = PackEntity(rhs.a);
              if (la != ra)
                return la < ra;
              const u64 lb = PackEntity(lhs.b);
              const u64 rb = PackEntity(rhs.b);
              if (lb != rb)
                return lb < rb;
              return static_cast<u8>(lhs.type) < static_cast<u8>(rhs.type);
            });
  std::sort(impl_->trigger_events.begin(), impl_->trigger_events.end(),
            [](const TriggerEvent &lhs, const TriggerEvent &rhs) {
              const u64 lt = PackEntity(lhs.trigger_entity);
              const u64 rt = PackEntity(rhs.trigger_entity);
              if (lt != rt)
                return lt < rt;
              const u64 lo = PackEntity(lhs.other_entity);
              const u64 ro = PackEntity(rhs.other_entity);
              if (lo != ro)
                return lo < ro;
              return static_cast<u8>(lhs.phase) < static_cast<u8>(rhs.phase);
            });

  /* Only *active* bodies moved this step - Jolt parks sleeping ones off the
     active list, so a settled world writes back nothing and skips
     DecomposeTRS / interpolation capture for sleeping bodies completely. */
  impl_->physics->GetActiveBodies(JPH::EBodyType::RigidBody, impl_->active_scratch);
  for (const JPH::BodyID bid : impl_->active_scratch) {
    const ecs::Entity e = UnpackEntity(bi.GetUserData(bid));
    const auto *rb = world.TryGet<ecs::RigidbodyComponent>(e);
    if (!rb || rb->motion_type != ecs::MotionType::Dynamic ||
        rb->body_id != bid.GetIndexAndSequenceNumber())
      continue; /* kinematic is engine-driven; character inner body is separate */

    const JPH::RVec3 p = bi.GetPosition(bid);
    const JPH::Quat q = bi.GetRotation(bid);
    const glm::vec3 pos(static_cast<f32>(p.GetX()), static_cast<f32>(p.GetY()),
                        static_cast<f32>(p.GetZ()));
    const glm::quat rot(q.GetW(), q.GetX(), q.GetY(), q.GetZ());
    world::SetWorldPose(world, e, pos, rot);

    auto *interp = world.TryGet<ecs::PhysicsInterpolationComponent>(e);
    if (!interp)
      interp = &world.Add<ecs::PhysicsInterpolationComponent>(e);
    if (!interp->valid) {
      interp->prev_pos = pos;
      interp->prev_rot = rot;
      interp->valid = true;
    }
    interp->curr_pos = pos;
    interp->curr_rot = rot;
    interp->interpolated = false;
  }
}

std::span<const ContactEvent> Scene::ContactEvents() const {
  if (!impl_ || !impl_->initialized)
    return {};
  return impl_->events;
}

std::span<const TriggerEvent> Scene::TriggerEvents() const {
  if (!impl_ || !impl_->initialized)
    return {};
  return impl_->trigger_events;
}

/* Ray casting & overlap queries */

bool Scene::RayCast(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                    RayHit &out_hit, const QueryFilter &filter) const {
  if (!impl_ || !impl_->initialized || max_distance <= 0.0f)
    return false;

  const f32 len_sq =
      direction.x * direction.x + direction.y * direction.y + direction.z * direction.z;
  if (!std::isfinite(len_sq) || len_sq < 1e-12f)
    return false;

  const f32 inv_len = 1.0f / std::sqrt(len_sq);
  const glm::vec3 dir = direction * (inv_len * max_distance);
  JPH::RRayCast ray{JPH::RVec3(origin.x, origin.y, origin.z), ToJph(dir)};
  JPH::RayCastResult hit;

  MaskBroadPhaseLayerFilter bp_filter(filter.layer_mask);
  MaskLayerFilter layer_filter(filter.layer_mask);
  QueryBodyFilter body_filter(&impl_->body_slots, filter.ignore_entity, filter.include_sensors);
  if (!impl_->physics->GetNarrowPhaseQuery().CastRay(ray, hit, bp_filter, layer_filter,
                                                     body_filter))
    return false;

  out_hit.entity = LookupEntity(impl_.get(), hit.mBodyID);
  out_hit.distance = hit.mFraction * max_distance;

  const JPH::RVec3 p = ray.GetPointOnRay(hit.mFraction);
  out_hit.point =
      glm::vec3(static_cast<f32>(p.GetX()), static_cast<f32>(p.GetY()), static_cast<f32>(p.GetZ()));

  out_hit.normal = {0, 0, 0};
  JPH::BodyLockRead lock(impl_->physics->GetBodyLockInterface(), hit.mBodyID);
  if (lock.Succeeded()) {
    out_hit.normal = ToGlm(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, p));
  }
  return true;
}

u32 Scene::RayCastAll(const glm::vec3 &origin, const glm::vec3 &direction, f32 max_distance,
                      std::span<RayHit> out_hits, const QueryFilter &filter) const {
  if (!impl_ || !impl_->initialized || max_distance <= 0.0f || out_hits.empty())
    return 0u;

  const f32 len_sq =
      direction.x * direction.x + direction.y * direction.y + direction.z * direction.z;
  if (!std::isfinite(len_sq) || len_sq < 1e-12f)
    return 0u;

  const f32 inv_len = 1.0f / std::sqrt(len_sq);
  const glm::vec3 dir = direction * (inv_len * max_distance);
  const JPH::RRayCast ray{JPH::RVec3(origin.x, origin.y, origin.z), ToJph(dir)};
  const JPH::RayCastSettings settings;
  JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;

  MaskBroadPhaseLayerFilter bp_filter(filter.layer_mask);
  MaskLayerFilter layer_filter(filter.layer_mask);
  QueryBodyFilter body_filter(&impl_->body_slots, filter.ignore_entity, filter.include_sensors);
  impl_->physics->GetNarrowPhaseQuery().CastRay(ray, settings, collector, bp_filter, layer_filter,
                                                body_filter);
  if (!collector.HadHit())
    return 0u;

  collector.Sort();

  u32 n = 0u;
  for (const JPH::RayCastResult &hit : collector.mHits) {
    if (n >= out_hits.size())
      break;

    const ecs::Entity e = LookupEntity(impl_.get(), hit.mBodyID);
    if (!e.IsValid())
      continue;

    RayHit &dst = out_hits[n++];
    dst.entity = e;
    dst.distance = hit.mFraction * max_distance;
    const JPH::RVec3 p = ray.GetPointOnRay(hit.mFraction);
    dst.point = glm::vec3(static_cast<f32>(p.GetX()), static_cast<f32>(p.GetY()),
                          static_cast<f32>(p.GetZ()));
    dst.normal = {0.0f, 0.0f, 0.0f};
    JPH::BodyLockRead lock(impl_->physics->GetBodyLockInterface(), hit.mBodyID);
    if (lock.Succeeded()) {
      dst.normal = ToGlm(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, p));
    }
  }
  return n;
}

bool Scene::SweepSphere(const glm::vec3 &origin, f32 radius, const glm::vec3 &direction,
                        f32 max_distance, RayHit &out_hit, const QueryFilter &filter) const {
  if (!IsInitialized() || radius <= 0.0f || max_distance <= 0.0f)
    return false;

  const f32 dir_len_sq =
      direction.x * direction.x + direction.y * direction.y + direction.z * direction.z;
  if (!std::isfinite(dir_len_sq) || dir_len_sq <= 1e-12f)
    return false;

  const f32 inv_len = 1.0f / std::sqrt(dir_len_sq);
  const glm::vec3 sweep = direction * (inv_len * max_distance);

  if (!std::isfinite(radius) || !std::isfinite(max_distance) || !std::isfinite(origin.x) ||
      !std::isfinite(origin.y) || !std::isfinite(origin.z))
    return false;
  const JPH::RShapeCast shape_cast = JPH::RShapeCast::sFromWorldTransform(
      impl_->unit_sphere, JPH::Vec3::sReplicate(radius),
      JPH::RMat44::sTranslation(JPH::RVec3(origin.x, origin.y, origin.z)), ToJph(sweep));

  JPH::ShapeCastSettings settings;
  JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;

  MaskBroadPhaseLayerFilter bp_filter(filter.layer_mask);
  MaskLayerFilter layer_filter(filter.layer_mask);
  QueryBodyFilter body_filter(&impl_->body_slots, filter.ignore_entity, filter.include_sensors);
  impl_->physics->GetNarrowPhaseQuery().CastShape(shape_cast, settings, JPH::RVec3::sZero(),
                                                  collector, bp_filter, layer_filter, body_filter);

  if (!collector.HadHit())
    return false;

  const JPH::ShapeCastResult &hit = collector.mHit;
  out_hit.entity = LookupEntity(impl_.get(), hit.mBodyID2);
  out_hit.point = ToGlm(hit.mContactPointOn2);
  out_hit.normal = hit.mPenetrationAxis.LengthSq() > 0.0f
                       ? ToGlm(-hit.mPenetrationAxis.Normalized())
                       : glm::vec3(0.0f);
  out_hit.distance = hit.mFraction * max_distance;
  return true;
}

u32 Scene::OverlapSphere(const glm::vec3 &center, f32 radius, std::span<ecs::Entity> out,
                         const QueryFilter &filter) const {
  if (!impl_ || !impl_->initialized || out.empty())
    return 0;

  if (!(radius > 0) || !std::isfinite(radius) || !std::isfinite(center.x) ||
      !std::isfinite(center.y) || !std::isfinite(center.z))
    return 0;
  JPH::CollideShapeSettings settings;
  JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;

  MaskBroadPhaseLayerFilter bp_filter(filter.layer_mask);
  MaskLayerFilter layer_filter(filter.layer_mask);
  QueryBodyFilter body_filter(&impl_->body_slots, filter.ignore_entity, filter.include_sensors);
  impl_->physics->GetNarrowPhaseQuery().CollideShape(
      impl_->unit_sphere, JPH::Vec3::sReplicate(radius),
      JPH::RMat44::sTranslation(JPH::RVec3(center.x, center.y, center.z)), settings,
      JPH::RVec3::sZero(), collector, bp_filter, layer_filter, body_filter);

  u32 n = 0;
  for (const JPH::CollideShapeResult &r : collector.mHits) {
    if (n >= out.size())
      break;

    const ecs::Entity e = LookupEntity(impl_.get(), r.mBodyID2);
    if (!e.IsValid())
      continue;

    /* Deduplicate */
    bool seen = false;
    for (u32 i = 0; i < n; ++i)
      if (out[i] == e) {
        seen = true;
        break;
      }

    if (!seen)
      out[n++] = e;
  }
  return n;
}

u32 Scene::OverlapBox(const glm::vec3 &center, const glm::vec3 &half_extents,
                      const glm::quat &rotation, std::span<ecs::Entity> out,
                      const QueryFilter &filter) const {
  if (!impl_ || !impl_->initialized || out.empty())
    return 0u;
  if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) ||
      !std::isfinite(half_extents.x) || !std::isfinite(half_extents.y) ||
      !std::isfinite(half_extents.z) || !(half_extents.x > 0.0f) || !(half_extents.y > 0.0f) ||
      !(half_extents.z > 0.0f))
    return 0u;

  const f32 qlen_sq = rotation.x * rotation.x + rotation.y * rotation.y + rotation.z * rotation.z +
                      rotation.w * rotation.w;
  const glm::quat q = (std::isfinite(qlen_sq) && qlen_sq > 1e-12f)
                          ? rotation * (1.0f / std::sqrt(qlen_sq))
                          : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

  JPH::CollideShapeSettings settings;
  JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;

  const JPH::RMat44 transform = JPH::RMat44::sRotationTranslation(
      JPH::Quat(q.x, q.y, q.z, q.w), JPH::RVec3(center.x, center.y, center.z));

  MaskBroadPhaseLayerFilter bp_filter(filter.layer_mask);
  MaskLayerFilter layer_filter(filter.layer_mask);
  QueryBodyFilter body_filter(&impl_->body_slots, filter.ignore_entity, filter.include_sensors);
  impl_->physics->GetNarrowPhaseQuery().CollideShape(
      impl_->unit_box, ToJph(half_extents), transform, settings, JPH::RVec3::sZero(), collector,
      bp_filter, layer_filter, body_filter);

  u32 n = 0u;
  for (const JPH::CollideShapeResult &r : collector.mHits) {
    if (n >= out.size())
      break;

    const ecs::Entity e = LookupEntity(impl_.get(), r.mBodyID2);
    if (!e.IsValid())
      continue;

    bool seen = false;
    for (u32 i = 0u; i < n; ++i) {
      if (out[i] == e) {
        seen = true;
        break;
      }
    }
    if (!seen)
      out[n++] = e;
  }
  return n;
}

/* Body manipulation (velocity, impulse, force, torque, kinematic move) */

void Scene::SetLinearVelocity(ecs::World &world, ecs::Entity e, const glm::vec3 &v) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().SetLinearVelocity(bid, ToJph(v));
}

glm::vec3 Scene::LinearVelocity(const ecs::World &world, ecs::Entity e) const {
  JPH::BodyID bid;
  if (!BodyFor(impl_.get(), world, e, bid))
    return {0, 0, 0};
  return ToGlm(impl_->physics->GetBodyInterface().GetLinearVelocity(bid));
}

void Scene::AddImpulse(ecs::World &world, ecs::Entity e, const glm::vec3 &impulse) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().AddImpulse(bid, ToJph(impulse));
}

void Scene::AddForce(ecs::World &world, ecs::Entity e, const glm::vec3 &force) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().AddForce(bid, ToJph(force));
}

void Scene::AddImpulseAt(ecs::World &world, ecs::Entity e, const glm::vec3 &impulse,
                         const glm::vec3 &point) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().AddImpulse(bid, ToJph(impulse),
                                                  JPH::RVec3(point.x, point.y, point.z));
}

void Scene::AddForceAt(ecs::World &world, ecs::Entity e, const glm::vec3 &force,
                       const glm::vec3 &point) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().AddForce(bid, ToJph(force),
                                                JPH::RVec3(point.x, point.y, point.z));
}

void Scene::AddTorque(ecs::World &world, ecs::Entity e, const glm::vec3 &torque) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().AddTorque(bid, ToJph(torque));
}

void Scene::SetAngularVelocity(ecs::World &world, ecs::Entity e, const glm::vec3 &omega) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid))
    impl_->physics->GetBodyInterface().SetAngularVelocity(bid, ToJph(omega));
}

glm::vec3 Scene::AngularVelocity(const ecs::World &world, ecs::Entity e) const {
  JPH::BodyID bid;
  if (!BodyFor(impl_.get(), world, e, bid))
    return {0.0f, 0.0f, 0.0f};
  return ToGlm(impl_->physics->GetBodyInterface().GetAngularVelocity(bid));
}

void Scene::MoveKinematic(ecs::World &world, ecs::Entity e, const glm::vec3 &target_pos,
                          const glm::quat &target_rot, f32 dt) {
  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid) && dt > 0.0f) {
    impl_->physics->GetBodyInterface().MoveKinematic(
        bid, JPH::RVec3(target_pos.x, target_pos.y, target_pos.z),
        JPH::Quat(target_rot.x, target_rot.y, target_rot.z, target_rot.w), dt);
  }
}

void Scene::Teleport(ecs::World &world, ecs::Entity e, const glm::vec3 &position,
                     const glm::quat &rotation) {
  if (!impl_ || !impl_->initialized)
    return;

  JPH::BodyID bid;
  if (BodyFor(impl_.get(), world, e, bid)) {
    auto &bi = impl_->physics->GetBodyInterface();
    bi.SetPositionAndRotation(bid, JPH::RVec3(position.x, position.y, position.z),
                              JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w),
                              JPH::EActivation::Activate);
    bi.SetLinearAndAngularVelocity(bid, JPH::Vec3::sZero(), JPH::Vec3::sZero());
  }

  if (auto *cc = world.TryGet<ecs::CharacterControllerComponent>(e);
      cc && cc->character_id != ~0u && cc->character_id < impl_->characters.size() &&
      impl_->characters[cc->character_id]) {
    impl_->characters[cc->character_id]->SetPosition(
        JPH::RVec3(position.x, position.y, position.z));
    cc->velocity = {0.0f, 0.0f, 0.0f};
  }

  world::SetWorldPose(world, e, position, rotation);

  /* Snap the interpolation history - otherwise BeginFixedStep restores the old
     pose over this write and the renderer blends across the teleport. */
  if (auto *interp = world.TryGet<ecs::PhysicsInterpolationComponent>(e)) {
    interp->prev_pos = interp->curr_pos = position;
    interp->prev_rot = interp->curr_rot = rotation;
    interp->valid = true;
    interp->interpolated = false;
  }
}

void Scene::SetGravity(const glm::vec3 &gravity) {
  if (IsInitialized())
    impl_->physics->SetGravity(ToJph(gravity));
}

glm::vec3 Scene::Gravity() const {
  return IsInitialized() ? ToGlm(impl_->physics->GetGravity()) : glm::vec3(0.0f);
}

void Scene::OptimizeBroadPhase() {
  if (impl_ && impl_->initialized && impl_->physics)
    impl_->physics->OptimizeBroadPhase();
}

void Scene::ResetWorld(ecs::World &world) {
  if (!impl_ || !impl_->initialized)
    return;

  /* Drain in-flight background collider cooks before releasing bodies/shapes. */
  impl_->cooks.Wait();
  impl_->pending_cooks.clear();

  ClearAllJoints(*impl_);

  auto &bi = impl_->physics->GetBodyInterface();
  for (JPH::BodyID id : impl_->bodies) {
    if (bi.IsAdded(id))
      bi.RemoveBody(id);
    bi.DestroyBody(id);
  }

  impl_->bodies.clear();
  impl_->retired_scratch.clear();
  impl_->add_scratch.clear();
  impl_->active_scratch.clear();
  for (auto &c : impl_->characters)
    if (c)
      impl_->char_vs_char.Remove(c.GetPtr());
  impl_->characters.clear();
  impl_->character_owners.clear();
  impl_->free_characters.clear();
  std::fill(impl_->body_slots.begin(), impl_->body_slots.end(), BodySlot{});
  impl_->events.clear();
  impl_->trigger_events.clear();
  impl_->shape_cache.clear();
  impl_->pending_mesh_errors.clear();
  impl_->warned_character_rigidbody = false;

  if (impl_->contacts) {
    std::scoped_lock lock(impl_->contacts->mutex);
    impl_->contacts->staged.clear();
    impl_->contacts->staged_triggers.clear();
    impl_->contacts->active_triggers.clear();
  }

  /* Clear runtime IDs so bodies re-register next step */
  for (auto [e, rb] : world.View<ecs::RigidbodyComponent>())
    rb.body_id = ~0u;

  for (auto [e, cc] : world.View<ecs::CharacterControllerComponent>()) {
    cc.character_id = ~0u;
    cc.grounded = false;
    cc.velocity = {0.0f, 0.0f, 0.0f};
  }

  /* Invalidate pose history to avoid blending into the next session */
  for (auto [e, interp] : world.View<ecs::PhysicsInterpolationComponent>()) {
    interp.valid = false;
    interp.interpolated = false;
  }
}

/* Character controllers */

void Scene::UpdateCharacters(ecs::World &world, f32 dt) {
  if (!impl_ || !impl_->initialized || dt <= 0.0f)
    return;

  impl_->ReleaseStaleCharacters(world);

  for (auto [e, cc] : world.View<ecs::CharacterControllerComponent>()) {
    if (!cc.enabled) {
      if (cc.character_id != ~0u) {
        cc.character_id = ~0u;
        cc.grounded = false;
        /* Whoever moves the entity from now on must not be blended back to the old pose. */
        if (auto *interp = world.TryGet<ecs::PhysicsInterpolationComponent>(e))
          interp->valid = interp->interpolated = false;
      }
      continue;
    }
    if (!(cc.radius > 0) || !std::isfinite(cc.radius) || !(cc.half_height >= 0) ||
        !std::isfinite(cc.half_height))
      continue;
    /* Lazy creation */
    if (cc.character_id == ~0u) {
      JPH::RVec3 pos = JPH::RVec3::sZero();
      JPH::Quat rot = JPH::Quat::sIdentity();

      glm::vec3 wpos;
      glm::quat wrot;
      if (world::GetWorldPose(world, e, wpos, wrot)) {
        pos = JPH::RVec3(wpos.x, wpos.y, wpos.z);
        rot = JPH::Quat(wrot.x, wrot.y, wrot.z, wrot.w);
      }

      JPH::Ref<JPH::CharacterVirtualSettings> cs = new JPH::CharacterVirtualSettings();
      const auto capsule = JPH::CapsuleShapeSettings(cc.half_height, cc.radius).Create();
      if (!capsule.IsValid())
        continue;
      cs->mShape = PlaceShape(capsule.Get(), cc.offset, glm::vec3(0.0f));
      if (!cs->mShape)
        continue;
      const u8 init_layer = cc.layer < kMaxLayers ? cc.layer : 1u;
      /* Attach an inner rigid body so RayCast, RayCastAll, and SweepSphere
         can pick character controllers directly. */
      cs->mInnerBodyShape = cs->mShape;
      cs->mInnerBodyLayer = static_cast<JPH::ObjectLayer>(init_layer);
      cs->mMaxSlopeAngle = cc.max_slope;
      cs->mUp = JPH::Vec3::sAxisY();
      cs->mEnhancedInternalEdgeRemoval = cc.enhanced_internal_edge_removal;

      JPH::Ref<JPH::CharacterVirtual> ch_ref =
          new JPH::CharacterVirtual(cs, pos, rot, PackEntity(e), impl_->physics.get());
      ch_ref->SetCharacterVsCharacterCollision(&impl_->char_vs_char);
      impl_->char_vs_char.Add(ch_ref.GetPtr());
      const JPH::BodyID inner_bid = ch_ref->GetInnerBodyID();
      if (!inner_bid.IsInvalid()) {
        SetBodySlot(impl_->body_slots, inner_bid, e);
        impl_->physics->GetBodyInterfaceNoLock().SetUserData(inner_bid, PackEntity(e));
      }

      /* Reuse a freed slot when available so the vector doesn't grow unbounded.
       */
      u32 id;
      if (!impl_->free_characters.empty()) {
        id = impl_->free_characters.back();
        impl_->free_characters.pop_back();
        impl_->characters[id] = ch_ref;
        impl_->character_owners[id] = e;
      } else {
        id = static_cast<u32>(impl_->characters.size());
        impl_->characters.push_back(ch_ref);
        impl_->character_owners.push_back(e);
      }
      cc.character_id = id;
      cc.grounded = false;
    }

    if (cc.character_id >= impl_->characters.size() || !impl_->characters[cc.character_id])
      continue;
    JPH::CharacterVirtual *ch = impl_->characters[cc.character_id];

    const u8 layer = cc.layer < kMaxLayers ? cc.layer : 1u;

    /* Dynamic crouch / stand capsule resize with ceiling clearance check.
       Keep the bottom of the capsule planted on the floor by shifting Y by
       -(stand_hh - crouch_hh) on crouch and +(stand_hh - crouch_hh) on stand.
       On stand, shift before SetShape so clearance is tested at floor level
       rather than penetrating the floor, and revert if blocked. */
    if (cc.want_crouch != cc.is_crouching) {
      const f32 stand_hh = std::max(0.05f, cc.half_height);
      const f32 crouch_hh = std::max(0.05f, cc.crouch_half_height);
      const f32 target_hh = cc.want_crouch ? crouch_hh : stand_hh;
      const f32 hh_delta = stand_hh - crouch_hh;
      if (!std::isfinite(target_hh))
        continue;
      const auto capsule = JPH::CapsuleShapeSettings(target_hh, cc.radius).Create();
      if (!capsule.IsValid())
        continue;
      const bool feet_at_origin = cc.offset.y > 0.0f;
      glm::vec3 target_offset = cc.offset;
      if (feet_at_origin && cc.want_crouch)
        target_offset.y = std::max(0.0f, target_offset.y - hh_delta);
      const auto target_shape = PlaceShape(capsule.Get(), target_offset, glm::vec3(0.0f));
      if (!target_shape)
        continue;
      const JPH::RVec3 old_pos = ch->GetPosition();
      if (!feet_at_origin && !cc.want_crouch) {
        ch->SetPosition(old_pos + JPH::RVec3(0.0f, hh_delta, 0.0f));
      }
      if (ch->SetShape(target_shape, 1.5f * impl_->physics->GetPhysicsSettings().mPenetrationSlop,
                       impl_->physics->GetDefaultBroadPhaseLayerFilter(layer),
                       impl_->physics->GetDefaultLayerFilter(layer), {}, {}, *impl_->temp_alloc)) {
        ch->SetInnerBodyShape(target_shape);
        if (!feet_at_origin && cc.want_crouch) {
          ch->SetPosition(old_pos - JPH::RVec3(0.0f, hh_delta, 0.0f));
        }
        cc.is_crouching = cc.want_crouch;
      } else if (!feet_at_origin && !cc.want_crouch) {
        ch->SetPosition(old_pos);
      }
    }

    const JPH::Vec3 gravity = impl_->physics->GetGravity() * cc.gravity_factor;
    const bool was_grounded =
        (ch->GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround);
    if (was_grounded && cc.velocity.y <= 0.0f)
      cc.velocity.y = 0.0f;
    else
      cc.velocity.y += gravity.GetY() * dt;

    const JPH::Vec3 gvel = was_grounded ? ch->GetGroundVelocity() : JPH::Vec3::sZero();
    const glm::vec3 total_vel =
        cc.velocity + cc.root_motion_velocity + glm::vec3(gvel.GetX(), gvel.GetY(), gvel.GetZ());
    cc.root_motion_velocity = glm::vec3(0.0f);
    ch->SetLinearVelocity(ToJph(total_vel));

    JPH::CharacterVirtual::ExtendedUpdateSettings us;
    us.mStickToFloorStepDown = JPH::Vec3(0.0f, -cc.step_height, 0.0f);
    us.mWalkStairsStepUp = JPH::Vec3(0.0f, cc.step_height, 0.0f);

    ch->ExtendedUpdate(dt, gravity, us, impl_->physics->GetDefaultBroadPhaseLayerFilter(layer),
                       impl_->physics->GetDefaultLayerFilter(layer), {}, {}, *impl_->temp_alloc);

    cc.grounded = (ch->GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround);
    if (cc.grounded) {
      cc.coyote_timer = cc.coyote_time;
      const JPH::Vec3 gn = ch->GetGroundNormal();
      const JPH::Vec3 gv = ch->GetGroundVelocity();
      cc.ground_normal = glm::vec3(gn.GetX(), gn.GetY(), gn.GetZ());
      cc.ground_velocity = glm::vec3(gv.GetX(), gv.GetY(), gv.GetZ());
    } else {
      cc.coyote_timer = std::max(0.0f, cc.coyote_timer - dt);
      cc.ground_normal = glm::vec3(0.0f, 1.0f, 0.0f);
      cc.ground_velocity = glm::vec3(0.0f);
    }

    /* Write back position (rotation is unchanged) */
    glm::vec3 wpos;
    glm::quat wrot;
    if (world::GetWorldPose(world, e, wpos, wrot)) {
      const JPH::RVec3 p = ch->GetPosition();
      world::SetWorldPose(world, e,
                          glm::vec3(static_cast<f32>(p.GetX()), static_cast<f32>(p.GetY()),
                                    static_cast<f32>(p.GetZ())),
                          wrot);
    }
  }
}

/* Fixed-step pose interpolation */

void Scene::BeginFixedStep(ecs::World &world) {
  for (auto [e, interp] : world.View<ecs::PhysicsInterpolationComponent>()) {
    if (!interp.valid)
      continue;
    /* Undo visual interpolation only when ApplyTransformInterpolation actually
       wrote a blended pose; settled/sleeping bodies skip SetWorldPose. */
    if (interp.interpolated) {
      world::SetWorldPose(world, e, interp.curr_pos, interp.curr_rot);
      interp.interpolated = false;
    }
    interp.prev_pos = interp.curr_pos;
    interp.prev_rot = interp.curr_rot;
  }
}

void Scene::EndFixedStep(ecs::World &world) {
  if (!impl_)
    return;

  const auto capture = [&world](ecs::Entity e) {
    glm::vec3 wpos;
    glm::quat wrot;
    if (!world::GetWorldPose(world, e, wpos, wrot))
      return;

    auto *interp = world.TryGet<ecs::PhysicsInterpolationComponent>(e);
    if (!interp)
      interp = &world.Add<ecs::PhysicsInterpolationComponent>(e);

    if (!interp->valid) {
      /* First capture: snap, don't interpolate from zero */
      interp->prev_pos = wpos;
      interp->prev_rot = wrot;
      interp->valid = true;
    }
    interp->curr_pos = wpos;
    interp->curr_rot = wrot;
    interp->interpolated = false;
  };

  /* Collect entities before calling capture() so world.Add<PhysicsInterpolationComponent>
     never performs a structural archetype move inside an active Query::Iterator loop. */
  auto &to_capture = impl_->capture_scratch;
  to_capture.clear();

  /* Awake dynamic rigidbodies already captured their pose in StepSimulation
     directly from Jolt's active list; only seed newly spawned sleeping bodies
     here so sleeping bodies never pay for DecomposeTRS. */
  for (auto [e, rb] : world.View<ecs::RigidbodyComponent>()) {
    if (rb.body_id == ~0u || rb.motion_type == ecs::MotionType::Static)
      continue;
    if (const auto *interp = world.TryGet<ecs::PhysicsInterpolationComponent>(e);
        interp && interp->valid)
      continue;
    to_capture.push_back(e);
  }
  for (auto [e, cc] : world.View<ecs::CharacterControllerComponent>()) {
    if (cc.character_id == ~0u)
      continue;
    to_capture.push_back(e);
  }

  for (const ecs::Entity e : to_capture) {
    capture(e);
  }
}

void Scene::StepFixed(ecs::World &world, f32 dt, i32 collision_steps, bool deterministic) {
  if (!IsInitialized())
    return;
  if (impl_->deterministic_mode != deterministic) {
    JPH::PhysicsSettings settings = impl_->physics->GetPhysicsSettings();
    settings.mDeterministicSimulation = deterministic;
    impl_->physics->SetPhysicsSettings(settings);
    impl_->deterministic_mode = deterministic;
  }
  if (deterministic)
    impl_->cooks.Wait();
  BeginFixedStep(world);
  StepSimulation(world, dt, collision_steps);
  UpdateCharacters(world, dt);
  EndFixedStep(world);
}

} /* namespace mosaic::physics */
