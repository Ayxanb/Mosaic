#pragma once

// Animation node graph - the authoring asset, the compiled definition, the
// per-instance context, and the evaluator. Everything is a node producing a
// local-space Pose in a DAG rooted at a single Result node; AnimGraphAsset
// compiles once into an immutable, topologically sorted AnimGraphDef and ticks
// per entity through an ECS-free AnimGraphContext.

#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/inertialization.hpp>
#include <mosaic/animation/montage_types.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/core/module_id.hpp>

#include <glm/glm.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::animation {

/// Joint-local forward of glTF and Mixamo rigs, whose bind pose faces +Z. This is model data, not
/// the engine's -Z forward: set the axis explicitly for a rig authored otherwise.
inline constexpr glm::vec3 kImportedRigForward{0.0f, 0.0f, 1.0f};

enum class VarType : u8 { Float, Bool, Int, Trigger, Vec2, Vec3 };

struct AnimVar {
  std::string name;
  VarType type = VarType::Float;
  glm::vec4 default_value{0.0f}; // Float/Bool/Int in .x, Vec2 in .xy, Vec3 in .xyz
};

/// Serialized by ordinal: append new kinds, never reorder. LoadGraph rejects ordinals past the last
/// kind.
enum class NodeKind : u8 {
  Result = 0,
  ClipSampler,
  Blend,
  BlendSpace1D,
  BlendSpace2D,
  StateMachine,
  LayeredBlend,
  Additive,
  TwoBoneIK,
  FootIK,
  LookAt,
  RefPose,
  Fabrik,
};

struct BlendSample1D {
  std::string clip;
  f32 threshold = 0.0f;
};
struct BlendSample2D {
  std::string clip;
  f32 x = 0.0f;
  f32 y = 0.0f;
};

enum class TransitionMode : u8 {
  Inertialize,
  CrossFade,
  Frozen, // snap to target, hold last frame of previous (zero eval cost)
};

enum class Compare : u8 {
  Greater,
  Less,
  GreaterEqual,
  LessEqual,
  Equal,
  NotEqual, // float
  IsTrue,
  IsFalse,    // bool
  TriggerSet, // trigger
};

struct Condition {
  std::string var;
  Compare op = Compare::Greater;
  f32 value = 0.0f;
};

/// A state's pose is the StateMachine node's i-th pose input (states are parallel to inputs). When
/// sub_graph_index != U32_MAX, Compile inlines AnimGraphAsset::sub_graphs[sub_graph_index] into the
/// parent graph and wires the state's input to the sub-graph's result node. Nested sub-graphs can
/// themselves contain further nested sub-graphs (recursive inlining). Value-safe index avoids
/// raw-pointer dangling across vector reallocations and copies.
struct StateDesc {
  std::string name;

  StateDesc() = default;
  explicit StateDesc(std::string n, u32 sub_graph = U32_MAX)
      : name(std::move(n)), sub_graph_index(sub_graph) {}

  /// Index into owning AnimGraphAsset::sub_graphs when this state contains a nested state machine,
  /// or U32_MAX when none. Compile inlines it once and resets sub_graph_index to U32_MAX.
  u32 sub_graph_index = U32_MAX;
};

struct TransitionDesc {
  static constexpr u32 kAnyState = U32_MAX; // from == kAnyState -> from any state

  u32 from = kAnyState;              // source STATE index
  u32 to = 0;                        // target STATE index
  std::vector<Condition> conditions; // AND - all must hold to fire
  f32 duration = 0.15f;              // blend seconds
  f32 exit_time = 0.0f;              // normalized phase gate (ignored for Any)
  TransitionMode mode = TransitionMode::Inertialize;
};

struct BoneMaskEntry {
  std::string joint;
  f32 weight = 1.0f;
  bool include_descendants = true; // also weight the whole subtree
};
struct BoneMask {
  std::string name;
  f32 default_weight = 0.0f; // joints not listed
  std::vector<BoneMaskEntry> entries;
};

/// Resolve a named mask to a per-joint weight array against an actual skeleton.
MOSAIC_ANIMATION_API void ResolveBoneMask(const BoneMask &mask, const assets::SkeletonAsset &skel,
                                          std::vector<f32> &out_weights);

