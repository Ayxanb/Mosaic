#include <mosaic/animation/anim_graph.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/core/json_reflect.hpp>

#include <format>
#include <utility>

namespace {

/* .animgraph wire mirror. Enum fields ride as i32 ordinals and vec3/vec4 as
   float arrays; the apply step range-checks and converts. The wire default of
   "kind" is 0 (Result), unlike GraphNode's C++ default. */
struct WVar {
  std::string name;
  i32 type = 0;
  std::vector<f32> value;
};
struct WSample1D {
  std::string clip;
  f32 threshold = 0.0f;
};
struct WSample2D {
  std::string clip;
  f32 x = 0.0f;
  f32 y = 0.0f;
};
struct WLayer {
  std::string mask;
  std::string weight_var;
  bool additive = false;
};
struct WState {
  std::string name;
  u32 sub_graph = U32_MAX; /* index into the owning graph's sub_graphs */
};
struct WCondition {
  std::string var;
  i32 op = 0;
  f32 value = 0.0f;
};
struct WTransition {
  u32 from = mosaic::animation::TransitionDesc::kAnyState;
  u32 to = 0;
  f32 duration = 0.15f;
  f32 exit_time = 0.0f;
  i32 mode = 0;
  std::vector<WCondition> conditions;
};
struct WNode {
  i32 kind = 0;
  std::string name;
  std::vector<u32> inputs;
  std::string clip;
  bool loop = true;
  f32 speed = 1.0f;
  std::string x_var;
  std::string y_var;
  std::string weight_var;
  std::string rate_var;
  std::string sync_group;
  bool root_motion = false;
  std::vector<WSample1D> samples_1d;
  std::vector<WSample2D> samples_2d;
  std::vector<WLayer> layers;
  std::vector<WState> states;
  std::vector<WTransition> transitions;
  u32 default_state = 0;
  std::string mask;
  std::string joint_a;
  std::string joint_b;
  std::string joint_c;
  std::string joint_a2;
  std::string joint_b2;
  std::string joint_c2;
  std::vector<std::string> chain_joints;
  std::string target_var;
  std::string target_var2;
  std::string pole_var;
  std::vector<f32> look_axis;
  f32 look_max_angle_rad = 3.14159265f;
  u32 fabrik_iterations = 10u;
  f32 fabrik_tolerance = 0.005f;
  f32 foot_lock_distance = 0.15f;
  f32 foot_unlock_speed = 8.0f;
};
struct WMaskEntry {
  std::string joint;
  f32 weight = 1.0f;
  bool include_descendants = true;
};
struct WMask {
  std::string name;
  f32 default_weight = 0.0f;
  std::vector<WMaskEntry> entries;
};
struct WGraph {
  i32 version = 1;
  u32 result_node = 0;
  std::vector<WVar> variables;
  std::vector<WNode> nodes;
  std::vector<WMask> masks;
  std::vector<WGraph> sub_graphs;
};

/* .animevents wire mirror: root is an ARRAY of these. */
struct WEvent {
  f32 time = 0.0f;
  std::string name;
  std::string payload;
};
struct WClipEvents {
  std::string clip;
  std::vector<WEvent> events;
};

} /* namespace */

MOSAIC_REFLECT_COMPONENT(WVar, name, type, value)
MOSAIC_REFLECT_COMPONENT(WSample1D, clip, threshold)
MOSAIC_REFLECT_COMPONENT(WSample2D, clip, x, y)
MOSAIC_REFLECT_COMPONENT(WLayer, mask, weight_var, additive)
MOSAIC_REFLECT_COMPONENT(WState, name, sub_graph)
MOSAIC_REFLECT_COMPONENT(WCondition, var, op, value)
MOSAIC_REFLECT_COMPONENT(WTransition, from, to, duration, exit_time, mode, conditions)
MOSAIC_REFLECT_COMPONENT(WNode, kind, name, inputs, clip, loop, speed, x_var, y_var, weight_var,
                         rate_var, sync_group, root_motion, samples_1d, samples_2d, layers, states,
                         transitions, default_state, mask, joint_a, joint_b, joint_c, joint_a2,
                         joint_b2, joint_c2, chain_joints, target_var, target_var2, pole_var,
                         look_axis, look_max_angle_rad, fabrik_iterations, fabrik_tolerance,
                         foot_lock_distance, foot_unlock_speed)
MOSAIC_REFLECT_COMPONENT(WMaskEntry, joint, weight, include_descendants)
MOSAIC_REFLECT_COMPONENT(WMask, name, default_weight, entries)
MOSAIC_REFLECT_COMPONENT(WGraph, version, result_node, variables, nodes, masks, sub_graphs)
MOSAIC_REFLECT_COMPONENT(WEvent, time, name, payload)
MOSAIC_REFLECT_COMPONENT(WClipEvents, clip, events)

