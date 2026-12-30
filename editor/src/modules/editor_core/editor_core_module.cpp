#include "modules/editor_core/editor_core_module.hpp"

#include <utility>

#include <mosaic/app/app.hpp>

#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/asset_list.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/code_project.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/entity_clipboard.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/file_dialogs.hpp"
#include "modules/editor_core/log_store.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/unsaved_changes.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] EditContext Context(App &app) {
  return {*app.Query<SceneDocument>(), *app.Query<EntityDirectory>(),
          *app.Query<SelectionService>(), *app.Query<serialize::TypeRegistry>()};
}

[[nodiscard]] bool HasSelection(App &app) { return !app.Query<SelectionService>()->IsEmpty(); }

[[nodiscard]] FileActions &Files(App &app) { return *app.Query<FileActions>(); }

[[nodiscard]] bool HasDialogs(App &app) { return app.Query<FileDialogs>() != nullptr; }

// Saving ends play mode, and with it what was changed there. Nobody should learn that afterwards.
[[nodiscard]] bool RefusesToSave(App &app) {
  constexpr const char *kNotice = "scene.save";
  auto *notices = app.Query<Notifications>();
  const bool playing = app.Query<SceneDocument>()->Play() != PlayMode::Editing;
  if (notices != nullptr && playing) {
    notices->Post(kNotice, NoticeLevel::Info, "Stop playing to save the scene",
                  "Changes made while playing are not kept.");
  }
  return playing;
}

/// Virtual path of the open scene; empty if it is not a file of the project.
[[nodiscard]] std::string OpenSceneInProject(App &app) {
  return ProjectVirtualPath(*app.Query<ProjectManager>(), app.Query<SceneDocument>()->Path());
}

[[nodiscard]] VoidResult UseAsStartupScene(App &app) {
  const std::string path = OpenSceneInProject(app);
  MOSAIC_TRY(SetStartupScene(*app.Query<ProjectManager>(), path));
  if (auto *notices = app.Query<Notifications>()) {
    notices->Post("project.startup_scene", NoticeLevel::Info, "The project now begins with " + path,
                  "Outside of the editor, once its program is built again.");
  }
  return {};
}

