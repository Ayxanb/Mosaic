#pragma once

#include <vector>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/base/defines.hpp>

#include "modules/editor_anim_graph/graph_model.hpp"

namespace mosaic::editor {

/// Which node of the edited graph each node of a compiled one was made from. Compiling sorts the
/// nodes and copies nested graphs into the graph around them, once for every state that has them.
class CompiledNodes {
public:
  struct Source {
    GraphPath level{};
    u32 node = 0u;
  };

  CompiledNodes() = default;
  /// Empty when the graph does not compile.
  explicit CompiledNodes(const animation::AnimGraphAsset &asset);

  /// Whether `definition` has the same nodes. It does not when it was compiled from the file before
  /// the graph was edited; then the two cannot be compared.
  [[nodiscard]] bool Match(const animation::AnimGraphAsset &asset,
                           const animation::AnimGraphDef &definition) const;
  /// Parallel to AnimGraphDef::nodes.
  [[nodiscard]] const std::vector<Source> &Sources() const noexcept { return sources_; }

private:
  std::vector<Source> sources_{};
};

/// What a running graph does on one level.
struct LiveLevel {
  std::vector<u8> active{}; ///< Parallel to the nodes: whether they contribute to the pose.
  // Of a level of states:
  u32 state = kNoNode;
  u32 previous = kNoNode;   ///< The state that is being left, while there is a transition.
  u32 transition = kNoNode; ///< The first transition that leads from `previous` to `state`.
  f32 progress = 0.0f;      ///< Of the transition, 0 to 1.
};
/// `nodes` must match the definition that `context` runs.
[[nodiscard]] LiveLevel ReadLive(const CompiledNodes &nodes, const animation::AnimGraphAsset &asset,
                                 const GraphPath &level,
                                 const animation::AnimGraphContext &context);

} // namespace mosaic::editor