/// Layers are parallel to the node's inputs[1..] (inputs[0] is the base pose).
struct LayerDesc {
  std::string mask;       // bone mask name ("" = full body)
  std::string weight_var; // float weight in [0,1] ("" = 1)
  bool additive = false;  // additive layer (vs the bind pose) instead of override
};

/// One authored node. A single fat struct (rather than a class hierarchy) keeps the asset trivially
/// copyable and serializable; each kind reads the fields relevant to it.
struct GraphNode {
  NodeKind kind = NodeKind::ClipSampler;
  std::string name;

  /// Pose inputs as child node ids. Authoring stores original ids; Compile remaps them to
  /// sorted-array indices. Result uses inputs[0]; Blend uses inputs[0]=A, inputs[1]=B.
  std::vector<u32> inputs;

  /// Source playback (ClipSampler / BlendSpace).
  std::string clip; // ClipSampler clip name
  bool loop = true;
  f32 speed = 1.0f;

  /// Variable references by name ("" = unset).
  std::string x_var;      // BlendSpace1D / BlendSpace2D X axis
  std::string y_var;      // BlendSpace2D Y axis
  std::string weight_var; // Blend weight in [0,1] (out = lerp(A, B, weight))
  std::string rate_var;   // optional float multiplier on playback speed

  std::vector<BlendSample1D> samples_1d; // BlendSpace1D motion samples
  std::vector<BlendSample2D> samples_2d; // BlendSpace2D motion samples

  /// Source nodes sharing a non-empty sync group keep a common normalized phase (feet aligned
  /// across walk<->run etc.).
  std::string sync_group;

  /// When set on a source node, the root joint's motion is extracted from the clip (loop-aware)
  /// into the context's root-motion delta and stripped from the pose, so the entity moves through
  /// the world instead of the mesh sliding. Flag the locomotion source.
  bool root_motion = false;

  /// StateMachine: states are parallel to `inputs` (state i's pose = inputs[i]).
  std::vector<StateDesc> states;
  std::vector<TransitionDesc> transitions;
  u32 default_state = 0;

  /// LayeredBlend: layers parallel to inputs[1..] (inputs[0] = base).
  std::vector<LayerDesc> layers;

  /// Additive: inputs[0] is the base, inputs[1] the source taken relative to the bind pose,
  /// weight_var the alpha (1 if unset) and `mask` its bone mask. The fields after `mask` are IK and
  /// LookAt joint references and targets; unset weight_var means weight 1 (0 for Blend).
  std::string mask;                          // Additive bone mask name
  std::string joint_a;                       // TwoBoneIK root  / LookAt / FootIK left  hip
  std::string joint_b;                       // TwoBoneIK mid   /          FootIK left  knee
  std::string joint_c;                       // TwoBoneIK end   /          FootIK left  foot
  std::string joint_a2, joint_b2, joint_c2;  // FootIK right leg chain
  std::vector<std::string> chain_joints;     // Fabrik parent -> child chain (2 or more)
  std::string target_var;                    // vec3 model-space IK target / FootIK left  target
  std::string target_var2;                   // vec3 FootIK right target
  std::string pole_var;                      // vec3 model-space pole (TwoBoneIK)
  glm::vec3 look_axis = kImportedRigForward; // LookAt joint-local forward axis
  f32 look_max_angle_rad = 3.14159265f;      // LookAt cone half-angle, radians

  /// Fabrik solve budget and the end-effector distance that counts as reached.
  u32 fabrik_iterations = 10u;
  f32 fabrik_tolerance = 0.005f;

  /// FootIK locking: max drift before a planted foot unlocks, and the blend-out rate.
  f32 foot_lock_distance = 0.15f;
  f32 foot_unlock_speed = 8.0f;
};

/// Authoring form: nodes refer to each other by index into `nodes`.
struct AnimGraphAsset {
  std::vector<AnimVar> variables;
  std::vector<GraphNode> nodes;
  std::vector<BoneMask> masks;
  std::vector<AnimGraphAsset> sub_graphs; // value-owned nested sub-SM assets
  u32 result_node = 0;                    // authoring id of the Result node
};

