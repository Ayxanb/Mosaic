#include "modules/editor_shell/title_bar.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include <IconsLucide.h>
#include <glm/vec3.hpp>
#include <imgui.h>

#include "host/ui_registry.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kToggleWidth = 34.0f;
constexpr f32 kWindowButtonWidth = 44.0f;
constexpr f32 kHoverInset = 3.0f;
constexpr f32 kPillHeight = 24.0f;
constexpr f32 kPillPadding = 14.0f;
constexpr f32 kPillMinWidth = 240.0f;
constexpr f32 kDirtyRadius = 3.5f;
constexpr f32 kPlayButtonWidth = 32.0f;

[[nodiscard]] PixelRect Pixels(ImVec2 min, ImVec2 max) {
  return {static_cast<i32>(min.x), static_cast<i32>(min.y), static_cast<i32>(std::ceil(max.x)),
          static_cast<i32>(std::ceil(max.y))};
}

struct TitleButtonLook {
  bool closes = false;              ///< Red under the mouse.
  const glm::vec4 *color = nullptr; ///< Of the glyph; null is that of text.
};

/// A button whose whole rectangle takes the click while only an inset of it is painted.
[[nodiscard]] bool TitleButton(const ShellContext &context, const char *id, const char *icon,
                               ImVec2 min, ImVec2 size, std::vector<PixelRect> &client,
                               TitleButtonLook look = {}) {
  ImGui::SetCursorScreenPos(min);
  const bool pressed = ImGui::InvisibleButton(id, size);
  const ImGuiID item_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const ImVec2 max(min.x + size.x, min.y + size.y);
  client.push_back(Pixels(min, max));

  const ThemeTokens &theme = context.theme;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 hover_t = AnimFloat(item_id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
  const f32 press_t =
      AnimFloat(item_id ^ 0x85ebca6bu, (hovered && held) ? 1.0f : 0.0f, kPressSpeed);

  ImVec4 ink = ToImVec4(look.color != nullptr ? *look.color : theme.colors.text_primary);
  if (hover_t > 0.01f) {
    const f32 inset = context.Px(kHoverInset);
    ImU32 fill = 0u;
    if (look.closes) {
      fill = WithAlphaU32(theme.colors.danger, theme.colors.danger.a * hover_t);
      const glm::vec4 contrast(glm::vec3(theme.glass_overlays.surface), 1.0f);
      ink = LerpColor(theme.colors.text_primary, contrast, hover_t);
    } else {
      const ImVec4 hover_col = LerpColor(ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered),
                                         ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive), press_t);
      fill = MultiplyAlpha(ImGui::ColorConvertFloat4ToU32(hover_col), hover_t);
    }
    draw_list.AddRectFilled(ImVec2(min.x + inset, min.y + inset),
                            ImVec2(max.x - inset, max.y - inset), fill,
                            ImGui::GetStyle().FrameRounding);
  }
  CenteredText(draw_list, min, max, ImGui::GetColorU32(ink), icon);
  return pressed;
}

/// Play or stop, which never moves, and to its left what a scene that plays can be told. Ends at
/// `right`; returns its left edge.
[[nodiscard]] f32 DrawPlayButtons(const ShellContext &context, PlayMode play, f32 right,
                                  TitleBarActions &actions, std::vector<PixelRect> &client) {
  if (context.commands.Find("play.toggle") == nullptr)
    return right;
  const ThemeTokens::Colors &colors = context.theme.colors;
  const bool playing = play != PlayMode::Editing;
  const ImVec2 size(context.Px(kPlayButtonWidth), context.Px(kTitleBarHeight));
  f32 x = right;
  const auto button = [&](const char *command, const char *icon, const char *name,
                          const glm::vec4 *color = nullptr) {
    const CommandDesc *const found = context.commands.Find(command);
    if (found == nullptr)
      return;
    x -= size.x;
    ImGui::BeginDisabled(!context.commands.IsEnabled(context.app, command));
    if (TitleButton(context, command, icon, ImVec2(x, 0.0f), size, client, {.color = color}))
      actions.run_command = command;
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s  %s", name, ShortcutText(found).c_str());
  };
  button("play.toggle", playing ? ICON_LC_SQUARE : ICON_LC_PLAY, playing ? "Stop" : "Play",
         playing ? &colors.danger : &colors.success);
  const f32 presence = Presence(ImGui::GetID("##playing"), playing);
  if (presence <= 0.0f)
    return x;
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * presence);
  const bool paused = play == PlayMode::Paused;
  button("play.step", ICON_LC_STEP_FORWARD, "Single step");
  button("play.pause", paused ? ICON_LC_PLAY : ICON_LC_PAUSE, paused ? "Resume" : "Pause",
         paused ? &colors.warning : nullptr);
  const CommandDesc *const camera = context.commands.Find("viewport.game_camera");
  const bool game_camera = camera != nullptr && camera->checked && camera->checked(context.app);
  button("viewport.game_camera", ICON_LC_VIDEO, game_camera ? "Game camera" : "Editor camera",
         game_camera ? &colors.accent : &colors.text_muted);
  ImGui::PopStyleVar();
  return x;
}

