#include "modules/editor_shell/editor_shell.hpp"

#include <algorithm>
#include <bitset>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <mosaic/app/app.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/platform.hpp>

#include "host/editor_services.hpp"
#include "host/ui_frame.hpp"
#include "host/ui_registry.hpp"
#include "modules/editor_core/file_id.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/log_store.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_shell/command_palette.hpp"
#include "modules/editor_shell/dock_layout.hpp"
#include "modules/editor_shell/drawer.hpp"
#include "modules/editor_shell/panel_layout.hpp"
#include "modules/editor_shell/hit_test.hpp"
#include "modules/editor_shell/notice_view.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/shortcut_editor.hpp"
#include "modules/editor_shell/sidebar.hpp"
#include "modules/editor_shell/spring.hpp"
#include "modules/editor_shell/status_bar.hpp"
#include "modules/editor_shell/title_bar.hpp"
#include "modules/editor_shell/dialogs.hpp"
#include "modules/editor_shell/user_state.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogShell, "Shell", ::mosaic::logging::Priority::Info);

constexpr const char *kStateFile = "/shell.json";
constexpr const char *kKeymapFile = "/keymap.json";
constexpr const char *kTitleWindow = "##shell_title";
constexpr const char *kDrawerWindow = "##shell_drawer";
constexpr const char *kRightDrawerWindow = "##shell_drawer_right";
constexpr const char *kBottomDrawerWindow = "##shell_drawer_bottom";
constexpr const char *kNoticesWindow = "##shell_notices";
// Lengths at a UI scale of 1.
constexpr f32 kMinLeftPx = 180.0f;
constexpr f32 kMinRightPx = 220.0f;
constexpr f32 kMinBottomPx = 160.0f;
/// The opacity that new content starts with.
constexpr f32 kFadeFrom = 0.3f;
constexpr size_t kWorkspaceShortcuts = 9u;

[[nodiscard]] std::string DirectoryName(std::string_view root) {
  auto path = PathFromUtf8<std::filesystem::path>(root).lexically_normal();
  if (!path.has_filename()) // a trailing separator
    path = path.parent_path();
  const std::u8string name = path.filename().u8string();
  return {name.begin(), name.end()};
}

/// The next save replaces the file, which may only need a small repair, so a copy stays.
void KeepBroken(const std::string &file) {
  std::error_code ec;
  const auto path = PathFromUtf8<std::filesystem::path>(file);
  auto kept = path;
  kept += ".bak";
  std::filesystem::copy_file(path, kept, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec)
    MOSAIC_LOG_WARN(LogShell, "{} is not backed up: {}", file, ec.message());
}

/// How a workspace is before the user changes it.
[[nodiscard]] WorkspaceState Initial(const Workspace &workspace) {
  WorkspaceState initial{.sidebar = workspace.sidebar};
  initial.panels.hidden.insert(workspace.hidden.begin(), workspace.hidden.end());
  return initial;
}

} // namespace

struct EditorShell::Impl {
  App &app;
  const Assets &content;
  window::WindowHandle window{};
  std::string user_directory{};
  CommandRegistry &commands;
  UiRegistry &panels;
  ThemeService &theme;
  SceneDocument &scene;
  EntityDirectory &directory;
  SelectionService &selection;
  ProjectManager &project;
  Notifications &notices;
  std::vector<Workspace> workspaces{};

  UserState state{}; // has an entry for every workspace
  size_t active = 0u;
  std::optional<size_t> loaded{}; // whose layout ImGui holds
  bool reload = false;            // the active layout is to be loaded again
  bool check_layout = false;      // a saved layout was loaded and not yet looked at
  bool layout_drawn = false;

  f32 scale = 1.0f;
  Spring sidebar_width{}; // at a UI scale of 1
  bool sidebar_placed = false;
  Drawer left_drawer{};  // the auto-hidden sidebar
  Drawer right_drawer{}; // the auto-hidden panels
  Drawer bottom_drawer{};
  EdgeDrag sidebar_drag{};
  EdgeDrag sidebar_divider{};
  f32 wheel = 0.0f;
  CommandPalette palette{};
  ShortcutEditor shortcuts{};
  std::optional<std::pair<size_t, bool>> gradient_of{}; // workspace and dark theme, as last applied

  std::vector<std::string> own_commands{};
  std::unordered_set<std::string> panel_commands{}; // panels that have theirs
  // Two ways to look at a workspace, which leave its own arrangement as it is.
  bool zen = false;        // nothing but the center
  std::string maximized{}; // nothing but this panel
  PanelLayout shown{};     // what to draw in this frame
  f32 fade = 1.0f;         // of the content, after it has changed as a whole
  bool naming = false;     // a workspace is being saved
  std::array<char, 64> name{};
  std::string to_delete{}; // workspace, once nothing refers to it
  std::vector<KeyChord> pressed{};
  std::bitset<platform::KEY_COUNT> held{};

  // The hit test runs while events are polled and reads what the last frame drew.
  std::vector<PixelRect> client{};
  i32 title_height = 0;
  i32 status_height = 0;
  i32 border = 0;
  ImVec2 hit_point{};
  bool hit_client = true;
  bool hit_new = false;

  ImGuiContext *context = nullptr;
  ImGuiID hook = 0;

  ~Impl();

  [[nodiscard]] WorkspaceState &StateOf(size_t index) {
    return state.workspaces.find(workspaces[index].id)->second;
  }
  [[nodiscard]] PanelLayout &Panels() { return StateOf(active).panels; }
  /// The arrangement of the active workspace as Zen and a maximized panel let it show.
  [[nodiscard]] PanelLayout Shown() {
    if (!zen && maximized.empty())
      return Panels();
    const Workspace &workspace = workspaces[active];
    PanelLayout layout;
    std::ranges::copy_if(
        workspace.sidebar_panels, std::inserter(layout.hidden, layout.hidden.end()),
        [&](const std::string &id) { return !Panels().IsInSidebar(workspace, id); });
    layout.hidden.insert(workspace.right.panels.begin(), workspace.right.panels.end());
    layout.hidden.insert(workspace.bottom.panels.begin(), workspace.bottom.panels.end());
    if (!maximized.empty())
      layout.hidden.insert(workspace.center.begin(), workspace.center.end());
    return layout;
  }
  [[nodiscard]] SidebarMode Sidebar() {
    return zen ? SidebarMode::Compact : StateOf(active).sidebar;
  }
  [[nodiscard]] bool IsPanelVisible(std::string_view id) {
    const PanelLayout layout = Shown();
    return id == maximized || layout.IsShown(workspaces[active], id) ||
           (layout.IsInSidebar(workspaces[active], id) && Sidebar() != SidebarMode::Rail && !zen);
  }
  /// Goes back to the workspace's own arrangement. Every change of it starts with this.
  void ShowAll() {
    if (zen || !maximized.empty())
      fade = kFadeFrom;
    zen = false;
    maximized.clear();
  }
  void TogglePanel(std::string_view id) {
    const bool limited = zen || !maximized.empty();
    ShowAll();
    // Whoever asks for a panel that Zen conceals wants to see it.
    if (limited && IsPanelVisible(id))
      return;
    if (BelongsInSidebar(workspaces[active], id))
      Panels().ToggleInSidebar(workspaces[active], id, StateOf(active).sidebar);
    else
      Panels().Toggle(workspaces[active], id);
  }
  [[nodiscard]] Edge DefaultEdge(std::string_view id) const {
    const std::vector<std::string> &bottom = workspaces[active].bottom.panels;
    const bool wide = std::ranges::find(bottom, id) != bottom.end() || id == "console" ||
                      id == "material_graph" || id == "anim_graph" || id == "behavior_tree";
    return wide ? Edge::Bottom : Edge::Right;
  }
  /// Moves the panels of an edge into its drawer, or back when all of them are there.
  void ToggleAutoHide(const std::vector<std::string> &ids, Edge edge) {
    ShowAll();
    const bool all = AreAutoHidden(ids);
    for (const std::string &id : ids) {
      if (all)
        Panels().Dock(workspaces[active], id);
      else
        Panels().AutoHide(id, edge);
    }
  }
  [[nodiscard]] bool AreAutoHidden(const std::vector<std::string> &ids) {
    return !ids.empty() && std::ranges::all_of(ids, [this](const std::string &id) {
      return Panels().auto_hide.contains(id);
    });
  }

