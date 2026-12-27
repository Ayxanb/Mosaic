#include "modules/editor_core/entity_commands.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>

#include <mosaic/base/hash.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#include "modules/editor_core/entity_snapshot.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"

namespace mosaic::editor {

namespace {

using detail::ComponentData;
using detail::Snapshot;
using serialize::ComponentTypeDesc;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] Result<ecs::Entity> Live(const EditContext &ctx, EditId id) {
  const ecs::Entity entity = ctx.directory.Resolve(id);
  if (!ctx.document.World().IsValid(entity)) {
    return std::unexpected(Invalid("the entity does not exist"));
  }
  return entity;
}

[[nodiscard]] std::string NameOf(const EditContext &ctx, EditId id) {
  const auto entity = Live(ctx, id);
  const auto *name =
      entity ? ctx.document.World().TryGetConst<ecs::NameComponent>(*entity) : nullptr;
  return name && !name->Get().empty() ? std::string(name->Get()) : "Entity";
}

[[nodiscard]] std::string Subject(const EditContext &ctx, std::span<const EditId> ids) {
  return ids.size() == 1u ? NameOf(ctx, ids.front()) : std::to_string(ids.size()) + " entities";
}

// Truncates like NameComponent::Set, but not inside a UTF-8 sequence.
void SetName(ecs::NameComponent &component, std::string_view name) {
  size_t size = std::min<size_t>(name.size(), ecs::NameComponent::MAX_NAME - 1u);
  while (size > 0u && size < name.size() && (static_cast<u8>(name[size]) & 0xC0u) == 0x80u) {
    --size;
  }
  component = {}; // binary saves hold the whole buffer
  component.Set(name.substr(0u, size));
}

[[nodiscard]] Result<const ComponentTypeDesc *> ComponentType(const EditContext &ctx,
                                                              const std::string &name) {
  const ComponentTypeDesc *type = ctx.registry.Find(name);
  if (!type || !type->add || !type->get || !type->has || !type->remove) {
    return std::unexpected(Invalid("unknown component type '" + name + "'"));
  }
  // The hierarchy is changed by reparenting only.
  if (type->type_id == ecs::ComponentIdFor<ecs::HierarchyComponent>()) {
    return std::unexpected(Invalid("the hierarchy component cannot be edited"));
  }
  return type;
}

[[nodiscard]] Error NoJsonForm(const std::string &component) {
  return Error{ErrorCategory::UnsupportedFormat, "component '" + component + "' has no JSON form"};
}

class CreateEntity final : public EditCommand {
public:
  CreateEntity(EditContext ctx, NewEntity entity)
      : ctx_(ctx), new_(std::move(entity)), label_("Create " + new_.name) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    ecs::World &world = ctx_.document.World();
    ecs::Entity parent = ecs::InvalidEntity;
    if (new_.parent != EditId::None) {
      MOSAIC_TRY_ASSIGN(parent, Live(ctx_, new_.parent));
    }
    previous_.assign(ctx_.selection.Ids().begin(), ctx_.selection.Ids().end());
    parent_had_links_ = parent.IsValid() && world.Has<ecs::HierarchyComponent>(parent);

    const ecs::Entity entity = world.Create();
    SetName(world.Add<ecs::NameComponent>(entity), new_.name);
    ecs::TransformComponent &transform = ecs::AddTransform(world, entity);
    transform.position = new_.pose.position;
    transform.rotation = new_.pose.rotation;
    transform.scale = new_.pose.scale;
    if (auto equipped = AddComponents(entity); !equipped) {
      world.Destroy(entity);
      return equipped;
    }
    if (parent.IsValid()) {
      [[maybe_unused]] const bool linked = world::TrySetParent(world, entity, parent);
      MOSAIC_ASSERT(linked, "a new entity cannot make a cycle");
    }
    if (id_ == EditId::None) {
      id_ = ctx_.directory.IdOf(entity);
    } else {
      ctx_.directory.Bind(id_, entity);
    }
    ctx_.selection.Set(id_);
    return {};
  }

