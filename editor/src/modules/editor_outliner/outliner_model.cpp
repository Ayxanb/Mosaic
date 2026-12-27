#include "modules/editor_outliner/outliner_model.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include <mosaic/ecs/components_core.hpp>

#include "modules/editor_core/fuzzy_match.hpp"
#include "modules/editor_core/undo_stack.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] ecs::Entity ParentOf(const ecs::World &world, ecs::Entity entity) noexcept {
  const auto *links = world.TryGetConst<ecs::HierarchyComponent>(entity);
  return links != nullptr && world.IsValid(links->parent) ? links->parent : ecs::InvalidEntity;
}

struct Node {
  ecs::Entity entity{};
  u32 depth = 0u;
  u32 parent = ~0u; // index into the nodes
  bool has_children = false;
};

// Depth first, parents before children. Iterative: a hierarchy can be deeper than the stack.
[[nodiscard]] std::vector<Node> Walk(const ecs::World &world, std::span<const ecs::Entity> roots,
                                     EntityDirectory &directory,
                                     const std::unordered_set<EditId> *closed) {
  std::vector<Node> nodes;
  nodes.reserve(world.EntityCount());
  std::vector<Node> pending;
  for (size_t i = roots.size(); i-- > 0u;)
    pending.push_back({roots[i]});
  std::vector<ecs::Entity> children;
  while (!pending.empty()) {
    Node node = pending.back();
    pending.pop_back();
    children.clear();
    if (const auto *links = world.TryGetConst<ecs::HierarchyComponent>(node.entity)) {
      for (ecs::Entity child = links->first_child; world.IsValid(child);) {
        children.push_back(child);
        const auto *next = world.TryGetConst<ecs::HierarchyComponent>(child);
        child = next != nullptr ? next->next_sibling : ecs::InvalidEntity;
      }
    }
    node.has_children = !children.empty();
    const u32 index = static_cast<u32>(nodes.size());
    nodes.push_back(node);
    if (closed != nullptr && closed->contains(directory.IdOf(node.entity)))
      continue;
    for (size_t i = children.size(); i-- > 0u;)
      pending.push_back({children[i], node.depth + 1u, index});
  }
  return nodes;
}

} // namespace

void OutlinerRows::Build(const ecs::World &world, std::span<const ecs::Entity> roots,
                         EntityDirectory &directory, const std::unordered_set<EditId> &closed,
                         std::string_view search) {
  rows_.clear();
  const bool searching = search.find_first_not_of(' ') != std::string_view::npos;
  const std::vector<Node> nodes = Walk(world, roots, directory, searching ? nullptr : &closed);
  std::vector<bool> shown(nodes.size(), !searching);
  if (searching) {
    std::vector<std::string_view> names;
    names.reserve(nodes.size());
    for (const Node &node : nodes)
      names.push_back(EntityName(world, node.entity));
    std::vector<u32> matches;
    RankByQuery(search, names, matches);
    for (const u32 match : matches) {
      for (u32 at = match; at != ~0u && !shown[at]; at = nodes[at].parent)
        shown[at] = true;
    }
  }
  // A line has children to show when one of them is shown.
  std::vector<bool> shown_below(nodes.size(), false);
  for (size_t i = 0u; i < nodes.size(); ++i) {
    if (shown[i] && nodes[i].parent != ~0u)
      shown_below[nodes[i].parent] = true;
  }
  rows_.reserve(nodes.size());
  for (size_t i = 0u; i < nodes.size(); ++i) {
    if (!shown[i])
      continue;
    const Node &node = nodes[i];
    const EditId id = directory.IdOf(node.entity);
    const bool has_children = searching ? shown_below[i] : node.has_children;
    rows_.push_back({.entity = node.entity,
                     .id = id,
                     .depth = node.depth,
                     .has_children = has_children,
                     .open = has_children && (searching || !closed.contains(id))});
  }
}

std::optional<u32> OutlinerRows::IndexOf(EditId id) const noexcept {
  const auto found = std::ranges::find(rows_, id, &OutlinerRow::id);
  if (found == rows_.end())
    return std::nullopt;
  return static_cast<u32>(found - rows_.begin());
}

std::string_view EntityName(const ecs::World &world, ecs::Entity entity) noexcept {
  const auto *name = world.TryGetConst<ecs::NameComponent>(entity);
  return name != nullptr ? name->Get() : std::string_view();
}

std::vector<EditId> RangeSelection(const OutlinerRows &rows, EditId anchor, EditId target) {
  const std::optional<u32> from = rows.IndexOf(anchor);
  const std::optional<u32> to = rows.IndexOf(target);
  if (!from || !to)
    return {target};
  std::vector<EditId> ids;
  const i64 step = *from <= *to ? 1 : -1;
  for (i64 i = *from;; i += step) {
    ids.push_back(rows.All()[static_cast<size_t>(i)].id);
    if (i == *to)
      break;
  }
  return ids;
}

std::vector<EditId> TopLevelOf(const ecs::World &world, EntityDirectory &directory,
                               std::span<const EditId> ids) {
  const std::unordered_set<EditId> given(ids.begin(), ids.end());
  std::vector<EditId> top;
  for (const EditId id : ids) {
    const ecs::Entity entity = directory.Resolve(id);
    if (!world.IsValid(entity))
      continue;
    bool below = false;
    for (ecs::Entity at = ParentOf(world, entity); at.IsValid() && !below; at = ParentOf(world, at))
      below = given.contains(directory.IdOf(at));
    if (!below)
      top.push_back(id);
  }
  return top;
}

bool CanDrop(const ecs::World &world, const EntityDirectory &directory,
             std::span<const EditId> dragged, EditId target) noexcept {
  const ecs::Entity parent = directory.Resolve(target);
  if (target != EditId::None && !world.IsValid(parent))
    return false;
  bool moves = false;
  for (const EditId id : dragged) {
    const ecs::Entity entity = directory.Resolve(id);
    if (!world.IsValid(entity))
      return false;
    for (ecs::Entity at = parent; world.IsValid(at); at = ParentOf(world, at)) {
      if (at == entity)
        return false;
    }
    moves = moves || ParentOf(world, entity) != parent;
  }
  return moves;
}

std::unique_ptr<EditCommand> MakeDrop(EditContext ctx, std::span<const EditId> dragged,
                                      EditId target) {
  std::vector<std::unique_ptr<EditCommand>> steps;
  // The engine puts a new child in front of the others, so the last one goes first.
  for (size_t i = dragged.size(); i-- > 0u;)
    steps.push_back(MakeReparent(ctx, dragged[i], target, true));
  if (steps.size() == 1u)
    return std::move(steps.front());
  return MakeGroup("Move " + std::to_string(steps.size()) + " entities", std::move(steps));
}

} // namespace mosaic::editor