namespace mosaic::animation {

/* .animgraph on-disk format version. Bump when the wire layout changes
   incompatibly; LoadGraph refuses anything newer (or non-positive), matching
   the engine's one-version read-window policy. */
constexpr i32 kGraphVersion = 2;

namespace {

/* Range-check a wire ordinal against the enum's last value. */
template <typename E>
[[nodiscard]] VoidResult ReadEnum(i32 ordinal, E last, std::string_view what, E &out) {
  if (ordinal < 0 || ordinal > static_cast<i32>(std::to_underlying(last)))
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, std::format("{} {} is out of range", what, ordinal)});
  out = static_cast<E>(ordinal);
  return {};
}

WNode NodeToWire(const GraphNode &n) {
  WNode w;
  w.kind = static_cast<i32>(n.kind);
  w.name = n.name;
  w.inputs = n.inputs;
  w.clip = n.clip;
  w.loop = n.loop;
  w.speed = n.speed;
  w.x_var = n.x_var;
  w.y_var = n.y_var;
  w.weight_var = n.weight_var;
  w.rate_var = n.rate_var;
  w.sync_group = n.sync_group;
  w.root_motion = n.root_motion;
  for (const BlendSample1D &s : n.samples_1d)
    w.samples_1d.push_back({s.clip, s.threshold});
  for (const BlendSample2D &s : n.samples_2d)
    w.samples_2d.push_back({s.clip, s.x, s.y});
  for (const LayerDesc &l : n.layers)
    w.layers.push_back({l.mask, l.weight_var, l.additive});
  for (const StateDesc &s : n.states)
    w.states.push_back({s.name, s.sub_graph_index});
  for (const TransitionDesc &t : n.transitions) {
    WTransition wt{t.from, t.to, t.duration, t.exit_time, static_cast<i32>(t.mode), {}};
    for (const Condition &c : t.conditions)
      wt.conditions.push_back({c.var, static_cast<i32>(c.op), c.value});
    w.transitions.push_back(std::move(wt));
  }
  w.default_state = n.default_state;
  w.mask = n.mask;
  w.joint_a = n.joint_a;
  w.joint_b = n.joint_b;
  w.joint_c = n.joint_c;
  w.joint_a2 = n.joint_a2;
  w.joint_b2 = n.joint_b2;
  w.joint_c2 = n.joint_c2;
  w.chain_joints = n.chain_joints;
  w.target_var = n.target_var;
  w.target_var2 = n.target_var2;
  w.pole_var = n.pole_var;
  w.look_axis = {n.look_axis.x, n.look_axis.y, n.look_axis.z};
  w.look_max_angle_rad = n.look_max_angle_rad;
  w.fabrik_iterations = n.fabrik_iterations;
  w.fabrik_tolerance = n.fabrik_tolerance;
  w.foot_lock_distance = n.foot_lock_distance;
  w.foot_unlock_speed = n.foot_unlock_speed;
  return w;
}

Result<GraphNode> NodeFromWire(const WNode &w) {
  GraphNode n;
  MOSAIC_TRY(ReadEnum(w.kind, NodeKind::Fabrik, "node kind", n.kind));
  n.name = w.name;
  n.inputs = w.inputs;
  n.clip = w.clip;
  n.loop = w.loop;
  n.speed = w.speed;
  n.x_var = w.x_var;
  n.y_var = w.y_var;
  n.weight_var = w.weight_var;
  n.rate_var = w.rate_var;
  n.sync_group = w.sync_group;
  n.root_motion = w.root_motion;
  for (const WSample1D &s : w.samples_1d)
    n.samples_1d.push_back({s.clip, s.threshold});
  for (const WSample2D &s : w.samples_2d)
    n.samples_2d.push_back({s.clip, s.x, s.y});
  for (const WLayer &l : w.layers)
    n.layers.push_back({l.mask, l.weight_var, l.additive});
  for (const WState &s : w.states)
    n.states.emplace_back(s.name, s.sub_graph);
  for (const WTransition &t : w.transitions) {
    TransitionDesc td;
    td.from = t.from;
    td.to = t.to;
    td.duration = t.duration;
    td.exit_time = t.exit_time;
    MOSAIC_TRY(ReadEnum(t.mode, TransitionMode::Frozen, "transition mode", td.mode));
    for (const WCondition &c : t.conditions) {
      Compare op = Compare::Greater;
      MOSAIC_TRY(ReadEnum(c.op, Compare::TriggerSet, "condition operator", op));
      td.conditions.push_back({c.var, op, c.value});
    }
    n.transitions.push_back(std::move(td));
  }
  n.default_state = w.default_state;
  n.mask = w.mask;
  n.joint_a = w.joint_a;
  n.joint_b = w.joint_b;
  n.joint_c = w.joint_c;
  n.joint_a2 = w.joint_a2;
  n.joint_b2 = w.joint_b2;
  n.joint_c2 = w.joint_c2;
  n.chain_joints = w.chain_joints;
  n.target_var = w.target_var;
  n.target_var2 = w.target_var2;
  n.pole_var = w.pole_var;
  if (w.look_axis.size() == 3)
    n.look_axis = {w.look_axis[0], w.look_axis[1], w.look_axis[2]};
  n.look_max_angle_rad = w.look_max_angle_rad;
  n.fabrik_iterations = w.fabrik_iterations;
  n.fabrik_tolerance = w.fabrik_tolerance;
  n.foot_lock_distance = w.foot_lock_distance;
  n.foot_unlock_speed = w.foot_unlock_speed;
  return n;
}