  VoidResult Revert() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    ecs::World &world = ctx_.document.World();
    const ecs::Entity parent = detail::ParentOf(world, entity);
    world::DestroyEntity(world, entity);
    ctx_.directory.Unbind(id_);
    if (parent.IsValid()) {
      detail::DropHierarchy(world, parent, parent_had_links_);
    }
    ctx_.selection.Set(previous_);
    return {};
  }

private:
  VoidResult AddComponents(ecs::Entity entity) {
    ecs::World &world = ctx_.document.World();
    for (const NewComponent &component : new_.components) {
      MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, component.name));
      if (type->has(world, entity)) {
        return std::unexpected(Invalid("the entity already has '" + component.name + "'"));
      }
      type->add(world, entity);
      if (component.data.IsNull()) {
        continue;
      }
      if (!type->read_json) {
        return std::unexpected(NoJsonForm(component.name));
      }
      MOSAIC_TRY(type->read_json(world, entity, component.data.View()));
    }
    return {};
  }

  EditContext ctx_;
  NewEntity new_;
  std::string label_;
  EditId id_ = EditId::None;
  bool parent_had_links_ = false;
  std::vector<EditId> previous_{};
};

class CreateTree final : public EditCommand {
public:
  CreateTree(EditContext ctx, NewEntity root, std::vector<NewEntity> children)
      : ctx_(ctx), label_("Create " + root.name), root_(ctx, std::move(root)),
        pending_(std::move(children)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    MOSAIC_TRY(root_.Apply());
    const EditId parent = ctx_.selection.Primary();
    // The children are made once the root has the id that they keep naming.
    for (NewEntity &child : pending_) {
      child.parent = parent;
      children_.push_back(std::make_unique<CreateEntity>(ctx_, std::move(child)));
    }
    pending_.clear();
    for (size_t i = 0; i < children_.size(); ++i) {
      if (auto applied = children_[i]->Apply(); !applied) {
        while (i > 0u) {
          (void)children_[--i]->Revert();
        }
        (void)root_.Revert();
        return applied;
      }
    }
    ctx_.selection.Set(parent);
    return {};
  }

  VoidResult Revert() override {
    for (auto child = children_.rbegin(); child != children_.rend(); ++child) {
      MOSAIC_TRY((*child)->Revert());
    }
    return root_.Revert();
  }

private:
  EditContext ctx_;
  std::string label_;
  CreateEntity root_;
  std::vector<NewEntity> pending_;
  std::vector<std::unique_ptr<CreateEntity>> children_{};
};

class DeleteEntities final : public EditCommand {
public:
  DeleteEntities(EditContext ctx, std::span<const EditId> ids)
      : ctx_(ctx), ids_(ids.begin(), ids.end()), label_("Delete " + Subject(ctx, ids)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    MOSAIC_TRY_ASSIGN(const auto top, detail::TopLevel(ctx_, ids_));
    MOSAIC_TRY_ASSIGN(snapshot_, detail::Capture(ctx_, top, detail::Scope::Delete));
    previous_.assign(ctx_.selection.Ids().begin(), ctx_.selection.Ids().end());
    detail::Destroy(ctx_, snapshot_);
    for (const detail::EntityData &entity : snapshot_.entities) {
      ctx_.selection.Remove(snapshot_.refs[entity.self]);
    }
    return {};
  }

  VoidResult Revert() override {
    MOSAIC_TRY(detail::Restore(ctx_, snapshot_));
    ctx_.selection.Set(previous_);
    return {};
  }

private:
  EditContext ctx_;
  std::vector<EditId> ids_;
  std::string label_;
  Snapshot snapshot_{};
  std::vector<EditId> previous_{};
};

