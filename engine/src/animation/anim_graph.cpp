#include <mosaic/animation/anim_graph.hpp>

#include <algorithm>
#include <atomic>

namespace mosaic::animation {

namespace {

/* Add any of `src`'s variables whose name isn't already declared in `dst`
   (parent wins on a name collision). Sub-state-machine nodes reference
   variables by name, so an inlined sub-SM's variables must exist in the
   flattened graph for the game to drive them. Masks follow the same rule. */
void MergeVariables(AnimGraphAsset &dst, const AnimGraphAsset &src) {
  for (const AnimVar &v : src.variables) {
    bool present = false;
    for (const AnimVar &e : dst.variables)
      if (e.name == v.name) {
        present = true;
        break;
      }
    if (!present)
      dst.variables.push_back(v);
  }
}

void MergeMasks(AnimGraphAsset &dst, const AnimGraphAsset &src) {
  for (const BoneMask &m : src.masks) {
    bool present = false;
    for (const BoneMask &e : dst.masks)
      if (e.name == m.name) {
        present = true;
        break;
      }
    if (!present)
      dst.masks.push_back(m);
  }
}

/* Flattening copies a sub-graph once per state that references it, so nested
   references multiply. Bound the result before doing the work. */
constexpr u64 kMaxFlattenedNodes = 65536u;

u64 FlattenedNodeCount(const AnimGraphAsset &a) {
  std::vector<u64> sub_counts;
  sub_counts.reserve(a.sub_graphs.size());
  for (const AnimGraphAsset &sub : a.sub_graphs)
    sub_counts.push_back(FlattenedNodeCount(sub));
  u64 total = a.nodes.size();
  for (const GraphNode &n : a.nodes) {
    if (n.kind != NodeKind::StateMachine)
      continue;
    for (const StateDesc &s : n.states)
      if (s.sub_graph_index < sub_counts.size())
        total = std::min(total + sub_counts[s.sub_graph_index], kMaxFlattenedNodes + 1u);
  }
  return std::min(total, kMaxFlattenedNodes + 1u);
}

/* Inline every state's nested sub-state-machine into `a` in place: recursively
   flatten the sub-graph, append its nodes (input ids offset by the current node
   count), union its variables/masks, and wire the owning state's content input
   to the sub-graph's Result node. After this returns no state carries a
   sub_graph_index and the graph is one flat node array - the evaluator's
   active-set walk then descends nested SMs uniformly via SmContent. */
void FlattenSubStateMachines(AnimGraphAsset &a) {
  for (u32 i = 0; i < a.nodes.size(); ++i) {
    if (a.nodes[i].kind != NodeKind::StateMachine)
      continue;
    const u32 nstates = static_cast<u32>(a.nodes[i].states.size());
    for (u32 s = 0; s < nstates; ++s) {
      const u32 sub_idx = a.nodes[i].states[s].sub_graph_index;
      if (sub_idx == U32_MAX || sub_idx >= a.sub_graphs.size())
        continue;

      AnimGraphAsset sub = a.sub_graphs[sub_idx]; /* copy before any reallocation */
      FlattenSubStateMachines(sub);
      MergeVariables(a, sub);
      MergeMasks(a, sub);

      const u32 base = static_cast<u32>(a.nodes.size());
      for (const GraphNode &sn : sub.nodes) {
        GraphNode copy = sn;
        for (u32 &in : copy.inputs)
          in += base;
        a.nodes.push_back(std::move(copy)); /* may reallocate a.nodes */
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
  if (FlattenedNodeCount(asset) > kMaxFlattenedNodes)
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "animation graph expands to too many nodes"});
  AnimGraphAsset flat = asset;
  FlattenSubStateMachines(flat);

  /* One diagnostics pass gates compilation; warnings are the host's business.
   */
  for (const GraphIssue &issue : ValidateGraph(flat))
    if (issue.severity == IssueSeverity::Error)
      return std::unexpected(Error{ErrorCategory::InvalidArgument, issue.message});

  /* Post-order DFS from every node (so disconnected nodes are kept) -> children
     before parents. Validation already rejected cycles and bad input ids. */
  const u32 n = static_cast<u32>(flat.nodes.size());
  enum { kWhite, kGray, kBlack };
  std::vector<u8> color(n, kWhite);
  std::vector<u32> order;
  order.reserve(n);

  struct DfsVisitor {
    const AnimGraphAsset &asset;
    std::vector<u8> &color;
    std::vector<u32> &order;
    void Visit(u32 u) const {
      color[u] = kGray;
      for (u32 child : asset.nodes[u].inputs)
        if (color[child] == kWhite)
          Visit(child);
      color[u] = kBlack;
      order.push_back(u);
    }
  };
  const DfsVisitor dfs{flat, color, order};
  for (u32 u = 0; u < n; ++u)
    if (color[u] == kWhite)
      dfs.Visit(u);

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
