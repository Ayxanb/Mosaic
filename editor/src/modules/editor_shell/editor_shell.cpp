#include "modules/editor_shell/editor_shell.hpp"

#include <algorithm>
#include <bitset>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <format>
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
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/log_store.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_shell/command_palette.hpp"
#include "modules/editor_shell/dock_layout.hpp"
#include "modules/editor_shell/hit_test.hpp"
#include "modules/editor_shell/notice_view.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/sidebar.hpp"
#include "modules/editor_shell/spring.hpp"
#include "modules/editor_shell/status_bar.hpp"
#include "modules/editor_shell/title_bar.hpp"
#include "modules/editor_shell/unsaved_dialog.hpp"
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
/// The compact sidebar slides in while the mouse is this close to the left edge, at a UI scale
/// of 1.
constexpr f32 kHoverEdge = 8.0f;
constexpr f32 kResizeGrabPx = 7.0f;
constexpr f32 kMinLeftDrawerPx = 180.0f;
constexpr f32 kMinRightDrawerPx = 220.0f;
constexpr f32 kMinBottomDrawerPx = 160.0f;
constexpr size_t kWorkspaceShortcuts = 9u;

constexpr ImGuiWindowFlags kBareWindow =
    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoFocusOnAppearing;

/// Begins a window without decoration, background or padding of its own.
void BeginBare(const char *name, ImVec2 pos, ImVec2 size, ImVec2 padding, ImGuiWindowFlags flags) {
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
  ImGui::Begin(name, nullptr, kBareWindow | flags);
  ImGui::PopStyleVar(3);
}

[[nodiscard]] std::string DirectoryName(std::string_view root) {
  auto path = PathFromUtf8<std::filesystem::path>(root).lexically_normal();
  if (!path.has_filename()) // a trailing separator
    path = path.parent_path();
  const std::u8string name = path.filename().u8string();
  return {name.begin(), name.end()};
}

struct DrawerResizeSpec {
  const char *id = "";
  ImVec2 handle_min{};
  ImVec2 handle_size{};
  bool vertical_edge = true; // true: left/right drawer (EW), false: bottom drawer (NS)
  f32 edge_coord = 0.0f;     // current screen coordinate of the draggable inner edge
  f32 anchor_coord = 0.0f;   // fixed outer edge coordinate
  f32 sign = 1.0f;           // +1 for left drawer, -1 for right/bottom drawers
  f32 min_px = 0.0f;
  f32 max_px = 0.0f;
};

/// Interactive edge resize handle for compacted drawers. Double-clicking resets to default size.
void DrawDrawerResizeEdge(const ShellContext &shell, const DrawerResizeSpec &spec,
                          f32 &stored_unscaled_px, bool &resizing, f32 &drag_offset) {
  if (spec.handle_size.x < 1.0f || spec.handle_size.y < 1.0f) {
    resizing = false;
    return;
  }
  ImGui::SetCursorScreenPos(spec.handle_min);
  ImGui::InvisibleButton(spec.id, spec.handle_size);
  const ImGuiID item_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const f32 mouse_coord = spec.vertical_edge ? mouse.x : mouse.y;

  if (ImGui::IsItemActivated()) {
    resizing = true;
    drag_offset = spec.edge_coord - mouse_coord;
  }
  if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    resizing = true;
    const f32 new_edge = mouse_coord + drag_offset;
    const f32 new_size_px =
        std::clamp((new_edge - spec.anchor_coord) * spec.sign, spec.min_px, spec.max_px);
    stored_unscaled_px = new_size_px / std::max(shell.scale, 0.25f);
  } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    resizing = false;
  }

  if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    stored_unscaled_px = 0.0f;
    resizing = false;
  }

  if (hovered || resizing) {
    ImGui::SetMouseCursor(spec.vertical_edge ? ImGuiMouseCursor_ResizeEW
                                             : ImGuiMouseCursor_ResizeNS);
  }

  const f32 target_t = resizing ? 1.0f : (hovered ? 0.72f : 0.0f);
  const f32 glow = AnimFloat(item_id, target_t, 18.0f, 0.0f);
  if (glow > 0.01f) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const f32 grip_thick = std::max(std::round(shell.Px(resizing ? 3.0f : 2.0f)), 2.0f);
    const f32 edge_inset = std::round(shell.Px(1.5f));
    if (spec.vertical_edge) {
      const f32 line_x = spec.sign > 0.0f ? spec.edge_coord - edge_inset - grip_thick * 0.5f
                                          : spec.edge_coord + edge_inset + grip_thick * 0.5f;
      dl->AddLine(ImVec2(line_x, spec.handle_min.y),
                  ImVec2(line_x, spec.handle_min.y + spec.handle_size.y),
                  Color(shell.theme.colors.accent, 0.30f * glow), 1.0f);
      const f32 pill_h = std::clamp(spec.handle_size.y * (resizing ? 0.36f : 0.26f),
                                    shell.Px(36.0f), shell.Px(140.0f));
      const f32 pill_y = std::round(spec.handle_min.y + (spec.handle_size.y - pill_h) * 0.5f);
      dl->AddRectFilled(ImVec2(line_x - grip_thick * 0.5f, pill_y),
                        ImVec2(line_x + grip_thick * 0.5f, pill_y + pill_h),
                        Color(shell.theme.colors.accent, 0.92f * glow), grip_thick * 0.5f);
    } else {
      const f32 line_y = spec.edge_coord + edge_inset + grip_thick * 0.5f;
      dl->AddLine(ImVec2(spec.handle_min.x, line_y),
                  ImVec2(spec.handle_min.x + spec.handle_size.x, line_y),
                  Color(shell.theme.colors.accent, 0.30f * glow), 1.0f);
      const f32 pill_w = std::clamp(spec.handle_size.x * (resizing ? 0.28f : 0.20f),
                                    shell.Px(44.0f), shell.Px(160.0f));
      const f32 pill_x = std::round(spec.handle_min.x + (spec.handle_size.x - pill_w) * 0.5f);
      dl->AddRectFilled(ImVec2(pill_x, line_y - grip_thick * 0.5f),
                        ImVec2(pill_x + pill_w, line_y + grip_thick * 0.5f),
                        Color(shell.theme.colors.accent, 0.92f * glow), grip_thick * 0.5f);
    }
  }
}

} // namespace