class DuplicateEntities final : public EditCommand {
public:
  DuplicateEntities(EditContext ctx, std::span<const EditId> ids)
      : ctx_(ctx), ids_(ids.begin(), ids.end()), label_("Duplicate " + Subject(ctx, ids)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    ecs::World &world = ctx_.document.World();
    MOSAIC_TRY_ASSIGN(const auto top, detail::TopLevel(ctx_, ids_));
    std::vector<EditId> originals;
    for (const ecs::Entity entity : top) {
      originals.push_back(ctx_.directory.IdOf(entity));
    }
    previous_.assign(ctx_.selection.Ids().begin(), ctx_.selection.Ids().end());

    if (copies_.empty()) {
      MOSAIC_TRY_ASSIGN(Snapshot snapshot, detail::Capture(ctx_, top, detail::Scope::Copy));
      std::vector<u32> top_refs;
      for (const EditId id : originals) {
        top_refs.push_back(snapshot.Ref(id));
      }
      for (const detail::EntityData &entity : snapshot.entities) {
        snapshot.refs[entity.self] = EditId::None;
      }
      MOSAIC_TRY(detail::Restore(ctx_, snapshot));
      for (const u32 ref : top_refs) {
        copies_.push_back(snapshot.refs[ref]);
      }
      snapshot_ = std::move(snapshot);
    } else {
      MOSAIC_TRY(detail::Restore(ctx_, snapshot_));
    }

    // Each copy goes right after its original; roots have no order to choose.
    for (size_t i = 0u; i < top.size(); ++i) {
      const ecs::Entity parent = detail::ParentOf(world, top[i]);
      if (!parent.IsValid()) {
        continue;
      }
      const ecs::Entity copy = ctx_.directory.Resolve(copies_[i]);
      // Restored copies keep no link to an outside parent, so the list does not hold them yet.
      std::vector<ecs::Entity> children = detail::ChildrenOf(world, parent);
      std::erase(children, copy);
      children.insert(std::next(std::ranges::find(children, top[i])), copy);
      detail::OrderChildren(world, parent, children);
    }
    ctx_.selection.Set(copies_);
    return {};
  }

  VoidResult Revert() override {
    for (const EditId id : copies_) {
      MOSAIC_TRY(Live(ctx_, id));
    }
    detail::Destroy(ctx_, snapshot_);
    ctx_.selection.Set(previous_);
    return {};
  }

private:
  EditContext ctx_;
  std::vector<EditId> ids_;
  std::string label_;
  Snapshot snapshot_{};
  std::vector<EditId> copies_{}; // of the top level entities, in the order of TopLevel
  std::vector<EditId> previous_{};
};

class RenameEntity final : public EditCommand {
public:
  RenameEntity(EditContext ctx, EditId id, std::string name)
      : ctx_(ctx), id_(id), name_(std::move(name)), label_("Rename " + NameOf(ctx, id)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    ecs::World &world = ctx_.document.World();
    const auto *current = world.TryGetConst<ecs::NameComponent>(entity);
    before_ = current ? std::optional(*current) : std::nullopt;
    SetName(current ? world.Get<ecs::NameComponent>(entity) : world.Add<ecs::NameComponent>(entity),
            name_);
    return {};
  }

  VoidResult Revert() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    ecs::World &world = ctx_.document.World();
    if (before_) {
      world.Set<ecs::NameComponent>(entity, *before_);
    } else {
      world.Remove<ecs::NameComponent>(entity);
    }
    return {};
  }

private:
  EditContext ctx_;
  EditId id_;
  std::string name_;
  std::string label_;
  std::optional<ecs::NameComponent> before_{};
};

[[nodiscard]] glm::mat4 LocalMatrix(const ecs::TransformComponent &transform) {
  if (transform.use_local_matrix) {
    return transform.local_matrix;
  }
  glm::mat4 matrix = glm::mat4_cast(transform.rotation);
  matrix[0] *= transform.scale.x;
  matrix[1] *= transform.scale.y;
  matrix[2] *= transform.scale.z;
  matrix[3] = glm::vec4(transform.position, 1.0f);
  return matrix;
}

