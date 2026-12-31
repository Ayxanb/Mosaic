#pragma once

#include <utility>
#include <vector>

#include <mosaic/animation/anim_graph.hpp>

namespace mosaic::animation {

/* Depth-first order over node inputs, children before parents. The walk keeps its own stack: the
   length of an input chain comes from a file and must not be recursion depth. Every input id must
   be a valid node. */
class DepthFirstOrder {
public:
  explicit DepthFirstOrder(const std::vector<GraphNode> &nodes)
      : nodes_(nodes), marks_(nodes.size(), Mark::None) {
    order_.reserve(nodes.size());
  }

  /* Appends `root` and what it reaches, without the nodes of earlier visits. Returns false at the
     first cycle, after which only Visited() is meaningful. */
  [[nodiscard]] bool Visit(u32 root) {
    if (Visited(root))
      return true;
    marks_[root] = Mark::Open;
    open_.assign(1u, {root, 0u});
    while (!open_.empty()) {
      auto &[id, next] = open_.back();
      const std::vector<u32> &inputs = nodes_[id].inputs;
      if (next == inputs.size()) {
        marks_[id] = Mark::Closed;
        order_.push_back(id);
        open_.pop_back();
        continue;
      }
      const u32 child = inputs[next++];
      if (marks_[child] == Mark::Open)
        return false;
      if (marks_[child] == Mark::None) {
        marks_[child] = Mark::Open;
        open_.emplace_back(child, 0u);
      }
    }
    return true;
  }

  [[nodiscard]] bool Visited(u32 id) const noexcept { return marks_[id] != Mark::None; }
  [[nodiscard]] const std::vector<u32> &Order() const noexcept { return order_; }

private:
  enum class Mark : u8 { None, Open, Closed };

  const std::vector<GraphNode> &nodes_;
  std::vector<Mark> marks_;
  std::vector<u32> order_;
  std::vector<std::pair<u32, size_t>> open_; /* a node and its next input */
};

} /* namespace mosaic::animation */
