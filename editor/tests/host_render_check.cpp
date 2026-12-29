// A program to look at, not a CTest test: the editor's host with editor.core and a module that
// provides the panels the workspaces name. Takes the options of mosaic_editor, --max-frames prints
// the frame rate, and the environment variable EDITOR_CHECK_SCENE drives the shell into one state:
//   <workspace id>  that workspace        rail, drawer, tooltip, close  sidebar and title bar
//   states palette, empty  the command palette   notices, floating, restore    notices and docking
//   tabs            lookdev, left and returned to
//   keys, click,    the shortcut path     moving, busy                  for the frame rate
//   enter, wheel    and the mouse         drawergone                    the drawer after its delay
//   setting, entity Enter on them in the palette
//   remember, recall  state across two runs
//   crash, recovery   the same with an abrupt end, and a click on Restore
//   fold            a panel leaves the sidebar
// Without --project a small project is made next to the program; the scene noproject opens none.

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/keycodes.hpp>

#include "host/editor_host.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/entity_commands.hpp"
#include "modules/editor_core/entity_directory.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/undo_stack.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace {

using namespace mosaic;
using namespace mosaic::editor;
using Clock = std::chrono::steady_clock;

// The first frames load fonts and pipelines.
constexpr u32 kWarmupFrames = 60u;
constexpr const char *kPingCommand = "check.ping";
constexpr const char *kSetting = "check.wireframe";
constexpr const char *kProject = EDITOR_CHECK_PROJECT;

// Lives on the App, which is all the module's plain functions are given.
struct Check {
  std::string scene{};
  App *app = nullptr;
  u32 frame = 0u;
  u32 pings = 0u;
  u32 asked = 0u; // frame of the recovery question
  Clock::time_point start{};
  Clock::time_point last{};

  [[nodiscard]] float Scale() const { return ImGui::GetStyle().FontScaleMain; }

  void Run(const char *command) const {
    if (auto ran = app->Query<CommandRegistry>()->Run(*app, command); !ran)
      std::printf("%s: %s\n", command, ran.error().message.c_str());
  }

  [[nodiscard]] std::string_view ActiveWorkspace() const {
    for (const CommandDesc &command : app->Query<CommandRegistry>()->All())
      if (command.category == "Workspace" && command.checked(*app))
        return command.id;
    return "none";
  }