// Computed from the authored transforms: WorldTransformComponent may be a frame behind.
[[nodiscard]] glm::mat4 WorldMatrix(const ecs::World &world, ecs::Entity entity) {
  glm::mat4 matrix(1.0f);
  for (; world.IsValid(entity); entity = detail::ParentOf(world, entity)) {
    if (const auto *transform = world.TryGetConst<ecs::TransformComponent>(entity)) {
      matrix = LocalMatrix(*transform) * matrix;
    }
  }
  return matrix;
}

// Shear, which position, rotation and scale cannot hold, is lost.
void SetLocalMatrix(ecs::TransformComponent &transform, const glm::mat4 &matrix) {
  if (transform.use_local_matrix) {
    transform.local_matrix = matrix;
    return;
  }
  glm::mat3 basis(matrix);
  glm::vec3 scale(glm::length(basis[0]), glm::length(basis[1]), glm::length(basis[2]));
  if (glm::determinant(basis) < 0.0f) {
    scale.x = -scale.x;
  }
  for (int i = 0; i < 3; ++i) {
    basis[i] = std::abs(scale[i]) > 1e-8f ? basis[i] / scale[i] : glm::mat3(1.0f)[i];
  }
  transform.position = glm::vec3(matrix[3]);
  transform.rotation = glm::normalize(glm::quat_cast(basis));
  transform.scale = scale;
}

class Reparent final : public EditCommand {
public:
  Reparent(EditContext ctx, EditId id, EditId parent, bool keep_world_pose)
      : ctx_(ctx), id_(id), parent_(parent), keep_world_pose_(keep_world_pose),
        label_("Move " + NameOf(ctx, id) +
               (parent == EditId::None ? std::string(" to the root")
                                       : " into " + NameOf(ctx, parent))) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    ecs::World &world = ctx_.document.World();
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    ecs::Entity parent = ecs::InvalidEntity;
    if (parent_ != EditId::None) {
      MOSAIC_TRY_ASSIGN(parent, Live(ctx_, parent_));
    }
    for (ecs::Entity at = parent; at.IsValid(); at = detail::ParentOf(world, at)) {
      if (at == entity) {
        return std::unexpected(Invalid("an entity cannot be moved below itself"));
      }
    }
    const ecs::Entity old_parent = detail::ParentOf(world, entity);
    moved_ = old_parent != parent;
    if (!moved_) {
      return {};
    }

    const auto *transform = world.TryGetConst<ecs::TransformComponent>(entity);
    before_ = transform ? std::optional(*transform) : std::nullopt;
    std::optional<glm::mat4> local;
    if (keep_world_pose_ && transform) {
      const glm::mat4 base = WorldMatrix(world, parent);
      if (std::abs(glm::determinant(base)) < 1e-12f) {
        return std::unexpected(Invalid("the new parent has no scale to keep the pose under"));
      }
      local = glm::inverse(base) * WorldMatrix(world, entity);
    }

    old_parent_ = ctx_.directory.IdOf(old_parent);
    siblings_.clear();
    if (old_parent.IsValid()) {
      for (const ecs::Entity child : detail::ChildrenOf(world, old_parent)) {
        siblings_.push_back(ctx_.directory.IdOf(child));
      }
    }
    had_links_ = world.Has<ecs::HierarchyComponent>(entity);
    parent_had_links_ = parent.IsValid() && world.Has<ecs::HierarchyComponent>(parent);

