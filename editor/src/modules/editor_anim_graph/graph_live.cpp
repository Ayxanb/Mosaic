#include "modules/editor_anim_graph/graph_live.hpp"

#include <algorithm>
#include <charconv>
#include <string>

namespace mosaic::editor {

using animation::AnimGraphAsset;
using animation::GraphNode;
using animation::NodeKind;

namespace {

// Names every node by its number in `sources`. Compiling keeps names, which tells afterwards where
// a node came from, whatever it did with them.
void Tag(AnimGraphAsset &graph, const GraphPath &level,
         std::vector<CompiledNodes::Source> &sources) {
  for (u32 id = 0u; id < graph.nodes.size(); ++id) {
    graph.nodes[id].name = std::to_string(sources.size());
    sources.push_back({level, id});
  }
  std::vector<u8> done(graph.sub_graphs.size(), 0u);
  for (u32 id = 0u; id < graph.nodes.size(); ++id) {
    if (graph.nodes[id].kind != NodeKind::StateMachine) {
      continue;
    }
    for (const animation::StateDesc &state : graph.nodes[id].states) {
      const u32 nested = state.sub_graph_index;
      if (nested < done.size() && done[nested] == 0u) {
        done[nested] = 1u;
        Tag(graph.sub_graphs[nested], level.Into(id).Into(nested), sources);
      }
    }
  }
}

} // namespace

CompiledNodes::CompiledNodes(const AnimGraphAsset &asset) {
  AnimGraphAsset tagged = asset;
  std::vector<Source> all;
  Tag(tagged, {}, all);
  const auto compiled = animation::Compile(tagged);
  if (!compiled) {
    return;
  }
  sources_.reserve(compiled->nodes.size());
  for (const GraphNode &node : compiled->nodes) {
    size_t number = 0u;
    std::from_chars(node.name.data(), node.name.data() + node.name.size(), number);
    sources_.push_back(all[number]);
  }
}

bool CompiledNodes::Match(const AnimGraphAsset &asset,
                          const animation::AnimGraphDef &definition) const {
  if (sources_.empty() || definition.nodes.size() != sources_.size()) {
    return false;
  }
  for (size_t i = 0u; i < sources_.size(); ++i) {
    const AnimGraphAsset *const graph = FindGraph(asset, sources_[i].level);
    if (graph == nullptr || sources_[i].node >= graph->nodes.size()) {
      return false;
    }
    const GraphNode &node = graph->nodes[sources_[i].node];
    const GraphNode &running = definition.nodes[i];
    const auto same_state = [](const auto &a, const auto &b) { return a.name == b.name; };
    const auto same_transition = [](const auto &a, const auto &b) {
      return a.from == b.from && a.to == b.to;
    };
    if (node.kind != running.kind || node.name != running.name || node.clip != running.clip ||
        !std::ranges::equal(node.states, running.states, same_state) ||
        !std::ranges::equal(node.transitions, running.transitions, same_transition)) {
      return false;
    }
  }
  return true;
}

LiveLevel ReadLive(const CompiledNodes &nodes, const AnimGraphAsset &asset, const GraphPath &level,
                   const animation::AnimGraphContext &context) {
  LiveLevel live;
  const AnimGraphAsset *const graph = FindGraph(asset, level);
  if (graph == nullptr) {
    return live;
  }
  live.active.assign(graph->nodes.size(), 0u);
  GraphPath around = level;
  if (level.IsMachine()) {
    around.steps.pop_back();
  }
  const std::vector<CompiledNodes::Source> &sources = nodes.Sources();
  const auto is_active = [&](size_t i) {
    return i < context.active_scratch.size() && context.active_scratch[i] != 0u;
  };
  const animation::SmRuntime *running = nullptr;
  for (size_t i = 0u; i < sources.size(); ++i) {
    if (sources[i].level != around || sources[i].node >= live.active.size()) {
      continue;
    }
    live.active[sources[i].node] |= is_active(i) ? 1u : 0u;
    // States that share a nested graph have copies of its machines; the running one is shown.
    if (level.IsMachine() && sources[i].node == level.steps.back() &&
        (running == nullptr || is_active(i))) {
      running = context.TrySmRuntime(static_cast<u32>(i));
    }
  }
  const GraphNode *const machine = FindMachine(asset, level);
  if (running == nullptr || machine == nullptr || running->current >= machine->states.size()) {
    return live;
  }
  live.state = running->current;
  if (running->transition_dur > 0.0f && running->prev < machine->states.size()) {
    live.previous = running->prev;
    live.progress = std::clamp(running->transition_time / running->transition_dur, 0.0f, 1.0f);
    for (u32 i = 0u; i < machine->transitions.size(); ++i) {
      const animation::TransitionDesc &transition = machine->transitions[i];
      if (transition.to == live.state &&
          (transition.from == live.previous ||
           transition.from == animation::TransitionDesc::kAnyState)) {
        live.transition = i;
        break;
      }
    }
  }
  return live;
}

} // namespace mosaic::editor
