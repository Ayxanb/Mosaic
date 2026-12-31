#include <mosaic/animation/anim_graph.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "graph_order.hpp"

namespace mosaic::animation {

/* Diagnostic sweep over an authoring AnimGraphAsset. Errors are the structural
   failures Compile refuses; warnings are reference problems that evaluate (as
   zero / bind pose) but are almost certainly authoring mistakes. The host
   surfaces the full list live. */

namespace {

/* Names come from the file and end up in many messages. Cuts between UTF-8 characters. */
[[nodiscard]] std::string_view Short(std::string_view name) {
  constexpr size_t kMaxNameBytes = 64u;
  if (name.size() <= kMaxNameBytes)
    return name;
  size_t end = kMaxNameBytes;
  while (end > 0u && (static_cast<u8>(name[end]) & 0xC0u) == 0x80u)
    --end;
  return name.substr(0u, end);
}

class Report {
public:
  explicit Report(const AnimGraphAsset &asset) : asset_(asset) {
    for (const AnimVar &v : asset.variables)
      variables_.try_emplace(v.name, &v);
    for (const BoneMask &m : asset.masks)
      masks_.insert(m.name);
  }

  /* The first of a name; null if undeclared. */
  [[nodiscard]] const AnimVar *FindVar(std::string_view name) const {
    const auto it = variables_.find(name);
    return it != variables_.end() ? it->second : nullptr;
  }
  [[nodiscard]] bool HasMask(std::string_view name) const { return masks_.contains(name); }

  void Graph(IssueSeverity sev, std::string msg) {
    issues_.push_back({sev, U32_MAX, std::move(msg)});
  }

  void Node(IssueSeverity sev, u32 id, std::string_view msg) {
    const std::string &name = asset_.nodes[id].name;
    issues_.push_back({sev, id,
                       name.empty() ? std::format("node #{}: {}", id, msg)
                                    : std::format("node '{}' (#{}): {}", Short(name), id, msg)});
  }