    [[maybe_unused]] const bool linked = world::TrySetParent(world, entity, parent);
    MOSAIC_ASSERT(linked, "checked above");
    if (local) {
      SetLocalMatrix(world.Get<ecs::TransformComponent>(entity), *local);
    }
    return {};
  }

  VoidResult Revert() override {
    if (!moved_) {
      return {};
    }
    ecs::World &world = ctx_.document.World();
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    ecs::Entity old_parent = ecs::InvalidEntity;
    if (old_parent_ != EditId::None) {
      MOSAIC_TRY_ASSIGN(old_parent, Live(ctx_, old_parent_));
    }
    std::vector<ecs::Entity> siblings;
    for (const EditId id : siblings_) {
      MOSAIC_TRY_ASSIGN(const ecs::Entity sibling, Live(ctx_, id));
      siblings.push_back(sibling);
    }
    const ecs::Entity parent = detail::ParentOf(world, entity);

    [[maybe_unused]] const bool linked = world::TrySetParent(world, entity, old_parent);
    MOSAIC_ASSERT(linked, "the hierarchy returns to an earlier state");
    if (old_parent.IsValid()) {
      detail::OrderChildren(world, old_parent, siblings);
    }
    detail::DropHierarchy(world, entity, had_links_);
    if (parent.IsValid()) {
      detail::DropHierarchy(world, parent, parent_had_links_);
    }
    if (before_) {
      ecs::TransformComponent &transform = world.Get<ecs::TransformComponent>(entity);
      transform = *before_;
      transform.dirty = true;
    }
    return {};
  }

private:
  EditContext ctx_;
  EditId id_;
  EditId parent_;
  bool keep_world_pose_;
  std::string label_;
  bool moved_ = false;
  bool had_links_ = false;
  bool parent_had_links_ = false;
  EditId old_parent_ = EditId::None;
  std::vector<EditId> siblings_{}; // children of the old parent, the moved one included
  std::optional<ecs::TransformComponent> before_{};
};

[[nodiscard]] std::string PoseLabel(const EditContext &ctx, const std::vector<PoseEdit> &edits) {
  const auto changes = [&](auto member) {
    return std::ranges::any_of(
        edits, [&](const PoseEdit &e) { return e.before.*member != e.after.*member; });
  };
  const char *verb = changes(&LocalPose::position)   ? "Move "
                     : changes(&LocalPose::rotation) ? "Rotate "
                     : changes(&LocalPose::scale)    ? "Scale "
                                                     : "Move ";
  return verb + (edits.size() == 1u ? NameOf(ctx, edits.front().id)
                                    : std::to_string(edits.size()) + " entities");
}

[[nodiscard]] u64 NonZeroKey(u64 hash) noexcept { return hash != 0u ? hash : 1u; }

class SetPoses final : public EditCommand {
public:
  SetPoses(EditContext ctx, std::vector<PoseEdit> edits)
      : ctx_(ctx), edits_(std::move(edits)), label_(PoseLabel(ctx, edits_)) {}

  std::string_view Label() const noexcept override { return label_; }
  VoidResult Apply() override { return Write(&PoseEdit::after); }
  VoidResult Revert() override { return Write(&PoseEdit::before); }

  u64 MergeKey() const noexcept override {
    u64 hash = base::Fnv1a64("editor.set_poses");
    for (const PoseEdit &edit : edits_) {
      hash = base::HashCombine64(hash, static_cast<u64>(edit.id));
    }
    return NonZeroKey(hash);
  }

  bool MergeWith(const EditCommand &next) override {
    const auto &other = static_cast<const SetPoses &>(next);
    if (!std::ranges::equal(edits_, other.edits_, {}, &PoseEdit::id, &PoseEdit::id)) {
      return false;
    }
    for (size_t i = 0u; i < edits_.size(); ++i) {
      edits_[i].after = other.edits_[i].after;
    }
    return true;
  }

private:
  VoidResult Write(LocalPose PoseEdit::*pose) {
    ecs::World &world = ctx_.document.World();
    std::vector<ecs::Entity> entities;
    for (const PoseEdit &edit : edits_) {
      MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, edit.id));
      if (!world.Has<ecs::TransformComponent>(entity)) {
        return std::unexpected(Invalid("the entity has no transform"));
      }
      entities.push_back(entity);
    }
    if (entities.empty()) {
      return std::unexpected(Invalid("no poses given"));
    }
    for (size_t i = 0u; i < entities.size(); ++i) {
      ecs::TransformComponent &transform = world.Get<ecs::TransformComponent>(entities[i]);
      const LocalPose &value = edits_[i].*pose;
      transform.position = value.position;
      transform.rotation = value.rotation;
      transform.scale = value.scale;
      transform.dirty = true;
    }
    return {};
  }

  EditContext ctx_;
  std::vector<PoseEdit> edits_;
  std::string label_;
};