struct EditorShell::Impl {
  App &app;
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
  Spring drawer{}; // 0 hidden, 1 out
  bool drawer_open = false;
  f32 drawer_idle = 0.0f;
  bool drawer_resizing = false;
  f32 drawer_resize_offset = 0.0f;
  f32 wheel = 0.0f;
  CommandPalette palette{};
  std::optional<std::pair<size_t, bool>> gradient_of{}; // workspace and dark theme, as last applied

  std::vector<std::string> own_commands{};
  std::unordered_set<std::string> extra_panels{};
  std::unordered_set<std::string> hidden_panels{};
  std::unordered_set<std::string> locked_panels{};
  std::unordered_map<std::string, CompactEdge> compact_panels{};
  std::unordered_set<std::string> registered_panel_cmds{};
  Spring right_drawer{};
  bool right_drawer_open = false;
  f32 right_drawer_idle = 0.0f;
  bool right_drawer_resizing = false;
  f32 right_drawer_resize_offset = 0.0f;
  std::string right_drawer_active{};
  Spring bottom_drawer{};
  bool bottom_drawer_open = false;
  f32 bottom_drawer_idle = 0.0f;
  bool bottom_drawer_resizing = false;
  f32 bottom_drawer_resize_offset = 0.0f;
  std::string bottom_drawer_active{};
  bool zen_focus = false;
  std::unordered_set<std::string> focus_saved_hidden{};
  SidebarMode focus_saved_sidebar = SidebarMode::Expanded;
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
  [[nodiscard]] bool IsWorkspacePanel(std::string_view id) const {
    const Workspace &ws = workspaces[active];
    const auto has = [id](const std::vector<std::string> &list) {
      return std::ranges::find(list, id) != list.end();
    };
    return has(ws.center) || has(ws.right.panels) || has(ws.bottom.panels);
  }
  [[nodiscard]] CompactEdge DefaultCompactEdge(std::string_view id) const {
    const Workspace &ws = workspaces[active];
    if (std::ranges::find(ws.bottom.panels, id) != ws.bottom.panels.end()) {
      return CompactEdge::Bottom;
    }
    if (id == "console" || id == "material_graph" || id == "anim_graph" || id == "behavior_tree") {
      return CompactEdge::Bottom;
    }
    return CompactEdge::Right;
  }
  [[nodiscard]] bool IsPanelVisible(std::string_view id) const {
    const std::string key(id);
    if (compact_panels.contains(key)) {
      return true;
    }
    if (IsWorkspacePanel(id)) {
      return !hidden_panels.contains(key);
    }
    return extra_panels.contains(key);
  }
  void TogglePanel(std::string_view id) {
    const std::string key(id);
    if (compact_panels.erase(key) > 0u) {
      hidden_panels.erase(key);
      if (!IsWorkspacePanel(id)) {
        extra_panels.insert(key);
      }
      return;
    }
    if (IsWorkspacePanel(id)) {
      if (!hidden_panels.erase(key)) {
        hidden_panels.insert(key);
      }
    } else if (!extra_panels.erase(key)) {
      extra_panels.insert(key);
    }
  }
  void ToggleCompactPanel(std::string_view id) {
    if (id == "viewport") {
      return;
    }
    const std::string key(id);
    if (compact_panels.erase(key) == 0u) {
      compact_panels[key] = DefaultCompactEdge(id);
      hidden_panels.erase(key);
    }
  }

  [[nodiscard]] VoidResult Init(const Assets &content);
  [[nodiscard]] VoidResult AddCommand(CommandDesc desc);
  [[nodiscard]] VoidResult AddCommands();
  void ApplyKeymaps(const Assets &content);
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
  void ScrollWorkspaces(const ShellContext &shell);
  void SyncPanelCommands();
  void DrawDock(const ShellContext &shell, UiFrame &ui, f32 left);
  void DrawDrawer(const ShellContext &shell, UiFrame &ui);
  void DrawSideDrawers(const ShellContext &shell, UiFrame &ui, f32 left);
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
  app.RemoveResource<Notifications>();
}

VoidResult EditorShell::Impl::AddCommand(CommandDesc desc) {
  std::string id = desc.id;
  MOSAIC_TRY(commands.Add(std::move(desc)));
  own_commands.push_back(std::move(id));
  return {};
}