void DrawPill(const ShellContext &context, const TitleBarModel &model, f32 width, f32 side,
              TitleBarActions &actions, std::vector<PixelRect> &client) {
  const std::string_view project = model.project.empty() ? "No project" : model.project;
  const std::string_view separator = "  /  ";
  const auto measure = [](std::string_view text) {
    return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
  };
  const f32 dot_space = model.dirty ? context.Px(kDirtyRadius * 2.0f + 8.0f) : 0.0f;
  constexpr std::string_view icon = ICON_LC_SEARCH "  ";
  const f32 text_width =
      measure(icon) + measure(project) + measure(separator) + measure(model.scene) + dot_space;
  // Centered in the window, so it may only be as wide as the wider side leaves on both.
  const f32 room = width - 2.0f * side;
  const f32 pill_width = std::min(
      std::max(text_width + context.Px(2.0f * kPillPadding), context.Px(kPillMinWidth)), room);
  if (pill_width < context.Px(2.0f * kPillPadding))
    return;
  const f32 pill_height = context.Px(kPillHeight);
  const ImVec2 min(std::floor((width - pill_width) * 0.5f),
                   std::floor((context.Px(kTitleBarHeight) - pill_height) * 0.5f));
  const ImVec2 max(min.x + pill_width, min.y + pill_height);

  ImGui::SetCursorScreenPos(min);
  actions.open_palette = ImGui::InvisibleButton("##pill", ImVec2(pill_width, pill_height));
  const ImGuiID pill_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  client.push_back(Pixels(min, max));
  const CommandDesc *palette = context.commands.Find("palette.open");
  const std::string palette_shortcut = ShortcutText(palette);
  ImGui::SetItemTooltip("Command palette  %s", palette_shortcut.c_str());

  const f32 hover_t = AnimFloat(pill_id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
  const ThemeTokens &theme = context.theme;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 rounding = pill_height * 0.5f;
  draw_list.AddRectFilled(min, max, Color(theme.glass_overlays.surface), rounding);
  if (hover_t > 0.01f) {
    draw_list.AddRectFilled(
        min, max, MultiplyAlpha(ImGui::GetColorU32(ImGuiCol_ButtonHovered), hover_t), rounding);
  }
  const ImVec4 border_col =
      LerpColor(ImVec4(theme.glass_overlays.border.r, theme.glass_overlays.border.g,
                       theme.glass_overlays.border.b, theme.glass_overlays.border.a),
                WithAlpha(theme.colors.accent, 0.45f), hover_t);
  draw_list.AddRect(min, max, ImGui::ColorConvertFloat4ToU32(border_col), rounding);

  const f32 padding = context.Px(kPillPadding);
  f32 right_limit = max.x - padding;
  if (!palette_shortcut.empty() &&
      pill_width >= text_width + context.Px(2.0f * kPillPadding + 64.0f)) {
    const f32 badge_w =
        DrawKeycapBadge(draw_list, ImVec2(max.x - context.Px(8.0f), (min.y + max.y) * 0.5f),
                        palette_shortcut, theme, context.scale, 0.65f + 0.35f * hover_t);
    right_limit = max.x - context.Px(14.0f) - badge_w;
  }

  const f32 text_y = std::floor((min.y + max.y - ImGui::GetFontSize()) * 0.5f);
  f32 x = std::floor(std::max(min.x + padding, (min.x + right_limit - text_width) * 0.5f));
  draw_list.PushClipRect(ImVec2(min.x + padding, min.y), ImVec2(right_limit, max.y), true);
  const auto write = [&](std::string_view text, const glm::vec4 &color) {
    draw_list.AddText(ImVec2(x, text_y), Color(color), text.data(), text.data() + text.size());
    x += measure(text);
  };
  write(icon, theme.colors.text_muted);
  write(project, theme.colors.text_muted);
  write(separator, theme.colors.text_muted);
  write(model.scene, theme.colors.text_primary);
  if (model.dirty) {
    const ImVec2 center(x + context.Px(8.0f + kDirtyRadius), std::floor((min.y + max.y) * 0.5f));
    draw_list.AddCircleFilled(center, context.Px(kDirtyRadius), Color(theme.colors.warning));
  }
  draw_list.PopClipRect();
}

} // namespace

