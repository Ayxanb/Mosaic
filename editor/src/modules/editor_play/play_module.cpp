#include "modules/editor_play/play_module.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/transforms.hpp>

#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_play/game_build.hpp"
#include "modules/editor_play/game_library.hpp"
#include "modules/editor_play/output_window.hpp"
#include "modules/editor_play/play_session.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/text.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kOverlay = "play.game_code";
constexpr const char *kPopup = "##play_game_code";
constexpr const char *kBuild = "game.build";
constexpr const char *kBuildTitle = "Build Game";
constexpr const char *kStopTitle = "Stop Building";
constexpr const char *kCommands[] = {"play.toggle", "play.pause",  "play.step", "play.stop",
                                     "game.reload", "game.output", kBuild};

[[nodiscard]] PlayMode Mode(App &app) { return app.Query<SceneDocument>()->Play(); }
[[nodiscard]] bool IsRunning(App &app) { return Mode(app) != PlayMode::Editing; }
[[nodiscard]] bool IsPaused(App &app) { return Mode(app) == PlayMode::Paused; }

[[nodiscard]] VoidResult Stop(App &app) {
  app.Query<PlaySession>()->Stop();
  return {};
}

// The registry cannot rename a command, so the build's is added anew when its title changes.
[[nodiscard]] VoidResult AddBuildCommand(CommandRegistry &commands, bool building) {
  return commands.Add({.id = kBuild,
                       .title = building ? kStopTitle : kBuildTitle,
                       .category = "Play",
                       .icon = building ? ICON_LC_SQUARE : ICON_LC_HAMMER,
                       .shortcut = KeyChord{.key = input::Keys::B, .ctrl = true},
                       .enabled =
                           [](App &app) {
                             return app.Query<GameBuild>()->IsRunning() ||
                                    !app.Query<GameLibrary>()->BuildCommands().empty();
                           },
                       .needs = "The project has no build commands in game.json.",
                       .run = [](App &app) -> VoidResult {
                         app.Query<GameBuild>()->Toggle();
                         return {};
                       }});
}

// Not from a command of the registry's own list while it is read.
void SyncBuildTitle(CommandRegistry &commands, const GameBuild &build) {
  const CommandDesc *const command = commands.Find(kBuild);
  if (command != nullptr && (command->title == kStopTitle) != build.IsRunning()) {
    commands.Remove(kBuild);
    // Cannot fail: its id and shortcut have just been freed.
    (void)AddBuildCommand(commands, build.IsRunning());
  }
}

[[nodiscard]] VoidResult AddCommands(CommandRegistry &commands) {
  using input::Keys;
  MOSAIC_TRY(commands.Add({.id = kCommands[0],
                           .title = "Play or Stop",
                           .category = "Play",
                           .icon = ICON_LC_PLAY,
                           .shortcut = KeyChord{.key = Keys::F5},
                           .checked = &IsRunning,
                           .run = [](App &app) {
                             return IsRunning(app) ? Stop(app) : app.Query<PlaySession>()->Start();
                           }}));
  MOSAIC_TRY(commands.Add(
      {.id = kCommands[1],
       .title = "Pause or Resume",
       .category = "Play",
       .icon = ICON_LC_PAUSE,
       .shortcut = KeyChord{.key = Keys::F6},
       .enabled = &IsRunning,
       .needs = "Play the scene first.",
       .checked = &IsPaused,
       .run = [](App &app) { return app.Query<PlaySession>()->SetPaused(!IsPaused(app)); }}));
  MOSAIC_TRY(commands.Add({.id = kCommands[2],
                           .title = "Single Step",
                           .category = "Play",
                           .icon = ICON_LC_STEP_FORWARD,
                           .shortcut = KeyChord{.key = Keys::F10},
                           .enabled = &IsPaused,
                           .needs = "Pause the game first.",
                           .run = [](App &app) { return app.Query<PlaySession>()->Step(); }}));
  MOSAIC_TRY(commands.Add({.id = kCommands[3],
                           .title = "Stop",
                           .category = "Play",
                           .icon = ICON_LC_SQUARE,
                           .shortcut = KeyChord{.key = Keys::F5, .shift = true},
                           .enabled = &IsRunning,
                           .needs = "Play the scene first.",
                           .run = &Stop}));
  MOSAIC_TRY(commands.Add({.id = kCommands[4],
                           .title = "Load Game Code",
                           .category = "Play",
                           .icon = ICON_LC_REFRESH_CW,
                           .enabled = [](App &app) { return app.Query<GameLibrary>()->IsNamed(); },
                           .needs = "The project has no game library in game.json.",
                           .run = [](App &app) { return app.Query<GameLibrary>()->Load(); }}));
  MOSAIC_TRY(commands.Add({.id = kCommands[5],
                           .title = "Show Output",
                           .category = "View",
                           .checked = [](App &app) { return app.Query<OutputWindow>()->IsOpen(); },
                           .run = [](App &app) -> VoidResult {
                             OutputWindow &window = *app.Query<OutputWindow>();
                             window.SetOpen(!window.IsOpen());
                             return {};
                           }}));
  return AddBuildCommand(commands, false);
}

