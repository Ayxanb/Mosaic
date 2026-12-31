#include "modules/editor_ai_debug/tree_picture.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <type_traits>
#include <variant>

#include <glm/vec3.hpp>

#include <mosaic/ecs/ecs.hpp>

namespace mosaic::editor {

using ai::BehaviorTree;
using ai::Blackboard;
using ai::BtNode;
using ai::BtNodeKind;

namespace {

constexpr u32 kDeepest = 128u;

// Returns the middle of the node that was placed. `free` is where the next leaf goes.
f32 Place(const BehaviorTree &tree, u32 node, u32 parent, u32 depth, f32 &free,
          TreePicture &picture) {
  constexpr glm::vec2 kNode = TreePicture::kNode;
  constexpr glm::vec2 kGap = TreePicture::kGap;
  const size_t at = picture.items.size();
  const f32 y = static_cast<f32>(depth) * (kNode.y + kGap.y);
  picture.items.push_back({.node = node, .parent = parent, .position = {0.0f, y}});
  picture.size.y = std::max(picture.size.y, y + kNode.y);
  std::optional<f32> first;
  f32 last = 0.0f;
  if (depth < kDeepest) {
    for (const u32 child : tree.nodes[node].children) {
      if (child < tree.nodes.size()) {
        last = Place(tree, child, static_cast<u32>(at), depth + 1u, free, picture);
        first = first.value_or(last);
      }
    }
  }
  if (!first) {
    first = last = free + kNode.x * 0.5f;
    free += kNode.x + kGap.x;
    picture.size.x = std::max(picture.size.x, free - kGap.x);
  }
  const f32 middle = (*first + last) * 0.5f;
  picture.items[at].position.x = middle - kNode.x * 0.5f;
  return middle;
}

// `known` says that the node runs because its parent does. Returns whether it runs.
bool Mark(const BehaviorTree &tree, const Blackboard &blackboard, u32 node, bool known, u32 depth,
          std::vector<u8> &running) {
  if (node >= tree.nodes.size() || depth > kDeepest) {
    return false;
  }
  const BtNode &described = tree.nodes[node];
  bool runs = known;
  switch (described.kind) {
  case BtNodeKind::Sequence:
  case BtNodeKind::Selector:
  case BtNodeKind::UtilitySelector:
    if (const u32 child = blackboard.GetNodeMemory(node); child != U32_MAX) {
      (void)Mark(tree, blackboard, child, true, depth + 1u, running);
      runs = true;
    }
    break;
  case BtNodeKind::Parallel:
    for (const u32 child : described.children) {
      const bool child_runs = blackboard.IsChildRunning(child);
      runs = Mark(tree, blackboard, child, child_runs, depth + 1u, running) || runs;
    }
    break;
  case BtNodeKind::Inverter:
  case BtNodeKind::Succeeder:
  case BtNodeKind::Repeater:
  case BtNodeKind::UtilityOption:
    if (!described.children.empty()) {
      // A repeater keeps running when its child does not.
      const bool child_runs = known && described.kind != BtNodeKind::Repeater;
      runs = Mark(tree, blackboard, described.children.front(), child_runs, depth + 1u, running) ||
             runs;
    }
    break;
  case BtNodeKind::Action:
  case BtNodeKind::Condition:
    break;
  }
  running[node] |= runs ? 1u : 0u;
  return runs;
}

} // namespace

TreePicture ArrangeTree(const BehaviorTree &tree) {
  TreePicture picture;
  if (tree.root < tree.nodes.size()) {
    f32 free = 0.0f;
    (void)Place(tree, tree.root, U32_MAX, 0u, free, picture);
  }
  return picture;
}

std::vector<u8> RunningNodes(const BehaviorTree &tree, const Blackboard &blackboard) {
  std::vector<u8> running(tree.nodes.size(), 0u);
  (void)Mark(tree, blackboard, tree.root, false, 0u, running);
  return running;
}

std::string_view TreeNodeName(BtNodeKind kind) noexcept {
  constexpr std::array<std::string_view, 10> kNames{
      "Sequence", "Selector", "Parallel",  "Inverter",         "Succeeder",
      "Repeater", "Action",   "Condition", "Utility selector", "Option"};
  const auto index = static_cast<size_t>(kind);
  return index < kNames.size() ? kNames[index] : "Unknown";
}

std::string BlackboardText(const Blackboard::Value &value) {
  return std::visit(
      []<typename T>(const T &held) -> std::string {
        if constexpr (std::is_same_v<T, f32>) {
          return std::format("{:g}", held);
        } else if constexpr (std::is_same_v<T, bool>) {
          return held ? "true" : "false";
        } else if constexpr (std::is_same_v<T, glm::vec3>) {
          return std::format("{:.2f}, {:.2f}, {:.2f}", held.x, held.y, held.z);
        } else if constexpr (std::is_same_v<T, ecs::Entity>) {
          return held.IsValid() ? std::format("entity {}", held.index) : "no entity";
        } else if constexpr (std::is_same_v<T, void *>) {
          return held != nullptr ? "a pointer" : "null";
        } else {
          return std::format("{}", held);
        }
      },
      value);
}

} // namespace mosaic::editor