[[nodiscard]] bool IsTransform(const ComponentTypeDesc &type) {
  return type.type_id == ecs::ComponentIdFor<ecs::TransformComponent>();
}

class AddComponent final : public EditCommand {
public:
  AddComponent(EditContext ctx, EditId id, std::string_view component)
      : ctx_(ctx), id_(id), component_(component),
        label_("Add " + component_ + " to " + NameOf(ctx, id)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, component_));
    ecs::World &world = ctx_.document.World();
    if (type->has(world, entity)) {
      return std::unexpected(Invalid("the entity already has '" + component_ + "'"));
    }
    type->add(world, entity);
    // A transform is drawn and saved through its world transform.
    added_world_transform_ = IsTransform(*type) && !world.Has<ecs::WorldTransformComponent>(entity);
    if (added_world_transform_) {
      world.Add<ecs::WorldTransformComponent>(entity);
    }
    return {};
  }

  VoidResult Revert() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, component_));
    ecs::World &world = ctx_.document.World();
    if (type->has(world, entity)) {
      type->remove(world, entity);
    }
    if (added_world_transform_) {
      world.Remove<ecs::WorldTransformComponent>(entity);
    }
    return {};
  }

private:
  EditContext ctx_;
  EditId id_;
  std::string component_;
  std::string label_;
  bool added_world_transform_ = false;
};

class RemoveComponent final : public EditCommand {
public:
  RemoveComponent(EditContext ctx, EditId id, std::string_view component)
      : ctx_(ctx), id_(id), component_(component),
        label_("Remove " + component_ + " from " + NameOf(ctx, id)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, component_));
    ecs::World &world = ctx_.document.World();
    if (!type->has(world, entity)) {
      return std::unexpected(Invalid("the entity has no '" + component_ + "'"));
    }
    std::vector<const ComponentTypeDesc *> types{type};
    if (IsTransform(*type) && world.Has<ecs::WorldTransformComponent>(entity)) {
      if (const auto *computed = ctx_.registry.Find("world_transform")) {
        types.push_back(computed);
      }
    }
    Snapshot snapshot;
    std::vector<ComponentData> removed;
    for (const ComponentTypeDesc *each : types) {
      MOSAIC_TRY_ASSIGN(ComponentData data,
                        detail::CaptureComponent(ctx_, snapshot, *each, entity));
      removed.push_back(std::move(data));
    }
    for (const ComponentTypeDesc *each : types) {
      each->remove(world, entity);
    }
    snapshot_ = std::move(snapshot);
    removed_ = std::move(removed);
    return {};
  }

  VoidResult Revert() override {
    MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id_));
    ecs::World &world = ctx_.document.World();
    std::vector<const ComponentTypeDesc *> types;
    for (const ComponentData &data : removed_) {
      MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, data.type));
      if (type->has(world, entity)) {
        return std::unexpected(Invalid("the entity already has '" + data.type + "'"));
      }
      types.push_back(type);
    }
    for (size_t i = 0u; i < removed_.size(); ++i) {
      if (auto restored = detail::RestoreComponent(ctx_, snapshot_, removed_[i], entity);
          !restored) {
        for (size_t j = 0u; j <= i; ++j) {
          if (types[j]->has(world, entity)) {
            types[j]->remove(world, entity);
          }
        }
        return restored;
      }
    }
    return {};
  }

private:
  EditContext ctx_;
  EditId id_;
  std::string component_;
  std::string label_;
  Snapshot snapshot_{};
  std::vector<ComponentData> removed_{};
};

class SetComponentJson final : public EditCommand {
public:
  SetComponentJson(EditContext ctx, std::string_view component, std::string_view field,
                   std::vector<ComponentEdit> edits)
      : ctx_(ctx), component_(component), field_(field), edits_(std::move(edits)),
        label_("Edit " + component_ + " of " +
               (edits_.size() == 1u ? NameOf(ctx, edits_.front().id)
                                    : std::to_string(edits_.size()) + " entities")) {}

