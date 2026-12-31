#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/entity_commands.hpp"

namespace mosaic::editor {

/// What a field is called: its FieldMeta label, else its name with spaces for underscores and a
/// capital first letter.
[[nodiscard]] std::string FieldLabel(std::string_view name, std::string_view label = {});
/// An enumerator's name as text: "SPOT_LIGHT" is "Spot light"; a name in mixed case stays.
[[nodiscard]] std::string EnumeratorLabel(std::string_view name);

/// Whether the inspector lists the component: all but the name, which is the header, and the
/// hierarchy and world transform, which the engine derives or the outliner edits.
[[nodiscard]] bool IsListed(const serialize::ComponentTypeDesc &type);

/// The degrees shown for a rotation. They stay what was typed or dragged, beyond 90 degrees of yaw
/// too, for as long as the rotation is the one they stand for.
class EulerAngles {
public:
  /// The degrees for `rotation`, recomputed only when it is another than the last one.
  [[nodiscard]] glm::vec3 Sync(const glm::quat &rotation) noexcept;
  /// Takes new degrees and returns their rotation.
  [[nodiscard]] glm::quat Set(const glm::vec3 &degrees) noexcept;

private:
  glm::vec3 degrees_{0.0f};
  glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
  bool valid_ = false;
};

/// A step into the JSON form of a component: a member of an object, or an element of an array.
struct PathStep {
  std::string key{};
  u64 index = 0u;
  bool element = false;
};
using FieldPath = std::vector<PathStep>;

enum class ControlKind : u8 {
  Bool,
  Integer, ///< A JSON integer, limited to what the field's type holds.
  Number,
  Vector,      ///< 2 to 4 numbers.
  Color,       ///< Linear RGB or RGBA as numbers.
  PackedColor, ///< RGBA in an integer, red in the lowest byte.
  Rotation,    ///< A quaternion [w, x, y, z].
  Enum,
  Text,
  Asset,   ///< An object with "guid" and "path".
  Path,    ///< A string holding a path.
  Entity,  ///< An entity reference, which the JSON form leaves out.
  List,    ///< An array; its elements are the rows below it.
  Group,   ///< An object; its members are the rows below it.
  ReadOnly ///< Cannot be edited here.
};

/// One line of a component: a field, or a part of one.
struct FieldRow {
  /// A longer list, such as the vertices of a collider, shows only its length.
  static constexpr u64 kMostElements = 128u;

  ControlKind kind = ControlKind::ReadOnly;
  u32 depth = 0u;
  std::string label{};
  std::string id{}; ///< The path as text, such as "points.2.x".
  FieldPath path{}; ///< Starts with the field's name.
  std::string tooltip{};
  std::string unit{};
  f64 min = 0.0; ///< Of the stored value; infinite where there is no bound.
  f64 max = 0.0;
  f64 step = 0.0;
  bool angle = false;   ///< Stored in radians, shown in degrees.
  bool slider = false;  ///< The field's own range has two ends.
  bool element = false; ///< An element of a list, which can be removed.
  bool can_add = false; ///< A list that an element can be added to.
  bool mixed = false;   ///< The selected entities have different values.
  u32 mixed_parts = 0u; ///< One bit for each number of a Vector or Color that differs.
  JsonValue value{};    ///< Of the primary entity; null for Entity.
  ecs::Entity target{}; ///< Entity only.
  std::vector<std::string> enumerators{}; ///< Of an Enum, or of the elements of a List.
  std::string asset{};                    ///< The kind of file as FieldMeta::asset names it.
  /// Text, Path and Asset: what to type over, empty when mixed. ImGui types into it, and the
  /// typed text lives until the value is read again.
  mutable std::vector<char> text{};
};

/// Whether a row takes the file at a virtual path. The kind of file comes from the field's
/// metadata, else from a name such as "texture_path", else from the file it has now; an empty field
/// that tells nothing takes any.
[[nodiscard]] bool AcceptsAsset(const FieldRow &row, std::string_view path);
/// The path that an Asset or Path row holds; empty for none.
[[nodiscard]] std::string_view PathOf(const FieldRow &row);

/// One component of the selection.
struct Section {
  std::string component{}; ///< Stable name.
  std::string title{};
  bool has_json = false;
  std::vector<FieldRow> rows{};
};

/// What the inspector shows of the selected entities and how it changes them. The values are read
/// again only when something changed; until then Refresh allocates nothing. Main thread only.
class InspectorModel {
public:
  InspectorModel(EditContext context, UndoStack &undo) noexcept : ctx_(context), undo_(undo) {}

