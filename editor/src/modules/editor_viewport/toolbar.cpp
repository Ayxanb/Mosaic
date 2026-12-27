#include "modules/editor_viewport/toolbar.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

#include <IconsLucide.h>

#include <mosaic/app/app.hpp>
#include <mosaic/core/cvar.hpp>

#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

// Pixels at a UI scale of 1.
constexpr f32 kButton = 28.0f;
constexpr f32 kPadding = 4.0f;
constexpr f32 kGroupGap = 9.0f;
constexpr f32 kShadingWidth = 148.0f;

struct Pill {
  ImDrawList &draw_list;
  const ThemeTokens &theme;
  f32 scale;
  ImVec2 cursor;
  bool tips_below = false; ///< For a pill at the top of its picture.

  /// Nearly opaque: a glass card would blur what lies under the panels, not the picture.
  void Background(ImVec2 min, ImVec2 max) const {
    glm::vec4 surface = theme.glass_overlays.surface;
    surface.a = std::max(surface.a, 0.9f);
    const f32 rounding = 0.5f * (max.y - min.y);
    draw_list.AddRectFilled(min, max, Color(surface), rounding);
    draw_list.AddRect(min, max, Color(theme.glass_overlays.border), rounding);
  }

  [[nodiscard]] ImU32 Color(glm::vec4 color, f32 alpha = 1.0f) const {
    color.a *= alpha;
    return ImGui::GetColorU32(ToImVec4(color));
  }

  /// An item of the pill, `width` wide, filled while active or hovered.
  bool Item(const char *id, f32 width, bool active, const std::string &tooltip,
            bool paint_active = true) {
    const ImVec2 size(width * scale, kButton * scale);
    ImGui::SetCursorScreenPos(cursor);
    const bool clicked = ImGui::InvisibleButton(id, size);
    const ImGuiID item_id = ImGui::GetItemID();
    const bool hovered = ImGui::IsItemHovered();
    const f32 hover_t = AnimFloat(item_id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
    const f32 active_t = AnimFloat(item_id ^ 0xc2b2ae35u, active ? 1.0f : 0.0f, kSelectSpeed);
    const ImVec2 end(cursor.x + size.x, cursor.y + size.y);
    if (paint_active && active_t > 0.01f) {
      draw_list.AddRectFilled(cursor, end, Color(theme.colors.accent, 0.28f * active_t),
                              0.5f * size.y);
    }
    if (hover_t > 0.01f) {
      draw_list.AddRectFilled(
          cursor, end, Color(theme.colors.accent, 0.13f * hover_t * (1.0f - 0.5f * active_t)),
          0.5f * size.y);
    }
    // Beside the pill, not over its other items.
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
      const f32 y = tips_below ? cursor.y + size.y + 10.0f * scale : cursor.y - 10.0f * scale;
      ImGui::SetNextWindowPos({cursor.x + 0.5f * size.x, y}, ImGuiCond_Always,
                              {0.5f, tips_below ? 0.0f : 1.0f});
      ImGui::SetTooltip("%s", tooltip.c_str());
    }
    cursor.x += size.x;
    return clicked;
  }

  bool Icon(const char *id, const char *glyph, bool active, const std::string &tooltip,
            bool paint_active = true) {
    const ImVec2 at = cursor;
    const bool clicked = Item(id, kButton, active, tooltip, paint_active);
    const f32 active_t =
        AnimFloat(ImGui::GetItemID() ^ 0xc2b2ae35u, active ? 1.0f : 0.0f, kSelectSpeed);
    const ImVec2 extent = ImGui::CalcTextSize(glyph);
    const ImVec4 ink = LerpColor(theme.colors.text_primary, theme.colors.accent, active_t);
    draw_list.AddText({std::floor(at.x + 0.5f * (kButton * scale - extent.x)),
                       std::floor(at.y + 0.5f * (kButton * scale - extent.y))},
                      ImGui::GetColorU32(ink), glyph);
    return clicked;
  }

  void Separator() {
    const f32 x = cursor.x + 0.5f * kGroupGap * scale;
    draw_list.AddLine({x, cursor.y + 6.0f * scale}, {x, cursor.y + (kButton - 6.0f) * scale},
                      Color(theme.glass_overlays.border), 1.0f);
    cursor.x += kGroupGap * scale;
  }
};