  std::string_view Label() const noexcept override { return label_; }
  VoidResult Apply() override { return Write(&ComponentEdit::after); }
  VoidResult Revert() override { return Write(&ComponentEdit::before); }

  u64 MergeKey() const noexcept override {
    if (field_.empty()) {
      return 0u;
    }
    u64 hash = base::Fnv1a64("editor.set_component_json");
    hash = base::HashCombine64(hash, base::Fnv1a64(component_));
    hash = base::HashCombine64(hash, base::Fnv1a64(field_));
    for (const ComponentEdit &edit : edits_) {
      hash = base::HashCombine64(hash, static_cast<u64>(edit.id));
    }
    return NonZeroKey(hash);
  }

  bool MergeWith(const EditCommand &next) override {
    const auto &other = static_cast<const SetComponentJson &>(next);
    if (component_ != other.component_ || field_ != other.field_ ||
        !std::ranges::equal(edits_, other.edits_, {}, &ComponentEdit::id, &ComponentEdit::id)) {
      return false;
    }
    for (size_t i = 0u; i < edits_.size(); ++i) {
      edits_[i].after = other.edits_[i].after;
    }
    return true;
  }

private:
  VoidResult Write(JsonValue ComponentEdit::*json) {
    MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, component_));
    if (!type->read_json) {
      return std::unexpected(NoJsonForm(component_));
    }
    if (edits_.empty()) {
      return std::unexpected(Invalid("no edits given"));
    }
    ecs::World &world = ctx_.document.World();
    Snapshot snapshot;
    std::vector<ecs::Entity> entities;
    std::vector<ComponentData> backups;
    for (const ComponentEdit &edit : edits_) {
      MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, edit.id));
      if (!type->has(world, entity)) {
        return std::unexpected(Invalid("the entity has no '" + component_ + "'"));
      }
      MOSAIC_TRY_ASSIGN(ComponentData backup,
                        detail::CaptureComponent(ctx_, snapshot, *type, entity));
      entities.push_back(entity);
      backups.push_back(std::move(backup));
    }
    for (size_t i = 0u; i < edits_.size(); ++i) {
      // Reads into the component that is there, whose entity references the JSON form lacks.
      if (auto read = type->read_json(world, entities[i], (edits_[i].*json).View()); !read) {
        // A failed read may leave half a value behind.
        for (size_t j = 0u; j <= i; ++j) {
          if (type->has(world, entities[j])) {
            type->remove(world, entities[j]);
          }
          // Restores what was captured above, from the same registration.
          (void)detail::RestoreComponent(ctx_, snapshot, backups[j], entities[j]);
        }
        return read;
      }
    }
    return {};
  }

  EditContext ctx_;
  std::string component_;
  std::string field_;
  std::vector<ComponentEdit> edits_;
  std::string label_;
};

class SetEntityField final : public EditCommand {
public:
  SetEntityField(EditContext ctx, std::span<const EditId> ids, std::string_view component,
                 std::string_view field, EditId target)
      : ctx_(ctx), ids_(ids.begin(), ids.end()), component_(component), field_(field),
        target_(target), label_("Edit " + component_ + " of " + Subject(ctx, ids)) {}

  std::string_view Label() const noexcept override { return label_; }

  VoidResult Apply() override {
    MOSAIC_TRY_ASSIGN(const auto fields, Fields());
    ecs::Entity target = ecs::InvalidEntity;
    if (target_ != EditId::None) {
      MOSAIC_TRY_ASSIGN(target, Live(ctx_, target_));
    }
    before_.clear();
    for (ecs::Entity *field : fields) {
      const bool live = ctx_.document.World().IsValid(*field);
      before_.push_back(live ? ctx_.directory.IdOf(*field) : EditId::None);
      *field = target;
    }
    return {};
  }