  /// Brings the sections up to date. Returns whether they were rebuilt.
  bool Refresh();

  /// The components that all selected entities have, in registration order.
  [[nodiscard]] std::span<const Section> Sections() const noexcept { return sections_; }
  /// The selected entities that exist, primary last.
  [[nodiscard]] std::span<const EditId> Ids() const noexcept { return ids_; }

  /// Sets the value at `path` on every selected entity, as one step that merges with later ones for
  /// the same path until Seal.
  [[nodiscard]] VoidResult Set(std::string_view component, const FieldPath &path,
                               const JsonValue &value);
  /// Sets one Euler angle axis (in degrees) on every selected entity while preserving each
  /// entity's own other two axes.
  [[nodiscard]] VoidResult SetRotationAxis(std::string_view component, const FieldPath &path,
                                           int axis, f32 degrees);
  /// Adds an element to the list at `path`, a copy of its last one.
  [[nodiscard]] VoidResult Append(std::string_view component, const FieldPath &path);
  /// Removes the element that `path` ends in.
  [[nodiscard]] VoidResult Erase(std::string_view component, const FieldPath &path);
  [[nodiscard]] VoidResult SetEntity(std::string_view component, std::string_view field,
                                     EditId target);
  /// Gives the component its default values and clears its entity references.
  [[nodiscard]] VoidResult Reset(std::string_view component);
  [[nodiscard]] VoidResult Remove(std::string_view component);
  /// Renames the primary entity.
  [[nodiscard]] VoidResult Rename(std::string_view name);
  /// Adds the component to the selected entities that lack it.
  [[nodiscard]] VoidResult Add(std::string_view component);
  /// Ends the run of merging edits.
  void Seal() noexcept { undo_.Seal(); }

  /// The components that can be added: listed ones that not every selected entity has, those that
  /// RankByQuery matches by display name. Groups are together, ordered by their best match.
  [[nodiscard]] std::vector<const serialize::ComponentTypeDesc *>
  Addable(std::string_view query) const;

private:
  struct Stamp {
    u64 selection = 0u;
    u64 generation = 0u;
    u64 history = 0u;
    u64 edits = 0u;
    size_t types = 0u;
    bool operator==(const Stamp &) const = default;
  };

  [[nodiscard]] Stamp Now() const noexcept;
  [[nodiscard]] bool Unchanged() const noexcept;
  void Rebuild();
  void BuildSection(const serialize::ComponentTypeDesc &type);
  [[nodiscard]] VoidResult Execute(std::unique_ptr<EditCommand> command);
  /// One step in the history for all of them, which nothing merges with.
  [[nodiscard]] VoidResult ExecuteAll(std::string label,
                                      std::vector<std::unique_ptr<EditCommand>> steps);
  /// `change` turns one entity's JSON form into the new one.
  template <typename Change>
  [[nodiscard]] VoidResult Edit(std::string_view component, std::string_view field, Change change);

  struct FieldSnapshot {
    std::vector<u8> raw{};
    std::vector<std::string> strings{};
  };

  EditContext ctx_;
  UndoStack &undo_;
  std::vector<EditId> ids_{};
  std::vector<Section> sections_{};
  std::vector<const serialize::ComponentTypeDesc *> present_{}; // of the primary, listed ones
  std::vector<FieldSnapshot> snapshots_{}; // per section, padding-free field snapshots
  mutable std::vector<u8> scratch_{};      // reused buffer for Array field comparisons
  Stamp stamp_{};
  u64 edits_ = 0u;
  bool built_ = false;
};

/// The JSON form of a rotation field.
[[nodiscard]] JsonValue RotationJson(const glm::quat &rotation);

/// The value at `path` inside `root`; a null view when the path does not exist.
[[nodiscard]] JsonView At(JsonView root, const FieldPath &path);
/// A copy of `root` with the value at `path` replaced. Unchanged when the path does not exist.
[[nodiscard]] JsonValue With(JsonView root, std::span<const PathStep> path, const JsonValue &value);

} // namespace mosaic::editor
