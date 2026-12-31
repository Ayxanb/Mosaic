#pragma once

/* Internal contract between the physics TUs (physics_system.cpp,
   scene.cpp, physics_shapes.cpp). Src-local on purpose. */

#include <mosaic/physics/components.hpp>
#include <mosaic/physics/physics_events.hpp>
#include <mosaic/physics/scene.hpp>

/* clang-format off */
#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystem.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyType.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
/* clang-format on */

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mosaic::physics::detail {

/* entity -> u64 packing */
inline u64 PackEntity(ecs::Entity e) { return (static_cast<u64>(e.version) << 32) | e.index; }
inline ecs::Entity UnpackEntity(u64 ud) {
  ecs::Entity e;
  e.index = static_cast<u32>(ud & 0xFFFFFFFFu);
  e.version = static_cast<u32>(ud >> 32);
  return e;
}

inline u64 PackBodyPair(u32 a, u32 b) {
  const u32 lo = a < b ? a : b;
  const u32 hi = a < b ? b : a;
  return (static_cast<u64>(lo) << 32) | hi;
}

/* Flat O(1) BodyID -> Entity slot indexed by JPH::BodyID::GetIndex(), validated
   by the full 32-bit index+sequence value so recycled indices never alias. */
struct BodySlot {
  u32 full_id = ~0u;
  ecs::Entity entity = ecs::InvalidEntity;
};

inline ecs::Entity LookupBodySlot(const std::vector<BodySlot> &slots, JPH::BodyID bid) noexcept {
  const u32 idx = bid.GetIndex();
  if (idx >= slots.size())
    return ecs::InvalidEntity;
  const BodySlot &slot = slots[idx];
  return slot.full_id == bid.GetIndexAndSequenceNumber() ? slot.entity : ecs::InvalidEntity;
}

inline void SetBodySlot(std::vector<BodySlot> &slots, JPH::BodyID bid, ecs::Entity e) noexcept {
  const u32 idx = bid.GetIndex();
  if (idx < slots.size()) {
    slots[idx].full_id = bid.GetIndexAndSequenceNumber();
    slots[idx].entity = e;
  }
}

inline void ClearBodySlot(std::vector<BodySlot> &slots, JPH::BodyID bid) noexcept {
  const u32 idx = bid.GetIndex();
  if (idx < slots.size() && slots[idx].full_id == bid.GetIndexAndSequenceNumber()) {
    slots[idx].full_id = ~0u;
    slots[idx].entity = ecs::InvalidEntity;
  }
}

/* glm -> Jolt vector / quaternion */
inline JPH::Vec3 ToJph(const glm::vec3 &v) { return {v.x, v.y, v.z}; }
inline glm::vec3 ToGlm(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }

/* Stages contact and trigger/sensor events for later publishing */
struct ContactListenerImpl final : JPH::ContactListener {
  struct ActiveTrigger {
    ecs::Entity trigger_entity = ecs::InvalidEntity;
    ecs::Entity other_entity = ecs::InvalidEntity;
    u32 subshape_count = 0u;
    bool both_sensors = false;
  };

  std::mutex mutex;
  std::vector<ContactEvent> staged;
  std::vector<TriggerEvent> staged_triggers;
  std::unordered_map<u64, ActiveTrigger> active_triggers;
  const std::vector<BodySlot> *body_slots = nullptr; /* flat BodyID index -> Entity */

  void OnContactAdded(const JPH::Body &b1, const JPH::Body &b2,
                      const JPH::ContactManifold &manifold, JPH::ContactSettings &) override {
    const ecs::Entity e1 = UnpackEntity(b1.GetUserData());
    const ecs::Entity e2 = UnpackEntity(b2.GetUserData());
    const bool s1 = b1.IsSensor();
    const bool s2 = b2.IsSensor();

    ContactEvent ev;
    ev.a = e1;
    ev.b = e2;
    ev.type = ContactType::Begin;
    ev.either_sensor = s1 || s2;

    if (manifold.mRelativeContactPointsOn1.size() > 0) {
      const JPH::RVec3 p = manifold.GetWorldSpaceContactPointOn1(0);
      ev.point = glm::vec3(static_cast<f32>(p.GetX()), static_cast<f32>(p.GetY()),
                           static_cast<f32>(p.GetZ()));
    }
    ev.normal = glm::vec3(manifold.mWorldSpaceNormal.GetX(), manifold.mWorldSpaceNormal.GetY(),
                          manifold.mWorldSpaceNormal.GetZ());
    if (manifold.mRelativeContactPointsOn1.size() > 0) {
      const JPH::RVec3 at = manifold.GetWorldSpaceContactPointOn1(0);
      const JPH::Vec3 closing = b1.GetPointVelocity(at) - b2.GetPointVelocity(at);
      ev.speed = std::max(0.0f, closing.Dot(manifold.mWorldSpaceNormal));
    }

    std::scoped_lock lock(mutex);
    staged.push_back(ev);

    if (s1 || s2) {
      const u64 pair_key = PackBodyPair(b1.GetID().GetIndexAndSequenceNumber(),
                                        b2.GetID().GetIndexAndSequenceNumber());
      auto it = active_triggers.find(pair_key);
      if (it == active_triggers.end()) {
        const ecs::Entity trig = s1 ? e1 : e2;
        const ecs::Entity other = s1 ? e2 : e1;
        active_triggers.emplace(pair_key, ActiveTrigger{trig, other, 1u, s1 && s2});
        staged_triggers.push_back(TriggerEvent{trig, other, TriggerPhase::Enter});
        if (s1 && s2) {
          staged_triggers.push_back(TriggerEvent{other, trig, TriggerPhase::Enter});
        }
      } else {
        ++it->second.subshape_count;
      }
    }
  }

  std::unordered_set<u64> persisted_triggers_this_step;

  void OnContactPersisted(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &,
                          JPH::ContactSettings &) override {
    const bool s1 = b1.IsSensor();
    const bool s2 = b2.IsSensor();
    if (!s1 && !s2)
      return;

    const u64 pair_key = PackBodyPair(b1.GetID().GetIndexAndSequenceNumber(),
                                      b2.GetID().GetIndexAndSequenceNumber());
    const ecs::Entity e1 = UnpackEntity(b1.GetUserData());
    const ecs::Entity e2 = UnpackEntity(b2.GetUserData());
    const ecs::Entity trig = s1 ? e1 : e2;
    const ecs::Entity other = s1 ? e2 : e1;

    std::scoped_lock lock(mutex);
    if (!persisted_triggers_this_step.insert(pair_key).second)
      return;
    staged_triggers.push_back(TriggerEvent{trig, other, TriggerPhase::Stay});
    if (s1 && s2) {
      staged_triggers.push_back(TriggerEvent{other, trig, TriggerPhase::Stay});
    }
  }

  void OnContactRemoved(const JPH::SubShapeIDPair &pair) override {
    const u32 id1 = pair.GetBody1ID().GetIndexAndSequenceNumber();
    const u32 id2 = pair.GetBody2ID().GetIndexAndSequenceNumber();
    const u64 pair_key = PackBodyPair(id1, id2);

    ContactEvent ev;
    ev.type = ContactType::End;
    if (body_slots) {
      ev.a = LookupBodySlot(*body_slots, pair.GetBody1ID());
      ev.b = LookupBodySlot(*body_slots, pair.GetBody2ID());
    }

    std::scoped_lock lock(mutex);
    auto trig_it = active_triggers.find(pair_key);
    if (trig_it != active_triggers.end()) {
      ev.either_sensor = true;
      if (trig_it->second.subshape_count > 1u) {
        --trig_it->second.subshape_count;
      } else {
        const ActiveTrigger info = trig_it->second;
        active_triggers.erase(trig_it);
        staged_triggers.push_back(
            TriggerEvent{info.trigger_entity, info.other_entity, TriggerPhase::Exit});
        if (info.both_sensors) {
          staged_triggers.push_back(
              TriggerEvent{info.other_entity, info.trigger_entity, TriggerPhase::Exit});
        }
      }
    }

    if (ev.a.IsValid() || ev.b.IsValid())
      staged.push_back(ev);
  }
};

/* Active Jolt constraint synced from an entity's JointComponent */
struct ActiveJoint {
  JPH::Ref<JPH::TwoBodyConstraint> constraint;
  JPH::BodyID body_a;
  JPH::BodyID body_b;         /* invalid BodyID when constrained to world */
  ecs::JointComponent config; /* what the constraint was last given */
};

/* Per-scene physics state */
struct State {
  std::unique_ptr<JPH::TempAllocatorImpl> temp_alloc;
  std::unique_ptr<JPH::JobSystem> job_system;
  std::unique_ptr<JPH::BroadPhaseLayerInterfaceTable> bp_iface;
  std::unique_ptr<JPH::ObjectLayerPairFilterTable> obj_pair;
  std::unique_ptr<JPH::PhysicsSystem> physics;
  std::unique_ptr<ContactListenerImpl> contacts;

  std::vector<JPH::BodyID> bodies;
  /* Reused each step so the hot loops never allocate: bodies retired or created
     this step (batch-inserted via AddBodiesPrepare) and the active-body set
     read back. */
  std::vector<JPH::BodyID> retired_scratch;
  std::vector<JPH::BodyID> add_scratch;
  JPH::BodyIDVector active_scratch;
  std::vector<ecs::Entity> capture_scratch;
  std::vector<JPH::Ref<JPH::CharacterVirtual>> characters;
  /* Parallel to `characters`: the entity owning each slot (InvalidEntity =
     freed). Lets UpdateCharacters release CharacterVirtuals whose entity died
     and recycle the slot via free_characters, so existing character_id indices
     stay stable. */
  std::vector<ecs::Entity> character_owners;
  std::vector<u32> free_characters;
  std::vector<BodySlot> body_slots;
  std::unordered_map<u64, ActiveJoint> joints; /* PackEntity(owner) -> joint */
  /* Rejects two bodies of the same non-zero ColliderComponent::collision_group. */
  JPH::Ref<JPH::GroupFilterTable> same_group;
  std::vector<ContactEvent> events;
  std::vector<TriggerEvent> trigger_events;
  std::unordered_map<u64, JPH::ShapeRefC> shape_cache;
  std::unordered_set<u64> pending_mesh_errors;

  /* Reusable unit query shapes (scaled via inShapeScale on CastShape /
     CollideShape so queries never heap-allocate shapes). */
  JPH::ShapeRefC unit_sphere;
  JPH::ShapeRefC unit_box;

  std::string layer_names[kMaxLayers] = {"World",  "Default", "Layer2", "Layer3",
                                         "Layer4", "Layer5",  "Layer6", "Layer7"};

  bool deterministic_mode = false;
  bool initialized = false;
};

/* Compiled configuration string from vendor_jolt (defined in jolt_impl.cpp). */
const char *GetJoltLibraryConfigurationString() noexcept;

/* Shape cooking (defined in physics_shapes.cpp) */
JPH::ShapeRefC CookColliderGeometry(const ecs::MeshColliderComponent &, const glm::vec3 &);

/* Wrap a shape with a local offset / rotation. Identity transforms return the
 * inner shape directly. */
JPH::ShapeRefC PlaceShape(JPH::ShapeRefC inner, const glm::vec3 &offset,
                          const glm::vec3 &rotation_euler);

/* Create Jolt shape from a ColliderComponent. */
JPH::ShapeRefC MakeShape(State &state, ecs::World &world, ecs::Entity e,
                         const ecs::ColliderComponent &col);

} /* namespace mosaic::physics::detail */