/// `text`, and the shortcut of the command that does the same.
[[nodiscard]] std::string Tip(const CommandRegistry &commands, const char *text,
                              std::string_view command) {
  const CommandDesc *const found = commands.Find(command);
  return found != nullptr && found->shortcut
             ? std::format("{} ({})", text, FormatKeyChord(*found->shortcut))
             : std::string(text);
}

void Switch(const char *label, cvar::ICVar &variable) {
  const bool on = variable.AsF64() != 0.0;
  if (ImGui::MenuItem(label, nullptr, on)) {
    (void)variable.SetF64(on ? 0.0 : 1.0); // a bool that is not read-only takes both
  }
}

} // namespace

ScreenRect DrawToolbar(const ToolbarContext &context, ImVec2 bottom_center, f32 opacity, f32 scale,
                       ShadingMode &shading) {
  const auto &[theme, shared, commands, gizmo, sky, icons, free_camera, toggle_free_camera] =
      context;
  // An open list of shading modes keeps its pill.
  const bool listing = ImGui::IsPopupOpen("shading");
  if (listing) {
    opacity = 1.0f;
  }
  if (opacity <= 0.0f) {
    return {};
  }
  const f32 eased = EaseOutCubic(opacity);
  const f32 slide_y = std::round((1.0f - eased) * 8.0f * scale);
  const f32 width = (6.0f * kButton + 3.0f * kGroupGap + kShadingWidth + 2.0f * kPadding) * scale;
  const f32 height = (kButton + 2.0f * kPadding) * scale;
  const ImVec2 min(std::round(bottom_center.x - 0.5f * width),
                   std::round(bottom_center.y - height) + slide_y);
  const ImVec2 max(min.x + width, min.y + height);

  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.01f, eased));
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  Pill pill{draw_list, theme, scale, {min.x + kPadding * scale, min.y + kPadding * scale}};
  pill.Background(min, max);

  // Smoothly gliding segmented pill indicator behind Translate / Rotate / Scale.
  const f32 mode_idx = gizmo.mode == GizmoMode::Translate ? 0.0f
                       : gizmo.mode == GizmoMode::Rotate  ? 1.0f
                                                          : 2.0f;
  const f32 seg_pos = AnimFloat(ImGui::GetID("##gizmo_seg"), mode_idx, kSelectSpeed * 1.4f);
  const f32 btn_px = kButton * scale;
  const ImVec2 seg_min(pill.cursor.x + seg_pos * btn_px, pill.cursor.y);
  const ImVec2 seg_max(seg_min.x + btn_px, seg_min.y + btn_px);
  draw_list.AddRectFilled(seg_min, seg_max, pill.Color(theme.colors.accent, 0.28f), 0.5f * btn_px);
  draw_list.AddRect(seg_min, seg_max, pill.Color(theme.colors.accent, 0.42f), 0.5f * btn_px);

  if (pill.Icon("translate", ICON_LC_MOVE, gizmo.mode == GizmoMode::Translate,
                Tip(commands, "Move", "gizmo.translate"), false)) {
    gizmo.mode = GizmoMode::Translate;
  }
  if (pill.Icon("rotate", ICON_LC_ROTATE_3D, gizmo.mode == GizmoMode::Rotate,
                Tip(commands, "Rotate", "gizmo.rotate"), false)) {
    gizmo.mode = GizmoMode::Rotate;
  }
  if (pill.Icon("scale", ICON_LC_SCALE_3D, gizmo.mode == GizmoMode::Scale,
                Tip(commands, "Scale", "gizmo.scale"), false)) {
    gizmo.mode = GizmoMode::Scale;
  }
  pill.Separator();
  if (pill.Icon("space", gizmo.local ? ICON_LC_BOX : ICON_LC_GLOBE, false,
                Tip(commands, gizmo.local ? "Local axes" : "World axes", "gizmo.space"))) {
    gizmo.local = !gizmo.local;
  }
  if (pill.Icon("snap", ICON_LC_MAGNET, gizmo.snap, Tip(commands, "Snapping", "snap.toggle"))) {
    gizmo.snap = !gizmo.snap;
  }
  pill.Separator();
  if (pill.Icon("free_cam", ICON_LC_NAVIGATION, free_camera,
                Tip(commands, "Free camera", "viewport.free_camera")) &&
      toggle_free_camera != nullptr) {
    *toggle_free_camera = true;
  }
  pill.Separator();

  const ImVec2 at = pill.cursor;
  if (pill.Item("mode", kShadingWidth, listing, "How the view shows the scene")) {
    ImGui::OpenPopup("shading");
  }
  const std::string_view name = ShadingModeName(shading);
  const f32 line = ImGui::GetTextLineHeight();
  const f32 text_y = at.y + 0.5f * (kButton * scale - line);
  draw_list.AddText({at.x + 10.0f * scale, text_y}, pill.Color(theme.colors.text_primary),
                    name.data(), name.data() + name.size());
  draw_list.AddText({at.x + (kShadingWidth - 20.0f) * scale, text_y},
                    pill.Color(theme.colors.text_muted), ICON_LC_CHEVRON_UP);
  ImGui::PopStyleVar();

  ImGui::SetNextWindowPos({at.x + 0.5f * kShadingWidth * scale, min.y - 4.0f * scale},
                          ImGuiCond_Always, {0.5f, 1.0f});
  if (ImGui::BeginPopup("shading")) {
    for (const ShadingMode mode : kShadingModes) {
      const bool supported = shared.Supports(mode);
      if (ImGui::Selectable(ShadingModeName(mode).data(), shading == mode,
                            supported ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled,
                            {kShadingWidth * scale, 0.0f})) {
        shading = mode;
      }
      if (!supported) {
        ImGui::SetItemTooltip("This graphics device cannot draw lines");
      }
    }
    ImGui::Separator();
    // Of all views.
    Switch("Sky", sky);
    Switch("Icons", icons);
    ImGui::EndPopup();
  }
  return {min, max};
}