  void Undock(const char *window) const {
    if (ImGuiWindow *found = ImGui::FindWindowByName(window))
      ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), found);
  }

  void Place(const char *window, ImVec2 pos, ImVec2 size) const {
    ImGui::SetWindowPos(window, ImVec2(pos.x * Scale(), pos.y * Scale()));
    ImGui::SetWindowSize(window, ImVec2(size.x * Scale(), size.y * Scale()));
  }

  void PostNotices() const {
    Notifications &notices = *app->Query<Notifications>();
    notices.Post("check.info", NoticeLevel::Info, "Importing 3 textures");
    notices.Post("check.success", NoticeLevel::Success, "Scene saved", "scenes/harbor.scene.json");
    notices.Post("check.warning", NoticeLevel::Warning, "Two materials use a missing texture",
                 "Crate and Barrel fall back to the checker pattern until the file is back.");
    notices.Post("check.error", NoticeLevel::Error, "Shader build failed",
                 "water.slang(42): error 30015: undefined identifier 'foamColor'\n"
                 "water.slang(57): error 30019: cannot convert float3 to float");
  }

  void Entities() const {
    auto &document = *app->Query<SceneDocument>();
    auto &directory = *app->Query<EntityDirectory>();
    auto &selection = *app->Query<SelectionService>();
    auto &undo = *app->Query<UndoStack>();
    const EditContext context{document, directory, selection,
                              *app->Query<serialize::TypeRegistry>()};
    for (const char *name : {"Harbor crane", "Crate", "Barrel", "Key light", "Main camera"}) {
      if (auto made = undo.Execute(MakeCreateEntity(context, {.name = name})); !made)
        std::printf("entity %s: %s\n", name, made.error().message.c_str());
    }
  }

  // The middle of a button of the rail: the panels from the top, the workspaces from the bottom.
  [[nodiscard]] ImVec2 Rail(int from_top) const {
    const ImGuiWindow *const sidebar = ImGui::FindWindowByName("##shell_sidebar");
    const float middle = (static_cast<float>(from_top) * 36.0f + 16.0f) * Scale();
    if (sidebar == nullptr)
      return ImVec2(-1.0f, -1.0f);
    return ImVec2(24.0f * Scale(), sidebar->Pos.y + middle);
  }
  [[nodiscard]] ImVec2 RailWorkspace(int from_bottom) const {
    const ImGuiWindow *const sidebar = ImGui::FindWindowByName("##shell_sidebar");
    const float middle = (static_cast<float>(from_bottom) * 36.0f + 24.0f) * Scale();
    if (sidebar == nullptr)
      return ImVec2(-1.0f, -1.0f);
    return ImVec2(24.0f * Scale(), sidebar->Pos.y + sidebar->Size.y - middle);
  }

  void Key(input::Keys key, bool down) const {
    if (down)
      events::Dispatch(events::KeyPressed{key});
    else
      events::Dispatch(events::KeyReleased{key});
  }

  // Runs inside the shell's frame, after the dock space and before the drawer and the palette.
  void Step() {
    ImGuiIO &io = ImGui::GetIO();
    const float height = io.DisplaySize.y;
    const float width = io.DisplaySize.x;
    if (frame == 1u) {
      if (scene != "recovery") // which gets them back
        Entities();
      for (const char *id : {"compose", "lookdev", "motion", "world", "profile"})
        if (scene == id)
          Run(("workspace." + scene).c_str());
    }

    if ((scene == "rail" || scene == "tooltip") && frame == 2u)
      Run("sidebar.toggle");
    if (scene == "tooltip" && frame > 30u) {
      const ImVec2 at = RailWorkspace(3); // the second of five
      io.AddMousePosEvent(at.x, at.y);
    }
    if (scene == "close" && frame > 2u)
      io.AddMousePosEvent(width - 22.0f * Scale(), 17.0f * Scale());

    if (scene == "drawer") {
      if (frame == 2u)
        Run("sidebar.compact");
      if (frame > 10u)
        io.AddMousePosEvent(frame < 40u ? 3.0f : 120.0f * Scale(), height * 0.5f);
    }
    if (scene == "right") {
      if (frame == 2u)
        Run("panels.compact_right");
      // Resting at the edge brings the drawer out; the same edge in passing does not.
      if (frame > 10u)
        io.AddMousePosEvent(width - 3.0f, height * 0.5f);
    }
    if (scene == "hidden" && frame == 2u) {
      Run("workspace.world");
      Run("panel.toggle.inspector");
    }
    if (scene == "showagain") {
      // The hidden inspector, by its button in the rail.
      if (frame == 2u)
        Run("panel.toggle.inspector");
      if (frame == 20u) {
        const ImVec2 at = Rail(2);
        io.AddMousePosEvent(at.x, at.y);
      }
      if (frame == 24u || frame == 26u)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame == 24u);
    }
    if (scene == "fold") {
      // The outliner, which leaves the assets alone in the sidebar.
      if (frame == 20u) {
        const ImVec2 at = Rail(0);
        io.AddMousePosEvent(at.x, at.y);
      }
      if (frame == 24u || frame == 26u)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame == 24u);
    }
    if (scene == "zen" && frame == 2u)
      Run("view.zen_focus");
    if (scene == "maximize" && frame == 10u) {
      ImGui::SetWindowFocus("###inspector");
      Run("panel.maximize");
    }
    if (scene == "saveas") {
      if (frame == 3u)
        Run("layout.save_as");
      if (frame == 12u)
        io.AddInputCharactersUTF8("Harbor view");
      if (frame == 40u || frame == 42u)
        io.AddKeyEvent(ImGuiKey_Enter, frame == 40u);
      if (frame == 60u) {
        const std::string_view active = ActiveWorkspace();
        std::printf("active: %.*s\n", static_cast<int>(active.size()), active.data());
      }
    }
    if (scene == "shortcuts") {
      // Waits for the keys of the first command that the search leaves.
      if (frame == 3u)
        Run("keys.edit");
      if (frame == 12u)
        io.AddInputCharactersUTF8("sidebar");
      const ImGuiWindow *const card = ImGui::FindWindowByName("##shell_shortcuts");
      if (frame == 30u && card != nullptr)
        io.AddMousePosEvent(card->Pos.x + card->Size.x - 160.0f * Scale(),
                            card->Pos.y + 135.0f * Scale());
      if (frame == 34u || frame == 36u)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame == 34u);
      if (frame == 45u || frame == 47u)
        Key(input::Keys::F9, frame == 45u);
    }
    // "crash" ends without a goodbye while there are unsaved changes; "recovery" is the next start.
    // It takes some seconds until the first run counts as dead.
    if ((scene == "crash" || scene == "recovery") && frame == 2u)
      app->Query<Recovery>()->Start(EDITOR_CHECK_RECOVERY);
    if (scene == "crash" && frame == 6u) {
      app->Query<Recovery>()->WriteNow();
      std::_Exit(3);
    }
    if (scene == "recovery") {
      // Restore, the right one of the three answers, once the question is there.
      const ImGuiWindow *const card = ImGui::FindWindowByName("##shell_recovery");
      if (asked == 0u && card != nullptr && card->WasActive)
        asked = frame;
      const u32 since = asked != 0u ? frame - asked : 0u;
      if (since == 30u)
        io.AddMousePosEvent(card->Pos.x + card->Size.x * 0.82f,
                            card->Pos.y + card->Size.y - 36.0f * Scale());
      if (since == 34u || since == 36u)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, since == 34u);
      if (since == 29u || since == 60u)
        std::printf(
            "%s: %llu entities, %s\n", since == 29u ? "asked" : "restored",
            static_cast<unsigned long long>(app->Query<SceneDocument>()->World().EntityCount()),
            app->Query<SceneDocument>()->IsDirty() ? "unsaved" : "saved");
    }
    if (scene == "menu") {
      if (frame == 5u)
        io.AddMousePosEvent(245.0f * Scale(), 17.0f * Scale());
      if (frame == 8u || frame == 10u)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame == 8u);
    }

    if (scene == "palette" || scene == "empty" || scene == "frostpalette") {
      if (frame == 3u)
        Run("palette.open");
      if (frame == 10u)
        io.AddInputCharactersUTF8(scene == "empty" ? "qqzx" : "ar");
    }

    if (scene == "notices" && frame == 2u)
      PostNotices();

    if (scene == "floating" || scene == "restore" || scene == "busy" || scene == "moving") {
      if (frame == 5u)
        Undock("###inspector");
      if (frame == 7u)
        Place("###inspector", ImVec2(520.0f, 180.0f), ImVec2(340.0f, 320.0f));
    }
    if (scene == "restore") {
      if (frame == 20u)
        Run("workspace.lookdev");
      if (frame == 40u)
        Run("workspace.compose");
    }

    if (scene == "tabs") {
      if (frame == 1u || frame == 40u)
        Run("workspace.lookdev");
      if (frame == 20u)
        Run("workspace.compose");
    }

    if (scene == "keys")
      DriveKeys();
    DriveMouse(io);
    DrivePick(io);
    DriveDrawerAway(io);

    if (scene == "moving") {
      if (frame == 8u)
        PostNotices();
      if (frame % 40u == 0u)
        Run(frame % 160u < 80u ? "sidebar.toggle" : "sidebar.compact");
      if (frame > 8u)
        io.AddMousePosEvent(3.0f, height * 0.5f);
    }
    if (scene == "busy") {
      if (frame == 8u)
        PostNotices();
      if (frame == 10u)
        Run("palette.open");
    }

    if (scene == "remember" && frame == 2u) {
      Run("workspace.motion");
      Run("sidebar.toggle");
    }
    if ((scene == "remember" || scene == "recall") && frame == 30u) {
      const std::string_view active = ActiveWorkspace();
      std::printf("active: %.*s\n", static_cast<int>(active.size()), active.data());
    }

    last = Clock::now();
    if (++frame == kWarmupFrames)
      start = last;
  }

  // Each prints the workspace it ends in.
  void DriveMouse(ImGuiIO &io) {
    if (scene == "click") {
      // The second of the five workspaces.
      if (frame == 5u) {
        const ImVec2 at = RailWorkspace(3);
        io.AddMousePosEvent(at.x, at.y);
      }
      if (frame == 8u || frame == 10u)
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, frame == 8u);
    }
    if (scene == "wheel") {
      // One notch down over the sidebar with Ctrl held.
      if (frame == 5u)
        io.AddMousePosEvent(100.0f * Scale(), 300.0f * Scale());
      if (frame == 8u || frame == 14u)
        io.AddKeyEvent(ImGuiMod_Ctrl, frame == 8u);
      if (frame == 11u)
        io.AddMouseWheelEvent(0.0f, -1.0f);
    }
    if (scene == "enter") {
      if (frame == 3u || frame == 40u)
        Run("palette.open");
      if (frame == 10u)
        io.AddInputCharactersUTF8("lookdev");
      if (frame == 14u || frame == 16u)
        io.AddKeyEvent(ImGuiKey_Enter, frame == 14u);
      if (frame == 46u || frame == 48u)
        io.AddKeyEvent(ImGuiKey_Escape, frame == 46u);
    }
    if ((scene == "click" || scene == "wheel" || scene == "enter") && frame == 30u) {
      const std::string_view active = ActiveWorkspace();
      std::printf("active: %.*s\n", static_cast<int>(active.size()), active.data());
    }
  }

  // Searches, presses Enter and prints what that did.
  void DrivePick(ImGuiIO &io) const {
    if (scene != "setting" && scene != "entity")
      return;
    if (frame == 3u)
      Run("palette.open");
    if (frame == 10u)
      io.AddInputCharactersUTF8(scene == "setting" ? kSetting : "barrel");
    if (frame == 14u || frame == 16u)
      io.AddKeyEvent(ImGuiKey_Enter, frame == 14u);
    if (frame != 30u)
      return;
    if (scene == "setting") {
      const auto setting = app->Query<cvar::CVarRegistry>()->Find(kSetting);
      std::printf("%s: %s\n", kSetting, setting->ToString().c_str());
      return;
    }
    const ecs::World &world = app->Query<SceneDocument>()->World();
    for (const ecs::Entity entity :
         app->Query<SelectionService>()->Entities(*app->Query<EntityDirectory>())) {
      const std::string name(world.TryGetConst<ecs::NameComponent>(entity)->Get());
      std::printf("selected: %s\n", name.c_str());
    }
  }

  // Out from the left edge, then far away: after its delay the drawer is gone again.
  void DriveDrawerAway(ImGuiIO &io) const {
    if (scene != "drawergone")
      return;
    if (frame == 2u)
      Run("sidebar.compact");
    if (frame > 10u)
      io.AddMousePosEvent(frame < 40u ? 3.0f : 600.0f * Scale(), io.DisplaySize.y * 0.5f);
  }

  void DriveKeys() {
    constexpr auto kKey = input::Keys::F9;
    if (frame == 10u || frame == 12u) // the second press is the repeat of a held key
      Key(kKey, true);
    if (frame == 14u)
      Key(kKey, false);
    if (frame == 16u)
      Key(kKey, true);
    if (frame == 18u) {
      Key(kKey, false);
      Run("palette.open");
    }
    if (frame == 30u) // a text field has the keyboard now
      Key(kKey, true);
    if (frame == 32u)
      Key(kKey, false);
    if (frame == 40u)
      std::printf("shortcut ran %u times, expected 2\n", pings);
  }

  void Viewport(UiFrame &ui) const {
    ImDrawList &draw = *ImGui::GetWindowDrawList();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 window = ImGui::GetWindowPos();
    const ImVec2 extent = ImGui::GetWindowSize();
    const ImVec2 max(window.x + extent.x, window.y + extent.y);
    const ThemeTokens &theme = ui.GetApp().Query<ThemeService>()->Current();
    const float rounding = theme.geometry.viewport_rounding_px * Scale();
    // Under a row of tabs only the lower corners are the card's.
    const bool tabs = min.y > ImGui::GetWindowPos().y + 1.0f;
    draw.AddRectFilled(min, max, IM_COL32(52, 58, 72, 255), rounding,
                       tabs ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll);
    const float horizon = min.y + (max.y - min.y) * 0.55f;
    for (int i = -8; i <= 8; ++i) {
      const float middle = 0.5f * (min.x + max.x);
      draw.AddLine(ImVec2(middle + static_cast<float>(i) * 24.0f, horizon),
                   ImVec2(middle + static_cast<float>(i) * 110.0f, max.y - 1.0f),
                   IM_COL32(255, 255, 255, 28));
    }
    for (float step = 8.0f; horizon + step < max.y; step *= 1.6f)
      draw.AddLine(ImVec2(min.x, horizon + step), ImVec2(max.x, horizon + step),
                   IM_COL32(255, 255, 255, 28));
    const ImVec2 box(min.x + (max.x - min.x) * 0.42f, horizon - 40.0f);
    draw.AddRectFilled(box, ImVec2(box.x + 120.0f, box.y + 100.0f), IM_COL32(214, 150, 84, 255),
                       4.0f);
    draw.AddCircleFilled(ImVec2(box.x + 190.0f, box.y + 60.0f), 40.0f, IM_COL32(120, 170, 220, 255),
                         48);
  }

  void Outliner(UiFrame &ui) const {
    const auto &document = *ui.GetApp().Query<SceneDocument>();
    int row = 0;
    for (const ecs::Entity entity : document.World().Entities()) {
      const auto *name = document.World().TryGetConst<ecs::NameComponent>(entity);
      if (name == nullptr)
        continue;
      const std::string label = std::string(ICON_LC_BOX "  ") + std::string(name->Get());
      ImGui::Selectable(label.c_str(), row++ == 1);
    }
  }
};

