#include "modules/editor_core/scene_document.hpp"

#include <algorithm>
#include <filesystem>
#include <ranges>
#include <span>
#include <unordered_set>
#include <utility>

#include <mosaic/base/hash.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/scene/scene.hpp>

#include "modules/editor_core/disk_version.hpp"
#include "modules/editor_core/entity_snapshot.hpp"

namespace mosaic::editor {

namespace {

// Systems remember when they ran, so the tick must never go back.
void CatchUp(ecs::World &world, const ecs::World &other) {
  while (world.CurrentTick() < other.CurrentTick()) {
    world.AdvanceTick();
  }
}

// A world that hands out indices from zero, so that a loaded scene keeps its order; Clear() would
// hand out the old ones backwards. The hooks of game code go on in it.
[[nodiscard]] ecs::World FreshWorld(const ecs::World &old) {
  ecs::World world;
  world.CopyHooks(old);
  CatchUp(world, old);
  return world;
}

// The order of a scene file. Loading creates entities in this order, which keeps the order of
// roots, and parents them in this order at the head of each child list, so children go in
// backwards.
[[nodiscard]] std::vector<ecs::Entity> FileOrder(const ecs::World &world,
                                                 std::span<const ecs::Entity> roots) {
  std::vector<ecs::Entity> order(roots.begin(), roots.end());
  for (size_t i = 0u; i < order.size(); ++i) {
    for (const ecs::Entity child : std::views::reverse(detail::ChildrenOf(world, order[i]))) {
      order.push_back(child);
    }
  }
  return order;
}

[[nodiscard]] std::vector<ecs::Entity> RootsOf(const ecs::World &world) {
  std::vector<ecs::Entity> roots;
  for (const ecs::Entity entity : world.Entities()) {
    if (!detail::ParentOf(world, entity).IsValid()) {
      roots.push_back(entity);
    }
  }
  std::ranges::sort(roots, {}, &ecs::Entity::index);
  return roots;
}

[[nodiscard]] Result<std::string> SceneText(const ecs::World &world,
                                            const serialize::TypeRegistry &registry) {
  MOSAIC_TRY_ASSIGN(const JsonValue document,
                    scene::SerializeScene(world, FileOrder(world, RootsOf(world)), registry));
  return document.Dump(2) + "\n";
}

} // namespace

SceneDocument::SceneDocument(const serialize::TypeRegistry &registry, EntityDirectory &directory,
                             SelectionService &selection, UndoStack &undo) noexcept
    : registry_(registry), directory_(directory), selection_(selection), undo_(undo) {}

void SceneDocument::Reset() {
  undo_.Clear();
  selection_.Clear();
  directory_.Clear();
  ++generation_;
  ++world_revision_;
}

void SceneDocument::New() {
  EndPlay();
  Reset();
  World() = FreshWorld(World());
  path_.clear();
}

VoidResult SceneDocument::Open(std::string_view path) {
  std::string text;
  MOSAIC_TRY(platform::fs::ReadTextFile(path, &text));
  ecs::World world = FreshWorld(World());
  if (auto loaded = scene::InstantiateSceneFromJsonText(world, text, registry_); !loaded) {
    return std::unexpected(std::move(loaded.error()).WithContext(path));
  }
  std::string opened(path);
  EndPlay();
  Reset();
  CatchUp(world, World());
  World() = std::move(world);
  path_ = std::move(opened);
  on_disk_ = base::Fnv1a64(text);
  return {};
}

VoidResult SceneDocument::Save() {
  if (path_.empty()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the scene has no file to save to"});
  }
  return SaveAs(path_);
}

VoidResult SceneDocument::SaveAs(std::string_view path) {
  if (path.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "no file name given"});
  }
  if (path == path_) {
    MOSAIC_TRY(CheckUnchanged(path, on_disk_));
  }
  EndPlay();
  MOSAIC_TRY_ASSIGN(const std::string text, SceneText(World(), registry_));
  std::string target(path);
  MOSAIC_TRY(platform::fs::WriteFileAtomic(target, std::as_bytes(std::span(text))));
  path_ = std::move(target);
  on_disk_ = base::Fnv1a64(text);
  undo_.MarkSaved();
  return {};
}

VoidResult SceneDocument::WriteCopy(std::string_view file) const {
  MOSAIC_TRY_ASSIGN(const std::string text,
                    SceneText(edited_ ? edited_->world : World(), registry_));
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

VoidResult SceneDocument::RestoreCopy(std::string_view file, std::string_view path) {
  std::string own(path);
  MOSAIC_TRY(Open(file));
  path_ = std::move(own);
  on_disk_ = path_.empty() ? 0u : HashFile(path_);
  undo_.MarkUnsaved();
  return {};
}

bool SceneDocument::IsOutdated() const { return !path_.empty() && HashFile(path_) != on_disk_; }

VoidResult SceneDocument::BeginPlay(std::function<void()> on_end) {
  if (edited_) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "the scene is already playing"});
  }
  MOSAIC_TRY_ASSIGN(ecs::World copy, World().CloneEntityState());
  std::vector<EditId> order = directory_.Order(World());
  edited_ = Edited{std::move(World()), std::move(order), std::move(on_end)};
  copy.CopyHooks(edited_->world);
  World() = std::move(copy);
  undo_.SetAside();
  play_ = PlayMode::Playing;
  ++world_revision_;
  return {};
}

void SceneDocument::EndPlay() {
  if (!edited_) {
    return;
  }
  Edited edited = std::move(*edited_);
  edited_.reset();
  play_ = PlayMode::Editing;
  if (edited.on_end) {
    edited.on_end();
  }
  CatchUp(edited.world, World());
  World() = std::move(edited.world);
  // Nothing can have changed the world set aside, so the count is the same.
  (void)directory_.Rebind(World(), edited.order);
  undo_.PutBack();
  const std::vector<EditId> selected(selection_.Ids().begin(), selection_.Ids().end());
  for (const EditId id : selected) {
    if (!directory_.Resolve(id).IsValid()) {
      selection_.Remove(id);
    }
  }
  ++world_revision_;
}

void SceneDocument::SetPaused(bool paused) noexcept {
  if (edited_) {
    play_ = paused ? PlayMode::Paused : PlayMode::Playing;
  }
}

std::string SceneDocument::Title() const {
  if (path_.empty()) {
    return "Untitled";
  }
  const auto stem = PathFromUtf8<std::filesystem::path>(path_).stem().u8string();
  std::string title(stem.begin(), stem.end());
  if (title.ends_with(".scene")) {
    title.resize(title.size() - 6u);
  }
  return title;
}

std::vector<std::string> SceneDocument::LeftOutOfFiles() const {
  const ecs::World &world = World();
  const std::span<const ecs::Entity> entities = world.Entities();
  std::vector<std::string> titles;
  for (const auto &type : registry_.Types()) {
    // These two are stored in another way or computed.
    if (type->write_json || type->type_id == ecs::ComponentIdFor<ecs::HierarchyComponent>() ||
        type->type_id == ecs::ComponentIdFor<ecs::WorldTransformComponent>()) {
      continue;
    }
    if (std::ranges::any_of(entities, [&](ecs::Entity entity) {
          return type->get_const(world, entity) != nullptr;
        })) {
      titles.push_back(type->display_name);
    }
  }
  return titles;
}

std::vector<ecs::Entity> SceneDocument::Roots() const { return RootsOf(World()); }

} // namespace mosaic::editor