ScreenRect DrawPlayBar(App &app, const CommandRegistry &commands, const ThemeTokens &theme,
                       PlayMode play, ImVec2 top_center, f32 scale) {
  if (commands.Find("play.stop") == nullptr) {
    return {};
  }
  const f32 enter_t = AnimFloat(ImGui::GetID("##play_bar_enter"), 1.0f, kOverlaySpeed, 0.0f);
  const f32 eased = EaseOutCubic(enter_t);
  const f32 slide_y = -std::round((1.0f - eased) * 10.0f * scale);
  const bool has_cam_toggle = commands.Find("viewport.game_camera") != nullptr;
  const f32 buttons = has_cam_toggle ? 4.0f : 3.0f;
  const f32 extra_gap = has_cam_toggle ? kGroupGap : 0.0f;
  const f32 width = (buttons * kButton + extra_gap + 2.0f * kPadding) * scale;
  const f32 height = (kButton + 2.0f * kPadding) * scale;
  const ImVec2 min(std::round(top_center.x - 0.5f * width), std::round(top_center.y) + slide_y);
  const ImVec2 max(min.x + width, min.y + height);
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.05f, eased));
  Pill pill{*ImGui::GetWindowDrawList(),
            theme,
            scale,
            {min.x + kPadding * scale, min.y + kPadding * scale},
            true};
  pill.Background(min, max);

  const bool paused = play == PlayMode::Paused;
  const char *chosen = nullptr;
  if (pill.Icon("play_pause", paused ? ICON_LC_PLAY : ICON_LC_PAUSE, false,
                Tip(commands, paused ? "Resume" : "Pause", "play.pause"))) {
    chosen = "play.pause";
  }
  ImGui::BeginDisabled(!paused);
  if (pill.Icon("play_step", ICON_LC_STEP_FORWARD, false,
                Tip(commands, "Single step", "play.step"))) {
    chosen = "play.step";
  }
  ImGui::EndDisabled();
  if (pill.Icon("play_stop", ICON_LC_SQUARE, false, Tip(commands, "Stop", "play.stop"))) {
    chosen = "play.stop";
  }
  if (has_cam_toggle) {
    pill.Separator();
    const CommandDesc *cam_cmd = commands.Find("viewport.game_camera");
    const bool active = cam_cmd->checked && cam_cmd->checked(app);
    if (pill.Icon("play_cam", ICON_LC_VIDEO, active,
                  Tip(commands, active ? "Using game camera" : "Using editor camera",
                      "viewport.game_camera"))) {
      chosen = "viewport.game_camera";
    }
  }
  ImGui::PopStyleVar();
  if (chosen != nullptr) {
    const VoidResult ran = commands.Run(app, chosen);
    if (Notifications *notices = app.Query<Notifications>(); !ran && notices != nullptr) {
      notices->Post(chosen, NoticeLevel::Error, "The command failed", ran.error().message);
    }
  }
  return {min, max};
}

} // namespace mosaic::editor