/// Compiled graph, immutable after Compile and shareable between entities.
struct AnimGraphDef {
  std::vector<GraphNode> nodes; // topologically sorted: children before parents
  std::vector<AnimVar> variables;
  std::vector<BoneMask> masks;
  u32 result_index = 0; // index of the Result node in `nodes`
  u64 id = 0;           // unique per Compile(); 0 for a hand-built definition

  u32 NodeCount() const noexcept { return static_cast<u32>(nodes.size()); }
};

enum class IssueSeverity : u8 {
  Warning, // evaluates, but almost certainly not what the author meant
  Error,   // structurally broken - Compile refuses the graph
};

struct GraphIssue {
  IssueSeverity severity = IssueSeverity::Warning;
  u32 node = U32_MAX; // authoring node id (U32_MAX = graph-level)
  std::string message;
};

/// Full diagnostic sweep over an authoring asset: structural errors (bad inputs, cycles, broken
/// state machines) plus reference warnings (unknown or mistyped variables, unknown masks, empty
/// clips, transitions that fire instantly, unreachable states). Reference problems are warnings,
/// not errors, so a half-authored graph still compiles and previews.
MOSAIC_ANIMATION_API std::vector<GraphIssue> ValidateGraph(const AnimGraphAsset &asset);

/// Validate `asset` (rejecting on any Error-severity issue) and topologically sort it into an
/// immutable AnimGraphDef. Disconnected nodes are kept but never evaluated.
[[nodiscard]] MOSAIC_ANIMATION_API Result<AnimGraphDef> Compile(const AnimGraphAsset &asset);

struct NodeState {
  f32 phase = 0.0f; // normalized [0,1) playback phase for source nodes
};

/// Runtime state for a StateMachine node (one per node slot; only SM nodes use theirs).
struct SmRuntime {
  u32 current = U32_MAX; // current state (U32_MAX = not started)
  u32 prev = U32_MAX;    // source state during a cross-fade
  f32 state_time = 0.0f;
  f32 transition_time = 0.0f;
  f32 transition_dur = 0.0f; // 0 = not transitioning
  TransitionMode mode = TransitionMode::Inertialize;

  Inertializer inert;       // drives inertialized transitions
  Pose out_prev, out_prev2; // last two displayed poses (velocity)
  Pose frozen_pose;         // snapshot for Frozen-mode transitions
  f32 dt_prev = 0.0f;
  bool has_hist = false;
  bool pending_inert = false; // control fired an inertialize; output begins it
};

/// Per-entity evaluation state; not synchronized. Masks work only after Init, which the first
/// Evaluate performs. Variables and montages set before it are kept. Evaluate runs Init again,
/// resetting variables and montages, when the definition's id or node count changes.
struct AnimGraphContext {
  std::vector<glm::vec4> values;     // parallel to def.variables
  std::vector<u8> triggers;          // parallel to def.variables; auto-reset each Evaluate
  std::vector<NodeState> node_state; // parallel to def.nodes
  std::vector<SmRuntime> sm;         // sparse: one entry per StateMachine node
  std::vector<u32> node_to_sm_index; // parallel to def.nodes; U32_MAX for non-SM nodes
  std::vector<Pose> node_pose;       // scratch output per node (reused each frame)
  Pose output;                       // final pose written by Evaluate

  /// Root motion extracted from a root_motion-flagged source this frame (else stays zero / unset
  /// and the animation system falls back to a frame-to-frame estimate).
  glm::vec3 root_translation{0.0f};
  glm::quat root_rotation{1.0f, 0.0f, 0.0f, 0.0f};
  bool root_motion_set = false;

  /// Everything that fired this frame: clip events and montage cues, in firing order. Cleared at
  /// the start of the next update, so read it after UpdateAnimation() returns; a host that runs
  /// several updates per rendered frame should use OnNotify instead.
  std::vector<AnimNotify> notifies;

  /// Register a callback for notifies named `name` ("" matches all). Returns an id for
  /// RemoveNotifyDelegate. Callbacks run inside the update; they may add or remove delegates (an
  /// added one first hears the next notify) and play montages, but must not change the world's
  /// structure.
  using NotifyCb = std::function<void(const AnimNotify &)>;
  MOSAIC_ANIMATION_API u32 OnNotify(std::string_view name, NotifyCb cb);
  MOSAIC_ANIMATION_API void RemoveNotifyDelegate(u32 id);
  MOSAIC_ANIMATION_API void ClearNotifyDelegates();
  /// Per-module hot-reload teardown: drops exactly the delegates registered under `owner_module`;
  /// sibling modules' delegates survive.
  MOSAIC_ANIMATION_API void ClearNotifyDelegatesOfModule(u16 owner_module);
  MOSAIC_INLINE u32 NotifyDelegateCount() const {
    return static_cast<u32>(notify_delegates_.size());
  }

