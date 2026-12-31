#include "modules/editor_anim_graph/graph_layout.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace mosaic::editor {

using animation::AnimGraphAsset;
using animation::GraphNode;
using animation::NodeKind;
using animation::TransitionDesc;

namespace {

constexpr glm::vec2 kGap{70.0f, 26.0f};
constexpr glm::vec2 kStart{40.0f, 40.0f};
constexpr u64 kVersion = 1u;

// Longest way from each node to one that nobody uses, so that every node is left of its users.
[[nodiscard]] std::vector<u32> Columns(const AnimGraphAsset &graph) {
  const u32 count = static_cast<u32>(graph.nodes.size());
  const auto for_each_input = [&](u32 id, auto &&fn) {
    for (const u32 input : graph.nodes[id].inputs) {
      if (input < count && input != id) {
        fn(input);
      }
    }
  };
  std::vector<u32> users(count, 0u);
  for (u32 id = 0u; id < count; ++id) {
    for_each_input(id, [&](u32 input) { ++users[input]; });
  }
  // A node follows its last user. A file may hold a cycle, whose nodes never do.
  std::vector<u32> column(count, 0u);
  std::vector<u32> open;
  for (u32 id = 0u; id < count; ++id) {
    if (users[id] == 0u) {
      open.push_back(id);
    }
  }
  for (size_t at = 0u; at < open.size(); ++at) {
    const u32 id = open[at];
    for_each_input(id, [&](u32 input) {
      column[input] = std::max(column[input], column[id] + 1u);
      if (--users[input] == 0u) {
        open.push_back(input);
      }
    });
  }
  return column;
}

// The order in which a reader comes across the nodes: from the result along the inputs.
void Visit(const AnimGraphAsset &graph, u32 id, std::vector<u8> &seen, std::vector<u32> &order) {
  std::vector<u32> open{id};
  while (!open.empty()) {
    const u32 next = open.back();
    open.pop_back();
    if (next >= graph.nodes.size() || std::exchange(seen[next], u8{1})) {
      continue;
    }
    order.push_back(next);
    const std::vector<u32> &inputs = graph.nodes[next].inputs;
    open.insert(open.end(), inputs.rbegin(), inputs.rend());
  }
}

void ArrangeStates(const GraphNode &machine, NodePlace &place) {
  const u32 count = static_cast<u32>(machine.states.size());
  // Steps from the default state; those that no transition leads to come last.
  std::vector<u32> column(count, U32_MAX);
  std::vector<u32> open;
  if (machine.default_state < count) {
    column[machine.default_state] = 0u;
    open.push_back(machine.default_state);
  }
  std::vector<const TransitionDesc *> leaving;
  leaving.reserve(machine.transitions.size());
  for (const TransitionDesc &transition : machine.transitions) {
    leaving.push_back(&transition);
  }
  std::ranges::stable_sort(leaving, {}, &TransitionDesc::from);
  u32 last = 0u;
  for (size_t at = 0u; at < open.size(); ++at) {
    const u32 from = open[at];
    for (const TransitionDesc *transition :
         std::ranges::equal_range(leaving, from, {}, &TransitionDesc::from)) {
      if (transition->to < count && column[transition->to] == U32_MAX) {
        column[transition->to] = column[from] + 1u;
        last = std::max(last, column[transition->to]);
        open.push_back(transition->to);
      }
    }
  }
  // Any state has the first row to itself, so that its links do not run behind the others.
  place.any_state = kStart;
  std::vector<f32> bottom(last + 2u, kStart.y + NodeMetrics::kStateHeight + 2.0f * kGap.y);
  place.states.assign(count, {});
  for (u32 state = 0u; state < count; ++state) {
    const u32 at = std::min(column[state], last + 1u);
    place.states[state] = {
        kStart.x + static_cast<f32>(at) * (NodeMetrics::kStateWidth + 1.5f * kGap.x), bottom[at]};
    bottom[at] += NodeMetrics::kStateHeight + 1.5f * kGap.y;
  }
}

[[nodiscard]] JsonValue Point(glm::vec2 point) {
  // Push cannot fail on an array, and Set not on an object.
  JsonValue array = JsonValue::Array();
  (void)array.Push(JsonValue(std::round(point.x)));
  (void)array.Push(JsonValue(std::round(point.y)));
  return array;
}

[[nodiscard]] std::optional<glm::vec2> Point(std::optional<JsonView> value) {
  if (!value || !value->IsArray() || value->Size() != 2u) {
    return std::nullopt;
  }
  const auto x = value->At(0u).AsF64();
  const auto y = value->At(1u).AsF64();
  if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)) {
    return std::nullopt;
  }
  return glm::vec2(static_cast<f32>(*x), static_cast<f32>(*y));
}

