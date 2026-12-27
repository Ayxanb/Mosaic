#pragma once

// Concise C++23 designated-initializer builder for AnimGraphAsset DAGs.
// Node factories return typed NodeIds; Build(root) && wraps the root in a
// Result node, validates via ValidateGraph, and returns Result<AnimGraphAsset>.

#include <mosaic/animation/anim_graph.hpp>

#include <string>
#include <utility>
#include <vector>

namespace mosaic::animation {

/// Index of a node in the builder that created it.
struct NodeId {
  u32 index = U32_MAX;
  [[nodiscard]] constexpr bool IsValid() const noexcept { return index != U32_MAX; }
  constexpr bool operator==(const NodeId &) const noexcept = default;
};

struct ClipDesc {
  std::string clip{};
  std::string name{};
  std::string rate_var{};
  std::string sync_group{};
  bool loop = true;
  bool root_motion = false;
  f32 speed = 1.0f;
};

struct BlendDesc {
  NodeId a{};
  NodeId b{};
  std::string weight_var{};
  std::string name{};
};

struct BlendSpace1DDesc {
  std::string x_var{};
  std::vector<BlendSample1D> samples{};
  std::string name{};
  std::string rate_var{};
  std::string sync_group{};
  bool loop = true;
  bool root_motion = false;
  f32 speed = 1.0f;
};

struct BlendSpace2DDesc {
  std::string x_var{};
  std::string y_var{};
  std::vector<BlendSample2D> samples{};
  std::string name{};
  std::string rate_var{};
  std::string sync_group{};
  bool loop = true;
  bool root_motion = false;
  f32 speed = 1.0f;
};

struct LayeredBlendDesc {
  NodeId base{};
  std::vector<std::pair<NodeId, LayerDesc>> overlays{};
  std::string name{};
};

struct AdditiveDesc {
  NodeId base{};
  NodeId additive{};
  std::string weight_var{};
  std::string mask{};
  std::string name{};
};

struct TwoBoneIkDesc {
  NodeId input{};
  std::string joint_a{};
  std::string joint_b{};
  std::string joint_c{};
  std::string target_var{};
  std::string pole_var{};
  std::string weight_var{};
  std::string name{};
};

struct FootIkDesc {
  NodeId input{};
  std::string left_a{};
  std::string left_b{};
  std::string left_c{};
  std::string right_a{};
  std::string right_b{};
  std::string right_c{};
  std::string target_var{};
  std::string target_var2{};
  std::string pole_var{};
  std::string weight_var{};
  std::string name{};
  f32 lock_distance = 0.15f;
  f32 unlock_speed = 8.0f;
};

struct FabrikDesc {
  NodeId input{};
  std::vector<std::string> chain_joints{};
  std::string target_var{};
  std::string weight_var{};
  std::string name{};
  u32 max_iterations = 10u;
  f32 tolerance = 0.005f;
};

struct LookAtDesc {
  NodeId input{};
  std::string joint{};
  std::string target_var{};
  glm::vec3 look_axis = kImportedRigForward;
  f32 max_angle_rad = 3.14159265f;
  std::string weight_var{};
  std::string name{};
};

struct StateEntry {
  std::string name{};
  NodeId content{};
  u32 sub_graph_index = U32_MAX;
};

struct StateMachineDesc {
  std::vector<StateEntry> states{};
  std::vector<TransitionDesc> transitions{};
  u32 default_state = 0;
  std::string name{};
};

/// Node factories append to one asset; descriptions are as GraphNode. Var and its typed forms
/// ignore a name already declared.
class AnimGraphBuilder {
public:
  explicit AnimGraphBuilder(std::string result_name = "Result")
      : result_name_(std::move(result_name)) {}