  /// Called by the evaluator and montage player: runs delegates, then appends to `notifies`.
  void FireNotify(AnimNotify notify);

  /// Transparent hashing so per-frame string_view probes avoid temporary std::string allocations.
  std::unordered_map<std::string, u32, base::TransparentStringHash, base::TransparentStringEqual>
      var_index;
  std::unordered_map<std::string, u32, base::TransparentStringHash, base::TransparentStringEqual>
      mask_index;
  std::vector<std::vector<f32>> mask_weights; // resolved, parallel to def.masks
  bool masks_resolved = false;
  std::unordered_map<std::string, f32, base::TransparentStringHash, base::TransparentStringEqual>
      sync_phase; // shared phase per sync group
  std::unordered_map<std::string, f32, base::TransparentStringHash, base::TransparentStringEqual>
      sync_prev_phase; // phase before this frame's sync-group step
  std::unordered_map<std::string, u8, base::TransparentStringHash, base::TransparentStringEqual>
      sync_ticked; // per-frame: group already advanced
  bool initialized = false;
  u64 def_id = 0; // AnimGraphDef::id of the last Init

  struct DelegateEntry {
    u32 id;
    std::string name; // empty = match all
    NotifyCb cb;
    u16 owner_module = kEngineModuleId;
  };
  std::vector<DelegateEntry> notify_delegates_;
  u32 next_delegate_id_ = 1;

  /// Sizes the state for `def` and seeds variable defaults. Call it again after the definition
  /// changes.
  MOSAIC_ANIMATION_API void Init(const AnimGraphDef &def);

  /// Once initialized, setters ignore unknown names. Getters return zero or false for them. SetBool
  /// stores 0 or 1 in the float.
  MOSAIC_ANIMATION_API void SetFloat(std::string_view name, f32 v);
  MOSAIC_ANIMATION_API void SetBool(std::string_view name, bool v);
  MOSAIC_ANIMATION_API void SetVec2(std::string_view name, glm::vec2 v);
  MOSAIC_ANIMATION_API void SetVec3(std::string_view name, glm::vec3 v);
  /// Set until a transition consumes it or the current Evaluate ends.
  MOSAIC_ANIMATION_API void SetTrigger(std::string_view name);
  MOSAIC_ANIMATION_API f32 GetFloat(std::string_view name) const;
  MOSAIC_ANIMATION_API bool GetBool(std::string_view name) const;
  MOSAIC_ANIMATION_API bool IsTriggerSet(std::string_view name) const;
  MOSAIC_ANIMATION_API glm::vec2 GetVec2(std::string_view name) const;
  MOSAIC_ANIMATION_API glm::vec3 GetVec3(std::string_view name) const;
  MOSAIC_ANIMATION_API i32 VarIndex(std::string_view name) const; // -1 if absent
  i32 SetIndex(std::string_view name); // VarIndex, adding a pending entry before Init

  [[nodiscard]] MOSAIC_INLINE SmRuntime *TrySmRuntime(u32 node_idx) noexcept {
    if (node_idx >= node_to_sm_index.size())
      return nullptr;
    const u32 sm_idx = node_to_sm_index[node_idx];
    return sm_idx < sm.size() ? &sm[sm_idx] : nullptr;
  }
  [[nodiscard]] MOSAIC_INLINE const SmRuntime *TrySmRuntime(u32 node_idx) const noexcept {
    if (node_idx >= node_to_sm_index.size())
      return nullptr;
    const u32 sm_idx = node_to_sm_index[node_idx];
    return sm_idx < sm.size() ? &sm[sm_idx] : nullptr;
  }

  /// Resolved per-joint weights for a named mask, or null for an unknown/empty name.
  MOSAIC_ANIMATION_API const std::vector<f32> *MaskByName(std::string_view name) const;