void DrawInspector(UiFrame &) {
  std::array<float, 3> position = {1.0f, 2.0f, 3.0f};
  float roughness = 0.4f;
  bool visible = true;
  ImGui::DragFloat3("Position", position.data(), 0.1f);
  ImGui::SliderFloat("Roughness", &roughness, 0.0f, 1.0f);
  ImGui::Checkbox("Visible", &visible);
  ImGui::Button(ICON_LC_PLUS "  Add component");
}

void DrawAssets(UiFrame &) {
  for (const char *name : {"crate.mesh", "barrel.mesh", "water.slang", "harbor.scene", "oak.mat"}) {
    const std::string label = std::string(ICON_LC_FILE "  ") + name;
    ImGui::Selectable(label.c_str());
  }
}

void DrawGraphs(UiFrame &) {
  ImDrawList &draw = *ImGui::GetWindowDrawList();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const std::array<ImVec2, 3> nodes = {ImVec2(at.x + 20.0f, at.y + 20.0f),
                                       ImVec2(at.x + 220.0f, at.y + 60.0f),
                                       ImVec2(at.x + 420.0f, at.y + 30.0f)};
  for (size_t i = 0u; i + 1u < nodes.size(); ++i) {
    const ImVec2 from(nodes[i].x + 120.0f, nodes[i].y + 30.0f);
    const ImVec2 to(nodes[i + 1u].x, nodes[i + 1u].y + 30.0f);
    draw.AddBezierCubic(from, ImVec2(from.x + 50.0f, from.y), ImVec2(to.x - 50.0f, to.y), to,
                        ImGui::GetColorU32(ImGuiCol_SliderGrab), 2.0f);
  }
  const std::array<const char *, 3> titles = {"Noise", "Remap", "Surface"};
  for (size_t i = 0u; i < nodes.size(); ++i) {
    draw.AddRectFilled(nodes[i], ImVec2(nodes[i].x + 120.0f, nodes[i].y + 60.0f),
                       ImGui::GetColorU32(ImGuiCol_FrameBg), 6.0f);
    draw.AddText(ImVec2(nodes[i].x + 10.0f, nodes[i].y + 8.0f), ImGui::GetColorU32(ImGuiCol_Text),
                 titles[i]);
  }
}

