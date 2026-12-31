#include "modules/editor_rendering/rendering_module.hpp"

#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <utility>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_rendering/rendering_panels.hpp"
#include "modules/editor_rendering/scene_sun.hpp"
#include "modules/editor_rendering/view_file.hpp"

namespace mosaic::editor {

MOSAIC_LOG_CATEGORY(LogViewSettings, "ViewSettings", ::mosaic::logging::Priority::Info);

namespace {

constexpr const char *kRenderer = "renderer";
constexpr const char *kEnvironment = "environment";
constexpr const char *kStage = "FrameUpdate";
constexpr const char *kSystem = "editor.rendering";
// A slider that is dragged changes the settings every frame; the file is written after it rests.
constexpr f32 kSaveDelaySeconds = 0.5f;

struct SwitchCommand {
  const char *id;
  const char *title;
  const char *icon;
  bool RenderSettings::*member;
};

constexpr std::array<SwitchCommand, 3> kSwitches{{
    {"rendering.shadows", "Shadows", ICON_LC_SUN_DIM, &RenderSettings::shadows},
    {"rendering.ambient_occlusion", "Ambient Occlusion", ICON_LC_CONTRAST,
     &RenderSettings::ambient_occlusion},
    {"rendering.bloom", "Bloom", ICON_LC_SPARKLES, &RenderSettings::bloom},
}};

/// Which project's file the settings came from, and what it holds.
struct ViewFile {
  std::string root{};
  ViewSettings saved{};
  ViewSettings seen{};
  f32 still_seconds = 0.0f;
};

[[nodiscard]] std::filesystem::path PathIn(const std::string &root) {
  const auto utf8 = [](std::string_view text) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t *>(text.data()), text.size()));
  };
  return utf8(root) / utf8(kViewFile);
}

void Save(ViewFile &file, const ViewSettings &settings) {
  if (file.root.empty() || settings == file.saved) {
    return;
  }
  file.saved = settings;
  const std::string text = WriteViewSettings(settings);
  if (const VoidResult written =
          platform::fs::WriteFileAtomic(PathIn(file.root), std::as_bytes(std::span(text)));
      !written) {
    MOSAIC_LOG_WARN(LogViewSettings, "{} was not saved: {}", kViewFile, written.error().message);
  }
}

[[nodiscard]] ViewSettings Load(const std::string &root) {
  if (root.empty() || !platform::fs::Exists(PathIn(root))) {
    return {};
  }
  std::string text;
  VoidResult read = platform::fs::ReadTextFile(PathIn(root), &text);
  Result<ViewSettings> settings =
      read ? ReadViewSettings(text) : Result<ViewSettings>(std::unexpected(read.error()));
  if (!settings) {
    MOSAIC_LOG_WARN(LogViewSettings, "{} was not read: {}", kViewFile, settings.error().message);
    return {};
  }
  return *settings;
}

// Loads the file of the project that was opened, and keeps it up to date.
void Sync(App &app, ViewFile &file, f32 delta_seconds) {
  ViewSettings &settings = *app.Query<ViewSettings>();
  const ProjectManager &projects = *app.Query<ProjectManager>();
  if (projects.Root() != file.root) {
    Save(file, settings);
    // Without a project before, what was chosen stays for a project that has no file.
    const bool keep = file.root.empty() && !platform::fs::Exists(PathIn(projects.Root()));
    file.root = projects.Root();
    if (!keep) {
      settings = Load(file.root);
    }
    file.saved = file.seen = settings;
    file.still_seconds = 0.0f;
    return;
  }
  if (settings != file.seen) {
    file.seen = settings;
    file.still_seconds = 0.0f;
    return;
  }
  file.still_seconds += delta_seconds;
  if (file.still_seconds >= kSaveDelaySeconds) {
    Save(file, settings);
  }
}

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  for (const SwitchCommand &entry : kSwitches) {
    const auto member = entry.member;
    MOSAIC_TRY(commands.Add(
        {.id = entry.id,
         .title = entry.title,
         .category = "Rendering",
         .icon = entry.icon,
         .checked = [member](App &app) { return app.Query<ViewSettings>()->render.*member; },
         .run = [member](App &app) -> VoidResult {
           bool &on = app.Query<ViewSettings>()->render.*member;
           on = !on;
           return {};
         }}));
  }
  for (const EnvironmentPreset &preset : kEnvironmentPresets) {
    MOSAIC_TRY(commands.Add({.id = std::format("environment.{}", preset.id),
                             .title = std::format("Environment: {}", preset.title),
                             .category = "Rendering",
                             .icon = ICON_LC_SUNRISE,
                             .run = [&preset](App &app) -> VoidResult {
                               VoidResult applied = ApplyEnvironment(app, preset.Make());
                               SealSceneSun(app);
                               return applied;
                             }}));
  }
  return {};
}

void Remove(App &app) {
  if (auto *commands = app.Query<CommandRegistry>()) {
    for (const SwitchCommand &entry : kSwitches) {
      commands->Remove(entry.id);
    }
    for (const EnvironmentPreset &preset : kEnvironmentPresets) {
      commands->Remove(std::format("environment.{}", preset.id));
    }
  }
  if (auto *panels = app.Query<UiRegistry>()) {
    panels->RemovePanel(kRenderer);
    panels->RemovePanel(kEnvironment);
  }
  // Fails only for a system that was never added.
  (void)app.MainSchedule().RemoveSystem(kStage, kSystem);
  if (auto *file = app.Query<ViewFile>()) {
    Save(*file, *app.Query<ViewSettings>());
  }
  app.RemoveResource<ViewFile>();
  app.RemoveResource<ViewSettings>();
}

[[nodiscard]] VoidResult Register(App &app) {
  MOSAIC_TRY_ASSIGN([[maybe_unused]] auto *settings, app.EmplaceResource<ViewSettings>());
  MOSAIC_TRY_ASSIGN(ViewFile * file, app.EmplaceResource<ViewFile>());
  MOSAIC_TRY(app.MainSchedule().AddSystem(kStage, kSystem, [file](App &running) -> VoidResult {
    Sync(running, *file, static_cast<f32>(running.LastDeltaSeconds()));
    return {};
  }));
  UiRegistry &panels = *app.Query<UiRegistry>();
  MOSAIC_TRY(panels.AddPanel({.id = kRenderer,
                              .title = "Renderer",
                              .icon = ICON_LC_APERTURE,
                              .area = PanelArea::Right,
                              .draw = [](UiFrame &frame) { DrawRenderer(frame.GetApp()); }}));
  MOSAIC_TRY(panels.AddPanel({.id = kEnvironment,
                              .title = "Environment",
                              .icon = ICON_LC_CLOUD_SUN,
                              .area = PanelArea::Right,
                              .draw = [](UiFrame &frame) { DrawEnvironment(frame.GetApp()); }}));
  return AddCommands(*app.Query<CommandRegistry>());
}

VoidResult Activate(App &app) {
  if (!app.Query<UiRegistry>() || !app.Query<CommandRegistry>() || !app.Query<ProjectManager>()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "editor.rendering needs the services of the editor host"});
  }
  VoidResult registered = Register(app);
  if (!registered) {
    Remove(app);
  }
  return registered;
}

VoidResult Deactivate(App &app) {
  Remove(app);
  return {};
}

} // namespace

ModuleDesc EditorRenderingModule() {
  return {.id = "editor.rendering",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