  /// Index of the named joint, or U32_MAX. Cached per context, so use one skeleton per context.
  MOSAIC_ANIMATION_API u32 JointIndexCached(const assets::SkeletonAsset &skel,
                                            std::string_view name);

  std::unordered_map<std::string, u32, base::TransparentStringHash, base::TransparentStringEqual>
      joint_cache; // name -> index, populated lazily

  /// Clip-name -> index cache, rebuilt only when the clip list changes (identity + count check in
  /// Evaluate - a per-frame rebuild dominated per-character CPU). In-place renames are not
  /// detected; reload the graph after authoring changes.
  std::unordered_map<std::string, i32, base::TransparentStringHash, base::TransparentStringEqual>
      clip_map;
  const void *clip_map_src = nullptr;
  u64 clip_map_count = 0;

  /// Per-frame active-node scratch (reachable-from-Result set), reused to stay allocation-free.
  std::vector<u8> active_scratch;

  /// Reused per-node evaluation temporaries (kept on the context so a steady-state frame does no
  /// heap allocation): blend-space sample weights + one sampled clip pose + the N-way accumulator,
  /// and the bind/delta pair a layered or additive node needs.
  std::vector<f32> bs_weights;
  Pose bs_sample;
  PoseAccumulator bs_accum;
  Pose layer_bind;
  Pose layer_delta;

  /// Per-entity foot-IK state and reusable IK scratch workspace.
  FootIKRunState foot_ik;
  IkWorkspace ik_workspace;
  FabrikConfig fabrik_scratch;

  /// Model-to-world transform used by FootIK to keep a planted foot fixed in the world while the
  /// character moves. Written by the host before the update; identity locks feet in model space.
  glm::mat4 character_world{1.0f};

  /// Montage / slot overlays played on top of the graph output (see montage.hpp). Per-context so
  /// characters never share montage state; montage_scratch is a reused sampling buffer so
  /// ApplyMontages does no per-frame heap allocation.
  std::vector<MontageSlot> montage_slots;
  Pose montage_scratch;
};

/// Advances the graph by `dt` seconds and writes ctx.output, initializing the context if needed.
/// `clips` is the entity's clip library; a source whose clip is missing shows the bind pose. The
/// clip name cache is keyed on the vector's storage and size.
MOSAIC_ANIMATION_API void Evaluate(const AnimGraphDef &def, AnimGraphContext &ctx,
                                   const assets::SkeletonAsset &skel,
                                   const std::vector<assets::AnimationClip> &clips, f32 dt);

/// Per-sample weights (parallel to `samples`), normalized to sum 1. 1D = bracketed lerp; 2D =
/// gradient-band (freeform) interpolation, resolving to a single clip on a sample point.
/// BlendSpace1D samples must be sorted by threshold (Compile() does this; direct callers must
/// either pre-sort or ensure thresholds are already in ascending order).
MOSAIC_ANIMATION_API void EvalBlendSpace1D(const std::vector<BlendSample1D> &samples, f32 x,
                                           std::vector<f32> &out_weights);
MOSAIC_ANIMATION_API void EvalBlendSpace2D(const std::vector<BlendSample2D> &samples, f32 x, f32 y,
                                           std::vector<f32> &out_weights);

/// Writes the graph as .animgraph JSON, replacing the file only once it is complete.
[[nodiscard]] MOSAIC_ANIMATION_API VoidResult SaveGraph(const AnimGraphAsset &asset, PathArg path);

/// Load an .animgraph through the mounted packs. Nested sub_graphs round-trip; an enum ordinal this
/// build does not know is an error, not a silent cast.
[[nodiscard]] MOSAIC_ANIMATION_API Result<AnimGraphAsset> LoadGraph(const Assets &assets,
                                                                    std::string_view virtual_path);

/// Replace the events of every clip named in an .animevents file. Format: [ { "clip": "Walk",
/// "events": [ { "time": 0.35, "name": "footstep", "payload": "left" } ] } ]. Clips are untouched
/// on error.
[[nodiscard]] MOSAIC_ANIMATION_API VoidResult LoadAnimationEvents(
    const Assets &assets, std::string_view virtual_path, std::vector<assets::AnimationClip> &clips);

} // namespace mosaic::animation
