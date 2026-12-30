#pragma once

// Animation-owned components: skeletal pose state, the clip-library direct
// player, and the node-based AnimGraph driver.

#include <memory>
#include <string>
#include <vector>

#include <mosaic/animation/anim_graph.hpp> // AnimGraphDef + AnimGraphContext
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/asset_guid.hpp>
#include <mosaic/math/math.hpp>

namespace mosaic::ecs {

/// CPU skeleton and pose history. Graphics owns GPU palette storage.
struct SkeletonComponent {
  assets::SkeletonAsset skeleton;
  std::vector<glm::mat4> current_palette;
  std::vector<glm::mat4> prev_palette;
  /// Where the mesh is drawn relative to its entity, for a mesh that is turned or shifted when it
  /// is drawn. Foot IK, foot placement and ragdolls need it to find the mesh in the world.
  glm::mat4 mesh_to_entity{1.0f};
};

} // namespace mosaic::ecs

namespace mosaic::ecs {

/// The entity's clip library + a simple direct player. When no AnimationGraphComponent is present
/// the animation system plays `current_clip`; when a graph is present it produces the pose instead
/// and the clips here are the graph's source library.
struct AnimatorComponent {
  std::vector<assets::AnimationClip> clips;
  assets::AssetRef source_model_path;
  u32 current_clip = 0;
  f32 time = 0.0f;
  f32 speed = 1.0f;
  bool looping = true;
  bool playing = true;

  /// Root motion: this frame's root-joint delta (translation + rotation). When apply_root_motion is
  /// set, the animation system extracts the delta and strips the in-place root motion from the
  /// pose. When apply_to_transform is true, RootMotionSystem advances TransformComponent directly;
  /// when false, it only writes world-space root_motion_velocity so a character controller or
  /// physics system can consume it cleanly.
  glm::vec3 root_motion_delta = glm::vec3(0.0f);
  glm::quat root_motion_rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  glm::vec3 root_motion_velocity{0.0f};
  bool apply_root_motion = false;
  bool apply_root_rotation = false;
  bool apply_to_transform = true;
  /// Runtime (not serialized).
  glm::vec3 prev_root_pos = glm::vec3(0.0f);
  glm::quat prev_root_rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
  bool has_prev_root = false;
};

} // namespace mosaic::ecs

MOSAIC_REFLECT_BEGIN(::mosaic::ecs::AnimatorComponent)
MOSAIC_REFLECT_FIELD_META(source_model_path, .asset = "mesh")
MOSAIC_REFLECT_FIELD(current_clip)
MOSAIC_REFLECT_FIELD(time)
MOSAIC_REFLECT_FIELD(speed)
MOSAIC_REFLECT_FIELD(looping)
MOSAIC_REFLECT_FIELD(playing)
MOSAIC_REFLECT_END()

namespace mosaic::ecs {

/// Drives the sibling AnimatorComponent's skeleton from a graph. Only graph_path is serialized;
/// `def` is the shared compiled graph and `context` this entity's state. Clear `loaded` to reload.
struct AnimationGraphComponent {
  assets::AssetRef graph_path;                        // .animgraph asset (serialized)
  std::shared_ptr<const animation::AnimGraphDef> def; // runtime: compiled, shared
  animation::AnimGraphContext context;                // runtime: live state + blackboard
  bool loaded = false;
  std::string load_error; // runtime: why the last load/compile failed ("" = ok)
  /// When true, skip graph evaluation and fall back to AnimatorComponent clip playback.
  bool paused = false;
};

} // namespace mosaic::ecs

// Only the .animgraph asset path persists; the loaded graph + live instance are runtime.
MOSAIC_REFLECT_BEGIN(::mosaic::ecs::AnimationGraphComponent)
MOSAIC_REFLECT_FIELD_META(graph_path, .asset = "animgraph")
MOSAIC_REFLECT_END()
