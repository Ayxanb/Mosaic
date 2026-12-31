#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <imgui.h>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/keycodes.hpp>

#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/editor_core_module.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_shell/dock_layout.hpp"
#include "modules/editor_shell/editor_shell.hpp"
#include "modules/editor_shell/hit_test.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_shell/shortcut_editor.hpp"
#include "modules/editor_shell/spring.hpp"
#include "modules/editor_shell/user_state.hpp"
#include "modules/editor_shell/workspace.hpp"
#include "modules/editor_theme/theme_service.hpp"

using namespace mosaic;
using namespace mosaic::editor;
using window::HitTest;

namespace {

/// A directory under the build tree, removed with its contents.
class TempDir {
public:
  explicit TempDir(std::string_view name)
      : path_(PathFromUtf8<std::filesystem::path>(EDITOR_TEST_TMP) /
              PathFromUtf8<std::filesystem::path>(name)) {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::create_directories(path_, error);
    REQUIRE(!error);
  }
  ~TempDir() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;

  [[nodiscard]] std::string Path(std::string_view relative = {}) const {
    const std::u8string text =
        (path_ / PathFromUtf8<std::filesystem::path>(relative)).generic_u8string();
    return {text.begin(), text.end()};
  }
  void Write(std::string_view relative, std::string_view text) const {
    REQUIRE(platform::fs::WriteTextFile(Path(relative), text).has_value());
  }

private:
  std::filesystem::path path_;
};

constexpr std::string_view kWorkspace = R"({
  "schema_version": 1,
  "order": 7,
  "name": "Check",
  "icon": "x",
  "sidebar": "compact",
  "sidebar_panels": ["outliner"],
  "center": ["viewport", "preview"],
  "right": { "panels": ["inspector"], "size_px": 280 },
  "bottom": { "panels": ["graphs"], "fraction": 0.25 },
  "gradient": ["#000000", "#FF8000"]
})";

[[nodiscard]] Result<Workspace> Parse(const JsonValue &document) {
  return ParseWorkspace("check", document.View());
}

[[nodiscard]] JsonValue Document() {
  auto document = JsonValue::Parse(kWorkspace);
  REQUIRE(document.has_value());
  return std::move(*document);
}

/// The message of a workspace that must not parse.
[[nodiscard]] std::string Failure(std::string_view key, std::string_view value) {
  JsonValue document = Document();
  if (value.empty()) {
    REQUIRE(document.Erase(key));
  } else {
    auto parsed = JsonValue::Parse(value);
    REQUIRE(parsed.has_value());
    REQUIRE(document.Set(key, std::move(*parsed)).has_value());
  }
  const Result<Workspace> workspace = Parse(document);
  REQUIRE_MESSAGE(!workspace.has_value(), key, " = ", value);
  CHECK(workspace.error().category == ErrorCategory::ParseFailure);
  return workspace.error().message;
}

void MountSource(Assets &assets) {
  REQUIRE(assets.MountPack(EDITOR_SOURCE_ASSETS_DIR).has_value());
}

[[nodiscard]] std::string Ids(const std::vector<Workspace> &workspaces) {
  std::string ids;
  for (const Workspace &workspace : workspaces)
    ids += workspace.id + " ";
  return ids;
}

} // namespace

TEST_CASE("a workspace document maps onto Workspace") {
  const Result<Workspace> workspace = Parse(Document());
  REQUIRE_MESSAGE(workspace.has_value(), workspace.error().message);
  CHECK(workspace->id == "check");
  CHECK(workspace->name == "Check");
  CHECK(workspace->icon == "x");
  CHECK(workspace->sidebar == SidebarMode::Compact);
  CHECK(workspace->sidebar_panels == std::vector<std::string>{"outliner"});
  CHECK(workspace->center == std::vector<std::string>{"viewport", "preview"});
  CHECK(workspace->right == DockRegion{.panels = {"inspector"}, .size_px = 280.0f});
  CHECK(workspace->bottom == DockRegion{.panels = {"graphs"}, .fraction = 0.25f});
  CHECK(workspace->gradient.count == 2u);
  CHECK(workspace->gradient.stops[1].r == 1.0f);
  CHECK(workspace->gradient.stops[1].g == doctest::Approx(128.0 / 255.0));

  JsonValue empty = Document();
  auto region = JsonValue::Parse(R"({ "panels": [] })");
  REQUIRE(region.has_value());
  REQUIRE(empty.Set("bottom", std::move(*region)).has_value());
  CHECK(Parse(empty).has_value());
}

