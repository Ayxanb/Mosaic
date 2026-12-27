#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_core/undo_stack.hpp"

namespace mosaic::editor {

class SceneDocument;
class SelectionService;

/// What entity commands act on. The referenced objects must outlive the commands.
struct EditContext {
  SceneDocument &document;
  EntityDirectory &directory;
  SelectionService &selection;
  const serialize::TypeRegistry &registry;
};

/// Local pose of an entity: the authored part of its TransformComponent.
struct LocalPose {
  glm::vec3 position{0.0f};
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  glm::vec3 scale{1.0f};
  bool operator==(const LocalPose &) const = default;
};

struct PoseEdit {
  EditId id = EditId::None;
  LocalPose before{};
  LocalPose after{};
};

struct NewComponent {
  std::string name{}; ///< Stable name in the registry.
  JsonValue data{};   ///< Its JSON form; null for the defaults.
};

/// An entity to create, with a name and a transform.
struct NewEntity {
  std::string name{};
  EditId parent = EditId::None; ///< None for a root.
  LocalPose pose{};
  std::vector<NewComponent> components{};
};

/// The JSON form of one entity's component, before and after an edit.
struct ComponentEdit {
  EditId id = EditId::None;
  JsonValue before{};
  JsonValue after{};
};

/// Creates the entity and selects it.
[[nodiscard]] std::unique_ptr<EditCommand> MakeCreateEntity(EditContext ctx, NewEntity entity);
/// Creates `root` and below it `children`, whose `parent` is ignored, as one step; selects `root`.
[[nodiscard]] std::unique_ptr<EditCommand> MakeCreateTree(EditContext ctx, NewEntity root,
                                                          std::vector<NewEntity> children);
/// Destroys the entities with everything below them. Undo restores all components the registry can
/// serialize, the hierarchy with its sibling order, and the selection.
[[nodiscard]] std::unique_ptr<EditCommand> MakeDeleteEntities(EditContext ctx,
                                                              std::span<const EditId> ids);
/// Copies the entities with everything below them, next to the originals, and selects the copies.
[[nodiscard]] std::unique_ptr<EditCommand> MakeDuplicateEntities(EditContext ctx,
                                                                 std::span<const EditId> ids);
[[nodiscard]] std::unique_ptr<EditCommand> MakeRenameEntity(EditContext ctx, EditId id,
                                                            std::string name);
/// Moves the entity under `parent` (None for a root), keeping its world pose when `keep_world_pose`
/// is set. Apply fails with InvalidArgument when that would make a cycle.
[[nodiscard]] std::unique_ptr<EditCommand> MakeReparent(EditContext ctx, EditId id, EditId parent,
                                                        bool keep_world_pose);
/// Merges with later pose edits of the same entities.
[[nodiscard]] std::unique_ptr<EditCommand> MakeSetPoses(EditContext ctx,
                                                        std::vector<PoseEdit> edits);
/// Adds a default component, or removes one. `component` is its stable name in the registry.
[[nodiscard]] std::unique_ptr<EditCommand> MakeAddComponent(EditContext ctx, EditId id,
                                                            std::string_view component);
[[nodiscard]] std::unique_ptr<EditCommand> MakeRemoveComponent(EditContext ctx, EditId id,
                                                               std::string_view component);
/// Replaces the JSON form of a component that all these entities have, for example after editing
/// one field. The JSON form holds no entity references; they stay as they are. Merges with later
/// edits of the same component of the same entities when `field` is equal and not empty.
[[nodiscard]] std::unique_ptr<EditCommand> MakeSetComponentJson(EditContext ctx,
                                                                std::string_view component,
                                                                std::string_view field,
                                                                std::vector<ComponentEdit> edits);
/// Lets an entity reference of a component that all these entities have point to `target`, or to
/// nothing when that is None.
[[nodiscard]] std::unique_ptr<EditCommand>
MakeSetEntityField(EditContext ctx, std::span<const EditId> ids, std::string_view component,
                   std::string_view field, EditId target);

} // namespace mosaic::editor
