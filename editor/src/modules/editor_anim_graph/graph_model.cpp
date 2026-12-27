#include "modules/editor_anim_graph/graph_model.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <type_traits>
#include <utility>

#include <IconsLucide.h>

namespace mosaic::editor {

using animation::AnimGraphAsset;
using animation::AnimVar;
using animation::BoneMask;
using animation::GraphNode;
using animation::LayerDesc;
using animation::NodeKind;
using animation::StateDesc;
using animation::TransitionDesc;

namespace {

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

template <typename T, typename U>
using SameConst = std::conditional_t<std::is_const_v<T>, const U, U>;

template <typename Asset>
[[nodiscard]] Asset *GraphAt(Asset &root, const GraphPath &level) noexcept {
  Asset *graph = &root;
  for (size_t i = 0u; i < level.steps.size(); ++i) {
    const u32 step = level.steps[i];
    if (i % 2u == 0u) {
      if (step >= graph->nodes.size() || graph->nodes[step].kind != NodeKind::StateMachine) {
        return nullptr;
      }
    } else {
      if (step >= graph->sub_graphs.size()) {
        return nullptr;
      }
      graph = &graph->sub_graphs[step];
    }
  }
  return graph;
}

template <typename Places>
[[nodiscard]] Places *PlacesAt(Places &root, const GraphPath &level) noexcept {
  Places *places = &root;
  for (size_t i = 1u; i < level.steps.size(); i += 2u) {
    if (level.steps[i] >= places->sub_graphs.size()) {
      return nullptr;
    }
    places = &places->sub_graphs[level.steps[i]];
  }
  return places;
}

// The names that a node refers to, for renaming, copying and the like. `visit` gets a string by
// reference; empty ones are no reference.
template <typename Node, typename Visit> void ForEachVariable(Node &node, Visit &&visit) {
  for (auto *name : {&node.x_var, &node.y_var, &node.weight_var, &node.rate_var, &node.target_var,
                     &node.target_var2, &node.pole_var}) {
    visit(*name);
  }
  for (auto &layer : node.layers) {
    visit(layer.weight_var);
  }
  for (auto &transition : node.transitions) {
    for (auto &condition : transition.conditions) {
      visit(condition.var);
    }
  }
}
template <typename Node, typename Visit> void ForEachMask(Node &node, Visit &&visit) {
  visit(node.mask);
  for (auto &layer : node.layers) {
    visit(layer.mask);
  }
}

template <typename Items>
[[nodiscard]] bool HasName(const Items &items, std::string_view name) noexcept {
  return std::ranges::any_of(items, [&](const auto &item) { return item.name == name; });
}

template <typename Items>
[[nodiscard]] std::string FreeName(const Items &items, std::string_view base) {
  std::string name(base);
  for (u32 number = 2u; HasName(items, name); ++number) {
    name = std::string(base) + std::to_string(number);
  }
  return name;
}

// Trailing inputs without a connection are left away: that is how the engine writes "none".
void TrimInputs(GraphNode &node) {
  while (!node.inputs.empty() && node.inputs.back() == kNoNode) {
    node.inputs.pop_back();
  }
}

[[nodiscard]] bool Reaches(const AnimGraphAsset &graph, u32 from, u32 target) {
  std::vector<u8> seen(graph.nodes.size(), 0u);
  std::vector<u32> open{from};
  while (!open.empty()) {
    const u32 node = open.back();
    open.pop_back();
    if (node == target) {
      return true;
    }
    if (node >= graph.nodes.size() || std::exchange(seen[node], u8{1})) {
      continue;
    }
    open.insert(open.end(), graph.nodes[node].inputs.begin(), graph.nodes[node].inputs.end());
  }
  return false;
}

// For each of `count` items its index after `removed` are gone, kNoNode for those.
[[nodiscard]] std::vector<u32> IndicesAfter(size_t count, std::span<const u32> removed) {
  std::vector<u32> after(count, 0u);
  u32 next = 0u;
  for (u32 i = 0u; i < count; ++i) {
    after[i] = std::ranges::find(removed, i) == removed.end() ? next++ : kNoNode;
  }
  return after;
}

template <typename T> void EraseRemoved(std::vector<T> &items, const std::vector<u32> &after) {
  size_t kept = 0u;
  for (size_t i = 0u; i < items.size(); ++i) {
    if (i >= after.size() || after[i] != kNoNode) {
      if (kept != i) {
        items[kept] = std::move(items[i]);
      }
      ++kept;
    }
  }
  items.resize(kept);
}

// Removes those of `candidates` that no state refers to any more.
void DropUnusedSubGraphs(AnimGraphAsset &graph, GraphPlaces &places, std::vector<u32> candidates) {
  std::erase_if(candidates, [&](u32 index) {
    return index >= graph.sub_graphs.size() ||
           std::ranges::any_of(graph.nodes, [&](const GraphNode &node) {
             return std::ranges::find(node.states, index, &StateDesc::sub_graph_index) !=
                    node.states.end();
           });
  });
  if (candidates.empty()) {
    return;
  }
  const std::vector<u32> after = IndicesAfter(graph.sub_graphs.size(), candidates);
  for (GraphNode &node : graph.nodes) {
    for (StateDesc &state : node.states) {
      if (state.sub_graph_index < after.size()) {
        state.sub_graph_index = after[state.sub_graph_index];
      }
    }
  }
  EraseRemoved(graph.sub_graphs, after);
  EraseRemoved(places.sub_graphs, after);
}

[[nodiscard]] std::vector<u32> SubGraphsOf(const GraphNode &node) {
  std::vector<u32> used;
  for (const StateDesc &state : node.states) {
    if (state.sub_graph_index != U32_MAX) {
      used.push_back(state.sub_graph_index);
    }
  }
  return used;
}

// Copies the sub graphs that the node's states refer to from one graph to another.
void MoveSubGraphs(GraphNode &node, const AnimGraphAsset &from, const GraphPlaces &from_places,
                   AnimGraphAsset &to, GraphPlaces &to_places) {
  std::vector<std::pair<u32, u32>> moved;
  for (StateDesc &state : node.states) {
    if (state.sub_graph_index >= from.sub_graphs.size()) {
      continue;
    }
    auto found = std::ranges::find(moved, state.sub_graph_index, &std::pair<u32, u32>::first);
    if (found == moved.end()) {
      found = moved.insert(moved.end(),
                           {state.sub_graph_index, static_cast<u32>(to.sub_graphs.size())});
      to.sub_graphs.push_back(from.sub_graphs[state.sub_graph_index]);
      to_places.sub_graphs.push_back(from_places.sub_graphs[state.sub_graph_index]);
    }
    state.sub_graph_index = found->second;
  }
}

// Adds the variables and masks that the node uses and `to` lacks.
void AddUsedNames(const GraphNode &node, const AnimGraphAsset &from, AnimGraphAsset &to) {
  ForEachVariable(node, [&](const std::string &name) {
    const auto found = std::ranges::find(from.variables, name, &AnimVar::name);
    if (found != from.variables.end() && !HasName(to.variables, name)) {
      to.variables.push_back(*found);
    }
  });
  ForEachMask(node, [&](const std::string &name) {
    const auto found = std::ranges::find(from.masks, name, &BoneMask::name);
    if (found != from.masks.end() && !HasName(to.masks, name)) {
      to.masks.push_back(*found);
    }
  });
}

void ReplaceVariable(AnimGraphAsset &graph, std::string_view from, std::string_view to) {
  for (GraphNode &node : graph.nodes) {
    ForEachVariable(node, [&](std::string &name) {
      if (name == from) {
        name = to;
      }
    });
  }
  for (AnimGraphAsset &nested : graph.sub_graphs) {
    if (!HasName(nested.variables, from)) {
      ReplaceVariable(nested, from, to);
    }
  }
}
void ReplaceMask(AnimGraphAsset &graph, std::string_view from, std::string_view to) {
  for (GraphNode &node : graph.nodes) {
    ForEachMask(node, [&](std::string &name) {
      if (name == from) {
        name = to;
      }
    });
  }
  for (AnimGraphAsset &nested : graph.sub_graphs) {
    if (!HasName(nested.masks, from)) {
      ReplaceMask(nested, from, to);
    }
  }
}

void CollectProblems(const AnimGraphAsset &graph, const std::vector<AnimVar> &outer_variables,
                     const std::vector<BoneMask> &outer_masks, const GraphPath &level,
                     std::vector<GraphProblem> &problems) {
  // Nested graphs are checked by themselves, so that their problems have a level to go to. A state
  // that has one needs no other pose, which takes a node here to say.
  AnimGraphAsset alone = graph;
  alone.sub_graphs.clear();
  for (const AnimVar &variable : outer_variables) {
    if (!HasName(alone.variables, variable.name)) {
      alone.variables.push_back(variable);
    }
  }
  for (const BoneMask &mask : outer_masks) {
    if (!HasName(alone.masks, mask.name)) {
      alone.masks.push_back(mask);
    }
  }
  const u32 count = static_cast<u32>(graph.nodes.size());
  for (u32 id = 0u; id < count; ++id) {
    if (graph.nodes[id].kind != NodeKind::StateMachine) {
      continue;
    }
    for (u32 state = 0u; state < graph.nodes[id].states.size(); ++state) {
      const u32 nested = std::exchange(alone.nodes[id].states[state].sub_graph_index, U32_MAX);
      if (nested == U32_MAX) {
        continue;
      }
      if (nested >= graph.sub_graphs.size()) {
        problems.push_back({animation::IssueSeverity::Error, level, id,
                            "state '" + graph.nodes[id].states[state].name +
                                "' refers to a nested graph that does not exist"});
        continue;
      }
      std::vector<u32> &inputs = alone.nodes[id].inputs;
      inputs.resize(std::max<size_t>(inputs.size(), state + 1u), kNoNode);
      inputs[state] = static_cast<u32>(alone.nodes.size());
    }
  }
  alone.nodes.push_back(GraphNode{.kind = NodeKind::RefPose});
  if (count == 0u) {
    alone.nodes.clear();
  }

  for (animation::GraphIssue &issue : animation::ValidateGraph(alone)) {
    if (issue.node != U32_MAX && issue.node >= count) {
      continue;
    }
    std::string message = std::move(issue.message);
    if (issue.node != U32_MAX) {
      // The panel shows which node it is.
      const std::string number = "#" + std::to_string(issue.node);
      const std::string &name = graph.nodes[issue.node].name;
      const std::string prefix =
          name.empty() ? "node " + number + ": " : "node '" + name + "' (" + number + "): ";
      if (message.starts_with(prefix)) {
        message.erase(0u, prefix.size());
      }
    }
    problems.push_back({issue.severity, level, issue.node, std::move(message)});
  }

  std::vector<u8> done(graph.sub_graphs.size(), 0u);
  for (u32 id = 0u; id < count; ++id) {
    for (const u32 nested : SubGraphsOf(graph.nodes[id])) {
      if (nested < done.size() && !std::exchange(done[nested], u8{1})) {
        CollectProblems(graph.sub_graphs[nested], alone.variables, alone.masks,
                        level.Into(id).Into(nested), problems);
      }
    }
  }
}

} // namespace

GraphPath GraphPath::Into(u32 step) const {
  GraphPath path = *this;
  path.steps.push_back(step);
  return path;
}

NodeKindInfo KindInfo(NodeKind kind) noexcept {
  switch (kind) {
  case NodeKind::Result:
    return {"Result", ICON_LC_FLAG};
  case NodeKind::ClipSampler:
    return {"Clip", ICON_LC_FILM};
  case NodeKind::Blend:
    return {"Blend", ICON_LC_BLEND};
  case NodeKind::BlendSpace1D:
    return {"Blend space 1D", ICON_LC_MOVE_HORIZONTAL};
  case NodeKind::BlendSpace2D:
    return {"Blend space 2D", ICON_LC_MOVE};
  case NodeKind::StateMachine:
    return {"State machine", ICON_LC_WORKFLOW};
  case NodeKind::LayeredBlend:
    return {"Layers", ICON_LC_LAYERS};
  case NodeKind::Additive:
    return {"Additive", ICON_LC_PLUS};
  case NodeKind::TwoBoneIK:
    return {"Two-bone IK", ICON_LC_BONE};
  case NodeKind::FootIK:
    return {"Foot IK", ICON_LC_FOOTPRINTS};
  case NodeKind::LookAt:
    return {"Look at", ICON_LC_EYE};
  case NodeKind::RefPose:
    return {"Bind pose", ICON_LC_PERSON_STANDING};
  case NodeKind::Fabrik:
    return {"Chain IK", ICON_LC_SPLINE};
  }
  return {"Unknown", ICON_LC_CIRCLE_HELP};
}

std::span<const NodeKind> AddableKinds() noexcept {
  static constexpr std::array kKinds{
      NodeKind::ClipSampler, NodeKind::BlendSpace1D, NodeKind::BlendSpace2D, NodeKind::StateMachine,
      NodeKind::Blend,       NodeKind::LayeredBlend, NodeKind::Additive,     NodeKind::TwoBoneIK,
      NodeKind::Fabrik,      NodeKind::FootIK,       NodeKind::LookAt,       NodeKind::RefPose};
  return kKinds;
}

std::string_view NodeTitle(const GraphNode &node) noexcept {
  return node.name.empty() ? KindInfo(node.kind).name : std::string_view(node.name);
}

u32 InputCount(const GraphNode &node) noexcept {
  u32 count = 0u;
  switch (node.kind) {
  case NodeKind::Result:
  case NodeKind::TwoBoneIK:
  case NodeKind::FootIK:
  case NodeKind::LookAt:
  case NodeKind::Fabrik:
    count = 1u;
    break;
  case NodeKind::Blend:
  case NodeKind::Additive:
    count = 2u;
    break;
  case NodeKind::StateMachine:
    count = static_cast<u32>(node.states.size());
    break;
  case NodeKind::LayeredBlend:
    count = 1u + static_cast<u32>(node.layers.size());
    break;
  case NodeKind::ClipSampler:
  case NodeKind::BlendSpace1D:
  case NodeKind::BlendSpace2D:
  case NodeKind::RefPose:
    break;
  }
  // A file may connect more than the kind reads; they are shown so that they can be removed.
  return std::max(count, static_cast<u32>(node.inputs.size()));
}

std::string InputName(const GraphNode &node, u32 slot) {
  switch (node.kind) {
  case NodeKind::Blend:
    return slot == 0u ? "A" : slot == 1u ? "B" : "Not used";
  case NodeKind::Additive:
    return slot == 0u ? "Base" : slot == 1u ? "Added" : "Not used";
  case NodeKind::LayeredBlend:
    if (slot == 0u) {
      return "Base";
    }
    if (slot <= node.layers.size() && !node.layers[slot - 1u].mask.empty()) {
      return node.layers[slot - 1u].mask;
    }
    return "Layer " + std::to_string(slot);
  case NodeKind::StateMachine:
    return slot < node.states.size() ? node.states[slot].name : "Not used";
  default:
    return slot == 0u ? "Pose" : "Not used";
  }
}

u32 InputOf(const GraphNode &node, u32 slot) noexcept {
  return slot < node.inputs.size() ? node.inputs[slot] : kNoNode;
}

const AnimGraphAsset *FindGraph(const AnimGraphAsset &root, const GraphPath &level) noexcept {
  return GraphAt(root, level);
}
AnimGraphAsset *FindGraph(AnimGraphAsset &root, const GraphPath &level) noexcept {
  return GraphAt(root, level);
}
const GraphNode *FindMachine(const AnimGraphAsset &root, const GraphPath &level) noexcept {
  const AnimGraphAsset *graph = level.IsMachine() ? GraphAt(root, level) : nullptr;
  return graph != nullptr ? &graph->nodes[level.steps.back()] : nullptr;
}
GraphNode *FindMachine(AnimGraphAsset &root, const GraphPath &level) noexcept {
  AnimGraphAsset *graph = level.IsMachine() ? GraphAt(root, level) : nullptr;
  return graph != nullptr ? &graph->nodes[level.steps.back()] : nullptr;
}
const GraphPlaces *FindPlaces(const GraphPlaces &root, const GraphPath &level) noexcept {
  return PlacesAt(root, level);
}
GraphPlaces *FindPlaces(GraphPlaces &root, const GraphPath &level) noexcept {
  return PlacesAt(root, level);
}
bool LevelExists(const AnimGraphAsset &root, const GraphPath &level) noexcept {
  return GraphAt(root, level) != nullptr;
}

GraphContent MakeEmptyGraph() {
  GraphContent content;
  content.asset.nodes.push_back(GraphNode{.kind = NodeKind::Result});
  content.places.nodes.push_back({.position = {320.0f, 80.0f}});
  return content;
}

u32 AddNode(GraphContent &content, const GraphPath &level, NodeKind kind, glm::vec2 position) {
  AnimGraphAsset &graph = *FindGraph(content.asset, level);
  GraphNode node{.kind = kind};
  if (kind == NodeKind::LayeredBlend) {
    node.layers.emplace_back();
  }
  graph.nodes.push_back(std::move(node));
  FindPlaces(content.places, level)->nodes.push_back({.position = position});
  return static_cast<u32>(graph.nodes.size() - 1u);
}

void RemoveNodes(GraphContent &content, const GraphPath &level, std::span<const u32> nodes) {
  AnimGraphAsset &graph = *FindGraph(content.asset, level);
  GraphPlaces &places = *FindPlaces(content.places, level);
  std::vector<u32> removed(nodes.begin(), nodes.end());
  std::erase_if(removed,
                [&](u32 id) { return id >= graph.nodes.size() || id == graph.result_node; });
  if (removed.empty()) {
    return;
  }
  std::vector<u32> nested;
  for (const u32 id : removed) {
    const std::vector<u32> used = SubGraphsOf(graph.nodes[id]);
    nested.insert(nested.end(), used.begin(), used.end());
  }
  const std::vector<u32> after = IndicesAfter(graph.nodes.size(), removed);
  EraseRemoved(graph.nodes, after);
  EraseRemoved(places.nodes, after);
  for (GraphNode &node : graph.nodes) {
    for (u32 &input : node.inputs) {
      input = input < after.size() ? after[input] : kNoNode;
    }
    TrimInputs(node);
  }
  if (graph.result_node < after.size()) {
    graph.result_node = after[graph.result_node];
  }
  DropUnusedSubGraphs(graph, places, std::move(nested));
}

VoidResult Connect(GraphContent &content, const GraphPath &level, u32 source, u32 node, u32 slot) {
  AnimGraphAsset &graph = *FindGraph(content.asset, level);
  if (source >= graph.nodes.size() || node >= graph.nodes.size() ||
      slot >= InputCount(graph.nodes[node]) || graph.nodes[source].kind == NodeKind::Result) {
    return std::unexpected(Invalid("these cannot be connected"));
  }
  if (Reaches(graph, source, node)) {
    return std::unexpected(Invalid("the graph would get a cycle"));
  }
  std::vector<u32> &inputs = graph.nodes[node].inputs;
  inputs.resize(std::max<size_t>(inputs.size(), slot + 1u), kNoNode);
  inputs[slot] = source;
  return {};
}

void Disconnect(GraphContent &content, const GraphPath &level, u32 node, u32 slot) {
  GraphNode &target = FindGraph(content.asset, level)->nodes[node];
  if (slot < target.inputs.size()) {
    target.inputs[slot] = kNoNode;
    TrimInputs(target);
  }
}

void AddLayer(GraphContent &content, const GraphPath &level, u32 node) {
  FindGraph(content.asset, level)->nodes[node].layers.emplace_back();
}

void RemoveLayer(GraphContent &content, const GraphPath &level, u32 node, u32 layer) {
  GraphNode &target = FindGraph(content.asset, level)->nodes[node];
  if (layer >= target.layers.size()) {
    return;
  }
  target.layers.erase(target.layers.begin() + layer);
  if (layer + 1u < target.inputs.size()) {
    target.inputs.erase(target.inputs.begin() + layer + 1);
    TrimInputs(target);
  }
}

u32 AddState(GraphContent &content, const GraphPath &level, glm::vec2 position) {
  GraphNode &machine = *FindMachine(content.asset, level);
  const u32 index = static_cast<u32>(machine.states.size());
  machine.states.emplace_back(FreeName(machine.states, "State"));
  FindPlaces(content.places, level)->nodes[level.steps.back()].states.push_back(position);
  return index;
}

void RemoveStates(GraphContent &content, const GraphPath &level, std::span<const u32> states) {
  AnimGraphAsset &graph = *FindGraph(content.asset, level);
  GraphPlaces &places = *FindPlaces(content.places, level);
  GraphNode &machine = *FindMachine(content.asset, level);
  std::vector<u32> removed(states.begin(), states.end());
  std::erase_if(removed, [&](u32 index) { return index >= machine.states.size(); });
  if (removed.empty()) {
    return;
  }
  std::vector<u32> nested;
  for (const u32 index : removed) {
    nested.push_back(machine.states[index].sub_graph_index);
  }
  const std::vector<u32> after = IndicesAfter(machine.states.size(), removed);
  EraseRemoved(machine.states, after);
  EraseRemoved(places.nodes[level.steps.back()].states, after);
  EraseRemoved(machine.inputs, after);
  TrimInputs(machine);
  const auto gone = [&](u32 index) { return index < after.size() && after[index] == kNoNode; };
  std::erase_if(machine.transitions, [&](const TransitionDesc &transition) {
    return gone(transition.to) ||
           (transition.from != TransitionDesc::kAnyState && gone(transition.from));
  });
  for (TransitionDesc &transition : machine.transitions) {
    if (transition.from < after.size()) {
      transition.from = after[transition.from];
    }
    if (transition.to < after.size()) {
      transition.to = after[transition.to];
    }
  }
  machine.default_state = machine.default_state < after.size() && !gone(machine.default_state)
                              ? after[machine.default_state]
                              : 0u;
  DropUnusedSubGraphs(graph, places, std::move(nested));
}

u32 AddTransition(GraphContent &content, const GraphPath &level, u32 from, u32 to) {
  GraphNode &machine = *FindMachine(content.asset, level);
  TransitionDesc transition;
  transition.from = from;
  transition.to = to;
  machine.transitions.push_back(std::move(transition));
  return static_cast<u32>(machine.transitions.size() - 1u);
}

void RemoveTransitions(GraphContent &content, const GraphPath &level, std::span<const u32> which) {
  GraphNode &machine = *FindMachine(content.asset, level);
  EraseRemoved(machine.transitions, IndicesAfter(machine.transitions.size(), which));
}

u32 NestGraph(GraphContent &content, const GraphPath &level, u32 state) {
  AnimGraphAsset &graph = *FindGraph(content.asset, level);
  GraphNode &machine = *FindMachine(content.asset, level);
  u32 &index = machine.states[state].sub_graph_index;
  if (index < graph.sub_graphs.size()) {
    return index;
  }
  GraphContent nested = MakeEmptyGraph();
  index = static_cast<u32>(graph.sub_graphs.size());
  graph.sub_graphs.push_back(std::move(nested.asset));
  FindPlaces(content.places, level)->sub_graphs.push_back(std::move(nested.places));
  if (state < machine.inputs.size()) {
    machine.inputs[state] = kNoNode;
    TrimInputs(machine);
  }
  return index;
}

std::string FreeVariableName(const AnimGraphAsset &graph, std::string_view base) {
  return FreeName(graph.variables, base);
}
std::string FreeMaskName(const AnimGraphAsset &graph, std::string_view base) {
  return FreeName(graph.masks, base);
}

VoidResult RenameVariable(AnimGraphAsset &graph, u32 variable, std::string_view name) {
  if (name.empty() || HasName(graph.variables, name)) {
    return std::unexpected(Invalid(name.empty() ? "a variable needs a name"
                                                : "there is already a variable of that name"));
  }
  const std::string before = std::exchange(graph.variables[variable].name, std::string(name));
  if (!before.empty()) {
    ReplaceVariable(graph, before, name);
  }
  return {};
}

VoidResult RenameMask(AnimGraphAsset &graph, u32 mask, std::string_view name) {
  if (name.empty() || HasName(graph.masks, name)) {
    return std::unexpected(
        Invalid(name.empty() ? "a mask needs a name" : "there is already a mask of that name"));
  }
  const std::string before = std::exchange(graph.masks[mask].name, std::string(name));
  if (!before.empty()) {
    ReplaceMask(graph, before, name);
  }
  return {};
}

GraphClip Copy(const GraphContent &content, const GraphPath &level, std::span<const u32> items) {
  const AnimGraphAsset &graph = *FindGraph(content.asset, level);
  const GraphPlaces &places = *FindPlaces(content.places, level);
  GraphClip clip;
  clip.is_states = level.IsMachine();
  AnimGraphAsset &copied = clip.content.asset;
  GraphPlaces &copied_places = clip.content.places;
  std::vector<u32> sorted(items.begin(), items.end());
  std::ranges::sort(sorted);

  if (clip.is_states) {
    const u32 id = level.steps.back();
    GraphNode machine = graph.nodes[id];
    NodePlace place = places.nodes[id];
    std::vector<u32> others;
    for (u32 state = 0u; state < machine.states.size(); ++state) {
      if (!std::ranges::binary_search(sorted, state)) {
        others.push_back(state);
      }
    }
    if (others.size() == machine.states.size()) {
      return clip;
    }
    // Their poses are nodes of the graph around the machine, which are not copied.
    machine.inputs.clear();
    copied.nodes.push_back(std::move(machine));
    copied_places.nodes.push_back(std::move(place));
    MoveSubGraphs(copied.nodes[0], graph, places, copied, copied_places);
    RemoveStates(clip.content, GraphPath{{0u}}, others);
    std::erase_if(copied.nodes[0].transitions, [](const TransitionDesc &transition) {
      return transition.from == TransitionDesc::kAnyState;
    });
    AddUsedNames(copied.nodes[0], graph, copied);
    return clip;
  }

  std::erase_if(sorted,
                [&](u32 id) { return id >= graph.nodes.size() || id == graph.result_node; });
  for (const u32 id : sorted) {
    GraphNode node = graph.nodes[id];
    for (u32 &input : node.inputs) {
      const auto found = std::ranges::lower_bound(sorted, input);
      input = found != sorted.end() && *found == input ? static_cast<u32>(found - sorted.begin())
                                                       : kNoNode;
    }
    TrimInputs(node);
    MoveSubGraphs(node, graph, places, copied, copied_places);
    AddUsedNames(node, graph, copied);
    copied.nodes.push_back(std::move(node));
    copied_places.nodes.push_back(places.nodes[id]);
  }
  return clip;
}

std::vector<u32> Paste(GraphContent &content, const GraphPath &level, const GraphClip &clip,
                       glm::vec2 offset) {
  std::vector<u32> added;
  if (clip.IsEmpty() || clip.is_states != level.IsMachine()) {
    return added;
  }
  AnimGraphAsset &graph = *FindGraph(content.asset, level);
  GraphPlaces &places = *FindPlaces(content.places, level);
  const AnimGraphAsset &from = clip.content.asset;
  const GraphPlaces &from_places = clip.content.places;

  if (clip.is_states) {
    GraphNode source = from.nodes[0];
    MoveSubGraphs(source, from, from_places, graph, places);
    AddUsedNames(source, from, graph);
    GraphNode &machine = *FindMachine(content.asset, level);
    NodePlace &place = places.nodes[level.steps.back()];
    const u32 base = static_cast<u32>(machine.states.size());
    for (u32 state = 0u; state < source.states.size(); ++state) {
      StateDesc copy = source.states[state];
      copy.name = FreeName(machine.states, copy.name);
      machine.states.push_back(std::move(copy));
      place.states.push_back(from_places.nodes[0].states[state] + offset);
      added.push_back(base + state);
    }
    for (TransitionDesc transition : source.transitions) {
      transition.from += base;
      transition.to += base;
      machine.transitions.push_back(std::move(transition));
    }
    return added;
  }

  const u32 base = static_cast<u32>(graph.nodes.size());
  for (u32 id = 0u; id < from.nodes.size(); ++id) {
    GraphNode node = from.nodes[id];
    for (u32 &input : node.inputs) {
      input = input == kNoNode ? kNoNode : input + base;
    }
    MoveSubGraphs(node, from, from_places, graph, places);
    AddUsedNames(node, from, graph);
    graph.nodes.push_back(std::move(node));
    places.nodes.push_back(from_places.nodes[id]);
    places.nodes.back().position += offset;
    added.push_back(base + id);
  }
  return added;
}

std::vector<GraphProblem> FindProblems(const AnimGraphAsset &asset) {
  std::vector<GraphProblem> problems;
  CollectProblems(asset, {}, {}, {}, problems);
  return problems;
}

} // namespace mosaic::editor