  [[nodiscard]] VoidResult Init();
  [[nodiscard]] VoidResult AddCommand(CommandDesc desc);
  [[nodiscard]] VoidResult AddCommands();
  void ApplyKeymaps();
  void SaveKeymap();
  void LoadState();
  void SaveState();
  void CaptureLayout();
  void BeforeFrame();
  [[nodiscard]] window::HitTest HitTest(i32 x, i32 y);
  void OnKey(input::Keys key, bool down);

  void Draw(UiFrame &ui, f32 ui_scale);
  void RunShortcuts(const ShellContext &shell);
  void SyncGradient();
  void DrawTitle(const ShellContext &shell);
  /// Returns the left edge of the dock space in pixels.
  [[nodiscard]] f32 DrawSidebar(const ShellContext &shell, UiFrame &ui);
  [[nodiscard]] SidebarModel SidebarContent();
  void ScrollWorkspaces(const ShellContext &shell);
  void SyncPanelCommands();
  void DrawDock(const ShellContext &shell, UiFrame &ui, f32 left);
  void DrawMaximized(const ShellContext &shell, UiFrame &ui, ImVec2 pos, ImVec2 size);
  void DrawDrawers(const ShellContext &shell, UiFrame &ui, f32 left);
  void DrawDrawerTabs(UiFrame &ui, Edge edge, const std::vector<const PanelDesc *> &list,
                      std::string &front);
  [[nodiscard]] VoidResult AddWorkspaceCommand(const Workspace &workspace, size_t index);
  void LoadOwnWorkspaces();
  [[nodiscard]] VoidResult SaveWorkspaceAs(std::string_view title);
  [[nodiscard]] VoidResult DeleteWorkspace(const std::string &id);
  [[nodiscard]] std::string WorkspaceFile(std::string_view id) const {
    return std::format("{}/workspaces/{}.json", user_directory, id);
  }
  [[nodiscard]] std::optional<ImVec2> Pointer() const;
  void RaiseOverlays() const;
  void CollectClientRects();
};

EditorShell::Impl::~Impl() {
  if (window.IsValid())
    (void)window::SetHitTestCallback(window, {});
  events::UnregisterAll(this);
  if (context != nullptr)
    ImGui::RemoveContextHook(context, hook);
  for (const std::string &id : own_commands)
    commands.Remove(id);
  if (gradient_of)
    theme.SetGradientOverride(std::nullopt);
  app.Unprovide<StatusItems>();
  app.RemoveResource<Notifications>();
}

VoidResult EditorShell::Impl::AddCommand(CommandDesc desc) {
  std::string id = desc.id;
  MOSAIC_TRY(commands.Add(std::move(desc)));
  own_commands.push_back(std::move(id));
  return {};
}

VoidResult EditorShell::Impl::AddWorkspaceCommand(const Workspace &workspace, size_t index) {
  std::optional<KeyChord> shortcut;
  if (index < kWorkspaceShortcuts) {
    const auto key = static_cast<input::Keys>(static_cast<u32>(input::Keys::Num1) + index);
    const KeyChord chord{.key = key, .alt = true};
    if (commands.FindByShortcut(chord) == nullptr)
      shortcut = chord;
  }
  const std::string id = workspace.id;
  return AddCommand({.id = "workspace." + id,
                     .title = workspace.name,
                     .category = "Workspace",
                     .icon = workspace.icon,
                     .shortcut = shortcut,
                     .checked = [this, id](App &) { return workspaces[active].id == id; },
                     .run = [this, id](App &) -> VoidResult {
                       const auto it = std::ranges::find(workspaces, id, &Workspace::id);
                       const auto index = static_cast<size_t>(it - workspaces.begin());
                       ShowAll();
                       if (index != active)
                         fade = kFadeFrom;
                       active = index;
                       return {};
                     }});
}