TitleBarActions DrawTitleBar(const ShellContext &context, const TitleBarModel &model,
                             std::vector<PixelRect> &client) {
  TitleBarActions actions;
  const f32 width = ImGui::GetMainViewport()->Size.x;
  const f32 height = context.Px(kTitleBarHeight);
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
  ImGui::Begin("##shell_title", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
  ImGui::PopStyleVar(3);

  // The toggle sits above the middle of the rail.
  const f32 toggle_width = context.Px(kToggleWidth);
  const f32 toggle_x = std::max(
      0.0f, std::floor((context.Px(context.theme.geometry.sidebar_rail_px) - toggle_width) * 0.5f));
  actions.toggle_sidebar = TitleButton(
      context, "##sidebar", model.sidebar_expanded ? ICON_LC_PANEL_LEFT_CLOSE : ICON_LC_PANEL_LEFT,
      ImVec2(toggle_x, 0.0f), ImVec2(toggle_width, height), client);
  ImGui::SetItemTooltip("Toggle sidebar  %s",
                        ShortcutText(context.commands.Find("sidebar.toggle")).c_str());

  const auto command_item = [&](const char *id, const char *fallback = nullptr) {
    const CommandDesc *cmd = context.commands.Find(id);
    if (!cmd) {
      return;
    }
    const bool enabled = context.commands.IsEnabled(context.app, id);
    const bool checked = cmd->checked && cmd->checked(context.app);
    const std::string shortcut = ShortcutText(cmd);
    const char *label = fallback ? fallback : cmd->title.c_str();
    if (ImGui::MenuItem(label, shortcut.empty() ? nullptr : shortcut.c_str(), checked, enabled)) {
      actions.run_command = id;
    }
    if (!enabled &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal |
                             ImGuiHoveredFlags_Stationary))
      ImGui::SetTooltip("%s", context.commands.WhyDisabled(context.app, id).c_str());
  };

  f32 menu_x = toggle_x + toggle_width + context.Px(4.0f);
  const auto menu_button = [&](const char *label, const char *popup_id, auto &&populate) {
    const f32 text_w = ImGui::CalcTextSize(label).x;
    const f32 btn_w = text_w + context.Px(14.0f);
    const ImVec2 min(menu_x, context.Px(4.0f));
    const ImVec2 max(menu_x + btn_w, height - context.Px(4.0f));
    ImGui::SetCursorScreenPos(min);
    const bool pressed = ImGui::InvisibleButton(popup_id, ImVec2(btn_w, max.y - min.y));
    const ImGuiID menu_id = ImGui::GetItemID();
    const bool open = ImGui::IsPopupOpen(popup_id);
    const bool hovered = ImGui::IsItemHovered();
    client.push_back(Pixels(min, max));
    const f32 hover_t =
        AnimFloat(menu_id ^ 0x9e3779b9u, (hovered || open) ? 1.0f : 0.0f, kHoverSpeed);
    const f32 open_t = AnimFloat(menu_id ^ 0x85ebca6bu, open ? 1.0f : 0.0f, kPressSpeed);
    if (hover_t > 0.01f) {
      const ImVec4 col = LerpColor(ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered),
                                   ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive), open_t);
      ImGui::GetWindowDrawList()->AddRectFilled(
          min, max, MultiplyAlpha(ImGui::ColorConvertFloat4ToU32(col), hover_t),
          ImGui::GetStyle().FrameRounding);
    }
    CenteredText(*ImGui::GetWindowDrawList(), min, max, Color(context.theme.colors.text_primary),
                 label);
    if (pressed) {
      ImGui::OpenPopup(popup_id);
    }
    ImGui::SetNextWindowPos(ImVec2(min.x, height), ImGuiCond_Always);
    if (ImGui::BeginPopup(popup_id)) {
      populate();
      ImGui::EndPopup();
    }
    menu_x += btn_w + context.Px(2.0f);
  };

  menu_button("File", "##menu_file", [&] {
    command_item("project.new");
    command_item("project.open");
    command_item("project.close");
    if (context.commands.Find("code.settings") != nullptr) {
      ImGui::Separator();
      command_item("code.settings");
    }
    ImGui::Separator();
    command_item("scene.new");
    command_item("scene.open");
    command_item("scene.save");
    command_item("scene.save_as");
    ImGui::Separator();
    if (ImGui::MenuItem("Exit")) {
      actions.close = true;
    }
  });
  menu_button("Edit", "##menu_edit", [&] {
    command_item("edit.undo");
    command_item("edit.redo");
    ImGui::Separator();
    command_item("edit.cut");
    command_item("edit.copy");
    command_item("edit.paste");
    command_item("edit.duplicate");
    command_item("edit.delete");
    ImGui::Separator();
    command_item("edit.select_all");
  });
  menu_button("Create", "##menu_create", [&] {
    for (const CommandDesc &cmd : context.commands.All()) {
      if (cmd.category == "Create") {
        command_item(cmd.id.c_str());
      }
    }
  });
  menu_button("Code", "##menu_code", [&] {
    command_item("code.new_module");
    command_item("code.new_cpp_file");
    command_item("code.modules");
    ImGui::Separator();
    command_item("code.open_project");
    command_item("game.build");
    command_item("game.reload");
    command_item("game.output");
    ImGui::Separator();
    command_item("code.init_project");
    command_item("code.settings");
  });
  menu_button("View", "##menu_view", [&] {
    for (const Workspace &ws : model.workspaces) {
      const std::string id = "workspace." + ws.id;
      command_item(id.c_str());
    }
    command_item("layout.save_as");
    command_item("layout.delete");
    ImGui::Separator();
    command_item("viewport.split");
    command_item("viewport.focus");
    command_item("viewport.free_camera");
    command_item("viewport.game_camera");
    ImGui::Separator();
    command_item("view.zen_focus");
    command_item("panel.maximize");
    command_item("sidebar.toggle");
    command_item("sidebar.compact");
    command_item("panels.compact_right");
    command_item("panels.compact_bottom");
    command_item("panels.restore_all");
    command_item("layout.reset");
    ImGui::Separator();
    command_item("view.status_bar");
    command_item("view.reduce_motion");
    if (context.commands.Find("theme.studio") != nullptr) {
      ImGui::Separator();
      command_item("theme.studio");
    }
  });
  menu_button("Window", "##menu_window", [&] {
    for (const PanelDesc &panel : context.panels.Panels()) {
      const bool visible = model.is_panel_visible ? model.is_panel_visible(panel.id) : false;
      if (ImGui::MenuItem(panel.title.c_str(), nullptr, visible)) {
        actions.toggle_panel = panel.id;
      }
    }
    ImGui::Separator();
    command_item("palette.open");
    command_item("console.clear");
  });
  menu_button("Help", "##menu_help", [&] {
    command_item("palette.open");
    command_item("keys.edit");
    ImGui::Separator();
    ImGui::MenuItem("Mosaic Editor 0.1.0 (SDK 0.2.0)", nullptr, false, false);
  });

  const f32 button = context.Px(kWindowButtonWidth);
  const ImVec2 size(button, height);
  actions.close =
      actions.close || TitleButton(context, "##close", ICON_LC_X, ImVec2(width - button, 0.0f),
                                   size, client, {.closes = true});
  actions.toggle_maximize =
      TitleButton(context, "##maximize", model.maximized ? ICON_LC_COPY : ICON_LC_SQUARE,
                  ImVec2(width - 2.0f * button, 0.0f), size, client);
  actions.minimize = TitleButton(context, "##minimize", ICON_LC_MINUS,
                                 ImVec2(width - 3.0f * button, 0.0f), size, client);
  const f32 play_x = DrawPlayButtons(context, model.play, width - 3.0f * button - context.Px(12.0f),
                                     actions, client);

  const f32 side = std::max(menu_x, width - play_x) + context.Px(12.0f);
  DrawPill(context, model, width, side, actions, client);
  ImGui::End();
  return actions;
}

} // namespace mosaic::editor