  std::vector<GraphIssue> Take() { return std::move(issues_); }

private:
  const AnimGraphAsset &asset_;
  std::unordered_map<std::string_view, const AnimVar *> variables_;
  std::unordered_set<std::string_view> masks_;
  std::vector<GraphIssue> issues_;
};

/* Warn when a non-empty variable reference is missing or not of the expected
 * type(s). */
void CheckVarRef(Report &r, u32 node, const std::string &var, std::string_view role,
                 std::initializer_list<VarType> expected) {
  if (var.empty())
    return;
  const AnimVar *v = r.FindVar(var);
  if (!v) {
    r.Node(IssueSeverity::Warning, node,
           std::format("{} references undeclared variable '{}' (reads as 0)", role, Short(var)));
    return;
  }
  for (VarType t : expected)
    if (v->type == t)
      return;
  r.Node(IssueSeverity::Warning, node,
         std::format("{} variable '{}' has the wrong type", role, Short(var)));
}

void CheckMaskRef(Report &r, u32 node, const std::string &mask, std::string_view role) {
  if (mask.empty() || r.HasMask(mask))
    return;
  r.Node(
      IssueSeverity::Warning, node,
      std::format("{} references unknown bone mask '{}' (applies full-body)", role, Short(mask)));
}

constexpr auto kFloatish = {VarType::Float, VarType::Int};

/* Both the duplicate check here and every evaluation compare all pairs. */
constexpr u64 kMaxSamples2D = 1024u;

void CheckSource(Report &r, const AnimGraphAsset &asset, u32 id) {
  const GraphNode &n = asset.nodes[id];
  CheckVarRef(r, id, n.rate_var, "playback rate", kFloatish);

  if (n.kind == NodeKind::ClipSampler) {
    if (n.clip.empty())
      r.Node(IssueSeverity::Warning, id, "no clip assigned (plays bind pose)");
    return;
  }

  const u64 sample_count =
      n.kind == NodeKind::BlendSpace2D ? n.samples_2d.size() : n.samples_1d.size();
  if (sample_count == 0)
    r.Node(IssueSeverity::Warning, id, "blend space has no samples (plays bind pose)");
  if (n.x_var.empty())
    r.Node(IssueSeverity::Warning, id, "blend space has no X-axis variable (stuck at 0)");
  else
    CheckVarRef(r, id, n.x_var, "X axis", kFloatish);
  if (n.kind == NodeKind::BlendSpace2D) {
    if (n.y_var.empty())
      r.Node(IssueSeverity::Warning, id, "2D blend space has no Y-axis variable (stuck at 0)");
    else
      CheckVarRef(r, id, n.y_var, "Y axis", kFloatish);
  }
  std::vector<f32> thresholds;
  thresholds.reserve(n.samples_1d.size());
  for (const BlendSample1D &s : n.samples_1d)
    thresholds.push_back(s.threshold);
  std::ranges::sort(thresholds);
  if (std::ranges::adjacent_find(thresholds) != thresholds.end()) {
    r.Node(IssueSeverity::Warning, id, "blend space has duplicate sample thresholds");
    return;
  }
  if (n.samples_2d.size() > kMaxSamples2D) {
    r.Node(IssueSeverity::Error, id,
           std::format("2D blend space has more than {} samples", kMaxSamples2D));
    return;
  }
  if (n.kind == NodeKind::BlendSpace2D && n.samples_2d.size() >= 2) {
    constexpr f32 kEps = 1.0e-5f;
    for (u64 i = 0; i + 1 < n.samples_2d.size(); ++i) {
      for (u64 j = i + 1; j < n.samples_2d.size(); ++j) {
        const f32 dx = n.samples_2d[i].x - n.samples_2d[j].x;
        const f32 dy = n.samples_2d[i].y - n.samples_2d[j].y;
        if (dx * dx + dy * dy <= kEps * kEps) {
          r.Node(IssueSeverity::Warning, id,
                 "2D blend space has duplicate sample positions (triangulation may degrade)");
          return;
        }
      }
    }
    if (n.samples_2d.size() >= 3) {
      /* Check whether all 2D samples are collinear, which falls back from Triangulated to
         GradientBand. */
      const f32 x0 = n.samples_2d[0].x;
      const f32 y0 = n.samples_2d[0].y;
      const f32 ux = n.samples_2d[1].x - x0;
      const f32 uy = n.samples_2d[1].y - y0;
      bool collinear = true;
      for (u64 i = 2; i < n.samples_2d.size(); ++i) {
        const f32 vx = n.samples_2d[i].x - x0;
        const f32 vy = n.samples_2d[i].y - y0;
        if (std::abs(ux * vy - uy * vx) > kEps) {
          collinear = false;
          break;
        }
      }
      if (collinear) {
        r.Node(IssueSeverity::Warning, id,
               "2D blend space samples are collinear (falls back to gradient band)");
      }
    }
  }
}

void CheckCondition(Report &r, u32 id, const Condition &c) {
  if (c.var.empty()) {
    r.Node(IssueSeverity::Warning, id, "transition condition has no variable (never fires)");
    return;
  }
  switch (c.op) {
  case Compare::TriggerSet:
    CheckVarRef(r, id, c.var, "trigger condition", {VarType::Trigger});
    break;
  case Compare::IsTrue:
  case Compare::IsFalse:
    CheckVarRef(r, id, c.var, "bool condition", {VarType::Bool});
    break;
  default:
    CheckVarRef(r, id, c.var, "condition", kFloatish);
    break;
  }
}

std::vector<GraphIssue> ValidateGraphImpl(const AnimGraphAsset &asset, u32 depth);

/* `reported` marks the sub-graphs of `asset` whose issues are in the report. */
void CheckStateMachine(Report &r, const AnimGraphAsset &asset, u32 id, u32 depth,
                       std::vector<u8> &reported) {
  const GraphNode &n = asset.nodes[id];
  const u32 nstates = static_cast<u32>(n.states.size());

  if (nstates == 0) {
    r.Node(IssueSeverity::Warning, id, "state machine has no states (plays bind pose)");
    return;
  }
  if (n.inputs.size() < nstates)
    r.Node(
        IssueSeverity::Warning, id,
        std::format("{} state(s) have no pose input (play bind pose)", nstates - n.inputs.size()));
  if (n.default_state >= nstates)
    r.Node(IssueSeverity::Error, id, "default state is out of range");

  std::vector<u8> entered(nstates, 0);
  entered[n.default_state < nstates ? n.default_state : 0] = 1;
  for (u64 t = 0; t < n.transitions.size(); ++t) {
    const TransitionDesc &tr = n.transitions[t];
    const bool any = tr.from == TransitionDesc::kAnyState;
    if (!any && tr.from >= nstates) {
      r.Node(IssueSeverity::Error, id, std::format("transition #{} is from a missing state", t));
      continue;
    }
    if (tr.to >= nstates) {
      r.Node(IssueSeverity::Error, id, std::format("transition #{} targets a missing state", t));
      continue;
    }
    entered[tr.to] = 1;
    if (tr.conditions.empty() && tr.exit_time <= 0.0f)
      r.Node(IssueSeverity::Warning, id,
             std::format("transition #{} ({} -> {}) has no conditions and no "
                         "exit time - it "
                         "fires immediately",
                         t, any ? "Any" : Short(n.states[tr.from].name),
                         Short(n.states[tr.to].name)));
    for (const Condition &c : tr.conditions)
      CheckCondition(r, id, c);
  }
  for (u32 s = 0; s < nstates; ++s)
    if (!entered[s])
      r.Node(IssueSeverity::Warning, id,
             std::format("state '{}' is unreachable (no transition enters it)",
                         Short(n.states[s].name)));

  /* Recurse into nested sub-state-machines. Compile validates the flattened
     graph, but the host validates the authoring asset directly, so surface
     sub-SM issues on the owning SM node. States can share a sub-graph; its issues
     go to the first one only, or they would multiply at every level. */
  for (u32 s = 0; s < nstates; ++s) {
    const u32 sub_idx = n.states[s].sub_graph_index;
    if (sub_idx == U32_MAX)
      continue;
    if (sub_idx >= asset.sub_graphs.size()) {
      r.Node(IssueSeverity::Error, id,
             std::format("state '{}' references out-of-range sub-graph #{}",
                         Short(n.states[s].name), sub_idx));
      continue;
    }
    if (reported[sub_idx] != 0u)
      continue;
    reported[sub_idx] = 1u;
    if (depth >= 32u) {
      r.Node(IssueSeverity::Error, id, "sub-state-machine nesting exceeds maximum depth (32)");
      continue;
    }
    for (const GraphIssue &sub : ValidateGraphImpl(asset.sub_graphs[sub_idx], depth + 1u))
      r.Node(
          sub.severity, id,
          std::format("sub-state-machine of state '{}': {}", Short(n.states[s].name), sub.message));
  }
}

void CheckIK(Report &r, const AnimGraphAsset &asset, u32 id) {
  const GraphNode &n = asset.nodes[id];
  CheckVarRef(r, id, n.weight_var, "IK weight", kFloatish);
  CheckVarRef(r, id, n.target_var, "IK target", {VarType::Vec3});
  CheckVarRef(r, id, n.pole_var, "IK pole", {VarType::Vec3});

  const auto require_joints = [&](std::initializer_list<const std::string *> joints,
                                  std::string_view what) {
    for (const std::string *j : joints)
      if (j->empty()) {
        r.Node(IssueSeverity::Warning, id,
               std::format("{} joint(s) unset (node is a pass-through)", what));
        return;
      }
  };

  switch (n.kind) {
  case NodeKind::LookAt:
    require_joints({&n.joint_a}, "LookAt");
    if (n.target_var.empty())
      r.Node(IssueSeverity::Warning, id, "LookAt has no target variable");
    break;
  case NodeKind::TwoBoneIK:
    require_joints({&n.joint_a, &n.joint_b, &n.joint_c}, "IK chain");
    if (n.target_var.empty())
      r.Node(IssueSeverity::Warning, id, "TwoBoneIK has no target variable");
    break;
  case NodeKind::Fabrik:
    if (n.chain_joints.size() < 2u)
      r.Node(IssueSeverity::Warning, id, "Fabrik chain needs two or more joints");
    for (const std::string &joint : n.chain_joints)
      require_joints({&joint}, "Fabrik chain");
    if (n.target_var.empty())
      r.Node(IssueSeverity::Warning, id, "Fabrik has no target variable");
    break;
  case NodeKind::FootIK:
    require_joints({&n.joint_a, &n.joint_b, &n.joint_c, &n.joint_a2, &n.joint_b2, &n.joint_c2},
                   "FootIK leg");
    CheckVarRef(r, id, n.target_var2, "right-foot target", {VarType::Vec3});
    break;
  default:
    break;
  }
}

std::vector<GraphIssue> ValidateGraphImpl(const AnimGraphAsset &asset, u32 depth) {
  Report r(asset);
  const u32 n = static_cast<u32>(asset.nodes.size());

  if (n == 0) {
    r.Graph(IssueSeverity::Error, "graph has no nodes");
    return r.Take();
  }
  if (asset.result_node >= n) {
    r.Graph(IssueSeverity::Error, "result node id is out of range");
    return r.Take();
  }
  if (asset.nodes[asset.result_node].kind != NodeKind::Result)
    r.Graph(IssueSeverity::Error, "result node id does not point at a Result node");

  {
    std::unordered_set<std::string_view> seen;
    for (const AnimVar &v : asset.variables) {
      if (v.name.empty())
        r.Graph(IssueSeverity::Warning, "a graph variable has no name");
      else if (!seen.insert(v.name).second)
        r.Graph(IssueSeverity::Error, std::format("duplicate variable name '{}'", Short(v.name)));
    }
    seen.clear();
    for (const BoneMask &m : asset.masks)
      if (!m.name.empty() && !seen.insert(m.name).second)
        r.Graph(IssueSeverity::Error, std::format("duplicate bone mask name '{}'", Short(m.name)));
  }

  bool inputs_ok = true;
  for (u32 id = 0; id < n; ++id)
    for (u32 in : asset.nodes[id].inputs)
      if (in >= n) {
        r.Node(IssueSeverity::Error, id, "input references a missing node");
        inputs_ok = false;
      }

  /* Reachability from Result (skipped if inputs are broken). Unreached nodes
     are legal - kept but never evaluated - so flag them as warnings, and detect
     cycles on the way. */
  if (inputs_ok) {
    DepthFirstOrder walk(asset.nodes);
    bool cycle = !walk.Visit(asset.result_node);
    std::vector<u8> reachable(n, 0);
    for (u32 id = 0; id < n; ++id)
      reachable[id] = walk.Visited(id) ? 1u : 0u;
    for (u32 id = 0; id < n && !cycle; ++id)
      cycle = !walk.Visit(id);
    if (cycle)
      r.Graph(IssueSeverity::Error, "graph contains a cycle");
    else
      for (u32 id = 0; id < n; ++id)
        if (!reachable[id] && asset.nodes[id].kind != NodeKind::Result)
          r.Node(IssueSeverity::Warning, id, "not connected to the Result node (never evaluated)");
  }

  std::vector<u8> reported(asset.sub_graphs.size(), 0u);
  for (u32 id = 0; id < n; ++id) {
    const GraphNode &node = asset.nodes[id];
    switch (node.kind) {
    case NodeKind::Result:
      if (node.inputs.empty())
        r.Node(IssueSeverity::Warning, id, "Result has no input (outputs bind pose)");
      break;
    case NodeKind::ClipSampler:
    case NodeKind::BlendSpace1D:
    case NodeKind::BlendSpace2D:
      CheckSource(r, asset, id);
      break;
    case NodeKind::Blend:
      if (node.inputs.size() < 2)
        r.Node(IssueSeverity::Warning, id, "Blend needs two inputs");
      if (node.weight_var.empty())
        r.Node(IssueSeverity::Warning, id, "Blend has no weight variable (stuck on input A)");
      else
        CheckVarRef(r, id, node.weight_var, "blend weight", kFloatish);
      break;
    case NodeKind::StateMachine:
      CheckStateMachine(r, asset, id, depth, reported);
      break;
    case NodeKind::LayeredBlend:
      if (node.inputs.empty())
        r.Node(IssueSeverity::Warning, id, "LayeredBlend has no base input (plays bind pose)");
      else if (node.layers.size() + 1 != node.inputs.size())
        r.Node(IssueSeverity::Warning, id, "layer count does not match overlay input count");
      for (const LayerDesc &l : node.layers) {
        CheckMaskRef(r, id, l.mask, "layer");
        CheckVarRef(r, id, l.weight_var, "layer weight", kFloatish);
      }
      break;
    case NodeKind::Additive:
      if (node.inputs.size() < 2)
        r.Node(IssueSeverity::Warning, id, "Additive needs a base and an additive input");
      CheckMaskRef(r, id, node.mask, "additive");
      CheckVarRef(r, id, node.weight_var, "additive alpha", kFloatish);
      break;
    case NodeKind::TwoBoneIK:
    case NodeKind::FootIK:
    case NodeKind::LookAt:
    case NodeKind::Fabrik:
      CheckIK(r, asset, id);
      break;
    case NodeKind::RefPose:
      break;
    }
  }

  return r.Take();
}

} /* namespace */

std::vector<GraphIssue> ValidateGraph(const AnimGraphAsset &asset) {
  return ValidateGraphImpl(asset, 0u);
}

} /* namespace mosaic::animation */