WGraph GraphToWire(const AnimGraphAsset &asset) {
  WGraph g;
  g.version = kGraphVersion;
  g.result_node = asset.result_node;
  for (const AnimVar &v : asset.variables)
    g.variables.push_back(
        {v.name,
         static_cast<i32>(v.type),
         {v.default_value.x, v.default_value.y, v.default_value.z, v.default_value.w}});
  for (const GraphNode &n : asset.nodes)
    g.nodes.push_back(NodeToWire(n));
  for (const BoneMask &m : asset.masks) {
    WMask wm{m.name, m.default_weight, {}};
    for (const BoneMaskEntry &e : m.entries)
      wm.entries.push_back({e.joint, e.weight, e.include_descendants});
    g.masks.push_back(std::move(wm));
  }
  for (const AnimGraphAsset &sub : asset.sub_graphs)
    g.sub_graphs.push_back(GraphToWire(sub));
  return g;
}

Result<AnimGraphAsset> GraphFromWire(const WGraph &g) {
  AnimGraphAsset asset;
  asset.result_node = g.result_node;
  for (const WVar &v : g.variables) {
    AnimVar av;
    av.name = v.name;
    MOSAIC_TRY(ReadEnum(v.type, VarType::Vec3, "variable type", av.type));
    if (v.value.size() == 4)
      av.default_value = {v.value[0], v.value[1], v.value[2], v.value[3]};
    asset.variables.push_back(std::move(av));
  }
  for (const WNode &w : g.nodes) {
    Result<GraphNode> node = NodeFromWire(w);
    if (!node)
      return std::unexpected(std::move(node.error()));
    asset.nodes.push_back(std::move(*node));
  }
  for (const WMask &m : g.masks) {
    BoneMask mask;
    mask.name = m.name;
    mask.default_weight = m.default_weight;
    for (const WMaskEntry &e : m.entries)
      mask.entries.push_back({e.joint, e.weight, e.include_descendants});
    asset.masks.push_back(std::move(mask));
  }
  for (const WGraph &w : g.sub_graphs) {
    Result<AnimGraphAsset> sub = GraphFromWire(w);
    if (!sub)
      return std::unexpected(std::move(sub.error()));
    asset.sub_graphs.push_back(std::move(*sub));
  }
  return asset;
}

} /* namespace */

VoidResult SaveGraph(const AnimGraphAsset &asset, PathArg path) {
  if (VoidResult saved = core::SaveJson(GraphToWire(asset), path); !saved)
    return std::unexpected(std::move(saved.error()).WithContext("Writing animation graph"));
  return {};
}

Result<AnimGraphAsset> LoadGraph(const Assets &assets, std::string_view virtual_path) {
  Result<std::string> text = assets.ReadText(virtual_path);
  if (!text)
    return std::unexpected(std::move(text.error()).WithContext("Reading animation graph"));

  WGraph g;
  if (VoidResult parsed = core::LoadJsonText(g, *text, virtual_path); !parsed)
    return std::unexpected(std::move(parsed.error()).WithContext("Parsing animation graph"));
  if (g.version < 1 || g.version > kGraphVersion) {
    return std::unexpected(Error{ErrorCategory::UnsupportedFormat,
                                 std::format("Animation graph '{}' is format version {}; this "
                                             "build reads versions 1 to {}",
                                             virtual_path, g.version, kGraphVersion)});
  }
  Result<AnimGraphAsset> asset = GraphFromWire(g);
  if (!asset)
    return std::unexpected(
        std::move(asset.error()).WithContext(std::format("Animation graph '{}'", virtual_path)));
  return asset;
}

VoidResult LoadAnimationEvents(const Assets &assets, std::string_view virtual_path,
                               std::vector<assets::AnimationClip> &clips) {
  Result<std::string> text = assets.ReadText(virtual_path);
  if (!text)
    return std::unexpected(std::move(text.error()).WithContext("Reading animation events"));

  std::vector<WClipEvents> entries;
  if (VoidResult parsed = core::LoadJsonArrayText(entries, *text, virtual_path); !parsed)
    return std::unexpected(std::move(parsed.error()).WithContext("Parsing animation events"));

  /* Build a name->clip map for O(1) lookup. */
  base::StringMap<u32> cmap;
  for (u32 i = 0; i < clips.size(); ++i)
    cmap[clips[i].name] = i;

  for (const WClipEvents &entry : entries) {
    const auto it = cmap.find(entry.clip);
    if (it == cmap.end())
      continue;
    assets::AnimationClip &clip = clips[it->second];
    clip.events.clear();
    for (const WEvent &ev : entry.events)
      clip.events.push_back({ev.time, ev.name, ev.payload});
  }
  return {};
}

} /* namespace mosaic::animation */