void DrawProfiler(UiFrame &) {
  std::array<float, 120> times{};
  for (size_t i = 0u; i < times.size(); ++i)
    times[i] = 6.0f + static_cast<float>((i * 37u) % 11u) * 0.2f;
  ImGui::PlotLines("##frame", times.data(), static_cast<int>(times.size()), 0, "frame time, ms",
                   0.0f, 12.0f, ImVec2(-1.0f, 90.0f));
  for (const char *pass : {"Depth prepass  0.41 ms", "Lighting  2.80 ms", "Post  0.93 ms"})
    ImGui::TextUnformatted(pass);
}

void DrawEnvironment(UiFrame &) {
  std::array<float, 3> sky = {0.35f, 0.5f, 0.8f};
  float exposure = 0.2f;
  ImGui::ColorEdit3("Sky", sky.data());
  ImGui::SliderFloat("Exposure", &exposure, -4.0f, 4.0f);
}

void DrawMods(UiFrame &) {
  bool on = true;
  bool off = false;
  ImGui::Checkbox("harbor.weather  1.2.0", &on);
  ImGui::Checkbox("night.market  0.4.1", &off);
}

VoidResult Activate(App &app) {
  UiRegistry *registry = app.Query<UiRegistry>();
  CommandRegistry *commands = app.Query<CommandRegistry>();
  ProjectManager *project = app.Query<ProjectManager>();
  if (registry == nullptr || commands == nullptr || project == nullptr)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "the host provides too little"});
  MOSAIC_TRY_ASSIGN(Check *const made, app.EmplaceResource<Check>());
  Check &check = *made;
  check.app = &app;
  if (const char *scene = std::getenv("EDITOR_CHECK_SCENE"))
    check.scene = scene;
  if (check.scene != "noproject" && !project->IsOpen() && !project->Open(kProject)) {
    const std::string root = kProject;
    MOSAIC_TRY(project->Create(root, "demo.harbor"));
    MOSAIC_TRY(platform::fs::CreateDirectories(root + "/textures"));
    for (const char *file :
         {"/textures/oak_albedo.png", "/textures/water_normal.png", "/scenes/harbor.scene.json"})
      MOSAIC_TRY(platform::fs::WriteTextFile(root + file, "{}"));
    MOSAIC_TRY(project->Open(root));
  }

  MOSAIC_TRY(app.Query<cvar::CVarRegistry>()->Register<bool>(kSetting, "Draws the scene as lines",
                                                             "Check", false, false, true));
  MOSAIC_TRY(commands->Add({.id = kPingCommand,
                            .title = "Ping",
                            .category = "Check",
                            .shortcut = KeyChord{.key = input::Keys::F9},
                            .run = [&check](App &) -> VoidResult {
                              ++check.pings;
                              return {};
                            }}));

  const auto add = [registry](const char *id, const char *title, auto draw, bool full_bleed) {
    return registry->AddPanel(
        {.id = id, .title = title, .full_bleed = full_bleed, .draw = std::move(draw)});
  };
  MOSAIC_TRY(add("viewport", "Viewport", [&check](UiFrame &ui) { check.Viewport(ui); }, true));
  MOSAIC_TRY(add("outliner", "Outliner", [&check](UiFrame &ui) { check.Outliner(ui); }, false));
  MOSAIC_TRY(add("inspector", "Inspector", DrawInspector, false));
  MOSAIC_TRY(add("assets", "Assets", DrawAssets, false));
  MOSAIC_TRY(add("graphs", "Graphs", DrawGraphs, false));
  MOSAIC_TRY(add("profiler", "Profiler", DrawProfiler, false));
  MOSAIC_TRY(add("environment", "Environment", DrawEnvironment, false));
  MOSAIC_TRY(add("mods", "Mods", DrawMods, false));
  return registry->AddOverlay({.id = "check", .draw = [&check](UiFrame &) { check.Step(); }});
}