VoidResult EditorShell::Impl::AddCommands() {
  for (size_t i = 0u; i < workspaces.size(); ++i)
    MOSAIC_TRY(AddWorkspaceCommand(workspaces[i], i));
  if (!user_directory.empty()) {
    MOSAIC_TRY(AddCommand({.id = "layout.save_as",
                           .title = "Save Layout as Workspace...",
                           .category = "Workspace",
                           .icon = ICON_LC_PLUS,
                           .run = [this](App &) -> VoidResult {
                             naming = true;
                             name = {};
                             return {};
                           }}));
    MOSAIC_TRY(AddCommand({.id = "layout.delete",
                           .title = "Delete This Workspace",
                           .category = "Workspace",
                           .enabled = [this](App &) { return workspaces[active].own; },
                           .needs = "This workspace comes with the editor.",
                           .run = [this](App &) -> VoidResult {
                             to_delete = workspaces[active].id;
                             return {};
                           }}));
  }
  MOSAIC_TRY(AddCommand({.id = "keys.edit",
                         .title = "Keyboard Shortcuts...",
                         .category = "View",
                         .icon = ICON_LC_KEYBOARD,
                         .run = [this](App &) -> VoidResult {
                           shortcuts.Open();
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "sidebar.toggle",
                         .title = "Toggle Sidebar",
                         .category = "View",
                         .icon = ICON_LC_PANEL_LEFT,
                         .run = [this](App &) -> VoidResult {
                           ShowAll();
                           SidebarMode &mode = StateOf(active).sidebar;
                           mode = mode == SidebarMode::Expanded ? SidebarMode::Rail
                                                                : SidebarMode::Expanded;
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand(
      {.id = "sidebar.compact",
       .title = "Auto-hide Sidebar",
       .category = "View",
       .checked = [this](App &) { return StateOf(active).sidebar == SidebarMode::Compact; },
       .run = [this](App &) -> VoidResult {
         ShowAll();
         SidebarMode &mode = StateOf(active).sidebar;
         mode = mode == SidebarMode::Compact ? SidebarMode::Expanded : SidebarMode::Compact;
         return {};
       }}));
  MOSAIC_TRY(AddCommand({.id = "palette.open",
                         .title = "Command Palette",
                         .category = "View",
                         .icon = ICON_LC_SEARCH,
                         .run = [this](App &) -> VoidResult {
                           palette.Open();
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "panel.console",
                         .title = "Toggle Console",
                         .category = "View",
                         .icon = ICON_LC_TERMINAL,
                         .shortcut = KeyChord{.key = input::Keys::Grave, .ctrl = true},
                         .checked = [this](App &) { return IsPanelVisible("console"); },
                         .run = [this](App &) -> VoidResult {
                           TogglePanel("console");
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "view.zen_focus",
                         .title = "Zen Mode",
                         .category = "View",
                         .icon = ICON_LC_FOCUS,
                         .shortcut = KeyChord{.key = input::Keys::Z, .alt = true},
                         .checked = [this](App &) { return zen; },
                         .run = [this](App &) -> VoidResult {
                           const bool begin = !zen;
                           ShowAll();
                           zen = begin;
                           fade = kFadeFrom;
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "panel.maximize",
                         .title = "Maximize Panel",
                         .category = "View",
                         .icon = ICON_LC_MAXIMIZE_2,
                         .shortcut = KeyChord{.key = input::Keys::M, .ctrl = true, .shift = true},
                         .checked = [this](App &) { return !maximized.empty(); },
                         .run = [this](App &) -> VoidResult {
                           const bool begin = maximized.empty();
                           ShowAll();
                           if (begin) {
                             const PanelDesc *const panel = FocusedPanel(panels);
                             maximized = panel != nullptr ? panel->id : "viewport";
                             fade = kFadeFrom;
                           }
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand(
      {.id = "panels.compact_right",
       .title = "Auto-hide Right Panels",
       .category = "View",
       .icon = ICON_LC_PANEL_RIGHT,
       .enabled = [this](App &) { return !workspaces[active].right.panels.empty(); },
       .needs = "This workspace has no panels there.",
       .checked = [this](App &) { return AreAutoHidden(workspaces[active].right.panels); },
       .run = [this](App &) -> VoidResult {
         ToggleAutoHide(workspaces[active].right.panels, Edge::Right);
         return {};
       }}));
  MOSAIC_TRY(AddCommand(
      {.id = "panels.compact_bottom",
       .title = "Auto-hide Bottom Panels",
       .category = "View",
       .icon = ICON_LC_PANEL_BOTTOM,
       .enabled = [this](App &) { return !workspaces[active].bottom.panels.empty(); },
       .needs = "This workspace has no panels there.",
       .checked = [this](App &) { return AreAutoHidden(workspaces[active].bottom.panels); },
       .run = [this](App &) -> VoidResult {
         ToggleAutoHide(workspaces[active].bottom.panels, Edge::Bottom);
         return {};
       }}));
  MOSAIC_TRY(AddCommand({.id = "panels.compact_all",
                         .title = "Auto-hide All Panels",
                         .category = "View",
                         .icon = ICON_LC_PANEL_RIGHT,
                         .run = [this](App &) -> VoidResult {
                           ShowAll();
                           const Workspace &workspace = workspaces[active];
                           for (const std::string &id : workspace.right.panels)
                             Panels().AutoHide(id, Edge::Right);
                           for (const std::string &id : workspace.bottom.panels)
                             Panels().AutoHide(id, Edge::Bottom);
                           for (const std::string &id : Panels().opened)
                             Panels().AutoHide(id, DefaultEdge(id));
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "view.status_bar",
                         .title = "Status Bar",
                         .category = "View",
                         .checked = [this](App &) { return state.status_bar; },
                         .run = [this](App &) -> VoidResult {
                           state.status_bar = !state.status_bar;
                           return {};
                         }}));
  for (const StatusItem &item : kStatusItems) {
    MOSAIC_TRY(AddCommand(
        {.id = item.command,
         .title = std::string("Status Bar: ") + item.title,
         .category = "View",
         .checked = [this, shown = item.shown](App &) { return state.status_items.*shown; },
         .run = [this, shown = item.shown](App &) -> VoidResult {
           state.status_items.*shown = !(state.status_items.*shown);
           return {};
         }}));
  }
  MOSAIC_TRY(AddCommand({.id = "view.reduce_motion",
                         .title = "Reduce Motion",
                         .category = "View",
                         .checked = [this](App &) { return state.reduce_motion; },
                         .run = [this](App &) -> VoidResult {
                           state.reduce_motion = !state.reduce_motion;
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "panels.restore_all",
                         .title = "Show All Panels",
                         .category = "View",
                         .run = [this](App &) -> VoidResult {
                           ShowAll();
                           Panels().hidden.clear();
                           Panels().auto_hide.clear();
                           if (StateOf(active).sidebar == SidebarMode::Rail &&
                               !workspaces[active].sidebar_panels.empty())
                             StateOf(active).sidebar = SidebarMode::Expanded;
                           return {};
                         }}));
  return AddCommand({.id = "layout.reset",
                     .title = "Reset Layout",
                     .category = "View",
                     .run = [this](App &) -> VoidResult {
                       WorkspaceState &entry = StateOf(active);
                       entry.sidebar = workspaces[active].sidebar;
                       entry.layout.clear();
                       ShowAll();
                       entry.compact_left_px = entry.compact_right_px = entry.compact_bottom_px =
                           entry.sidebar_lower_px = 0.0f;
                       entry.panels = Initial(workspaces[active]).panels;
                       reload = true;
                       return {};
                     }});
}

void EditorShell::Impl::ApplyKeymaps() {
  const auto defaults = content.ResolvePatchedJson("keymaps/default.json");
  const VoidResult applied =
      defaults ? commands.ApplyKeymap(defaults->value.Dump(), KeymapLayer::Shipped)
               : std::unexpected(defaults.error());
  if (!applied)
    MOSAIC_LOG_WARN(LogShell, "keymaps/default.json is ignored: {}", applied.error().message);

  if (user_directory.empty())
    return;
  const std::string file = user_directory + kKeymapFile;
  if (!platform::fs::Exists(file))
    return;
  std::string text;
  VoidResult read = platform::fs::ReadTextFile(file, &text);
  if (read)
    read = commands.ApplyKeymap(text);
  if (!read) {
    MOSAIC_LOG_WARN(LogShell, "{} is ignored: {}", file, read.error().message);
    notices.Post("keymap", NoticeLevel::Warning, "Your keyboard shortcuts are not used",
                 read.error().message);
    KeepBroken(file);
  }
}

void EditorShell::Impl::SaveKeymap() {
  if (user_directory.empty())
    return;
  const std::string text = commands.UserKeymap();
  const VoidResult written =
      platform::fs::WriteFileAtomic(user_directory + kKeymapFile, std::as_bytes(std::span(text)));
  if (!written)
    notices.Post("keymap", NoticeLevel::Error, "The keyboard shortcuts are not saved",
                 written.error().message);
}

void EditorShell::Impl::LoadState() {
  if (!user_directory.empty()) {
    const std::string file = user_directory + kStateFile;
    if (auto read = LoadUserState(file))
      state = *std::move(read);
    else {
      MOSAIC_LOG_WARN(LogShell, "{} is ignored: {}", file, read.error().message);
      KeepBroken(file);
    }
  }
  for (size_t i = 0u; i < workspaces.size(); ++i) {
    state.workspaces.try_emplace(workspaces[i].id, Initial(workspaces[i]));
    if (workspaces[i].id == state.active)
      active = i;
  }
}

void EditorShell::Impl::LoadOwnWorkspaces() {
  if (user_directory.empty())
    return;
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  const auto directory = PathFromUtf8<std::filesystem::path>(user_directory + "/workspaces");
  for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (it->path().extension() == ".json")
      files.push_back(it->path());
  }
  std::ranges::sort(files);
  for (const std::filesystem::path &file : files) {
    const auto stem = file.stem().u8string();
    const std::string id(stem.begin(), stem.end());
    std::string text;
    const auto read = [&]() -> Result<Workspace> {
      MOSAIC_TRY(platform::fs::ReadTextFile(file, &text));
      MOSAIC_TRY_ASSIGN(const JsonValue document, JsonValue::Parse(text));
      return ParseWorkspace(id, document.View());
    }();
    if (!read) {
      MOSAIC_LOG_WARN(LogShell, "The workspace '{}' is left out: {}", id, read.error().message);
    } else if (std::ranges::find(workspaces, id, &Workspace::id) == workspaces.end()) {
      workspaces.push_back(*read);
      workspaces.back().own = true;
    }
  }
}

// A copy of the active workspace under another name, with everything the user has arranged in it.
VoidResult EditorShell::Impl::SaveWorkspaceAs(std::string_view title) {
  const Workspace &from = workspaces[active];
  const std::string wanted = "my-" + FileIdOf(title, "workspace");
  std::string id = wanted;
  for (u32 number = 2u; std::ranges::find(workspaces, id, &Workspace::id) != workspaces.end() ||
                        platform::fs::Exists(WorkspaceFile(id));
       ++number)
    id = std::format("{}-{}", wanted, number);

  JsonValue document;
  if (from.own) {
    std::string text;
    MOSAIC_TRY(platform::fs::ReadTextFile(WorkspaceFile(from.id), &text));
    MOSAIC_TRY_ASSIGN(document, JsonValue::Parse(text));
  } else {
    MOSAIC_TRY_ASSIGN(auto preset,
                      content.ResolvePatchedJson(std::format("workspaces/{}.json", from.id)));
    document = std::move(preset.value);
  }
  MOSAIC_TRY(document.Set("name", JsonValue(title)));
  MOSAIC_TRY(document.Set("icon", JsonValue(std::string_view(ICON_LC_LAYOUT_PANEL_LEFT))));
  MOSAIC_TRY_ASSIGN(Workspace made, ParseWorkspace(id, document.View()));
  made.own = true;
  MOSAIC_TRY(platform::fs::CreateDirectories(user_directory + "/workspaces"));
  const std::string text = document.Dump(2) + "\n";
  MOSAIC_TRY(platform::fs::WriteFileAtomic(WorkspaceFile(id), std::as_bytes(std::span(text))));

  CaptureLayout();
  state.workspaces.insert_or_assign(id, StateOf(active));
  workspaces.push_back(std::move(made));
  MOSAIC_TRY(AddWorkspaceCommand(workspaces.back(), workspaces.size() - 1u));
  active = workspaces.size() - 1u;
  return {};
}

VoidResult EditorShell::Impl::DeleteWorkspace(const std::string &id) {
  const auto it = std::ranges::find(workspaces, id, &Workspace::id);
  if (it == workspaces.end() || !it->own)
    return {};
  std::error_code ec;
  std::filesystem::remove(PathFromUtf8<std::filesystem::path>(WorkspaceFile(id)), ec);
  if (ec)
    return std::unexpected(Error{ErrorCategory::IoFailure, ec.message()});
  commands.Remove("workspace." + id);
  std::erase(own_commands, "workspace." + id);
  state.workspaces.erase(id);
  workspaces.erase(it);
  active = 0u;
  loaded.reset(); // its layout goes with it
  return {};
}

void EditorShell::Impl::SaveState() {
  if (user_directory.empty())
    return;
  state.active = workspaces[active].id;
  const std::string file = user_directory + kStateFile;
  if (const VoidResult written = SaveUserState(file, state); !written)
    MOSAIC_LOG_WARN(LogShell, "{} is not saved: {}", file, written.error().message);
}

void EditorShell::Impl::CaptureLayout() {
  // A layout that was never drawn holds nothing worth keeping.
  if (!loaded || !layout_drawn)
    return;
  size_t size = 0u;
  const char *ini = ImGui::SaveIniSettingsToMemory(&size);
  WorkspaceState &entry = StateOf(*loaded);
  entry.layout.assign(ini, size);
  entry.layout_key = LayoutKey(workspaces[*loaded], panels, scale);
}

// Runs at the start of ImGui::NewFrame, the one point where docked windows can be swapped safely.
void EditorShell::Impl::BeforeFrame() {
  ImGui::GetStyle().WindowMenuButtonPosition = ImGuiDir_None;

  // No mouse events arrive for the caption and the resize border, so ImGui would keep hovering
  // where the mouse left.
  if (std::exchange(hit_new, false) && !hit_client && !ImGui::IsAnyMouseDown())
    ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);

  if (!to_delete.empty()) {
    if (const VoidResult deleted = DeleteWorkspace(std::exchange(to_delete, {})); !deleted)
      notices.Post("workspace", NoticeLevel::Error, "The workspace is not deleted",
                   deleted.error().message);
  }
  if (!reload && loaded == active)
    return;
  if (loaded && *loaded != active) {
    CaptureLayout();
    SaveState();
  }
  ImGui::ClearIniSettings();
  ForgetPanelWindows(panels);
  const std::string &layout = StateOf(active).layout;
  check_layout = !layout.empty();
  if (check_layout)
    ImGui::LoadIniSettingsFromMemory(layout.data(), layout.size());
  loaded = active;
  layout_drawn = false;
  reload = false;
}

window::HitTest EditorShell::Impl::HitTest(i32 x, i32 y) {
  const HitRegions regions{.width = static_cast<i32>(window::GetWidth(window)),
                           .height = static_cast<i32>(window::GetHeight(window)),
                           .title_height = title_height,
                           .border = border,
                           .maximized = window::IsMaximized(window),
                           .client = client};
  const window::HitTest hit = ClassifyPoint(regions, x, y);
  hit_point = ImVec2(static_cast<f32>(x), static_cast<f32>(y));
  hit_client = hit == window::HitTest::Client;
  hit_new = true;
  return hit;
}

void EditorShell::Impl::OnKey(input::Keys key, bool down) {
  const auto index = static_cast<size_t>(key);
  if (index >= held.size())
    return;
  // The system repeats the press of a held key; a shortcut runs once.
  if (down && !held.test(index)) {
    pressed.push_back({.key = key,
                       .ctrl = input::IsKeyHeldRaw(input::Keys::Control),
                       .shift = input::IsKeyHeldRaw(input::Keys::Shift),
                       .alt = input::IsKeyHeldRaw(input::Keys::Alt)});
  }
  held.set(index, down);
}

VoidResult EditorShell::Impl::Init() {
  MOSAIC_TRY_ASSIGN(workspaces, LoadWorkspaces(content));
  LoadOwnWorkspaces();
  LoadState();
  MOSAIC_TRY(app.Provide(&state.status_items));
  MOSAIC_TRY(AddCommands());
  ApplyKeymaps();
  SyncGradient();

  context = ImGui::GetCurrentContext();
  ImGuiContextHook before_frame{};
  before_frame.Type = ImGuiContextHookType_NewFramePre;
  before_frame.UserData = this;
  before_frame.Callback = [](ImGuiContext *, ImGuiContextHook *entry) {
    static_cast<Impl *>(entry->UserData)->BeforeFrame();
  };
  hook = ImGui::AddContextHook(context, &before_frame);

  events::Register<events::KeyPressed>(this, [this](const events::KeyPressed &event) {
    OnKey(event.key, true);
    return false;
  });
  events::Register<events::KeyReleased>(this, [this](const events::KeyReleased &event) {
    OnKey(event.key, false);
    return false;
  });
  // A release that happens in another window never arrives.
  events::Register<events::WindowFocusLost>(this, [this](const events::WindowFocusLost &event) {
    if (event.window_id == window.index)
      held.reset();
    return false;
  });

  if (window.IsValid() &&
      !window::SetHitTestCallback(window, [this](i32 x, i32 y) { return HitTest(x, y); }))
    MOSAIC_LOG_WARN(LogShell,
                    "The system has no hit testing; the window cannot be dragged or resized");
  return {};
}

void EditorShell::Impl::RunShortcuts(const ShellContext &shell) {
  const bool typing = ImGui::GetIO().WantTextInput;
  // While the user is asked about unsaved changes, nothing may change them.
  const bool asking = app.Query<UnsavedChanges>()->IsAsking();
  const bool palette_open = palette.IsOpen();
  for (const KeyChord &chord : std::exchange(pressed, {})) {
    if (asking)
      break;
    if (shortcuts.IsOpen()) {
      shortcuts.Press(commands, chord);
      continue;
    }
    const CommandDesc *command = commands.FindByShortcut(chord);
    if (!command)
      continue;
    if (palette_open && command->id != "palette.open")
      continue;
    if (!palette_open && typing && IsTextEditingChord(chord))
      continue;
    RunCommand(shell, std::string(command->id));
  }
}

void EditorShell::Impl::SyncGradient() {
  // The workspace gradients are dark, so a light theme keeps its own.
  const ThemeTokens &target = theme.Target();
  const bool replace =
      target.polarity == ThemePolarity::Dark && target.backdrop.workspace_gradients;
  const std::pair wanted(active, replace);
  if (gradient_of == wanted)
    return;
  theme.SetGradientOverride(replace ? std::optional(workspaces[active].gradient) : std::nullopt);
  gradient_of = wanted;
}

void EditorShell::Impl::DrawTitle(const ShellContext &shell) {
  const std::string project_name = project.IsOpen() ? DirectoryName(project.Root()) : std::string();
  const std::string scene_name = scene.Title();
  const bool maximized = window::IsMaximized(window);
  const TitleBarActions actions =
      DrawTitleBar(shell,
                   {.project = project_name,
                    .scene = scene_name,
                    .dirty = scene.IsDirty(),
                    .maximized = maximized,
                    .sidebar_expanded = Sidebar() == SidebarMode::Expanded,
                    .play = scene.Play(),
                    .workspaces = workspaces,
                    .active_workspace = workspaces[active].id,
                    .is_panel_visible = [this](std::string_view id) { return IsPanelVisible(id); }},
                   client);
  if (!actions.run_command.empty())
    RunCommand(shell, actions.run_command);
  if (!actions.toggle_panel.empty())
    TogglePanel(actions.toggle_panel);
  if (actions.toggle_sidebar)
    RunCommand(shell, "sidebar.toggle");
  if (actions.open_palette)
    RunCommand(shell, "palette.open");
  if (actions.minimize)
    window::Minimize(window);
  if (actions.toggle_maximize) {
    if (maximized)
      window::Restore(window);
    else
      window::Maximize(window);
  }
  if (actions.close)
    window::RequestClose(window);
}

void EditorShell::Impl::ScrollWorkspaces(const ShellContext &shell) {
  const ImGuiIO &io = ImGui::GetIO();
  if (!io.KeyCtrl || !ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
                                             ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
    return;
  // Keeps the panels under the mouse from scrolling as well.
  ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetID("##wheel"));
  wheel += io.MouseWheel;
  const int notches = static_cast<int>(wheel); // touchpads send parts of one
  if (notches == 0)
    return;
  wheel -= static_cast<f32>(notches);
  // Down goes to the next one.
  const int count = static_cast<int>(workspaces.size());
  const int next = ((static_cast<int>(active) - notches) % count + count) % count;
  RunCommand(shell, "workspace." + workspaces[static_cast<size_t>(next)].id);
}

SidebarModel EditorShell::Impl::SidebarContent() {
  return {.workspaces = workspaces,
          .active = &workspaces[active],
          .shown = &shown,
          .own = &Panels(),
          .is_visible = [this](std::string_view id) { return IsPanelVisible(id); },
          .lower_px = &StateOf(active).sidebar_lower_px,
          .divider = &sidebar_divider};
}

f32 EditorShell::Impl::DrawSidebar(const ShellContext &shell, UiFrame &ui) {
  const ThemeTokens::Geometry &geometry = shell.theme.geometry;
  const SidebarMode mode = Sidebar();
  const f32 rail = geometry.sidebar_rail_px;
  f32 &user_width = StateOf(active).compact_left_px;
  const f32 column =
      std::clamp(user_width > 0.0f ? user_width : geometry.sidebar_expanded_px, kMinLeftPx,
                 std::max(kMinLeftPx, ImGui::GetMainViewport()->Size.x * 0.45f / shell.scale));
  const bool filled =
      std::ranges::any_of(workspaces[active].sidebar_panels, [this](const std::string &id) {
        return panels.FindPanel(id) != nullptr && shown.IsInSidebar(workspaces[active], id);
      });
  const f32 target = mode == SidebarMode::Compact              ? 0.0f
                     : mode == SidebarMode::Expanded && filled ? rail + column
                                                               : rail;
  if (!std::exchange(sidebar_placed, true) || sidebar_drag.active)
    sidebar_width = Spring{.value = target};
  sidebar_width.Update(target, MotionDelta());

  const f32 width = std::max(sidebar_width.value, 0.0f);
  const f32 pixels = std::round(shell.Px(width));
  const f32 gap = shell.Px(geometry.content_gap_px);
  const f32 top = static_cast<f32>(title_height);
  const f32 height = ImGui::GetMainViewport()->Size.y - top - static_cast<f32>(status_height);
  if (pixels < 1.0f || height <= gap)
    return std::max(pixels, gap);

  BeginBare("##shell_sidebar", ImVec2(0.0f, top), ImVec2(pixels, height), ImVec2(0.0f, 0.0f),
            ImGuiWindowFlags_NoBringToFrontOnFocus);
  const SidebarModel model = SidebarContent();
  // Below its own width the rail slides out to the left. The panels fade while they come and go.
  const f32 rail_px = std::round(shell.Px(rail));
  const f32 slide = std::min(pixels - rail_px, 0.0f);
  const std::string clicked =
      DrawRail(shell, model, ImVec2(gap + slide, top), ImVec2(rail_px - 2.0f * gap, height - gap));
  if (pixels > rail_px) {
    const f32 alpha = std::clamp((width - rail) / column, 0.0f, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
    DrawSidebarPanels(shell, ui, model, ImVec2(rail_px, top),
                      ImVec2(std::round(shell.Px(column)) - gap, height - gap), true);
    ImGui::PopStyleVar();
  }
  if (target > rail && width > rail + 0.5f * column)
    DrawResizeEdge(shell,
                   {.id = "##sidebar_resize",
                    .edge = Edge::Left,
                    .min = ImVec2(pixels - gap, top),
                    .size = ImVec2(gap, height - gap),
                    .free_edge = pixels,
                    .fixed_edge = rail_px,
                    .smallest = shell.Px(kMinLeftPx),
                    .largest = ImGui::GetMainViewport()->Size.x * 0.45f},
                   user_width, sidebar_drag);
  else
    sidebar_drag.active = false;
  ScrollWorkspaces(shell);
  ImGui::End();
  if (!clicked.empty())
    TogglePanel(clicked);
  return std::max(pixels, gap);
}

void EditorShell::Impl::DrawDock(const ShellContext &shell, UiFrame &ui, f32 left) {
  const f32 gap = shell.Px(shell.theme.geometry.content_gap_px);
  const f32 top = static_cast<f32>(title_height);
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const ImVec2 size(std::max(display.x - left - gap, 1.0f),
                    std::max(display.y - top - static_cast<f32>(status_height) - gap, 1.0f));
  const size_t shown_index = loaded.value_or(active);

  BeginBare("##shell_dock", ImVec2(left, top), size, ImVec2(0.0f, 0.0f),
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);
  const ImGuiID dockspace = ImGui::GetID("##shell_dockspace");
  if (std::exchange(check_layout, false) &&
      (ImGui::DockBuilderGetNode(dockspace) == nullptr ||
       StateOf(shown_index).layout_key != LayoutKey(workspaces[shown_index], panels, scale))) {
    MOSAIC_LOG_INFO(LogShell,
                    "The saved layout of workspace '{}' is outdated; it starts from its file",
                    workspaces[shown_index].id);
    ImGui::DockBuilderRemoveNode(dockspace);
  }
  if (ImGui::DockBuilderGetNode(dockspace) == nullptr)
    BuildLayout(shell, dockspace, workspaces[shown_index], size);
  UpdateTabBars(panels, dockspace);
  // The gaps show the shell's background; a splitter shows only under the mouse. ImGui draws the
  // splitters of a dock space in the border color.
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::DockSpace(dockspace, size);
  ImGui::PopStyleColor();
  ImGui::End();

  const std::string to_maximize =
      DrawPanelWindows(shell, ui, workspaces[shown_index], shown, Panels());
  DrawPanelSurfaces(shell, dockspace, workspaces[shown_index], shown);
  if (!maximized.empty())
    DrawMaximized(shell, ui, ImVec2(left, top), size);
  if (!to_maximize.empty()) {
    maximized = to_maximize;
    fade = kFadeFrom;
  }
  layout_drawn = true;
}

void EditorShell::Impl::DrawMaximized(const ShellContext &shell, UiFrame &ui, ImVec2 pos,
                                      ImVec2 size) {
  const PanelDesc *const panel = panels.FindPanel(maximized);
  if (panel == nullptr) { // its module is gone
    ShowAll();
    return;
  }
  BeginBare("##shell_maximized", pos, size, ImVec2(0.0f, 0.0f),
            ImGuiWindowFlags_NoBringToFrontOnFocus);
  DrawPanelCard(shell, ui, *panel, pos, size, true, nullptr);
  const f32 button = shell.Px(22.0f);
  const f32 inset = shell.Px(3.0f);
  ImGui::SetCursorScreenPos(ImVec2(pos.x + size.x - button - inset, pos.y + inset));
  if (IconButton(shell, "##restore", ICON_LC_MINIMIZE_2, ImVec2(button, button)))
    ShowAll();
  ImGui::SetItemTooltip("Back to the layout  %s",
                        ShortcutText(commands.Find("panel.maximize")).c_str());
  ImGui::End();
}

std::optional<ImVec2> EditorShell::Impl::Pointer() const {
  if (ImGui::IsMousePosValid())
    return ImGui::GetIO().MousePos;
  // The hit test is all that knows where the mouse is over the resize border.
  if (!hit_client)
    return hit_point;
  return std::nullopt;
}

void EditorShell::Impl::SyncPanelCommands() {
  for (const PanelDesc &panel : panels.Panels()) {
    if (panel.id == "viewport" || !panel_commands.insert(panel.id).second)
      continue;
    const std::string id = panel.id;
    if (id != "console") {
      (void)AddCommand({.id = "panel.toggle." + id,
                        .title = "Toggle " + panel.title,
                        .category = "Panels",
                        .icon = panel.icon,
                        .checked = [this, id](App &) { return IsPanelVisible(id); },
                        .run = [this, id](App &) -> VoidResult {
                          TogglePanel(id);
                          return {};
                        }});
    }
    (void)AddCommand({.id = "panel.compact." + id,
                      .title = "Auto-hide " + panel.title,
                      .category = "Panels",
                      .icon = ICON_LC_PANEL_RIGHT,
                      .checked = [this, id](App &) { return Panels().auto_hide.contains(id); },
                      .run = [this, id](App &) -> VoidResult {
                        ShowAll();
                        if (Panels().auto_hide.contains(id))
                          TogglePanel(id);
                        else
                          Panels().AutoHide(id, DefaultEdge(id));
                        return {};
                      }});
  }
}

void EditorShell::Impl::DrawDrawers(const ShellContext &shell, UiFrame &ui, f32 left) {
  const Workspace &workspace = workspaces[active];
  WorkspaceState &entry = StateOf(active);
  const f32 gap = shell.Px(shell.theme.geometry.content_gap_px);
  const f32 top = static_cast<f32>(title_height);
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 bottom = display.y - static_cast<f32>(status_height);
  const std::optional<ImVec2> pointer = Pointer();
  // The size that the user chose, or else the usual one, within the limits.
  const auto sized = [&](DrawerDesc desc, f32 user_px, f32 usual, f32 smallest_px, f32 largest) {
    desc.smallest = shell.Px(smallest_px);
    desc.largest = std::max(largest, desc.smallest);
    desc.size = std::round(
        std::clamp(user_px > 0.0f ? shell.Px(user_px) : usual, desc.smallest, desc.largest));
    return desc;
  };

  if (Sidebar() == SidebarMode::Compact) {
    // The rail and its panels as one card.
    const f32 rail = shell.theme.geometry.sidebar_rail_px;
    f32 user_px = entry.compact_left_px > 0.0f ? entry.compact_left_px + rail : 0.0f;
    const DrawerDesc desc =
        sized({.window = kDrawerWindow,
               .edge = Edge::Left,
               .min = ImVec2(0.0f, top),
               .max = ImVec2(display.x, bottom),
               .user_size = &user_px,
               .padding = gap,
               .handle = !zen},
              user_px, shell.Px(rail + shell.theme.geometry.sidebar_expanded_px), kMinLeftPx + rail,
              display.x * 0.45f);
    if (BeginDrawer(shell, desc, left_drawer, pointer, ui.DeltaSeconds())) {
      const ImVec2 min = ImGui::GetWindowPos();
      const ImVec2 size = ImGui::GetWindowSize();
      const f32 rail_px = std::round(shell.Px(rail));
      const f32 height = size.y - 2.0f * gap;
      const SidebarModel model = SidebarContent();
      const std::string clicked = DrawRail(shell, model, ImVec2(min.x + gap, min.y + gap),
                                           ImVec2(rail_px - 2.0f * gap, height));
      DrawSidebarPanels(shell, ui, model, ImVec2(min.x + rail_px, min.y + gap),
                        ImVec2(size.x - rail_px - gap, height), false);
      ScrollWorkspaces(shell);
      EndDrawer(shell, desc, left_drawer);
      entry.compact_left_px = user_px > 0.0f ? user_px - rail : 0.0f;
      if (!clicked.empty())
        TogglePanel(clicked);
    }
  } else {
    left_drawer = {};
  }

  const auto draw_panels = [&](const DrawerDesc &desc, Drawer &drawer) {
    std::vector<const PanelDesc *> list; // in the order of the registry
    for (const PanelDesc &panel : panels.Panels()) {
      if (const auto it = shown.auto_hide.find(panel.id);
          it != shown.auto_hide.end() && it->second == desc.edge)
        list.push_back(&panel);
    }
    if (list.empty()) {
      drawer = {};
    } else if (BeginDrawer(shell, desc, drawer, pointer, ui.DeltaSeconds())) {
      DrawDrawerTabs(ui, desc.edge, list, drawer.panel);
      EndDrawer(shell, desc, drawer);
    }
  };
  draw_panels(sized({.window = kRightDrawerWindow,
                     .edge = Edge::Right,
                     .min = ImVec2(left, top),
                     .max = ImVec2(display.x, bottom),
                     .user_size = &entry.compact_right_px},
                    entry.compact_right_px,
                    shell.Px(workspace.right.size_px > 0.0f ? workspace.right.size_px : 320.0f),
                    kMinRightPx, display.x * 0.55f),
              right_drawer);
  const f32 height = bottom - top;
  draw_panels(sized({.window = kBottomDrawerWindow,
                     .edge = Edge::Bottom,
                     .min = ImVec2(left, top),
                     .max = ImVec2(display.x, bottom),
                     .user_size = &entry.compact_bottom_px},
                    entry.compact_bottom_px,
                    workspace.bottom.size_px > 0.0f    ? shell.Px(workspace.bottom.size_px)
                    : workspace.bottom.fraction > 0.0f ? height * workspace.bottom.fraction
                                                       : shell.Px(300.0f),
                    kMinBottomPx, height * 0.65f),
              bottom_drawer);
}

// Fills the current window with the panels of a drawer.
void EditorShell::Impl::DrawDrawerTabs(UiFrame &ui, Edge edge,
                                       const std::vector<const PanelDesc *> &list,
                                       std::string &front) {
  const Workspace &workspace = workspaces[active];
  const ImVec2 min = ImGui::GetWindowPos();
  const ImVec2 size = ImGui::GetWindowSize();
  const f32 pad = 6.0f * scale;
  ImGui::SetCursorScreenPos(ImVec2(min.x + pad, min.y + pad));
  const PanelDesc *selected = nullptr;
  std::string to_dock;
  std::string to_hide;
  std::string to_move;
  if (ImGui::BeginTabBar("##drawer_tabs", ImGuiTabBarFlags_AutoSelectNewTabs |
                                              ImGuiTabBarFlags_Reorderable |
                                              ImGuiTabBarFlags_FittingPolicyScroll)) {
    for (const PanelDesc *panel : list) {
      bool open = true;
      if (ImGui::BeginTabItem((PanelLabel(*panel) + "###ctab_" + panel->id).c_str(), &open)) {
        selected = panel;
        ImGui::EndTabItem();
      }
      if (ImGui::BeginPopupContextItem(("##ctab_ctx_" + panel->id).c_str())) {
        if (ImGui::MenuItem("Keep Open"))
          to_dock = panel->id;
        if (ImGui::MenuItem(edge == Edge::Right ? "Auto-hide at the Bottom Edge"
                                                : "Auto-hide at the Right Edge"))
          to_move = panel->id;
        if (ImGui::MenuItem("Hide"))
          to_hide = panel->id;
        ImGui::EndPopup();
      }
      if (!open)
        to_hide = panel->id;
    }
    if (ImGui::TabItemButton(ICON_LC_PIN "###cdock_pin",
                             ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip))
      to_dock = selected != nullptr ? selected->id : front;
    ImGui::SetItemTooltip("Keep this panel open");
    ImGui::EndTabBar();
  }
  if (selected == nullptr)
    selected = list.front();
  front = selected->id;

  const f32 body_y = ImGui::GetCursorScreenPos().y;
  ImGui::SetCursorScreenPos(ImVec2(min.x, body_y));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  if (selected->full_bleed)
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  if (ImGui::BeginChild(("##cdrawer_" + selected->id).c_str(),
                        ImVec2(size.x, std::max(min.y + size.y - body_y, 1.0f)),
                        ImGuiChildFlags_AlwaysUseWindowPadding))
    selected->draw(ui);
  ImGui::EndChild();
  if (selected->full_bleed)
    ImGui::PopStyleVar();
  ImGui::PopStyleColor();

  if (!to_dock.empty())
    TogglePanel(to_dock); // from its drawer to its place
  else if (!to_hide.empty())
    Panels().Hide(workspace, to_hide);
  else if (!to_move.empty())
    Panels().AutoHide(to_move, edge == Edge::Right ? Edge::Bottom : Edge::Right);
}

// The drawers and the notices lie above floating panels, but never above a popup.
void EditorShell::Impl::RaiseOverlays() const {
  if (!context->OpenPopupStack.empty())
    return;
  for (const char *name :
       {kDrawerWindow, kRightDrawerWindow, kBottomDrawerWindow, kNoticesWindow}) {
    if (ImGuiWindow *found = ImGui::FindWindowByName(name); found != nullptr && found->Active)
      ImGui::BringWindowToDisplayFront(found);
  }
}

// A window over the title bar, such as a panel dragged there, takes the mouse instead of the
// caption.
void EditorShell::Impl::CollectClientRects() {
  const ImGuiWindow *title = ImGui::FindWindowByName(kTitleWindow);
  for (const ImGuiWindow *found : context->Windows) {
    if (found == title || !found->Active || found->Hidden || found->IsFallbackWindow ||
        found->Pos.y >= static_cast<f32>(title_height) ||
        (found->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip |
                         ImGuiWindowFlags_NoMouseInputs)) != 0)
      continue;
    client.push_back({static_cast<i32>(found->Pos.x), static_cast<i32>(found->Pos.y),
                      static_cast<i32>(found->Pos.x + found->Size.x),
                      static_cast<i32>(found->Pos.y + found->Size.y)});
  }
}

void EditorShell::Impl::Draw(UiFrame &ui, f32 ui_scale) {
  scale = ui_scale;
  title_height = static_cast<i32>(std::round(kTitleBarHeight * ui_scale));
  const bool status = state.status_bar && !zen;
  status_height = status ? static_cast<i32>(std::round(kStatusBarHeight * ui_scale)) : 0;
  border = static_cast<i32>(std::round(kResizeBorder * ui_scale));
  client.clear();
  const ShellContext shell{app, commands, panels, notices, theme.Current(), ui_scale};

  SyncPanelCommands();
  SetReducedMotion(state.reduce_motion);
  notices.Update(ui.DeltaSeconds());
  RunShortcuts(shell);
  SyncGradient();
  DrawTitle(shell);
  shown = Shown();
  fade = Damp(fade, 1.0f, kOverlaySpeed, MotionDelta());
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * fade);
  const f32 left = DrawSidebar(shell, ui);
  DrawDock(shell, ui, left);
  ImGui::PopStyleVar();
  const bool times = state.status_items.frame_time;
  if (status && DrawStatusBar(shell, scene, selection, times, app.Query<LogStore>(),
                              app.Query<GraphicsServices>())
                    .toggle_console) {
    TogglePanel("console");
  }
  for (const OverlayDesc &overlay : panels.Overlays())
    overlay.draw(ui);
  DrawDrawers(shell, ui, left);
  palette.Draw(shell, {.workspaces = workspaces,
                       .scene = scene,
                       .directory = directory,
                       .selection = selection,
                       .project = project,
                       .cvars = app.Query<cvar::CVarRegistry>()});
  UnsavedChanges &unsaved = *app.Query<UnsavedChanges>();
  DrawUnsavedDialog(shell, unsaved);
  if (auto *recovery = app.Query<Recovery>())
    DrawRecoveryDialog(shell, *recovery, unsaved.IsAsking() || palette.IsOpen());
  if (shortcuts.Draw(shell))
    SaveKeymap();
  if (DrawNameDialog(shell, naming, name)) {
    if (const VoidResult saved = SaveWorkspaceAs(name.data()); !saved)
      notices.Post("workspace", NoticeLevel::Error, "The workspace is not saved",
                   saved.error().message);
  }
  DrawNotices(shell);
  RaiseOverlays();
  CollectClientRects();
}

EditorShell::EditorShell(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

EditorShell::~EditorShell() {
  impl_->CaptureLayout();
  impl_->SaveState();
}

Result<std::unique_ptr<EditorShell>> EditorShell::Create(const EditorShellDesc &desc) {
  App &app = desc.app;
  auto *commands = app.Query<CommandRegistry>();
  auto *panels = app.Query<UiRegistry>();
  auto *theme = app.Query<ThemeService>();
  auto *scene = app.Query<SceneDocument>();
  auto *directory = app.Query<EntityDirectory>();
  auto *selection = app.Query<SelectionService>();
  auto *project = app.Query<ProjectManager>();
  if (!commands || !panels || !theme || !scene || !directory || !selection || !project) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "the editor shell needs the services of editor.core, the theme "
                                 "and the UI registry on the App"});
  }
  if (ImGui::GetCurrentContext() == nullptr)
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "no current ImGui context"});

  MOSAIC_TRY_ASSIGN(Notifications *const notices, app.EmplaceResource<Notifications>());
  std::unique_ptr<Impl> impl(new Impl{.app = app,
                                      .content = desc.content,
                                      .window = desc.window,
                                      .user_directory = std::string(desc.user_directory),
                                      .commands = *commands,
                                      .panels = *panels,
                                      .theme = *theme,
                                      .scene = *scene,
                                      .directory = *directory,
                                      .selection = *selection,
                                      .project = *project,
                                      .notices = *notices});
  MOSAIC_TRY(impl->Init());
  return std::unique_ptr<EditorShell>(new EditorShell(std::move(impl)));
}

void EditorShell::Draw(UiFrame &ui, f32 ui_scale) { impl_->Draw(ui, ui_scale); }

std::span<const Workspace> EditorShell::Workspaces() const noexcept { return impl_->workspaces; }

const Workspace &EditorShell::Active() const noexcept { return impl_->workspaces[impl_->active]; }

VoidResult EditorShell::SetWorkspace(std::string_view id) {
  const auto found = std::ranges::find(impl_->workspaces, id, &Workspace::id);
  if (found == impl_->workspaces.end()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, std::format("unknown workspace '{}'", id)});
  }
  impl_->active = static_cast<size_t>(found - impl_->workspaces.begin());
  return {};
}

} // namespace mosaic::editor
