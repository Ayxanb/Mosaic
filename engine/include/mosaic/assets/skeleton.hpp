#pragma once

// Skeleton + animation asset types: the bind-pose skeleton (bones, inverse
// binds) and the keyframed AnimationClip / JointTrack data the CPU sampler
// poses each frame.

#include <mosaic/base/defines.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace mosaic::assets {

/// Keys of one animated joint. Each stream has its own timestamps, in seconds, because exporters
/// emit different key counts per stream. An empty stream is not animated.
struct JointTrack {
  u32 joint_index = 0;
  std::vector<f32> pos_times; // seconds, parallel to positions
  std::vector<f32> rot_times; // seconds, parallel to rotations
  std::vector<f32> scl_times; // seconds, parallel to scales
  std::vector<glm::vec3> positions;
  std::vector<glm::quat> rotations;
  std::vector<glm::vec3> scales;
};

/// Marker that fires when playback crosses `time`.
struct AnimationEvent {
  /// Seconds from clip start.
  f32 time = 0.0f;
  std::string name;    // e.g. "footstep", "hit", "swing"
  std::string payload; // optional data (bone name, SFX path, etc.)
};

struct AnimationClip {
  std::string name;
  f32 duration = 0.0f; // seconds
  std::vector<JointTrack> tracks;
  std::vector<AnimationEvent> events; // may be empty - events are optional
};

/// Decomposed local bind pose of one joint.
struct BindTrs {
  glm::vec3 t{0.0f};
  glm::quat r{1.0f, 0.0f, 0.0f, 0.0f};
  glm::vec3 s{1.0f};
};

/// Lets concurrent const calls fill SkeletonAsset's TRS cache while the asset stays copyable;
/// copies and moves start with the cache marked stale.
struct BindTrsCacheLock {
  mutable std::mutex mutex;
  mutable std::atomic<bool> ready{false};

  BindTrsCacheLock() noexcept = default;
  BindTrsCacheLock(const BindTrsCacheLock &) noexcept : ready(false) {}
  BindTrsCacheLock &operator=(const BindTrsCacheLock &) noexcept {
    ready.store(false, std::memory_order_release);
    return *this;
  }
  BindTrsCacheLock(BindTrsCacheLock &&) noexcept : ready(false) {}
  BindTrsCacheLock &operator=(BindTrsCacheLock &&) noexcept {
    ready.store(false, std::memory_order_release);
    return *this;
  }
};

/// Parallel arrays indexed by joint. parent_indices is -1 for roots, and inverse_bind_matrices take
/// mesh space to joint space.
struct SkeletonAsset {
  std::vector<std::string> joint_names;
  std::vector<i32> parent_indices;
  std::vector<glm::mat4> inverse_bind_matrices;
  /// Local transforms of the bind pose.
  std::vector<glm::mat4> local_bind_poses;

  /// Per joint, the product of the non-bone nodes (armature, wrapper, helpers) between it and its
  /// parent joint. Prepended to the local pose so the bone-only chain reproduces the node-global
  /// transform the inverse binds expect.
  std::vector<glm::mat4> node_prefix;

  /// Applied after the joints: takes out a transform of the root that the inverse binds leave out.
  /// Identity for glTF, whose inverse binds include all nodes above a joint.
  glm::mat4 global_inverse{1.0f};

  /// Filled by EnsureBindTrsCache, guarded by bind_trs_lock.
  mutable std::vector<BindTrs> bind_trs_cache;
  mutable BindTrsCacheLock bind_trs_lock;

  [[nodiscard]] u32 JointCount() const noexcept { return static_cast<u32>(joint_names.size()); }

  /// Call after editing local_bind_poses. Must not overlap use of a reference returned by
  /// EnsureBindTrsCache.
  void InvalidateBindTrsCache() const noexcept {
    std::lock_guard<std::mutex> lock(bind_trs_lock.mutex);
    bind_trs_lock.ready.store(false, std::memory_order_release);
    bind_trs_cache.clear();
  }

  /// TRS form of local_bind_poses, built on first use. Safe to call concurrently.
  [[nodiscard]] const std::vector<BindTrs> &EnsureBindTrsCache() const {
    const u32 jc = JointCount();
    if (bind_trs_lock.ready.load(std::memory_order_acquire) && bind_trs_cache.size() == jc) {
      return bind_trs_cache;
    }
    std::lock_guard<std::mutex> lock(bind_trs_lock.mutex);
    if (bind_trs_cache.size() != jc) {
      std::vector<BindTrs> built(jc);
      for (u32 j = 0; j < jc; ++j) {
        const glm::mat4 bp = local_bind_poses.size() > j ? local_bind_poses[j] : glm::mat4(1.0f);
        glm::vec3 s = {glm::length(glm::vec3(bp[0])), glm::length(glm::vec3(bp[1])),
                       glm::length(glm::vec3(bp[2]))};
        const glm::vec3 ss = {s.x > 1e-7f ? s.x : 1.0f, s.y > 1e-7f ? s.y : 1.0f,
                              s.z > 1e-7f ? s.z : 1.0f};
        glm::mat3 rot_m{glm::vec3(bp[0]) / ss.x, glm::vec3(bp[1]) / ss.y, glm::vec3(bp[2]) / ss.z};
        if (glm::determinant(rot_m) < 0.0f) {
          s.x = -s.x;
          rot_m[0] = -rot_m[0];
        }
        built[j].t = glm::vec3(bp[3]);
        built[j].r = glm::quat_cast(rot_m);
        built[j].s = s;
      }
      bind_trs_cache = std::move(built);
    }
    bind_trs_lock.ready.store(true, std::memory_order_release);
    return bind_trs_cache;
  }
};

} // namespace mosaic::assets