  AnimGraphBuilder &Var(AnimVar v) {
    for (const AnimVar &e : asset_.variables)
      if (e.name == v.name)
        return *this;
    asset_.variables.push_back(std::move(v));
    return *this;
  }
  AnimGraphBuilder &Float(std::string n, f32 d = 0.0f) {
    return Var({std::move(n), VarType::Float, {d, 0, 0, 0}});
  }
  AnimGraphBuilder &Bool(std::string n, bool d = false) {
    return Var({std::move(n), VarType::Bool, {d ? 1.0f : 0.0f, 0, 0, 0}});
  }
  AnimGraphBuilder &Int(std::string n, i32 d = 0) {
    return Var({std::move(n), VarType::Int, {static_cast<f32>(d), 0, 0, 0}});
  }
  AnimGraphBuilder &Trigger(std::string n) {
    return Var({std::move(n), VarType::Trigger, {0, 0, 0, 0}});
  }
  AnimGraphBuilder &Vec2(std::string n, glm::vec2 d = {}) {
    return Var({std::move(n), VarType::Vec2, {d.x, d.y, 0, 0}});
  }
  AnimGraphBuilder &Vec3(std::string n, glm::vec3 d = {}) {
    return Var({std::move(n), VarType::Vec3, {d.x, d.y, d.z, 0}});
  }
  AnimGraphBuilder &Mask(BoneMask m) {
    asset_.masks.push_back(std::move(m));
    return *this;
  }

  /// Adds a nested graph and returns the value for StateEntry::sub_graph_index.
  [[nodiscard]] u32 SubGraph(AnimGraphAsset sub) {
    const u32 idx = static_cast<u32>(asset_.sub_graphs.size());
    asset_.sub_graphs.push_back(std::move(sub));
    return idx;
  }

  [[nodiscard]] NodeId Node(GraphNode n) { return Emit(std::move(n)); }

