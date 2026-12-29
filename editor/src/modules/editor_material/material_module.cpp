#include "modules/editor_material/material_module.hpp"

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_material/material_panel.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kMaterialUpdate = "material_graph.update";
constexpr const char *kNewMaterial = "material.new";
constexpr const char *kEditMaterial = "material.edit";

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    if (auto *material = app.Query<MaterialPanel>()) {
      commands->ClearFocused(material);
    }
    commands->Remove(kNewMaterial);
    commands->Remove(kEditMaterial);
  }
  if (AssetHooks *hooks = app.Query<AssetHooks>()) {
    hooks->open_material = nullptr;
  }
  if (UnsavedChanges *unsaved = app.Query<UnsavedChanges>()) {
    unsaved->Remove(MaterialPanel::kId);
  }
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(MaterialPanel::kId);
    panels->RemoveOverlay(kMaterialUpdate);
  }
  app.RemoveResource<MaterialPanel>();
  return {};
}

VoidResult Activate(App &app) {
  auto *panels = app.Query<UiRegistry>();
  auto *unsaved = app.Query<UnsavedChanges>();
  auto *commands = app.Query<CommandRegistry>();
  if (!panels || !unsaved || !commands || !app.Query<ThemeService>()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              "editor.material needs editor.core and the host's services on the App"});
  }
  if (panels->FindPanel(MaterialPanel::kId) != nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the material panel already exists"});
  }
  MOSAIC_TRY_ASSIGN(MaterialPanel *const material, app.EmplaceResource<MaterialPanel>(app));
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(panels->AddPanel({.id = MaterialPanel::kId,
                                 .title = "Material",
                                 .icon = ICON_LC_PALETTE,
                                 .area = PanelArea::Bottom,
                                 .draw = [material](UiFrame &) { material->Draw(); }}));
    MOSAIC_TRY(panels->AddOverlay(
        {.id = kMaterialUpdate, .draw = [material](UiFrame &) { material->Update(); }}));
    if (auto *hooks = app.Query<AssetHooks>()) {
      hooks->open_material = [material](const std::string &path) { material->Open(path); };
    }
    const auto has_project = [](App &running) { return running.Query<ProjectManager>()->IsOpen(); };
    MOSAIC_TRY(commands->Add({.id = kNewMaterial,
                              .title = "New Material",
                              .category = "Assets",
                              .icon = ICON_LC_PALETTE,
                              .enabled = has_project,
                              .needs = "Open a project first.",
                              .run = [material](App &) -> VoidResult {
                                material->New();
                                return {};
                              }}));
    MOSAIC_TRY(
        commands->Add({.id = kEditMaterial,
                       .title = "Edit Material",
                       .category = "Assets",
                       .icon = ICON_LC_PALETTE,
                       .enabled = [material](App &) { return !material->OfSelected().empty(); },
                       .needs = "Select an entity with a material first.",
                       .run = [material](App &) -> VoidResult {
                         material->Open(material->OfSelected());
                         return {};
                       }}));
    return unsaved->Add(
        {.id = MaterialPanel::kId,
         .title = [material] { return material->Document().Path(); },
         .is_dirty = [material] { return material->Document().IsDirty(); },
         .save = [material]() -> Result<bool> {
           MOSAIC_TRY(material->Save());
           return true;
         },
         .renamed = [material](const AssetRename &rename) { material->Renamed(rename); },
         .copy = {.path = [material] { return material->Document().Path(); },
                  .revision = [material] { return material->Document().History().Changes(); },
                  .write =
                      [material](const std::string &file) {
                        return material->Document().WriteCopy(file);
                      },
                  .restore =
                      [material](const std::string &file, const std::string &path) {
                        return material->RestoreCopy(file, path);
                      }}});
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorMaterialModule() {
  return {.id = "editor.material",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