// Asks whether the project's code may run.
void DrawQuestion(const ThemeTokens &theme, ImFont *mono, GameLibrary &game) {
  const f32 scale = ImGui::GetStyle().FontScaleMain;
  // Not over another question.
  if (game.NeedsAnswer() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
    ImGui::OpenPopup(kPopup);
  }
  if (!ImGui::IsPopupOpen(kPopup)) {
    return;
  }
  const f32 padding = 20.0f * scale;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  ImGui::SetNextWindowPos({std::floor(display.x * 0.5f), std::floor(display.y * 0.42f)},
                          ImGuiCond_Always, {0.5f, 0.5f});
  ImGui::SetNextWindowSize({std::min(460.0f * scale, display.x - padding), 0.0f});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool visible =
      ImGui::BeginPopupModal(kPopup, nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleVar(2);
  if (!visible) {
    return;
  }
  const ImVec2 min = ImGui::GetWindowPos();
  const ImVec2 size = ImGui::GetWindowSize();
  DrawGlassSurface(*ImGui::GetWindowDrawList(), min, {min.x + size.x, min.y + size.y},
                   ImGui::GetStyle().WindowRounding, theme);

  ImGui::PushTextWrapPos(0.0f);
  PushTextSize(kTitleText);
  ImGui::TextUnformatted("Run this project's code?");
  ImGui::PopFont();
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme.colors.text_muted));
  ImGui::TextUnformatted("It can do anything that you can do on this computer. Allow it only if "
                         "you trust the project. Scenes that use its components cannot be opened "
                         "without it.");
  ImGui::PopStyleColor();
  ImGui::TextUnformatted(game.Path().c_str());
  if (!game.BuildCommands().empty()) {
    ImGui::Dummy({0.0f, 2.0f * scale});
    ImGui::TextUnformatted("Building it runs:");
    ImGui::PushFont(mono, 0.0f);
    for (const GameCommand &command : game.BuildCommands()) {
      std::string line;
      for (const std::string &part : command) {
        line += line.empty() ? part : ' ' + part;
      }
      ImGui::TextUnformatted(line.c_str());
    }
    ImGui::PopFont();
  }
  ImGui::PopTextWrapPos();
  ImGui::Dummy({0.0f, 6.0f * scale});

  std::optional<bool> answer;
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  const ImVec2 button(std::floor((ImGui::GetContentRegionAvail().x - gap) / 2.0f), 32.0f * scale);
  if (ImGui::Button("Don't allow", button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    answer = false;
  }
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetItemDefaultFocus();
  }
  ImGui::SameLine();
  if (ImGui::Button("Allow", button)) {
    answer = true;
  }
  if (answer) {
    game.Answer(*answer);
  }
  // Also when the project was closed or its library deleted meanwhile.
  if (!game.NeedsAnswer()) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

VoidResult Deactivate(App &app) {
  if (UiRegistry *panels = app.Query<UiRegistry>()) {
    panels->RemoveOverlay(kOverlay);
  }
  if (CommandRegistry *commands = app.Query<CommandRegistry>()) {
    for (const char *id : kCommands) {
      commands->Remove(id);
    }
  }
  app.RemoveResource<GameBuild>(); // ends a running build
  app.RemoveResource<OutputWindow>();
  if (PlaySession *session = app.Query<PlaySession>()) {
    session->Stop();
  }
  if (GameLibrary *game = app.Query<GameLibrary>()) {
    game->Unload();
  }
  app.RemoveResource<GameLibrary>();
  app.RemoveResource<PlaySession>();
  if (auto *runtime = app.Query<ecs::EcsRuntime>()) {
    runtime->UnregisterModule(CurrentModuleId());
  }
  return {};
}

VoidResult Activate(App &app) {
  auto *commands = app.Query<CommandRegistry>();
  auto *runtime = app.Query<ecs::EcsRuntime>();
  if (!app.Query<SceneDocument>() || !commands || !runtime) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "editor.play needs editor.core on the App"});
  }
  // Nothing of another owner may be taken away if a name is in use.
  if (std::ranges::any_of(kCommands, [&](const char *id) { return commands->Find(id); })) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the commands of play mode already exist"});
  }
  const auto added = [&]() -> VoidResult {
    MOSAIC_TRY(app.EmplaceResource<PlaySession>(app));
    MOSAIC_TRY_ASSIGN(GameLibrary *const game, app.EmplaceResource<GameLibrary>(app));
    MOSAIC_TRY_ASSIGN(GameBuild *const build, app.EmplaceResource<GameBuild>(app, *game));
    MOSAIC_TRY_ASSIGN(OutputWindow *const output, app.EmplaceResource<OutputWindow>());
    MOSAIC_TRY(runtime->RegisterSystem(std::make_unique<world::TransformSystem>()));
    MOSAIC_TRY(AddCommands(*commands));
    if (UiRegistry *panels = app.Query<UiRegistry>()) {
      const ThemeService *const theme = app.Query<ThemeService>();
      if (theme == nullptr) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, "editor.play needs a ThemeService on the App"});
      }
      return panels->AddOverlay(
          {.id = kOverlay,
           .order = 60,
           .draw =
               [game, build, output, theme](UiFrame &ui) {
                 App &owner = ui.GetApp();
                 const EditorFonts *const fonts = owner.Query<EditorFonts>();
                 ImFont *const mono = fonts != nullptr ? fonts->mono : nullptr;
                 if (const auto place = output->Draw(theme->Current(), mono, build->Output(),
                                                     build->Directories()))
                   OpenInCodeEditor(owner, place->file, place->line);
                 DrawQuestion(theme->Current(), mono, *game);
               },
           .update =
               [game, build, output](App &owner, f32 delta_seconds) {
                 game->Update(delta_seconds);
                 build->Update();
                 SyncBuildTitle(*owner.Query<CommandRegistry>(), *build);
                 if (build->TakeFailure()) {
                   output->SetOpen(true);
                 }
               }});
    }
    return {};
  }();
  if (!added) {
    (void)Deactivate(app);
  }
  return added;
}

} // namespace

ModuleDesc EditorPlayModule() {
  return {.id = "editor.play",
          .version = {0, 1, 0},
          .host_api = HostApiRange(),
          .deps = {{.id = "editor.core"}},
          .load_order = 1000, // after the engine's modules
          .activate = &Activate,
          .deactivate = &Deactivate};
}

} // namespace mosaic::editor