  [[nodiscard]] NodeId RefPose(std::string name = "RefPose") {
    GraphNode n{};
    n.kind = NodeKind::RefPose;
    n.name = std::move(name);
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId Clip(ClipDesc d) {
    GraphNode n{};
    n.kind = NodeKind::ClipSampler;
    n.name = d.name.empty() ? d.clip : std::move(d.name);
    n.clip = std::move(d.clip);
    n.loop = d.loop;
    n.speed = d.speed;
    n.rate_var = std::move(d.rate_var);
    n.sync_group = std::move(d.sync_group);
    n.root_motion = d.root_motion;
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId Blend(BlendDesc d) {
    GraphNode n{};
    n.kind = NodeKind::Blend;
    n.name = std::move(d.name);
    n.inputs = {d.a.index, d.b.index};
    n.weight_var = std::move(d.weight_var);
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId BlendSpace1D(BlendSpace1DDesc d) {
    GraphNode n{};
    n.kind = NodeKind::BlendSpace1D;
    n.name = std::move(d.name);
    n.loop = d.loop;
    n.speed = d.speed;
    n.x_var = std::move(d.x_var);
    n.rate_var = std::move(d.rate_var);
    n.samples_1d = std::move(d.samples);
    n.sync_group = std::move(d.sync_group);
    n.root_motion = d.root_motion;
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId BlendSpace2D(BlendSpace2DDesc d) {
    GraphNode n{};
    n.kind = NodeKind::BlendSpace2D;
    n.name = std::move(d.name);
    n.loop = d.loop;
    n.speed = d.speed;
    n.x_var = std::move(d.x_var);
    n.y_var = std::move(d.y_var);
    n.rate_var = std::move(d.rate_var);
    n.samples_2d = std::move(d.samples);
    n.sync_group = std::move(d.sync_group);
    n.root_motion = d.root_motion;
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId LayeredBlend(LayeredBlendDesc d) {
    GraphNode n{};
    n.kind = NodeKind::LayeredBlend;
    n.name = std::move(d.name);
    n.inputs.reserve(1u + d.overlays.size());
    n.inputs.push_back(d.base.index);
    n.layers.reserve(d.overlays.size());
    for (auto &[id, layer] : d.overlays) {
      n.inputs.push_back(id.index);
      n.layers.push_back(std::move(layer));
    }
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId Additive(AdditiveDesc d) {
    GraphNode n{};
    n.kind = NodeKind::Additive;
    n.name = std::move(d.name);
    n.inputs = {d.base.index, d.additive.index};
    n.weight_var = std::move(d.weight_var);
    n.mask = std::move(d.mask);
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId TwoBoneIK(TwoBoneIkDesc d) {
    GraphNode n{};
    n.kind = NodeKind::TwoBoneIK;
    n.name = std::move(d.name);
    n.inputs = {d.input.index};
    n.weight_var = std::move(d.weight_var);
    n.joint_a = std::move(d.joint_a);
    n.joint_b = std::move(d.joint_b);
    n.joint_c = std::move(d.joint_c);
    n.target_var = std::move(d.target_var);
    n.pole_var = std::move(d.pole_var);
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId FootIK(FootIkDesc d) {
    GraphNode n{};
    n.kind = NodeKind::FootIK;
    n.name = std::move(d.name);
    n.inputs = {d.input.index};
    n.weight_var = std::move(d.weight_var);
    n.joint_a = std::move(d.left_a);
    n.joint_b = std::move(d.left_b);
    n.joint_c = std::move(d.left_c);
    n.joint_a2 = std::move(d.right_a);
    n.joint_b2 = std::move(d.right_b);
    n.joint_c2 = std::move(d.right_c);
    n.target_var = std::move(d.target_var);
    n.target_var2 = std::move(d.target_var2);
    n.pole_var = std::move(d.pole_var);
    n.foot_lock_distance = d.lock_distance;
    n.foot_unlock_speed = d.unlock_speed;
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId Fabrik(FabrikDesc d) {
    GraphNode n{};
    n.kind = NodeKind::Fabrik;
    n.name = std::move(d.name);
    n.inputs = {d.input.index};
    n.weight_var = std::move(d.weight_var);
    n.chain_joints = std::move(d.chain_joints);
    n.target_var = std::move(d.target_var);
    n.fabrik_iterations = d.max_iterations;
    n.fabrik_tolerance = d.tolerance;
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId LookAt(LookAtDesc d) {
    GraphNode n{};
    n.kind = NodeKind::LookAt;
    n.name = std::move(d.name);
    n.inputs = {d.input.index};
    n.weight_var = std::move(d.weight_var);
    n.joint_a = std::move(d.joint);
    n.target_var = std::move(d.target_var);
    n.look_axis = d.look_axis;
    n.look_max_angle_rad = d.max_angle_rad;
    return Emit(std::move(n));
  }

  [[nodiscard]] NodeId StateMachine(StateMachineDesc d) {
    GraphNode n{};
    n.kind = NodeKind::StateMachine;
    n.name = std::move(d.name);
    n.transitions = std::move(d.transitions);
    n.default_state = d.default_state;
    n.states.reserve(d.states.size());
    n.inputs.reserve(d.states.size());
    for (StateEntry &s : d.states) {
      n.states.emplace_back(std::move(s.name), s.sub_graph_index);
      n.inputs.push_back(s.content.index);
    }
    return Emit(std::move(n));
  }

  /// Wraps `root` in a Result node if needed and validates. Fails with InvalidArgument for a bad
  /// root or the first Error issue. Consumes the builder.
  [[nodiscard]] Result<AnimGraphAsset> Build(NodeId root) && {
    if (!root.IsValid() || root.index >= asset_.nodes.size())
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "AnimGraphBuilder::Build: invalid root"});
    if (asset_.nodes[root.index].kind == NodeKind::Result) {
      asset_.result_node = root.index;
    } else {
      GraphNode res{};
      res.kind = NodeKind::Result;
      res.name = result_name_.empty() ? std::string("Result") : std::move(result_name_);
      res.inputs = {root.index};
      asset_.result_node = Emit(std::move(res)).index;
    }
    for (const GraphIssue &issue : ValidateGraph(asset_))
      if (issue.severity == IssueSeverity::Error)
        return std::unexpected(Error{ErrorCategory::InvalidArgument, issue.message});
    return std::move(asset_);
  }

private:
  NodeId Emit(GraphNode node) {
    const u32 id = static_cast<u32>(asset_.nodes.size());
    asset_.nodes.push_back(std::move(node));
    return NodeId{id};
  }

  AnimGraphAsset asset_;
  std::string result_name_;
};

} // namespace mosaic::animation