VoidResult Deactivate(App &app) {
  if (const Check *check = app.Query<Check>(); check != nullptr && check->frame > kWarmupFrames) {
    const double seconds = std::chrono::duration<double>(check->last - check->start).count();
    std::printf("%u frames after warmup, %.1f fps\n", check->frame - kWarmupFrames,
                static_cast<double>(check->frame - kWarmupFrames) / seconds);
  }
  if (CommandRegistry *commands = app.Query<CommandRegistry>())
    commands->Remove(kPingCommand);
  if (cvar::CVarRegistry *settings = app.Query<cvar::CVarRegistry>())
    settings->Unregister(kSetting);
  if (UiRegistry *registry = app.Query<UiRegistry>()) {
    (void)registry->RemoveOverlay("check");
    for (const char *id : {"viewport", "outliner", "inspector", "assets", "graphs", "profiler",
                           "environment", "mods"})
      (void)registry->RemovePanel(id);
  }
  app.RemoveResource<Check>();
  return {};
}

} // namespace

int main(int argc, char **argv) {
  const ModuleDesc modules[] = {EditorCoreModule(),
                                {.id = "check.panels",
                                 .version = {1, 0, 0},
                                 .load_order = 100,
                                 .activate = Activate,
                                 .deactivate = Deactivate}};
  return RunEditor(argc, argv, modules);
}
