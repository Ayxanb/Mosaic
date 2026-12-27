#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

#include <mosaic/ai/behavior_tree.hpp>
#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// Where the nodes of a behavior tree are drawn, from the top down, in units of an unscaled UI.
struct TreePicture {
  static constexpr glm::vec2 kNode{136.0f, 44.0f};
  static constexpr glm::vec2 kGap{16.0f, 34.0f};

  struct Item {
    u32 node = 0u;
    u32 parent = U32_MAX; ///< Index into items.
    glm::vec2 position{0.0f};
  };
  std::vector<Item> items{}; ///< A parent is before its children.
  glm::vec2 size{0.0f};
};
/// A parent is above the middle of its children, and nothing overlaps. Leaves out indices that lead
/// nowhere and whatever is deeper than the engine follows.
[[nodiscard]] TreePicture ArrangeTree(const ai::BehaviorTree &tree);

/// Parallel to the nodes of the tree: whether the node was running after the last tick, as far as
/// the engine records that. It does for sequences, selectors and parallels; a tree without one of
/// them running looks idle.
[[nodiscard]] std::vector<u8> RunningNodes(const ai::BehaviorTree &tree,
                                           const ai::Blackboard &blackboard);

[[nodiscard]] std::string_view TreeNodeName(ai::BtNodeKind kind) noexcept;
[[nodiscard]] std::string BlackboardText(const ai::Blackboard::Value &value);

} // namespace mosaic::editor
