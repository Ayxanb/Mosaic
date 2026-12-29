#include "modules/editor_assets/assets_module.hpp"

#include <algorithm>
#include <memory>
#include <string>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_assets/asset_library.hpp"
#include "modules/editor_assets/assets_panel.hpp"
#include "modules/editor_assets/preview.hpp"
#include "modules/editor_assets/shader_service.hpp"
#include "modules/editor_assets/thumbnails.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/asset_list.hpp"
#include "modules/editor_core/asset_preview.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/file_actions.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPanel = "assets";
constexpr const char *kOverlay = "assets.preview";
constexpr const char *kStage = "FrameUpdate";
constexpr const char *kSystem = "editor.assets";
constexpr const char *kCommands[] = {"asset.refresh", "asset.preview"};

// What the module keeps, in the order in which its parts need each other.
struct AssetServices {
  AssetLibrary library;
  std::unique_ptr<TextureUploads> uploads;
  MeshStudio studio;
  Thumbnails thumbnails;
  ShaderService shaders;
  std::unique_ptr<Preview> preview{};
  AssetsPanel panel;
  u64 project = 0u;
  ThemePolarity polarity = ThemePolarity::Dark;

  AssetServices(const ProjectManager &projects, const Assets &content, GraphicsServices &graphics,
                std::unique_ptr<TextureUploads> made, ShaderService::Setup setup,
                const SceneViewShared *shared)
      : library(projects), uploads(std::move(made)),
        studio(content, graphics.reloader, *uploads, shared), thumbnails(*uploads, studio),
        shaders(graphics.device, graphics.reloader, std::move(setup)), panel(library, thumbnails),
        project(projects.Generation()) {}

  void Update(UiFrame &frame) {
    App &app = frame.GetApp();
    auto *notices = app.Query<Notifications>();
    AssetPreview &shown = *app.Query<AssetPreview>();
    const ThemeTokens &theme = app.Query<ThemeService>()->Current();
    library.Update();
    AssetList &list = *app.Query<AssetList>();
    list.paths = library.Snapshot()->paths;
    if (const auto &changed = library.Changed(); !changed.empty()) {
      list.changed.assign(changed.begin(), changed.end());
      ++list.change_count;
    }
    if (const u64 generation = app.Query<ProjectManager>()->Generation(); generation != project) {
      project = generation;
      shown.Close();
      panel.Reset();
      shaders.Reset(notices);
      thumbnails.Forget("*");
    }
    // Pictures of meshes have the background of the theme.
    if (theme.polarity != polarity) {
      polarity = theme.polarity;
      thumbnails.Forget("*");
    }
    for (const std::string &path : library.Changed()) {
      thumbnails.Forget(path);
    }
    shaders.Changed(library.Snapshot(), library.Changed());
    shaders.Update(library.Snapshot(), notices);
    if (!preview->Draw(frame, library.Snapshot(), shown.Path(), library.Changed(), theme)) {
      shown.Close();
    }
    thumbnails.Update(frame.Graph(), glm::vec3(theme.glass_overlays.surface));
  }
};

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  MOSAIC_TRY(
      commands.Add({.id = kCommands[0],
                    .title = "Refresh Assets",
                    .category = "Assets",
                    .icon = ICON_LC_REFRESH_CW,
                    .enabled = [](App &app) { return app.Query<ProjectManager>()->IsOpen(); },
                    .needs = "Open a project first.",
                    .run = [](App &app) -> VoidResult {
                      app.Query<AssetServices>()->library.Refresh();
                      return {};
                    }}));
  return commands.Add(
      {.id = kCommands[1],
       .title = "Preview Asset",
       .category = "Assets",
       .icon = ICON_LC_EYE,
       .enabled =
           [](App &app) { return !app.Query<AssetServices>()->panel.SelectedFile().empty(); },
       .needs = "Select a file in Assets first.",
       .run = [](App &app) -> VoidResult {
         app.Query<AssetPreview>()->Show(app.Query<AssetServices>()->panel.SelectedFile());
         return {};
       }});
}

