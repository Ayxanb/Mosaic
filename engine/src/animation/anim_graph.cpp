#include <mosaic/animation/anim_graph.hpp>

#include <algorithm>
#include <atomic>
#include <string>
#include <unordered_set>

#include "graph_order.hpp"

namespace mosaic::animation {

namespace {

/* Appends the entries of nested graphs whose name the parent does not have yet, so the parent wins
   on a name collision. Sub-state-machine nodes reference variables and masks by name, so an inlined
   sub-graph's must exist in the flattened graph for the game to drive them. */
template <typename Named> class NameUnion {
public:
  explicit NameUnion(std::vector<Named> &dst) : dst_(dst) {
    for (const Named &entry : dst)
      names_.insert(entry.name);
  }
  void Add(std::vector<Named> &&src) {
    for (Named &entry : src)
      if (names_.insert(entry.name).second)
        dst_.push_back(std::move(entry));
  }

private:
  std::vector<Named> &dst_;
  std::unordered_set<std::string> names_;
};

/* Flattening copies a sub-graph once per state that references it, so nested references multiply
   both the nodes and the bytes. Bound the result before doing the work. */
constexpr u64 kMaxFlattenedNodes = 65536u;
constexpr u64 kMaxFlattenedBytes = 256ull * 1024ull * 1024ull;

template <typename... Strings> [[nodiscard]] u64 TextBytes(const Strings &...strings) {
  return (u64{0} + ... + strings.size());
}

[[nodiscard]] u64 CopyBytes(const GraphNode &n) {
  u64 bytes = sizeof(n) + n.inputs.size() * sizeof(u32) +
              TextBytes(n.name, n.clip, n.x_var, n.y_var, n.weight_var, n.rate_var, n.sync_group,
                        n.mask, n.joint_a, n.joint_b, n.joint_c, n.joint_a2, n.joint_b2, n.joint_c2,
                        n.target_var, n.target_var2, n.pole_var);
  for (const BlendSample1D &s : n.samples_1d)
    bytes += sizeof(s) + s.clip.size();
  for (const BlendSample2D &s : n.samples_2d)
    bytes += sizeof(s) + s.clip.size();
  for (const StateDesc &s : n.states)
    bytes += sizeof(s) + s.name.size();
  for (const LayerDesc &l : n.layers)
    bytes += sizeof(l) + TextBytes(l.mask, l.weight_var);
  for (const std::string &joint : n.chain_joints)
    bytes += sizeof(joint) + joint.size();
  for (const TransitionDesc &t : n.transitions) {
    bytes += sizeof(t);
    for (const Condition &c : t.conditions)
      bytes += sizeof(c) + c.var.size();
  }
  return bytes;
}

struct FlattenCost {
  u64 nodes = 0u;  /* in the flat graph */
  u64 bytes = 0u;  /* of the graph as authored, nested graphs included */
  u64 copied = 0u; /* bytes that flattening it copies */
};

[[nodiscard]] FlattenCost MeasureFlatten(const AnimGraphAsset &a) {
  std::vector<FlattenCost> subs;
  subs.reserve(a.sub_graphs.size());
  FlattenCost cost{.nodes = a.nodes.size(), .bytes = sizeof(a)};
  for (const AnimGraphAsset &sub : a.sub_graphs)
    cost.bytes += subs.emplace_back(MeasureFlatten(sub)).bytes;
  for (const AnimVar &v : a.variables)
    cost.bytes += sizeof(v) + v.name.size();
  for (const BoneMask &m : a.masks) {
    cost.bytes += sizeof(m) + m.name.size();
    for (const BoneMaskEntry &e : m.entries)
      cost.bytes += sizeof(e) + e.joint.size();
  }
  for (const GraphNode &n : a.nodes) {
    cost.bytes += CopyBytes(n);
    if (n.kind != NodeKind::StateMachine)
      continue;
    for (const StateDesc &s : n.states) {
      if (s.sub_graph_index >= subs.size())
        continue;
      /* Saturated at every step, so that nested products cannot wrap. */
      const FlattenCost &sub = subs[s.sub_graph_index];
      cost.nodes = std::min(cost.nodes + sub.nodes, kMaxFlattenedNodes + 1u);
      cost.copied = std::min(cost.copied + sub.bytes + sub.copied, kMaxFlattenedBytes + 1u);
    }
  }
  return cost;
}

/* Inline every state's nested sub-state-machine into `a` in place: recursively
   flatten the sub-graph, append its nodes (input ids offset by the current node
   count), union its variables/masks, and wire the owning state's content input
   to the sub-graph's Result node. After this returns no state carries a
   sub_graph_index and the graph is one flat node array - the evaluator's
   active-set walk then descends nested SMs uniformly via SmContent. */
void FlattenSubStateMachines(AnimGraphAsset &a) {
  if (a.sub_graphs.empty())
    return;
  NameUnion variables(a.variables);
  NameUnion masks(a.masks);
  /* Only the authored nodes: an index in an appended one is out of range in its own graph and must
     not select a graph of this one. */
  const u32 authored = static_cast<u32>(a.nodes.size());
  for (u32 i = 0; i < authored; ++i) {
    if (a.nodes[i].kind != NodeKind::StateMachine)
      continue;
    const u32 nstates = static_cast<u32>(a.nodes[i].states.size());
    for (u32 s = 0; s < nstates; ++s) {
      const u32 sub_idx = a.nodes[i].states[s].sub_graph_index;
      if (sub_idx == U32_MAX || sub_idx >= a.sub_graphs.size())
        continue;

      AnimGraphAsset sub = a.sub_graphs[sub_idx]; /* copy before any reallocation */
      FlattenSubStateMachines(sub);
      variables.Add(std::move(sub.variables));
      masks.Add(std::move(sub.masks));

      const u32 base = static_cast<u32>(a.nodes.size());
      for (GraphNode &node : sub.nodes) {
        for (u32 &in : node.inputs)
          in += base;
        a.nodes.push_back(std::move(node)); /* may reallocate a.nodes */
      }

      /* Re-index after the (possibly reallocating) appends. The state's content
         is the sub-graph's Result node; grow the inputs array (parallel to
         states) if it doesn't reach state s. */
      GraphNode &sm = a.nodes[i];
      if (sm.inputs.size() < nstates)
        sm.inputs.resize(nstates, U32_MAX);
      sm.inputs[s] = base + sub.result_node;
      sm.states[s].sub_graph_index = U32_MAX;
    }
  }
  a.sub_graphs.clear();
}

} /* namespace */

Result<AnimGraphDef> Compile(const AnimGraphAsset &asset) {
  /* Inline nested state machines into a single flat node array first, so
     validation and the topological sort operate on exactly what the evaluator
     will run. */
  const FlattenCost cost = MeasureFlatten(asset);
  if (cost.nodes > kMaxFlattenedNodes || cost.copied > kMaxFlattenedBytes)
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "animation graph expands to too many nodes"});
  AnimGraphAsset flat = asset;
  FlattenSubStateMachines(flat);

  /* One diagnostics pass gates compilation; warnings are the host's business.
   */
  for (const GraphIssue &issue : ValidateGraph(flat))
    if (issue.severity == IssueSeverity::Error)
      return std::unexpected(Error{ErrorCategory::InvalidArgument, issue.message});

  /* From every node, so that disconnected ones are kept. Validation already rejected cycles and bad
     input ids. */
  const u32 n = static_cast<u32>(flat.nodes.size());
  DepthFirstOrder walk(flat.nodes);
  for (u32 u = 0; u < n; ++u)
    (void)walk.Visit(u);
  const std::vector<u32> &order = walk.Order();

  /* Remap authoring ids -> sorted positions and rebuild. */
  std::vector<u32> new_pos(n, 0);
  for (u32 k = 0; k < order.size(); ++k)
    new_pos[order[k]] = k;

  static std::atomic<u64> next_id{0};
  AnimGraphDef out;
  out.id = ++next_id;
  out.nodes.reserve(n);
  for (u32 k = 0; k < order.size(); ++k) {
    GraphNode node = flat.nodes[order[k]];
    for (u32 &in : node.inputs)
      in = new_pos[in];

    /* Pre-sort BlendSpace1D samples by threshold once at compile time so the
       evaluator can use the in-place order directly every frame. */
    if (node.kind == NodeKind::BlendSpace1D && node.samples_1d.size() > 1) {
      std::sort(
          node.samples_1d.begin(), node.samples_1d.end(),
          [](const BlendSample1D &a, const BlendSample1D &b) { return a.threshold < b.threshold; });
    }

    out.nodes.push_back(std::move(node));
  }
  out.variables = flat.variables;
  out.masks = flat.masks;
  out.result_index = new_pos[flat.result_node];
  return out;
}

} /* namespace mosaic::animation */