[[nodiscard]] JsonValue WriteGraph(const GraphPlaces &places) {
  JsonValue nodes = JsonValue::Array();
  for (const NodePlace &place : places.nodes) {
    JsonValue node = JsonValue::Object();
    (void)node.Set("at", Point(place.position));
    if (!place.states.empty()) {
      JsonValue states = JsonValue::Array();
      for (const glm::vec2 state : place.states) {
        (void)states.Push(Point(state));
      }
      (void)node.Set("any", Point(place.any_state));
      (void)node.Set("states", std::move(states));
    }
    (void)nodes.Push(std::move(node));
  }
  JsonValue graph = JsonValue::Object();
  (void)graph.Set("nodes", std::move(nodes));
  if (!places.sub_graphs.empty()) {
    JsonValue nested = JsonValue::Array();
    for (const GraphPlaces &sub : places.sub_graphs) {
      (void)nested.Push(WriteGraph(sub));
    }
    (void)graph.Set("sub_graphs", std::move(nested));
  }
  return graph;
}

// Puts what the document has over an arrangement of the asset.
void ReadGraph(JsonView document, const AnimGraphAsset &asset, GraphPlaces &places) {
  const std::optional<JsonView> nodes = document.Find("nodes");
  if (nodes && nodes->IsArray() && nodes->Size() == asset.nodes.size()) {
    std::vector<NodePlace> read = places.nodes;
    bool complete = true;
    for (u64 id = 0u; id < read.size(); ++id) {
      const JsonView node = nodes->At(id);
      const std::optional<glm::vec2> at = Point(node.Find("at"));
      if (!at) {
        complete = false;
        break;
      }
      read[id].position = *at;
      const std::optional<JsonView> states = node.Find("states");
      if (!states || !states->IsArray() || states->Size() != read[id].states.size()) {
        continue;
      }
      std::vector<glm::vec2> positions;
      for (u64 state = 0u; state < states->Size(); ++state) {
        if (const std::optional<glm::vec2> position = Point(states->At(state))) {
          positions.push_back(*position);
        }
      }
      const std::optional<glm::vec2> any = Point(node.Find("any"));
      if (any && positions.size() == read[id].states.size()) {
        read[id].any_state = *any;
        read[id].states = std::move(positions);
      }
    }
    if (complete) {
      places.nodes = std::move(read);
    }
  }
  const std::optional<JsonView> nested = document.Find("sub_graphs");
  if (nested && nested->IsArray() && nested->Size() == asset.sub_graphs.size()) {
    for (u64 i = 0u; i < nested->Size(); ++i) {
      ReadGraph(nested->At(i), asset.sub_graphs[i], places.sub_graphs[i]);
    }
  }
}

} // namespace

glm::vec2 NodeExtent(const GraphNode &node) noexcept {
  const u32 rows = std::max(InputCount(node), 1u);
  return {NodeMetrics::kWidth,
          NodeMetrics::kTitle + NodeMetrics::kRow * static_cast<f32>(rows) + NodeMetrics::kBottom};
}

GraphPlaces ArrangeGraph(const AnimGraphAsset &asset) {
  GraphPlaces places;
  const u32 count = static_cast<u32>(asset.nodes.size());
  places.nodes.resize(count);
  const std::vector<u32> column = Columns(asset);
  const u32 last = count > 0u ? *std::ranges::max_element(column) : 0u;

  std::vector<u8> seen(count, 0u);
  std::vector<u32> order;
  Visit(asset, asset.result_node, seen, order);
  for (u32 id = 0u; id < count; ++id) {
    if (column[id] == 0u) {
      Visit(asset, id, seen, order);
    }
  }
  for (u32 id = 0u; id < count; ++id) {
    Visit(asset, id, seen, order);
  }

  std::vector<f32> bottom(last + 1u, 0.0f);
  for (const u32 id : order) {
    f32 &y = bottom[column[id]];
    places.nodes[id].position = {
        kStart.x + static_cast<f32>(last - column[id]) * (NodeMetrics::kWidth + kGap.x), y};
    y += NodeExtent(asset.nodes[id]).y + kGap.y;
  }
  // Each column is centered beside the tallest one.
  const f32 tallest = *std::ranges::max_element(bottom);
  for (u32 id = 0u; id < count; ++id) {
    places.nodes[id].position.y += kStart.y + std::floor((tallest - bottom[column[id]]) * 0.5f);
    if (asset.nodes[id].kind == NodeKind::StateMachine) {
      ArrangeStates(asset.nodes[id], places.nodes[id]);
    }
  }
  for (const AnimGraphAsset &nested : asset.sub_graphs) {
    places.sub_graphs.push_back(ArrangeGraph(nested));
  }
  return places;
}

JsonValue WritePlaces(const GraphPlaces &places) {
  JsonValue document = WriteGraph(places);
  (void)document.Set("schema_version", JsonValue(kVersion));
  return document;
}

Result<GraphPlaces> ReadPlaces(JsonView document, const AnimGraphAsset &asset) {
  const std::optional<JsonView> version = document.Find("schema_version");
  if (!version || version->AsU64().value_or(0u) != kVersion) {
    return std::unexpected(
        Error{ErrorCategory::UnsupportedFormat, "the positions are of another version"});
  }
  GraphPlaces places = ArrangeGraph(asset);
  ReadGraph(document, asset, places);
  return places;
}

} // namespace mosaic::editor