VoidResult EditorShell::Impl::AddCommands() {
  for (size_t i = 0u; i < workspaces.size(); ++i) {
    std::optional<KeyChord> shortcut;
    if (i < kWorkspaceShortcuts) {
      const auto key = static_cast<input::Keys>(static_cast<u32>(input::Keys::Num1) + i);
      shortcut = KeyChord{.key = key, .alt = true};
    }
    MOSAIC_TRY(AddCommand({.id = "workspace." + workspaces[i].id,
                           .title = workspaces[i].name,
                           .category = "Workspace",
                           .icon = workspaces[i].icon,
                           .shortcut = shortcut,
                           .checked = [this, i](App &) { return active == i; },
                           .run = [this, i](App &) -> VoidResult {
                             active = i;
                             zen_focus = false;
                             hidden_panels.clear();
                             for (auto it = extra_panels.begin(); it != extra_panels.end();) {
                               if (IsWorkspacePanel(*it)) {
                                 it = extra_panels.erase(it);
                               } else {
                                 ++it;
                               }
                             }
                             return {};
                           }}));
  }
  MOSAIC_TRY(AddCommand({.id = "sidebar.toggle",
                         .title = "Toggle Sidebar",
                         .category = "View",
                         .icon = ICON_LC_PANEL_LEFT,
                         .run = [this](App &) -> VoidResult {
                           SidebarMode &mode = StateOf(active).sidebar;
                           mode = mode == SidebarMode::Expanded ? SidebarMode::Rail
                                                                : SidebarMode::Expanded;
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand(
      {.id = "sidebar.compact",
       .title = "Compact Sidebar",
       .category = "View",
       .checked = [this](App &) { return StateOf(active).sidebar == SidebarMode::Compact; },
       .run = [this](App &) -> VoidResult {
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
  MOSAIC_TRY(AddCommand(
      {.id = "view.zen_focus",
       .title = "Zen Focus Mode",
       .category = "View",
       .icon = ICON_LC_MAXIMIZE_2,
       .shortcut = KeyChord{.key = input::Keys::Z, .alt = true},
       .checked = [this](App &) { return zen_focus; },
       .run = [this](App &) -> VoidResult {
         WorkspaceState &entry = StateOf(active);
         if (!zen_focus) {
           focus_saved_hidden = hidden_panels;
           focus_saved_sidebar = entry.sidebar;
           entry.sidebar = SidebarMode::Compact;
           const Workspace &ws = workspaces[active];
           for (const std::vector<std::string> *list : {&ws.right.panels, &ws.bottom.panels}) {
             for (const std::string &id : *list) {
               const PanelDesc *panel = panels.FindPanel(id);
               if (panel != nullptr && panel->collapsible && !locked_panels.contains(id)) {
                 hidden_panels.insert(id);
               }
             }
           }
           zen_focus = true;
         } else {
           hidden_panels = focus_saved_hidden;
           entry.sidebar = focus_saved_sidebar;
           zen_focus = false;
         }
         return {};
       }}));
  MOSAIC_TRY(AddCommand(
      {.id = "panels.compact_right",
       .title = "Compact Right Panels",
       .category = "View",
       .icon = ICON_LC_PANEL_RIGHT,
       .enabled = [this](App &) { return !workspaces[active].right.panels.empty(); },
       .checked =
           [this](App &) {
             const auto &list = workspaces[active].right.panels;
             return !list.empty() && std::ranges::all_of(list, [this](const std::string &id) {
               return compact_panels.contains(id);
             });
           },
       .run = [this](App &) -> VoidResult {
         const auto &list = workspaces[active].right.panels;
         const bool all = !list.empty() && std::ranges::all_of(list, [this](const std::string &id) {
           return compact_panels.contains(id);
         });
         for (const std::string &id : list) {
           if (all) {
             compact_panels.erase(id);
           } else {
             compact_panels[id] = CompactEdge::Right;
             hidden_panels.erase(id);
           }
         }
         return {};
       }}));
  MOSAIC_TRY(AddCommand(
      {.id = "panels.compact_bottom",
       .title = "Compact Bottom Panels",
       .category = "View",
       .icon = ICON_LC_PANEL_BOTTOM,
       .enabled = [this](App &) { return !workspaces[active].bottom.panels.empty(); },
       .checked =
           [this](App &) {
             const auto &list = workspaces[active].bottom.panels;
             return !list.empty() && std::ranges::all_of(list, [this](const std::string &id) {
               return compact_panels.contains(id);
             });
           },
       .run = [this](App &) -> VoidResult {
         const auto &list = workspaces[active].bottom.panels;
         const bool all = !list.empty() && std::ranges::all_of(list, [this](const std::string &id) {
           return compact_panels.contains(id);
         });
         for (const std::string &id : list) {
           if (all) {
             compact_panels.erase(id);
           } else {
             compact_panels[id] = CompactEdge::Bottom;
             hidden_panels.erase(id);
           }
         }
         return {};
       }}));
  MOSAIC_TRY(AddCommand({.id = "panels.compact_all",
                         .title = "Compact All Open Panels",
                         .category = "View",
                         .icon = ICON_LC_PANEL_RIGHT,
                         .run = [this](App &) -> VoidResult {
                           const Workspace &ws = workspaces[active];
                           for (const std::string &id : ws.right.panels) {
                             if (id != "viewport") {
                               compact_panels[id] = CompactEdge::Right;
                               hidden_panels.erase(id);
                             }
                           }
                           for (const std::string &id : ws.bottom.panels) {
                             if (id != "viewport") {
                               compact_panels[id] = CompactEdge::Bottom;
                               hidden_panels.erase(id);
                             }
                           }
                           for (const std::string &id : extra_panels) {
                             if (id != "viewport") {
                               compact_panels[id] = DefaultCompactEdge(id);
                             }
                           }
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "view.reduce_motion",
                         .title = "Reduce Motion",
                         .category = "View",
                         .checked = [this](App &) { return state.reduce_motion; },
                         .run = [this](App &) -> VoidResult {
                           state.reduce_motion = !state.reduce_motion;
                           return {};
                         }}));
  MOSAIC_TRY(AddCommand({.id = "panels.restore_all",
                         .title = "Restore All Panels",
                         .category = "View",
                         .run = [this](App &) -> VoidResult {
                           hidden_panels.clear();
                           compact_panels.clear();
                           zen_focus = false;
                           return {};
                         }}));
  return AddCommand({.id = "layout.reset",
                     .title = "Reset Layout",
                     .category = "View",
                     .run = [this](App &) -> VoidResult {
                       WorkspaceState &entry = StateOf(active);
                       entry.sidebar = workspaces[active].sidebar;
                       entry.layout.clear();
                       hidden_panels.clear();
                       locked_panels.clear();
                       compact_panels.clear();
                       zen_focus = false;
                       reload = true;
                       return {};
                     }});
}

void EditorShell::Impl::ApplyKeymaps(const Assets &content) {
  const auto defaults = content.ResolvePatchedJson("keymaps/default.json");
  const VoidResult applied =
      defaults ? commands.ApplyKeymap(defaults->value.Dump()) : std::unexpected(defaults.error());
  if (!applied)
    LOG_WARN(LogShell, "keymaps/default.json is ignored: {}", applied.error().message);

  if (user_directory.empty())
    return;
  const std::string file = user_directory + kKeymapFile;
  if (!platform::fs::Exists(file))
    return;
  std::string text;
  VoidResult read = platform::fs::ReadTextFile(file, &text);
  if (read)
    read = commands.ApplyKeymap(text);
  if (!read)
    LOG_WARN(LogShell, "{} is ignored: {}", file, read.error().message);
}

void EditorShell::Impl::LoadState() {
  if (!user_directory.empty()) {
    const std::string file = user_directory + kStateFile;
    if (auto read = LoadUserState(file))
      state = *std::move(read);
    else {
      LOG_WARN(LogShell, "{} is ignored: {}", file, read.error().message);
      // The next save replaces the file, which may only need a small repair.
      std::error_code ec;
      const auto path = PathFromUtf8<std::filesystem::path>(file);
      auto kept = path;
      kept += ".bak";
      std::filesystem::copy_file(path, kept, std::filesystem::copy_options::overwrite_existing, ec);
      if (ec)
        LOG_WARN(LogShell, "{} is not backed up: {}", file, ec.message());
    }
  }
  for (size_t i = 0u; i < workspaces.size(); ++i) {
    state.workspaces.try_emplace(workspaces[i].id,
                                 WorkspaceState{.sidebar = workspaces[i].sidebar});
    if (workspaces[i].id == state.active)
      active = i;
  }
}

void EditorShell::Impl::SaveState() {
  if (user_directory.empty())
    return;
  state.active = workspaces[active].id;
  const std::string file = user_directory + kStateFile;
  if (const VoidResult written = SaveUserState(file, state); !written)
    LOG_WARN(LogShell, "{} is not saved: {}", file, written.error().message);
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

VoidResult EditorShell::Impl::Init(const Assets &content) {
  MOSAIC_TRY_ASSIGN(workspaces, LoadWorkspaces(content));
  LoadState();
  MOSAIC_TRY(AddCommands());
  ApplyKeymaps(content);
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
    LOG_WARN(LogShell, "The system has no hit testing; the window cannot be dragged or resized");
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
                    .sidebar_expanded = StateOf(active).sidebar == SidebarMode::Expanded,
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

f32 EditorShell::Impl::DrawSidebar(const ShellContext &shell, UiFrame &ui) {
  const ThemeTokens::Geometry &geometry = shell.theme.geometry;
  const SidebarMode mode = StateOf(active).sidebar;
  const f32 rail = geometry.sidebar_rail_px;
  const f32 expanded = geometry.sidebar_expanded_px;
  const f32 target = mode == SidebarMode::Expanded ? expanded
                     : mode == SidebarMode::Rail   ? rail
                                                   : 0.0f;
  if (!std::exchange(sidebar_placed, true))
    sidebar_width.value = target;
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
  const SidebarModel model{workspaces, &workspaces[active], &compact_panels};
  // While it moves, the layout changes half way and each one fades out towards that point.
  const f32 middle = 0.5f * (rail + expanded);
  const bool wide = width > middle;
  const f32 span = std::max(std::abs(middle - rail), 1.0f);
  const f32 alpha = std::clamp(std::abs(width - middle) / span, 0.0f, 1.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * alpha);
  if (wide) {
    DrawExpandedSidebar(shell, ui, model, ImVec2(gap, top),
                        ImVec2(shell.Px(expanded) - 2.0f * gap, height - gap), true);
  } else {
    // Below the rail's width it slides out to the left.
    const f32 slide = std::min(pixels - std::round(shell.Px(rail)), 0.0f);
    DrawRailSidebar(shell, model, ImVec2(gap + slide, top),
                    ImVec2(shell.Px(rail) - 2.0f * gap, height - gap));
  }
  ImGui::PopStyleVar();
  ScrollWorkspaces(shell);
  ImGui::End();
  return std::max(pixels, gap);
}

void EditorShell::Impl::DrawDock(const ShellContext &shell, UiFrame &ui, f32 left) {
  const f32 gap = shell.Px(shell.theme.geometry.content_gap_px);
  const f32 top = static_cast<f32>(title_height);
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const ImVec2 size(std::max(display.x - left - gap, 1.0f),
                    std::max(display.y - top - static_cast<f32>(status_height) - gap, 1.0f));
  const size_t shown = loaded.value_or(active);

  BeginBare("##shell_dock", ImVec2(left, top), size, ImVec2(0.0f, 0.0f),
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);
  const ImGuiID dockspace = ImGui::GetID("##shell_dockspace");
  if (std::exchange(check_layout, false) &&
      (ImGui::DockBuilderGetNode(dockspace) == nullptr ||
       StateOf(shown).layout_key != LayoutKey(workspaces[shown], panels, scale))) {
    LOG_INFO(LogShell, "The saved layout of workspace '{}' is outdated; it starts from its file",
             workspaces[shown].id);
    ImGui::DockBuilderRemoveNode(dockspace);
  }
  if (ImGui::DockBuilderGetNode(dockspace) == nullptr)
    BuildLayout(shell, dockspace, workspaces[shown], size);
  UpdateTabBars(panels, dockspace);
  // The gaps show the shell's background; a splitter shows only under the mouse. ImGui draws the
  // splitters of a dock space in the border color.
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::DockSpace(dockspace, size);
  ImGui::PopStyleColor();
  ImGui::End();

  std::vector<std::string> closed_extra;
  DrawPanelWindows(shell, ui, workspaces[shown], extra_panels, hidden_panels, locked_panels,
                   compact_panels, closed_extra);
  for (const std::string &id : closed_extra) {
    extra_panels.erase(id);
  }
  DrawPanelSurfaces(shell, dockspace, workspaces[shown], extra_panels, hidden_panels,
                    compact_panels);
  DrawCollapsedTabs(shell, workspaces[shown], ImVec2(left, top), size, hidden_panels,
                    compact_panels);
  layout_drawn = true;
}

std::optional<ImVec2> EditorShell::Impl::Pointer() const {
  if (ImGui::IsMousePosValid())
    return ImGui::GetIO().MousePos;
  // The hit test is all that knows where the mouse is over the resize border.
  if (!hit_client)
    return hit_point;
  return std::nullopt;
}

void EditorShell::Impl::DrawDrawer(const ShellContext &shell, UiFrame &ui) {
  WorkspaceState &ws_state = StateOf(active);
  if (ws_state.sidebar != SidebarMode::Compact) {
    drawer_open = false;
    drawer_resizing = false;
    drawer = Spring{};
    return;
  }
  const ThemeTokens::Geometry &geometry = shell.theme.geometry;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 gap = shell.Px(geometry.content_gap_px);
  const f32 top = static_cast<f32>(title_height);
  const f32 min_w = shell.Px(kMinLeftDrawerPx);
  const f32 max_w = std::max(display.x * 0.55f, min_w);
  const f32 raw_w = ws_state.compact_left_px > 0.0f ? shell.Px(ws_state.compact_left_px)
                                                    : shell.Px(geometry.sidebar_expanded_px);
  const f32 width = std::round(std::clamp(raw_w, min_w, max_w));
  const ImVec2 size(width, display.y - top - static_cast<f32>(status_height) - gap);
  const std::optional<ImVec2> pointer = Pointer();
  const bool below_title = pointer && pointer->y >= top;

  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    drawer_resizing = false;
  }
  if (!drawer_open) {
    drawer_open = below_title && pointer->x < shell.Px(kHoverEdge) && !ImGui::IsAnyMouseDown();
    drawer_idle = 0.0f;
  } else {
    // A popup, such as a menu, or an item held since it was pressed there keeps the drawer out.
    ImGuiWindow *host = ImGui::FindWindowByName(kDrawerWindow);
    const ImGuiContext &g = *context;
    bool busy = host != nullptr && g.ActiveIdWindow != nullptr &&
                ImGui::IsWindowWithinBeginStackOf(g.ActiveIdWindow, host);
    for (const ImGuiPopupData &popup : g.OpenPopupStack) {
      busy = busy || (host != nullptr && popup.Window != nullptr &&
                      ImGui::IsWindowWithinBeginStackOf(popup.Window, host));
    }
    const bool inside = below_title && pointer->x < gap + width + shell.Px(4.0f);
    drawer_idle = inside || busy || drawer_resizing ? 0.0f : drawer_idle + ui.DeltaSeconds();
    drawer_open = drawer_idle * 1000.0f < geometry.compact_hover_delay_ms;
  }
  drawer.Update(drawer_open ? 1.0f : 0.0f, MotionDelta());
  // Subtle left-edge indicator pill so the user can tell Compact Sidebar is available on hover.
  if (drawer.value < 0.05f && size.y > shell.Px(64.0f)) {
    const f32 pill_w = std::max(std::round(shell.Px(3.0f)), 2.0f);
    const f32 pill_h = std::round(shell.Px(44.0f));
    const f32 pill_x = std::round(shell.Px(2.0f));
    const f32 pill_y = std::round(top + (size.y - pill_h) * 0.5f);
    const bool near_edge = below_title && pointer->x < shell.Px(24.0f);
    const ImU32 pill_col = near_edge ? Color(shell.theme.colors.accent, 0.85f)
                                     : Color(shell.theme.colors.text_muted, 0.34f);
    ImGui::GetForegroundDrawList()->AddRectFilled(
        ImVec2(pill_x, pill_y), ImVec2(pill_x + pill_w, pill_y + pill_h), pill_col, pill_w * 0.5f);
  }
  if ((!drawer_open && drawer.value <= 0.0f) || size.y <= 0.0f) {
    drawer_resizing = false;
    return;
  }

  const f32 x = std::round(-width + (width + gap) * drawer.value);
  BeginBare(kDrawerWindow, ImVec2(x, top), size, ImVec2(gap, gap),
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  const ImVec2 min = ImGui::GetWindowPos();
  DrawGlassSurface(*ImGui::GetWindowDrawList(), min, ImVec2(min.x + size.x, min.y + size.y),
                   shell.Px(geometry.viewport_rounding_px), shell.theme);
  DrawExpandedSidebar(shell, ui, {workspaces, &workspaces[active], &compact_panels},
                      ImVec2(min.x + gap, min.y + gap),
                      ImVec2(size.x - 2.0f * gap, size.y - 2.0f * gap), false);
  if (drawer.value > 0.85f || drawer_resizing) {
    const f32 grab = std::max(std::round(shell.Px(kResizeGrabPx)), 6.0f);
    const f32 inset = shell.Px(geometry.viewport_rounding_px);
    DrawDrawerResizeEdge(shell,
                         {.id = "##left_drawer_resize",
                          .handle_min = ImVec2(min.x + size.x - grab, min.y + inset),
                          .handle_size = ImVec2(grab, std::max(size.y - 2.0f * inset, 1.0f)),
                          .vertical_edge = true,
                          .edge_coord = min.x + size.x,
                          .anchor_coord = gap,
                          .sign = 1.0f,
                          .min_px = min_w,
                          .max_px = max_w},
                         ws_state.compact_left_px, drawer_resizing, drawer_resize_offset);
  }
  ScrollWorkspaces(shell);
  ImGui::End();
}

void EditorShell::Impl::SyncPanelCommands() {
  for (const PanelDesc &panel : panels.Panels()) {
    if (panel.id == "viewport" || !registered_panel_cmds.insert(panel.id).second) {
      continue;
    }
    const std::string id = panel.id;
    const std::string title = panel.title;
    const std::string icon = panel.icon;
    if (id != "console") {
      (void)AddCommand({.id = "panel.toggle." + id,
                        .title = "Toggle " + title,
                        .category = "Panels",
                        .icon = icon,
                        .checked = [this, id](App &) { return IsPanelVisible(id); },
                        .run = [this, id](App &) -> VoidResult {
                          TogglePanel(id);
                          return {};
                        }});
    }
    (void)AddCommand({.id = "panel.compact." + id,
                      .title = "Compact " + title + " to Edge",
                      .category = "Panels",
                      .icon = ICON_LC_PANEL_RIGHT,
                      .checked = [this, id](App &) { return compact_panels.contains(id); },
                      .run = [this, id](App &) -> VoidResult {
                        ToggleCompactPanel(id);
                        return {};
                      }});
    if (panel.collapsible) {
      (void)AddCommand({.id = "panel.collapsible." + id,
                        .title = "Toggle Collapsible: " + title,
                        .category = "Panels",
                        .icon = icon,
                        .checked = [this, id](App &) { return !locked_panels.contains(id); },
                        .run = [this, id](App &) -> VoidResult {
                          if (!locked_panels.erase(id)) {
                            locked_panels.insert(id);
                            hidden_panels.erase(id);
                          }
                          return {};
                        }});
    }
  }
}

void EditorShell::Impl::DrawSideDrawers(const ShellContext &shell, UiFrame &ui, f32 left) {
  const Workspace &ws = workspaces[active];
  const ThemeTokens::Geometry &geometry = shell.theme.geometry;
  const f32 gap = shell.Px(geometry.content_gap_px);
  const f32 top = static_cast<f32>(title_height);
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 bottom_y = display.y - static_cast<f32>(status_height);
  const f32 area_h = std::max(bottom_y - top - gap, 1.0f);
  const std::optional<ImVec2> pointer = Pointer();
  const bool in_v = pointer && pointer->y >= top && pointer->y <= bottom_y;
  const ImGuiContext &g = *context;

  const auto is_window_busy = [&](const char *name) {
    ImGuiWindow *host = ImGui::FindWindowByName(name);
    bool busy = host != nullptr && g.ActiveIdWindow != nullptr &&
                ImGui::IsWindowWithinBeginStackOf(g.ActiveIdWindow, host);
    for (const ImGuiPopupData &popup : g.OpenPopupStack) {
      busy = busy || (host != nullptr && popup.Window != nullptr &&
                      ImGui::IsWindowWithinBeginStackOf(popup.Window, host));
    }
    return busy;
  };

  const auto draw_drawer_contents = [&](const char *bar_id, CompactEdge edge,
                                        const std::vector<const PanelDesc *> &list,
                                        std::string &active_id, ImVec2 min, ImVec2 size) {
    const f32 pad = shell.Px(6.0f);
    ImGui::SetCursorScreenPos(ImVec2(min.x + pad, min.y + pad));
    const PanelDesc *selected = nullptr;
    std::string uncompact_id;
    std::string close_id;
    std::optional<std::pair<std::string, CompactEdge>> move_req;

    constexpr ImGuiTabBarFlags kTabFlags = ImGuiTabBarFlags_AutoSelectNewTabs |
                                           ImGuiTabBarFlags_Reorderable |
                                           ImGuiTabBarFlags_FittingPolicyScroll;
    if (ImGui::BeginTabBar(bar_id, kTabFlags)) {
      for (const PanelDesc *panel : list) {
        bool keep_compact = true;
        const std::string tab_label = panel->title + "###ctab_" + panel->id;
        if (ImGui::BeginTabItem(tab_label.c_str(), &keep_compact)) {
          selected = panel;
          active_id = panel->id;
          ImGui::EndTabItem();
        }
        if (ImGui::BeginPopupContextItem(("##ctab_ctx_" + panel->id).c_str())) {
          if (ImGui::MenuItem("Dock Back to Layout")) {
            uncompact_id = panel->id;
          }
          const CompactEdge other =
              edge == CompactEdge::Right ? CompactEdge::Bottom : CompactEdge::Right;
          if (ImGui::MenuItem(other == CompactEdge::Right ? "Move to Right Edge"
                                                          : "Move to Bottom Edge")) {
            move_req = {panel->id, other};
          }
          ImGui::Separator();
          if (ImGui::MenuItem("Close Panel")) {
            close_id = panel->id;
          }
          ImGui::EndPopup();
        }
        if (!keep_compact) {
          uncompact_id = panel->id;
        }
      }
      if (ImGui::TabItemButton(ICON_LC_PIN "###cdock_pin",
                               ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) {
        if (selected != nullptr) {
          uncompact_id = selected->id;
        } else if (!active_id.empty()) {
          uncompact_id = active_id;
        }
      }
      ImGui::SetItemTooltip("Dock active panel back to layout");
      ImGui::EndTabBar();
    }

    if (selected == nullptr && !list.empty()) {
      selected = list.front();
      active_id = selected->id;
    }
    if (selected != nullptr) {
      const f32 body_y = ImGui::GetCursorScreenPos().y;
      const ImVec2 body(size.x, std::max(min.y + size.y - body_y, 1.0f));
      ImGui::SetCursorScreenPos(ImVec2(min.x, body_y));
      ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
      if (selected->full_bleed) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
      }
      if (ImGui::BeginChild(("##cdrawer_" + selected->id).c_str(), body,
                            ImGuiChildFlags_AlwaysUseWindowPadding)) {
        selected->draw(ui);
      }
      ImGui::EndChild();
      if (selected->full_bleed) {
        ImGui::PopStyleVar();
      }
      ImGui::PopStyleColor();
    }

    if (!uncompact_id.empty()) {
      compact_panels.erase(uncompact_id);
      hidden_panels.erase(uncompact_id);
    } else if (!close_id.empty()) {
      compact_panels.erase(close_id);
      if (IsWorkspacePanel(close_id)) {
        hidden_panels.insert(close_id);
      } else {
        extra_panels.erase(close_id);
      }
    } else if (move_req) {
      compact_panels[move_req->first] = move_req->second;
    }
  };

  // Collect all compacted panels for each edge in deterministic registry order.
  std::vector<const PanelDesc *> right_list;
  std::vector<const PanelDesc *> bottom_list;
  for (const PanelDesc &panel : panels.Panels()) {
    if (const auto it = compact_panels.find(panel.id); it != compact_panels.end()) {
      if (it->second == CompactEdge::Right) {
        right_list.push_back(&panel);
      } else {
        bottom_list.push_back(&panel);
      }
    }
  }

  WorkspaceState &ws_state = StateOf(active);
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    right_drawer_resizing = false;
    bottom_drawer_resizing = false;
  }

  // Right compact drawer.
  if (right_list.empty()) {
    right_drawer_open = false;
    right_drawer_resizing = false;
    right_drawer = Spring{};
  } else {
    const f32 min_w = shell.Px(kMinRightDrawerPx);
    const f32 max_w = std::max(display.x * 0.55f, min_w);
    const f32 base_w = ws_state.compact_right_px > 0.0f ? shell.Px(ws_state.compact_right_px)
                       : ws.right.size_px > 0.0f        ? shell.Px(ws.right.size_px)
                                                        : shell.Px(320.0f);
    const f32 width = std::round(std::clamp(base_w, min_w, max_w));
    const bool near_right = in_v && pointer->x > display.x - shell.Px(24.0f);
    if (!right_drawer_open) {
      right_drawer_open =
          (in_v && pointer->x > display.x - shell.Px(kHoverEdge) && !ImGui::IsAnyMouseDown()) ||
          (near_right && ImGui::IsMouseClicked(ImGuiMouseButton_Left));
      right_drawer_idle = 0.0f;
    } else {
      const bool inside = in_v && pointer->x > display.x - gap - width - shell.Px(4.0f);
      right_drawer_idle = inside || is_window_busy(kRightDrawerWindow) || right_drawer_resizing
                              ? 0.0f
                              : right_drawer_idle + ui.DeltaSeconds();
      right_drawer_open = right_drawer_idle * 1000.0f < geometry.compact_hover_delay_ms;
    }
    right_drawer.Update(right_drawer_open ? 1.0f : 0.0f, MotionDelta());
    if (right_drawer.value < 0.05f && area_h > shell.Px(64.0f)) {
      const f32 pill_w = std::max(std::round(shell.Px(3.0f)), 2.0f);
      const f32 pill_h = std::round(shell.Px(44.0f));
      const f32 pill_x = std::round(display.x - pill_w - shell.Px(2.0f));
      const f32 pill_y = std::round(top + (area_h - pill_h) * 0.5f);
      const ImU32 pill_col = near_right ? Color(shell.theme.colors.accent, 0.85f)
                                        : Color(shell.theme.colors.text_muted, 0.34f);
      ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(pill_x, pill_y),
                                                    ImVec2(pill_x + pill_w, pill_y + pill_h),
                                                    pill_col, pill_w * 0.5f);
    }
    if ((right_drawer_open || right_drawer.value > 0.0f) && area_h > 0.0f) {
      const f32 x = std::round(display.x - (width + gap) * right_drawer.value);
      const ImVec2 size(width, area_h);
      BeginBare(kRightDrawerWindow, ImVec2(x, top), size, ImVec2(0.0f, 0.0f),
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
      const ImVec2 min = ImGui::GetWindowPos();
      DrawGlassSurface(*ImGui::GetWindowDrawList(), min, ImVec2(min.x + size.x, min.y + size.y),
                       shell.Px(geometry.viewport_rounding_px), shell.theme);
      draw_drawer_contents("##right_compact_tabs", CompactEdge::Right, right_list,
                           right_drawer_active, min, size);
      if (right_drawer.value > 0.85f || right_drawer_resizing) {
        const f32 grab = std::max(std::round(shell.Px(kResizeGrabPx)), 6.0f);
        const f32 inset = shell.Px(geometry.viewport_rounding_px);
        DrawDrawerResizeEdge(shell,
                             {.id = "##right_drawer_resize",
                              .handle_min = ImVec2(min.x, min.y + inset),
                              .handle_size = ImVec2(grab, std::max(size.y - 2.0f * inset, 1.0f)),
                              .vertical_edge = true,
                              .edge_coord = min.x,
                              .anchor_coord = display.x - gap,
                              .sign = -1.0f,
                              .min_px = min_w,
                              .max_px = max_w},
                             ws_state.compact_right_px, right_drawer_resizing,
                             right_drawer_resize_offset);
      }
      ImGui::End();
    } else {
      right_drawer_resizing = false;
    }
  }

  // Bottom compact drawer.
  if (bottom_list.empty()) {
    bottom_drawer_open = false;
    bottom_drawer_resizing = false;
    bottom_drawer = Spring{};
  } else {
    const f32 min_h = shell.Px(kMinBottomDrawerPx);
    const f32 max_h = std::max(area_h * 0.65f, min_h);
    const f32 raw_h = ws_state.compact_bottom_px > 0.0f ? shell.Px(ws_state.compact_bottom_px)
                      : ws.bottom.size_px > 0.0f        ? shell.Px(ws.bottom.size_px)
                      : ws.bottom.fraction > 0.0f       ? area_h * ws.bottom.fraction
                                                        : shell.Px(300.0f);
    const f32 height = std::round(std::clamp(raw_h, min_h, max_h));
    const f32 width = std::max(display.x - left - gap, shell.Px(240.0f));
    const bool in_h = pointer && pointer->x >= left && pointer->x <= display.x - gap;
    const bool near_bottom =
        in_h && pointer->y >= bottom_y - shell.Px(24.0f) && pointer->y <= bottom_y + shell.Px(4.0f);
    if (!bottom_drawer_open) {
      bottom_drawer_open = (in_h && pointer->y >= bottom_y - shell.Px(kHoverEdge) &&
                            pointer->y <= bottom_y + shell.Px(4.0f) && !ImGui::IsAnyMouseDown()) ||
                           (near_bottom && ImGui::IsMouseClicked(ImGuiMouseButton_Left));
      bottom_drawer_idle = 0.0f;
    } else {
      const bool inside =
          in_h && pointer->y >= bottom_y - gap - height - shell.Px(4.0f) && pointer->y <= bottom_y;
      bottom_drawer_idle = inside || is_window_busy(kBottomDrawerWindow) || bottom_drawer_resizing
                               ? 0.0f
                               : bottom_drawer_idle + ui.DeltaSeconds();
      bottom_drawer_open = bottom_drawer_idle * 1000.0f < geometry.compact_hover_delay_ms;
    }
    bottom_drawer.Update(bottom_drawer_open ? 1.0f : 0.0f, MotionDelta());
    if (bottom_drawer.value < 0.05f && width > shell.Px(64.0f)) {
      const f32 pill_w = std::round(shell.Px(44.0f));
      const f32 pill_h = std::max(std::round(shell.Px(3.0f)), 2.0f);
      const f32 pill_x = std::round(left + (width - pill_w) * 0.5f);
      const f32 pill_y = std::round(bottom_y - pill_h - shell.Px(2.0f));
      const ImU32 pill_col = near_bottom ? Color(shell.theme.colors.accent, 0.85f)
                                         : Color(shell.theme.colors.text_muted, 0.34f);
      ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(pill_x, pill_y),
                                                    ImVec2(pill_x + pill_w, pill_y + pill_h),
                                                    pill_col, pill_h * 0.5f);
    }
    if ((bottom_drawer_open || bottom_drawer.value > 0.0f) && width > 0.0f) {
      const f32 y = std::round(bottom_y - (height + gap) * bottom_drawer.value);
      const ImVec2 size(width, height);
      BeginBare(kBottomDrawerWindow, ImVec2(left, y), size, ImVec2(0.0f, 0.0f),
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
      const ImVec2 min = ImGui::GetWindowPos();
      DrawGlassSurface(*ImGui::GetWindowDrawList(), min, ImVec2(min.x + size.x, min.y + size.y),
                       shell.Px(geometry.viewport_rounding_px), shell.theme);
      draw_drawer_contents("##bottom_compact_tabs", CompactEdge::Bottom, bottom_list,
                           bottom_drawer_active, min, size);
      if (bottom_drawer.value > 0.85f || bottom_drawer_resizing) {
        const f32 grab = std::max(std::round(shell.Px(kResizeGrabPx)), 6.0f);
        const f32 inset = shell.Px(geometry.viewport_rounding_px);
        DrawDrawerResizeEdge(shell,
                             {.id = "##bottom_drawer_resize",
                              .handle_min = ImVec2(min.x + inset, min.y),
                              .handle_size = ImVec2(std::max(size.x - 2.0f * inset, 1.0f), grab),
                              .vertical_edge = false,
                              .edge_coord = min.y,
                              .anchor_coord = bottom_y - gap,
                              .sign = -1.0f,
                              .min_px = min_h,
                              .max_px = max_h},
                             ws_state.compact_bottom_px, bottom_drawer_resizing,
                             bottom_drawer_resize_offset);
      }
      ImGui::End();
    } else {
      bottom_drawer_resizing = false;
    }
  }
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
  status_height = static_cast<i32>(std::round(kStatusBarHeight * ui_scale));
  border = static_cast<i32>(std::round(kResizeBorder * ui_scale));
  client.clear();
  const ShellContext shell{app, commands, panels, notices, theme.Current(), ui_scale};

  SyncPanelCommands();
  SetReducedMotion(state.reduce_motion);
  notices.Update(ui.DeltaSeconds());
  RunShortcuts(shell);
  SyncGradient();
  DrawTitle(shell);
  const f32 left = DrawSidebar(shell, ui);
  DrawDock(shell, ui, left);
  if (DrawStatusBar(shell, scene, selection, workspaces[active].name, app.Query<LogStore>(),
                    app.Query<GraphicsServices>())
          .toggle_console) {
    TogglePanel("console");
  }
  for (const OverlayDesc &overlay : panels.Overlays())
    overlay.draw(ui);
  DrawDrawer(shell, ui);
  DrawSideDrawers(shell, ui, left);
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
  MOSAIC_TRY(impl->Init(desc.content));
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