TEST_CASE("a bad workspace names the offending key") {
  CHECK(Failure("schema_version", "2").starts_with("schema_version:"));
  CHECK(Failure("name", "").starts_with("name:"));
  CHECK(Failure("name", "\"\"").starts_with("name:"));
  CHECK(Failure("extra", "1").starts_with("extra:"));
  CHECK(Failure("order", "1.5").starts_with("order:"));
  CHECK(Failure("sidebar", "\"wide\"").starts_with("sidebar:"));
  CHECK(Failure("center", "\"viewport\"").starts_with("center:"));
  CHECK(Failure("center", "[1]").starts_with("center:"));
  CHECK(Failure("center", R"(["inspector"])").find("'inspector'") != std::string::npos);
  CHECK(Failure("right", R"({ "panels": ["a"] })").starts_with("right:"));
  CHECK(Failure("right", R"({ "panels": ["a"], "size_px": 3, "fraction": 0.1 })")
            .starts_with("right:"));
  CHECK(Failure("right", R"({ "panels": [], "size_px": 3 })").starts_with("right:"));
  CHECK(Failure("right", R"({ "panels": ["a"], "size_px": 0 })").starts_with("right.size_px:"));
  CHECK(Failure("bottom", R"({ "panels": ["a"], "fraction": 1 })").starts_with("bottom.fraction:"));
  CHECK(Failure("bottom", R"({ "panels": ["a"], "fraction": 0.5, "tabs": 1 })")
            .starts_with("bottom.tabs:"));
  CHECK(Failure("gradient", R"(["#000000"])").starts_with("gradient:"));
  CHECK(Failure("gradient", R"(["#000000", "red"])").starts_with("gradient:"));
  CHECK(Failure("gradient", R"(["#000000", "#00000G"])").starts_with("gradient:"));
  CHECK_FALSE(ParseWorkspace("check", JsonValue(3).View()).has_value());
}

TEST_CASE("the shipped workspaces are the five of the editor") {
  Assets assets;
  MountSource(assets);
  const auto workspaces = LoadWorkspaces(assets);
  REQUIRE_MESSAGE(workspaces.has_value(), workspaces.error().message);
  REQUIRE(Ids(*workspaces) == "compose lookdev motion world profile ");

  const Workspace &compose = (*workspaces)[0];
  CHECK(compose.name == "Compose");
  CHECK(compose.sidebar == SidebarMode::Expanded);
  CHECK(compose.sidebar_panels == std::vector<std::string>{"outliner", "assets"});
  CHECK(compose.center == std::vector<std::string>{"viewport"});
  CHECK(compose.right == DockRegion{.panels = {"inspector"}, .size_px = 320.0f});
  CHECK(compose.bottom == DockRegion{});

  const Workspace &lookdev = (*workspaces)[1];
  CHECK(lookdev.sidebar == SidebarMode::Rail);
  CHECK(lookdev.right == DockRegion{.panels = {"inspector"}, .size_px = 320.0f});
  CHECK(lookdev.bottom == DockRegion{.panels = {"material_graph"}, .fraction = 0.45f});

  CHECK((*workspaces)[2].bottom == DockRegion{.panels = {"anim_graph"}, .fraction = 0.6f});
  CHECK((*workspaces)[3].name == "World & AI");
  CHECK((*workspaces)[3].bottom == DockRegion{.panels = {"behavior_tree"}, .fraction = 0.4f});
  CHECK((*workspaces)[4].right == DockRegion{.panels = {"profiler"}, .fraction = 0.55f});
  for (const Workspace &workspace : *workspaces) {
    CHECK(workspace.gradient.count == 3u);
    CHECK_FALSE(workspace.icon.empty());
  }
}

TEST_CASE("mods patch and add workspaces") {
  const TempDir mod("workspace_mod");
  mod.Write("pack.json", R"({ "id": "test.mod", "version": "1.0.0", "host_api": "^0.3.0",
                              "load_order": 100, "deps": ["mosaic.editor.base"] })");
  mod.Write("workspaces/compose.json",
            R"({ "name": "Edit", "right": { "size_px": null, "fraction": 0.2 } })");
  std::string added(kWorkspace);
  added.replace(added.find("\"order\": 7"), 10u, "\"order\": 0");
  mod.Write("workspaces/check.json", added);

  Assets assets;
  MountSource(assets);
  REQUIRE(assets.MountPack(mod.Path()).has_value());
  const auto workspaces = LoadWorkspaces(assets);
  REQUIRE_MESSAGE(workspaces.has_value(), workspaces.error().message);
  CHECK(Ids(*workspaces) == "check compose lookdev motion world profile ");
  CHECK((*workspaces)[1].name == "Edit");
  CHECK((*workspaces)[1].right == DockRegion{.panels = {"inspector"}, .fraction = 0.2f});

  mod.Write("workspaces/broken.json", R"({ "schema_version": 1 })");
  const auto broken = LoadWorkspaces(assets);
  REQUIRE_FALSE(broken.has_value());
  CHECK(broken.error().message.find("workspaces/broken.json") != std::string::npos);

  const Assets nothing;
  CHECK_FALSE(LoadWorkspaces(nothing).has_value());
}

TEST_CASE("the spring takes the same path however time is divided") {
  const auto run = [](const std::vector<f32> &steps) {
    Spring spring;
    for (const f32 step : steps)
      spring.Update(100.0f, step);
    return spring;
  };
  const Spring coarse = run({0.1f, 0.1f});
  const Spring fine = run(std::vector<f32>(200u, 0.001f));
  const Spring uneven = run({0.003f, 0.09f, 0.0f, 0.007f, 0.05f, 0.05f});
  CHECK(coarse.value == doctest::Approx(fine.value).epsilon(0.001));
  CHECK(uneven.value == doctest::Approx(fine.value).epsilon(0.001));
  CHECK(coarse.velocity == doctest::Approx(fine.velocity).epsilon(0.01));
  CHECK(fine.value > 50.0f);
}

TEST_CASE("the spring comes to rest on its target and overshoots as its constants say") {
  // With a damping ratio of 26 / (2 sqrt(280)) the first overshoot is 2.06 percent.
  Spring spring{.damping = 26.0f};
  f32 highest = 0.0f;
  for (int frame = 0; frame < 240; ++frame) {
    spring.Update(1.0f, 1.0f / 120.0f);
    highest = std::max(highest, spring.value);
  }
  CHECK(highest > 1.015f);
  CHECK(highest < 1.0215f);
  CHECK(spring.AtRest(1.0f));

  // Heavier damping than critical, and critical damping, never pass the target.
  for (const f32 damping : {20.0f, 40.0f}) {
    Spring firm{.stiffness = 100.0f, .damping = damping};
    for (int frame = 0; frame < 600; ++frame) {
      firm.Update(-5.0f, 1.0f / 60.0f);
      CHECK(firm.value >= -5.0f);
    }
    CHECK(firm.AtRest(-5.0f));
  }
}

TEST_CASE("notices replace by key, age out, and errors stay") {
  Notifications notices;
  notices.Post("build", NoticeLevel::Error, "Build failed", "line 1\nline 2");
  notices.Post("save", NoticeLevel::Success, "Saved");
  notices.Post("disk", NoticeLevel::Warning, "Disk almost full");
  notices.Update(Notifications::kLifetimeSeconds * 0.6f);
  notices.Post("save", NoticeLevel::Info, "Saved again");
  REQUIRE(notices.Active().size() == 3u);
  CHECK(notices.Active()[2].title == "Saved again");
  CHECK(notices.Active()[2].age_seconds == 0.0f);
  CHECK(notices.Active()[0].detail == "line 1\nline 2");

  notices.Update(Notifications::kLifetimeSeconds * 0.6f);
  REQUIRE(notices.Active().size() == 2u);
  CHECK(notices.Active()[0].key == "build");
  CHECK(notices.Active()[1].key == "save");
  notices.Update(Notifications::kLifetimeSeconds * 10.0f);
  REQUIRE(notices.Active().size() == 1u);
  notices.Update(Notifications::kLeaveSeconds);
  REQUIRE(notices.Leaving().empty());
  notices.Dismiss("nothing");
  CHECK(notices.Active().size() == 1u);
  CHECK(notices.Leaving().empty());
  notices.Dismiss("build");
  CHECK(notices.Active().empty());
  REQUIRE(notices.Leaving().size() == 1u);
  CHECK(notices.Leaving()[0].age_seconds == 0.0f);

  // Posted again, it is back at once and only there.
  notices.Post("build", NoticeLevel::Error, "Build failed again");
  CHECK(notices.Leaving().empty());
  CHECK(notices.Active().size() == 1u);
}

TEST_CASE("the user state reads back what was saved") {
  const TempDir directory("state");
  const std::string file = directory.Path("deeper/shell.json");
  const auto missing = LoadUserState(file);
  REQUIRE(missing.has_value());
  CHECK(*missing == UserState{});

  UserState state;
  state.active = "lookdev";
  state.reduce_motion = true;
  state.workspaces["compose"] = {.sidebar = SidebarMode::Compact,
                                 .layout = "[Window][###viewport]\nPos=1,2\n",
                                 .layout_key = "1;viewport,",
                                 .compact_left_px = 340.0f,
                                 .compact_right_px = 410.0f,
                                 .compact_bottom_px = 280.0f,
                                 .sidebar_lower_px = 190.0f};
  state.workspaces["lookdev"] = {.sidebar = SidebarMode::Rail};
  state.status_bar = false;
  state.workspaces["lookdev"].panels = {
      .opened = {"console"},
      .hidden = {"inspector", "unknown"},
      .locked = {"viewport"},
      .auto_hide = {{"assets", Edge::Bottom}, {"outliner", Edge::Right}}};
  REQUIRE(SaveUserState(file, state).has_value());
  const auto read = LoadUserState(file);
  REQUIRE_MESSAGE(read.has_value(), read.error().message);
  CHECK(*read == state);
}

TEST_CASE("a broken or outdated state file is an error") {
  const TempDir directory("broken_state");
  for (const std::string_view text :
       {"not json", "[]", R"({ "schema_version": 2, "workspace": "a", "workspaces": {} })",
        R"({ "schema_version": 1, "workspaces": {} })",
        R"({ "schema_version": 1, "workspace": "a", "workspaces": [] })"}) {
    directory.Write("shell.json", text);
    CHECK_MESSAGE(!LoadUserState(directory.Path("shell.json")).has_value(), text);
  }
}

TEST_CASE("a broken workspace costs only its own layout") {
  const TempDir directory("broken_workspace");
  for (const std::string_view entry :
       {"3", R"({ "sidebar": "wide", "layout": "", "layout_key": "" })",
        R"({ "sidebar": "rail", "layout": 1, "layout_key": "" })",
        R"({ "sidebar": "rail", "layout": "", "layout_key": "", "compact_left_px": -1 })"}) {
    CAPTURE(entry);
    directory.Write("shell.json",
                    R"({ "schema_version": 1, "workspace": "b", "workspaces": { "a": )" +
                        std::string(entry) +
                        R"(, "b": { "sidebar": "rail", "layout": "kept", "layout_key": "k" } } })");
    const auto read = LoadUserState(directory.Path("shell.json"));
    REQUIRE(read.has_value());
    CHECK(read->active == "b");
    REQUIRE(read->workspaces.size() == 1u);
    CHECK(read->workspaces.at("b").layout == "kept");
  }
}

TEST_CASE("panels are hidden, moved into drawers and brought back") {
  const Workspace workspace{.center = {"viewport"}, .right = {.panels = {"inspector"}}};
  PanelLayout layout;
  CHECK(layout.IsShown(workspace, "inspector"));
  CHECK_FALSE(layout.IsShown(workspace, "console"));

  layout.Toggle(workspace, "inspector");
  layout.Toggle(workspace, "console");
  CHECK_FALSE(layout.IsShown(workspace, "inspector"));
  CHECK(layout.IsShown(workspace, "console"));
  layout.Toggle(workspace, "inspector");
  layout.Toggle(workspace, "console");
  CHECK(layout == PanelLayout{});

  layout.Hide(workspace, "inspector");
  layout.AutoHide("inspector", Edge::Right);
  layout.AutoHide("console", Edge::Bottom);
  layout.AutoHide("viewport", Edge::Right); // stays
  CHECK(layout.IsShown(workspace, "inspector"));
  CHECK(layout.auto_hide.size() == 2u);
  // A panel in a drawer goes back to its place first.
  layout.Toggle(workspace, "inspector");
  layout.Toggle(workspace, "console");
  CHECK(layout.auto_hide.empty());
  CHECK(layout.IsShown(workspace, "inspector"));
  CHECK(layout.opened.contains("console"));
  // What was only opened by the user leaves no trace when it is hidden.
  layout.AutoHide("console", Edge::Bottom);
  layout.Hide(workspace, "console");
  CHECK(layout == PanelLayout{});
}

TEST_CASE("panels of the sidebar come and go, and it folds when it would be empty") {
  const Workspace workspace{.sidebar_panels = {"outliner", "assets"}, .center = {"viewport"}};
  PanelLayout layout;
  SidebarMode sidebar = SidebarMode::Expanded;
  const auto shown = [&] {
    std::string ids;
    for (const std::string &id : workspace.sidebar_panels)
      if (sidebar != SidebarMode::Rail && layout.IsInSidebar(workspace, id))
        ids += id + " ";
    return ids;
  };
  CHECK(shown() == "outliner assets ");
  layout.ToggleInSidebar(workspace, "assets", sidebar);
  CHECK(shown() == "outliner ");
  layout.ToggleInSidebar(workspace, "outliner", sidebar);
  CHECK(sidebar == SidebarMode::Rail);
  // Unfolded without a wish it has what it had last.
  sidebar = SidebarMode::Expanded;
  CHECK(shown() == "outliner ");
  sidebar = SidebarMode::Rail;
  layout.ToggleInSidebar(workspace, "assets", sidebar);
  CHECK(shown() == "assets ");
  layout.ToggleInSidebar(workspace, "outliner", sidebar);
  CHECK(shown() == "outliner assets ");

  // Out of a drawer it goes back to the sidebar, and never floats as well.
  layout.AutoHide("assets", Edge::Bottom);
  CHECK(shown() == "outliner ");
  CHECK(layout.IsShown(workspace, "assets"));
  layout.ToggleInSidebar(workspace, "assets", sidebar);
  CHECK(shown() == "outliner assets ");
  CHECK_FALSE(layout.IsShown(workspace, "assets"));
  CHECK(layout == PanelLayout{});

  // A sidebar that hides itself stays that way, even without panels.
  sidebar = SidebarMode::Compact;
  layout.ToggleInSidebar(workspace, "assets", sidebar);
  layout.ToggleInSidebar(workspace, "outliner", sidebar);
  CHECK(sidebar == SidebarMode::Compact);
  CHECK(shown().empty());
}

TEST_CASE("the layout key changes with the scale, the preset and the panels that exist") {
  Assets assets;
  MountSource(assets);
  const auto workspaces = LoadWorkspaces(assets);
  REQUIRE(workspaces.has_value());
  Workspace compose = workspaces->front();
  UiRegistry panels;
  const auto add = [&](std::string_view id) {
    REQUIRE(panels.AddPanel({.id = std::string(id), .draw = [](UiFrame &) {}}).has_value());
  };
  add("viewport");
  const std::string without = LayoutKey(compose, panels, 1.0f);
  add("outliner"); // a sidebar panel is not part of the dock layout
  CHECK(LayoutKey(compose, panels, 1.0f) == without);
  add("inspector");
  const std::string with = LayoutKey(compose, panels, 1.0f);
  CHECK(with != without);
  CHECK(LayoutKey(compose, panels, 1.25f) != with);
  // A layout saved at another scale still fits; one of other panels does not.
  CHECK(SavedLayoutScale(LayoutKey(compose, panels, 1.25f), compose, panels) == 1.25f);
  CHECK_FALSE(SavedLayoutScale(without, compose, panels));
  CHECK_FALSE(SavedLayoutScale("", compose, panels));
  compose.right.size_px = 340.0f;
  CHECK(LayoutKey(compose, panels, 1.0f) != with);
}

TEST_CASE("the hit test gives the borderless window its title bar and resize border") {
  const PixelRect buttons[] = {{10, 0, 44, 34}, {600, 0, 800, 34}};
  HitRegions regions{.width = 800,
                     .height = 600,
                     .title_height = 34,
                     .border = 6,
                     .maximized = false,
                     .client = buttons};
  const auto at = [&](i32 x, i32 y) { return ClassifyPoint(regions, x, y); };
  CHECK(at(0, 0) == HitTest::TopLeft);
  CHECK(at(799, 5) == HitTest::TopRight);
  CHECK(at(0, 599) == HitTest::BottomLeft);
  CHECK(at(799, 599) == HitTest::BottomRight);
  CHECK(at(400, 5) == HitTest::Top);
  CHECK(at(400, 594) == HitTest::Bottom);
  CHECK(at(5, 300) == HitTest::Left);
  CHECK(at(794, 300) == HitTest::Right);
  CHECK(at(6, 6) == HitTest::Caption);
  CHECK(at(300, 20) == HitTest::Caption);
  CHECK(at(300, 33) == HitTest::Caption);
  CHECK(at(300, 34) == HitTest::Client);
  CHECK(at(10, 20) == HitTest::Client);
  CHECK(at(43, 20) == HitTest::Client);
  CHECK(at(44, 20) == HitTest::Caption);
  CHECK(at(700, 20) == HitTest::Client);
  // The border wins over a button.
  CHECK(at(700, 3) == HitTest::Top);
  CHECK(at(793, 599 - 6) == HitTest::Client);

  regions.maximized = true;
  CHECK(at(0, 0) == HitTest::Caption);
  CHECK(at(799, 599) == HitTest::Client);
  CHECK(at(700, 0) == HitTest::Client);
  CHECK(at(5, 300) == HitTest::Client);
}

TEST_CASE("the shell registers its commands, applies the keymaps and keeps the active workspace") {
  const TempDir user("shell_user");
  user.Write("keymap.json", R"({ "layout.reset": "Ctrl+Shift+R", "workspace.motion": null })");

  Assets content;
  MountSource(content);
  auto app = App::Create({.install_crash_handler = false});
  REQUIRE(app.has_value());
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  const std::string user_directory = user.Path();
  const EditorShellDesc desc{.app = *app, .content = content, .user_directory = user_directory};

  // Without the services there is no shell, and nothing is left behind.
  CHECK_FALSE(EditorShell::Create(desc).has_value());
  CHECK(app->Query<Notifications>() == nullptr);

  ProjectManager project("no_engine_pack");
  UiRegistry panels;
  auto theme = ThemeService::Create(content, "twilight");
  REQUIRE(theme.has_value());
  REQUIRE(app->Provide(&project).has_value());
  REQUIRE(app->Provide(&panels).has_value());
  REQUIRE(app->Provide(theme->get()).has_value());
  const ModuleDesc core = EditorCoreModule();
  REQUIRE(core.activate(*app).has_value());
  CommandRegistry &commands = *app->Query<CommandRegistry>();
  const auto shortcut = [&](std::string_view id) {
    const CommandDesc *command = commands.Find(id);
    REQUIRE_MESSAGE(command != nullptr, id);
    return command->shortcut ? FormatKeyChord(*command->shortcut) : std::string();
  };
  const auto frame = [] {
    ImGui::NewFrame();
    ImGui::EndFrame();
  };
  {
    auto shell = EditorShell::Create(desc);
    REQUIRE_MESSAGE(shell.has_value(), shell.error().message);
    CHECK(app->Query<Notifications>() != nullptr);
    CHECK(shortcut("palette.open") == "Ctrl+K");
    CHECK(shortcut("sidebar.compact") == "Ctrl+Alt+C");
    CHECK(shortcut("sidebar.toggle") == "Ctrl+Alt+B");
    CHECK(shortcut("workspace.compose") == "Alt+1");
    CHECK(shortcut("workspace.profile") == "Alt+5");
    CHECK(shortcut("workspace.motion") == "");
    CHECK(shortcut("layout.reset") == "Ctrl+Shift+R");
    CHECK(commands.Find("sidebar.toggle") != nullptr);

    CHECK((*shell)->Workspaces().size() == 5u);
    CHECK((*shell)->Active().id == "compose");
    CHECK_FALSE(commands.Find("sidebar.compact")->checked(*app));
    REQUIRE(commands.Run(*app, "sidebar.compact").has_value());
    CHECK(commands.Find("sidebar.compact")->checked(*app));

    frame();
    REQUIRE(commands.Run(*app, "workspace.lookdev").has_value());
    CHECK((*shell)->Active().id == "lookdev");
    CHECK(commands.Find("workspace.lookdev")->checked(*app));
    CHECK_FALSE(commands.Find("sidebar.compact")->checked(*app));
    // The change is saved at the next frame, not only at the end.
    frame();
    const auto saved = LoadUserState(user.Path("shell.json"));
    REQUIRE(saved.has_value());
    CHECK(saved->active == "lookdev");

    const VoidResult unknown = (*shell)->SetWorkspace("nowhere");
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().category == ErrorCategory::InvalidArgument);
    REQUIRE((*shell)->SetWorkspace("world").has_value());
  }
  CHECK(app->Query<Notifications>() == nullptr);
  CHECK(commands.Find("palette.open") == nullptr);
  CHECK(commands.Find("workspace.compose") == nullptr);
  CHECK(commands.Find("edit.undo") != nullptr);

  {
    auto shell = EditorShell::Create(desc);
    REQUIRE_MESSAGE(shell.has_value(), shell.error().message);
    CHECK((*shell)->Active().id == "world");
    REQUIRE((*shell)->SetWorkspace("compose").has_value());
    CHECK(commands.Find("sidebar.compact")->checked(*app));
  }

  // Zen and a maximized panel are ways to look at a workspace, not changes of it.
  {
    auto shell = EditorShell::Create(desc);
    REQUIRE(shell.has_value());
    REQUIRE(commands.Run(*app, "panels.compact_right").has_value());
    frame();
    for (const char *view : {"view.zen_focus", "panel.maximize"}) {
      CAPTURE(std::string(view));
      REQUIRE(commands.Run(*app, view).has_value());
      CHECK(commands.Find(view)->checked(*app));
      CHECK_FALSE(commands.Find("panel.console")->checked(*app));
      REQUIRE(commands.Run(*app, view).has_value());
      CHECK_FALSE(commands.Find(view)->checked(*app));
      REQUIRE(commands.Run(*app, view).has_value());
      // Whoever changes the layout wants to see it.
      REQUIRE(commands.Run(*app, "panel.console").has_value());
      CHECK_FALSE(commands.Find(view)->checked(*app));
      CHECK(commands.Find("panel.console")->checked(*app));
      REQUIRE(commands.Run(*app, "panel.console").has_value());
    }
    REQUIRE(commands.Run(*app, "view.zen_focus").has_value());
  }
  {
    const auto left = LoadUserState(user.Path("shell.json"));
    REQUIRE(left.has_value());
    const WorkspaceState &compose = left->workspaces.at("compose");
    CHECK(compose.panels.hidden.empty());
    CHECK(compose.panels.auto_hide.at("inspector") == Edge::Right);
    CHECK(compose.sidebar == SidebarMode::Compact); // as it was before Zen
    CHECK(left->workspaces.at("world").panels.hidden.contains("behavior_tree"));
  }

  // The user's own workspaces come after the others and can be deleted; a bad one is left out.
  user.Write("workspaces/my-harbor.json",
             R"({"schema_version": 1, "order": 1, "name": "Harbor", "icon": "H",
                 "sidebar": "rail", "sidebar_panels": [], "center": ["viewport"],
                 "right": {"panels": []}, "bottom": {"panels": []},
                 "gradient": ["#101010", "#202020"]})");
  user.Write("workspaces/my-broken.json", "{");
  {
    auto shell = EditorShell::Create(desc);
    REQUIRE(shell.has_value());
    REQUIRE((*shell)->Workspaces().size() == 6u);
    CHECK((*shell)->Workspaces().back().own);
    CHECK_FALSE(commands.IsEnabled(*app, "layout.delete"));
    CHECK(shortcut("workspace.my-harbor") == "Alt+6");
    REQUIRE(commands.Run(*app, "workspace.my-harbor").has_value());
    frame();
    REQUIRE(commands.Run(*app, "layout.delete").has_value());
    frame();
    CHECK((*shell)->Workspaces().size() == 5u);
    CHECK((*shell)->Active().id == "compose");
    CHECK(commands.Find("workspace.my-harbor") == nullptr);
  }
  CHECK_FALSE(std::filesystem::exists(user.Path("workspaces/my-harbor.json")));

  // Broken files of the user leave the defaults.
  user.Write("shell.json", "{");
  user.Write("keymap.json", "{");
  {
    auto shell = EditorShell::Create(desc);
    REQUIRE_MESSAGE(shell.has_value(), shell.error().message);
    CHECK((*shell)->Active().id == "compose");
    CHECK_FALSE(commands.Find("sidebar.compact")->checked(*app));
    CHECK(shortcut("palette.open") == "Ctrl+K");
  }

  ImGui::DestroyContext();
  REQUIRE(core.deactivate(*app).has_value());
}

TEST_CASE("the shortcut editor gives the next keys to the command that waits") {
  UiRegistry panels;
  int updates = 0;
  auto app = App::Create({.install_crash_handler = false});
  REQUIRE(app.has_value());
  REQUIRE(
      panels
          .AddOverlay({.id = "quiet",
                       .draw = [](UiFrame &) {},
                       .update = [&](App &, f32 seconds) { updates += seconds > 0.0f ? 1 : 0; }})
          .has_value());
  REQUIRE(panels.AddOverlay({.id = "none", .draw = [](UiFrame &) {}}).has_value());
  panels.Update(*app, 0.1f); // also without an update
  CHECK(updates == 1);

  // Without a command that waits, keys go nowhere.
  CommandRegistry commands;
  REQUIRE(commands.Add({.id = "a", .run = [](App &) -> VoidResult { return {}; }}).has_value());
  ShortcutEditor editor;
  editor.Open();
  editor.Press(commands, {.key = input::Keys::A, .ctrl = true});
  CHECK_FALSE(commands.Find("a")->shortcut);
}