[[nodiscard]] VoidResult AddFileCommands(CommandRegistry &commands) {
  using input::Keys;
  MOSAIC_TRY(commands.Add({.id = "scene.new",
                           .title = "New Scene",
                           .category = "Scene",
                           .shortcut = KeyChord{.key = Keys::N, .ctrl = true},
                           .run = [](App &app) -> VoidResult {
                             Files(app).NewScene();
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add({.id = "scene.open",
                           .title = "Open Scene...",
                           .category = "Scene",
                           .shortcut = KeyChord{.key = Keys::O, .ctrl = true},
                           .enabled = &HasDialogs,
                           .needs = "This system has no file dialogs.",
                           .run = [](App &app) { return Files(app).ChooseScene(); }}));
  MOSAIC_TRY(commands.Add({.id = "scene.save",
                           .title = "Save Scene",
                           .category = "Scene",
                           .shortcut = KeyChord{.key = Keys::S, .ctrl = true},
                           .run = [](App &app) -> VoidResult {
                             if (!RefusesToSave(app)) {
                               MOSAIC_TRY(Files(app).SaveScene());
                             }
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add({.id = "scene.save_as",
                           .title = "Save Scene As...",
                           .category = "Scene",
                           .shortcut = KeyChord{.key = Keys::S, .ctrl = true, .shift = true},
                           .enabled = &HasDialogs,
                           .needs = "This system has no file dialogs.",
                           .run = [](App &app) -> VoidResult {
                             if (!RefusesToSave(app)) {
                               MOSAIC_TRY(Files(app).SaveSceneAs());
                             }
                             return {};
                           }}));
  MOSAIC_TRY(commands.Add({.id = "project.open",
                           .title = "Open Project...",
                           .category = "Project",
                           .shortcut = KeyChord{.key = Keys::O, .ctrl = true, .shift = true},
                           .enabled = &HasDialogs,
                           .needs = "This system has no file dialogs.",
                           .run = [](App &app) { return Files(app).ChooseProject(); }}));
  MOSAIC_TRY(commands.Add({.id = "project.new",
                           .title = "New Project...",
                           .category = "Project",
                           .enabled = &HasDialogs,
                           .needs = "This system has no file dialogs.",
                           .run = [](App &app) { return Files(app).ChooseNewProject(); }}));
  MOSAIC_TRY(commands.Add({.id = "project.startup_scene",
                           .title = "Use as Startup Scene",
                           .category = "Project",
                           .enabled = [](App &app) { return !OpenSceneInProject(app).empty(); },
                           .needs = "Open a scene that is saved in the project first.",
                           .run = &UseAsStartupScene}));
  return commands.Add({.id = "project.close",
                       .title = "Close Project",
                       .category = "Project",
                       .enabled = [](App &app) { return app.Query<ProjectManager>()->IsOpen(); },
                       .needs = "No project is open.",
                       .run = [](App &app) -> VoidResult {
                         Files(app).CloseProject();
                         return {};
                       }});
}

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  using input::Keys;
  MOSAIC_TRY(commands.Add({.id = "edit.undo",
                           .title = "Undo",
                           .category = "Edit",
                           .shortcut = KeyChord{.key = Keys::Z, .ctrl = true},
                           .enabled = [](App &app) { return app.Query<UndoStack>()->CanUndo(); },
                           .needs = "There is nothing to undo.",
                           .run = [](App &app) { return app.Query<UndoStack>()->Undo(); }}));
  MOSAIC_TRY(commands.Add({.id = "edit.redo",
                           .title = "Redo",
                           .category = "Edit",
                           .shortcut = KeyChord{.key = Keys::Y, .ctrl = true},
                           .enabled = [](App &app) { return app.Query<UndoStack>()->CanRedo(); },
                           .needs = "There is nothing to redo.",
                           .run = [](App &app) { return app.Query<UndoStack>()->Redo(); }}));
  MOSAIC_TRY(commands.Add({.id = "edit.delete",
                           .title = "Delete",
                           .category = "Edit",
                           .shortcut = KeyChord{.key = Keys::Delete},
                           .enabled = &HasSelection,
                           .needs = "Select an entity first.",
                           .run = [](App &app) {
                             const EditContext ctx = Context(app);
                             return app.Query<UndoStack>()->Execute(
                                 MakeDeleteEntities(ctx, ctx.selection.Ids()));
                           }}));
  MOSAIC_TRY(commands.Add({.id = "edit.duplicate",
                           .title = "Duplicate",
                           .category = "Edit",
                           .shortcut = KeyChord{.key = Keys::D, .ctrl = true},
                           .enabled = &HasSelection,
                           .needs = "Select an entity first.",
                           .run = [](App &app) {
                             const EditContext ctx = Context(app);
                             return app.Query<UndoStack>()->Execute(
                                 MakeDuplicateEntities(ctx, ctx.selection.Ids()));
                           }}));
  MOSAIC_TRY(commands.Add({.id = "edit.copy",
                           .title = "Copy",
                           .category = "Edit",
                           .shortcut = KeyChord{.key = Keys::C, .ctrl = true},
                           .enabled = &HasSelection,
                           .needs = "Select an entity first.",
                           .run = [](App &app) -> VoidResult {
                             const EditContext ctx = Context(app);
                             return app.Query<EntityClipboard>()->Copy(ctx, ctx.selection.Ids());
                           }}));
  MOSAIC_TRY(commands.Add(
      {.id = "edit.cut",
       .title = "Cut",
       .category = "Edit",
       .shortcut = KeyChord{.key = Keys::X, .ctrl = true},
       .enabled = &HasSelection,
       .needs = "Select an entity first.",
       .run = [](App &app) -> VoidResult {
         const EditContext ctx = Context(app);
         MOSAIC_TRY(app.Query<EntityClipboard>()->Copy(ctx, ctx.selection.Ids()));
         return app.Query<UndoStack>()->Execute(MakeDeleteEntities(ctx, ctx.selection.Ids()));
       }}));
  MOSAIC_TRY(
      commands.Add({.id = "edit.paste",
                    .title = "Paste",
                    .category = "Edit",
                    .shortcut = KeyChord{.key = Keys::V, .ctrl = true},
                    .enabled = [](App &app) { return app.Query<EntityClipboard>()->HasEntities(); },
                    .needs = "Copy an entity first.",
                    .run = [](App &app) -> VoidResult {
                      const EditContext ctx = Context(app);
                      return app.Query<UndoStack>()->Execute(
                          MakePasteEntities(ctx, *app.Query<EntityClipboard>()));
                    }}));
  MOSAIC_TRY(commands.Add({.id = "edit.select_all",
                           .title = "Select All",
                           .category = "Edit",
                           .shortcut = KeyChord{.key = Keys::A, .ctrl = true},
                           .run = [](App &app) -> VoidResult {
                             const EditContext ctx = Context(app);
                             ctx.selection.Set(ctx.directory.Order(ctx.document.World()));
                             return {};
                           }}));
  return AddFileCommands(commands);
}

// Removes those of the module's resources that it registered, newest first.
void Remove(App &app, int count) {
  if (count > 14) {
    app.RemoveResource<Recovery>();
  }
  if (count > 13) {
    app.RemoveResource<CodeEditorService>();
  }
  if (count > 12) {
    if (auto *logs = app.Query<LogStore>()) {
      logs->Detach();
    }
    app.RemoveResource<LogStore>();
  }
  if (count > 11) {
    app.RemoveResource<EntityClipboard>();
  }
  if (count > 10) {
    app.Unprovide<ecs::EcsRuntime>();
  }
  if (count > 9) {
    app.RemoveResource<AssetList>();
    app.RemoveResource<AssetHooks>();
  }
  if (count > 8) {
    app.RemoveResource<FileActions>();
  }
  if (count > 7) {
    app.RemoveResource<UnsavedChanges>();
  }
  if (count > 6) {
    app.RemoveResource<AssetPreview>();
  }
  if (count > 5) {
    app.RemoveResource<SceneDocument>();
  }
  if (count > 4) {
    app.RemoveResource<CommandRegistry>();
  }
  if (count > 3) {
    app.RemoveResource<UndoStack>();
  }
  if (count > 2) {
    app.RemoveResource<SelectionService>();
  }
  if (count > 1) {
    app.RemoveResource<EntityDirectory>();
  }
  if (count > 0) {
    app.RemoveResource<serialize::TypeRegistry>();
  }
}

VoidResult Activate(App &app) {
  if (!app.Query<ProjectManager>()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "editor.core needs a ProjectManager on the App"});
  }
  int count = 0;
  const auto registered = [&]() -> VoidResult {
    MOSAIC_TRY_ASSIGN(auto *types, app.EmplaceResource<serialize::TypeRegistry>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *directory, app.EmplaceResource<EntityDirectory>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *selection, app.EmplaceResource<SelectionService>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *undo, app.EmplaceResource<UndoStack>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *commands, app.EmplaceResource<CommandRegistry>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *scene,
                      app.EmplaceResource<SceneDocument>(*types, *directory, *selection, *undo));
    ++count;
    MOSAIC_TRY(app.EmplaceResource<AssetPreview>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *unsaved, app.EmplaceResource<UnsavedChanges>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *files, app.EmplaceResource<FileActions>(app));
    ++count;
    MOSAIC_TRY(app.EmplaceResource<AssetList>());
    MOSAIC_TRY(app.EmplaceResource<AssetHooks>());
    ++count;
    MOSAIC_TRY(app.Provide<ecs::EcsRuntime>(&scene->Runtime()));
    ++count;
    MOSAIC_TRY(app.EmplaceResource<EntityClipboard>());
    ++count;
    MOSAIC_TRY_ASSIGN(auto *logs, app.EmplaceResource<LogStore>());
    logs->Attach();
    ++count;
    MOSAIC_TRY(app.EmplaceResource<CodeEditorService>());
    ++count;
    MOSAIC_TRY(app.EmplaceResource<Recovery>(app));
    ++count;
    MOSAIC_TRY(unsaved->Add(
        {.id = "scene",
         .title = [scene] { return scene->Title(); },
         .is_dirty = [scene] { return scene->IsDirty(); },
         .save = [files] { return files->SaveScene(); },
         .renamed = [files](const AssetRename &rename) { files->SceneRenamed(rename); },
         .copy = {.path = [scene] { return scene->Path(); },
                  .revision = [undo] { return undo->Changes(); },
                  .write = [scene](const std::string &file) { return scene->WriteCopy(file); },
                  .restore =
                      [scene](const std::string &file, const std::string &path) {
                        return scene->RestoreCopy(file, path);
                      }}}));
    return AddCommands(*commands);
  }();
  if (!registered) {
    Remove(app, count);
  }
  return registered;
}

VoidResult Deactivate(App &app) {
  Remove(app, 15);
  return {};
}

} // namespace

ModuleDesc EditorCoreModule() {
  return {.id = "editor.core",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