  VoidResult Revert() override {
    MOSAIC_TRY_ASSIGN(const auto fields, Fields());
    for (size_t i = 0u; i < fields.size(); ++i) {
      *fields[i] = ctx_.directory.Resolve(before_[i]);
    }
    return {};
  }

private:
  Result<std::vector<ecs::Entity *>> Fields() const {
    MOSAIC_TRY_ASSIGN(const ComponentTypeDesc *type, ComponentType(ctx_, component_));
    const serialize::ComponentFieldDesc *desc = type->FindField(std::string_view(field_));
    if (!desc || desc->type != serialize::ComponentFieldType::EntityRef) {
      return std::unexpected(
          Invalid("'" + component_ + "." + field_ + "' is not an entity reference"));
    }
    if (ids_.empty()) {
      return std::unexpected(Invalid("no entities given"));
    }
    ecs::World &world = ctx_.document.World();
    std::vector<ecs::Entity *> fields;
    for (const EditId id : ids_) {
      MOSAIC_TRY_ASSIGN(const ecs::Entity entity, Live(ctx_, id));
      if (!type->has(world, entity)) {
        return std::unexpected(Invalid("the entity has no '" + component_ + "'"));
      }
      auto *component = static_cast<u8 *>(type->get(world, entity));
      fields.push_back(reinterpret_cast<ecs::Entity *>(component + desc->offset));
    }
    return fields;
  }

  EditContext ctx_;
  std::vector<EditId> ids_;
  std::string component_;
  std::string field_;
  EditId target_;
  std::string label_;
  std::vector<EditId> before_{};
};

} // namespace

std::unique_ptr<EditCommand> MakeCreateEntity(EditContext ctx, NewEntity entity) {
  return std::make_unique<CreateEntity>(ctx, std::move(entity));
}

std::unique_ptr<EditCommand> MakeCreateTree(EditContext ctx, NewEntity root,
                                            std::vector<NewEntity> children) {
  return std::make_unique<CreateTree>(ctx, std::move(root), std::move(children));
}

std::unique_ptr<EditCommand> MakeDeleteEntities(EditContext ctx, std::span<const EditId> ids) {
  return std::make_unique<DeleteEntities>(ctx, ids);
}

std::unique_ptr<EditCommand> MakeDuplicateEntities(EditContext ctx, std::span<const EditId> ids) {
  return std::make_unique<DuplicateEntities>(ctx, ids);
}

std::unique_ptr<EditCommand> MakeRenameEntity(EditContext ctx, EditId id, std::string name) {
  return std::make_unique<RenameEntity>(ctx, id, std::move(name));
}

std::unique_ptr<EditCommand> MakeReparent(EditContext ctx, EditId id, EditId parent,
                                          bool keep_world_pose) {
  return std::make_unique<Reparent>(ctx, id, parent, keep_world_pose);
}

std::unique_ptr<EditCommand> MakeSetPoses(EditContext ctx, std::vector<PoseEdit> edits) {
  return std::make_unique<SetPoses>(ctx, std::move(edits));
}

std::unique_ptr<EditCommand> MakeAddComponent(EditContext ctx, EditId id,
                                              std::string_view component) {
  return std::make_unique<AddComponent>(ctx, id, component);
}

std::unique_ptr<EditCommand> MakeRemoveComponent(EditContext ctx, EditId id,
                                                 std::string_view component) {
  return std::make_unique<RemoveComponent>(ctx, id, component);
}

std::unique_ptr<EditCommand> MakeSetComponentJson(EditContext ctx, std::string_view component,
                                                  std::string_view field,
                                                  std::vector<ComponentEdit> edits) {
  return std::make_unique<SetComponentJson>(ctx, component, field, std::move(edits));
}

std::unique_ptr<EditCommand> MakeSetEntityField(EditContext ctx, std::span<const EditId> ids,
                                                std::string_view component, std::string_view field,
                                                EditId target) {
  return std::make_unique<SetEntityField>(ctx, ids, component, field, target);
}

} // namespace mosaic::editor
