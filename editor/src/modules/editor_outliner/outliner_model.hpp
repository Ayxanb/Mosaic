#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/ecs/world.hpp>

#include "modules/editor_core/entity_commands.hpp"

namespace mosaic::editor {

/// One visible line of the hierarchy.
struct OutlinerRow {
  ecs::Entity entity{};
  EditId id = EditId::None;
  u32 depth = 0u;
  bool has_children = false;
  bool open = false;
};

/// The hierarchy as a flat list of visible lines: roots in the order given, children in the order
/// of their parent's child list.
class OutlinerRows {
public:
  /// Lines below an entity in `closed` are left out. With a search text, `closed` is ignored and
  /// only the entities whose name RankByQuery matches are listed, together with their parents.
  void Build(const ecs::World &world, std::span<const ecs::Entity> roots,
             EntityDirectory &directory, const std::unordered_set<EditId> &closed,
             std::string_view search);

  [[nodiscard]] std::span<const OutlinerRow> All() const noexcept { return rows_; }
  [[nodiscard]] std::optional<u32> IndexOf(EditId id) const noexcept;

private:
  std::vector<OutlinerRow> rows_{};
};

/// The name of the entity, empty when it has none. Valid while the component is not changed.
[[nodiscard]] std::string_view EntityName(const ecs::World &world, ecs::Entity entity) noexcept;

/// The ids from the line of `anchor` to the line of `target`, `target` last so that it becomes the
/// primary. Only `target` when the anchor has no line.
[[nodiscard]] std::vector<EditId> RangeSelection(const OutlinerRows &rows, EditId anchor,
                                                 EditId target);

/// Those of the live entities that have none of the others above them, in their order.
[[nodiscard]] std::vector<EditId> TopLevelOf(const ecs::World &world, EntityDirectory &directory,
                                             std::span<const EditId> ids);

/// Whether `dragged` can move under `target` (None for the top level): the move makes no cycle and
/// changes the parent of at least one of them.
[[nodiscard]] bool CanDrop(const ecs::World &world, const EntityDirectory &directory,
                           std::span<const EditId> dragged, EditId target) noexcept;

/// One step that moves the entities under `target`, keeping their world poses. `dragged` is what
/// TopLevelOf returns, listed as shown; they are listed in the same order under the new parent.
[[nodiscard]] std::unique_ptr<EditCommand> MakeDrop(EditContext ctx,
                                                    std::span<const EditId> dragged, EditId target);

} // namespace mosaic::editor