VoidResult Deactivate(App &app) {
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    for (const char *id : kCommands) {
      commands->Remove(id);
    }
  }
  if (UiRegistry *ui = app.Query<UiRegistry>()) {
    ui->RemovePanel(kPanel);
    ui->RemoveOverlay(kOverlay);
  }
  if (AssetList *list = app.Query<AssetList>()) {
    list->paths.reset();
  }
  if (AssetHooks *hooks = app.Query<AssetHooks>()) {
    hooks->thumbnail = nullptr;
    hooks->refresh_assets = nullptr;
  }
  // Fails only for a system that was never added.
  (void)app.MainSchedule().RemoveSystem(kStage, kSystem);
  app.RemoveResource<AssetServices>();
  return {};
}

[[nodiscard]] VoidResult Register(App &app) {
  GraphicsServices &graphics = *app.Query<GraphicsServices>();
  const Assets &content = app.Query<EditorContent>()->assets;
  const EditorPaths &paths = *app.Query<EditorPaths>();
#ifdef _WIN32
  constexpr const char *kCookBinary = "/mosaic-cook.exe";
#else
  constexpr const char *kCookBinary = "/mosaic-cook";
#endif
  ShaderService::Setup setup{.cook = paths.program + kCookBinary,
                             .include_dirs = {paths.program + "/content/shaders_slang"},
                             .cache = paths.user + "/shader_cache"};
  MOSAIC_TRY(platform::fs::CreateDirectories(setup.cache));
  MOSAIC_TRY_ASSIGN(auto uploads, TextureUploads::Create(graphics.device));
  MOSAIC_TRY_ASSIGN(AssetServices *const made,
                    app.EmplaceResource<AssetServices>(
                        *app.Query<ProjectManager>(), content, graphics, std::move(uploads),
                        std::move(setup), app.Query<SceneViewShared>()));
  MOSAIC_TRY_ASSIGN(made->preview, Preview::Create(content, graphics.reloader, *made->uploads,
                                                   made->studio, made->shaders));
  MOSAIC_TRY(app.MainSchedule().AddSystem(kStage, kSystem, [made](App &running) -> VoidResult {
    const auto seconds = static_cast<f32>(running.LastDeltaSeconds());
    made->thumbnails.Age(seconds);
    made->preview->Age(seconds);
    return {};
  }));
  UiRegistry &ui = *app.Query<UiRegistry>();
  MOSAIC_TRY(ui.AddPanel({.id = kPanel,
                          .title = "Assets",
                          .icon = ICON_LC_FOLDER_TREE,
                          .area = PanelArea::Sidebar,
                          .draw = [made](UiFrame &frame) { made->panel.Draw(frame); }}));
  MOSAIC_TRY(
      ui.AddOverlay({.id = kOverlay, .draw = [made](UiFrame &frame) { made->Update(frame); }}));
  app.Query<AssetHooks>()->thumbnail =
      [made](std::string_view path) -> std::optional<AssetHooks::Image> {
    const auto snapshot = made->library.Snapshot();
    if (const AssetFile *file = FindFile(snapshot->index, path)) {
      const auto image = made->thumbnails.Want(*snapshot, *file);
      return image ? std::optional(AssetHooks::Image{image->slot, image->width, image->height})
                   : std::nullopt;
    }
    return std::nullopt;
  };
  app.Query<AssetHooks>()->refresh_assets = [made] { made->library.Refresh(); };
  return AddCommands(*app.Query<CommandRegistry>());
}

VoidResult Activate(App &app) {
  auto *commands = app.Query<CommandRegistry>();
  auto *ui = app.Query<UiRegistry>();
  if (!commands || !ui || !app.Query<FileActions>() || !app.Query<ThemeService>() ||
      !app.Query<EditorContent>() || !app.Query<EditorPaths>() || !app.Query<GraphicsServices>()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "editor.assets needs the services of the editor host"});
  }
  // Nothing of another owner may be taken away if a name is in use.
  if (ui->FindPanel(kPanel) != nullptr ||
      std::ranges::any_of(kCommands, [&](const char *id) { return commands->Find(id); })) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the asset panel or its commands already exist"});
  }
  VoidResult registered = Register(app);
  if (!registered) {
    (void)Deactivate(app);
  }
  return registered;
}

} // namespace

ModuleDesc EditorAssetsModule() {
  return {.id = "editor.assets",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
