#include "modules/editor_shell/drawer.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>

#include <imgui_internal.h>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

// Lengths at a UI scale of 1.
constexpr f32 kReach = 8.0f;         // from the edge, where resting opens a drawer
constexpr f32 kNear = 24.0f;         // from the edge, where its handle lights up
constexpr f32 kHandle = 44.0f;       // length of the handle
constexpr f32 kGrab = 7.0f;          // width of the strip that resizes
constexpr f32 kTolerance = 4.0f;     // that the mouse may be outside
constexpr f32 kDwellSeconds = 0.12f; // passing the edge on the way elsewhere opens nothing

// Whether a popup, such as a menu, or an item held since it was pressed there needs the window.
[[nodiscard]] bool IsBusy(const char *name) {
  ImGuiWindow *const host = ImGui::FindWindowByName(name);
  if (host == nullptr)
    return false;
  const ImGuiContext &g = *ImGui::GetCurrentContext();
  const auto within = [host](ImGuiWindow *window) {
    return window != nullptr && ImGui::IsWindowWithinBeginStackOf(window, host);
  };
  return within(g.ActiveIdWindow) ||
         std::ranges::any_of(g.OpenPopupStack,
                             [&](const ImGuiPopupData &popup) { return within(popup.Window); });
}

} // namespace

bool BeginDrawer(const ShellContext &context, const DrawerDesc &desc, Drawer &drawer,
                 std::optional<ImVec2> pointer, f32 delta_seconds) {
  const bool upright = desc.edge != Edge::Bottom;
  const f32 gap = context.Px(context.theme.geometry.content_gap_px);
  const ImVec2 middle((desc.min.x + desc.max.x) * 0.5f, (desc.min.y + desc.max.y) * 0.5f);

  f32 distance = FLT_MAX; // of the mouse from the edge
  bool at_handle = false;
  if (pointer) {
    const f32 along = upright ? pointer->y : pointer->x;
    if (along >= (upright ? desc.min.y : desc.min.x) &&
        along <= (upright ? desc.max.y : desc.max.x)) {
      distance = desc.edge == Edge::Left    ? pointer->x - desc.min.x
                 : desc.edge == Edge::Right ? desc.max.x - pointer->x
                                            : desc.max.y - pointer->y;
      if (distance < -context.Px(kTolerance))
        distance = FLT_MAX;
      at_handle = distance < context.Px(kNear) &&
                  std::abs(along - (upright ? middle.y : middle.x)) < context.Px(kHandle);
    }
  }

  if (!drawer.open) {
    const bool free = !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
    const bool resting = free && distance < context.Px(kReach) && !ImGui::IsAnyMouseDown();
    drawer.dwell = resting ? drawer.dwell + delta_seconds : 0.0f;
    drawer.open = drawer.dwell >= kDwellSeconds || (free && desc.handle && at_handle &&
                                                    ImGui::IsMouseClicked(ImGuiMouseButton_Left));
    drawer.idle = 0.0f;
  } else {
    const bool inside = distance < gap + desc.size + context.Px(kTolerance);
    drawer.idle =
        inside || drawer.drag.active || IsBusy(desc.window) ? 0.0f : drawer.idle + delta_seconds;
    drawer.open = drawer.idle * 1000.0f < context.theme.geometry.compact_hover_delay_ms;
    drawer.dwell = 0.0f;
  }
  drawer.slide.Update(drawer.open ? 1.0f : 0.0f, MotionDelta());

  const ImVec2 size = upright ? ImVec2(desc.size, desc.max.y - desc.min.y - gap)
                              : ImVec2(desc.max.x - desc.min.x - gap, desc.size);
  if (desc.handle && drawer.slide.value < 0.05f) {
    const f32 thick = std::max(std::round(context.Px(3.0f)), 2.0f);
    const f32 length = std::round(context.Px(kHandle));
    const f32 inset = std::round(context.Px(2.0f));
    const ImVec2 extent = upright ? ImVec2(thick, length) : ImVec2(length, thick);
    const ImVec2 min(desc.edge == Edge::Left    ? desc.min.x + inset
                     : desc.edge == Edge::Right ? desc.max.x - inset - thick
                                                : std::round(middle.x - length * 0.5f),
                     upright ? std::round(middle.y - length * 0.5f) : desc.max.y - inset - thick);
    const ThemeTokens::Colors &colors = context.theme.colors;
    ImGui::GetBackgroundDrawList()->AddRectFilled(min, ImVec2(min.x + extent.x, min.y + extent.y),
                                                  distance < context.Px(kNear)
                                                      ? Color(colors.accent, 0.85f)
                                                      : Color(colors.text_muted, 0.34f),
                                                  thick * 0.5f);
  }
  if ((!drawer.open && drawer.slide.value <= 0.0f) || size.x < 1.0f || size.y < 1.0f) {
    drawer.drag.active = false;
    return false;
  }

  const f32 out = std::round((desc.size + gap) * drawer.slide.value);
  const ImVec2 pos(desc.edge == Edge::Left    ? desc.min.x - desc.size + out
                   : desc.edge == Edge::Right ? desc.max.x - out
                                              : desc.min.x,
                   upright ? desc.min.y : desc.max.y - out);
  BeginBare(desc.window, pos, size, ImVec2(desc.padding, desc.padding),
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  DrawGlassSurface(*ImGui::GetWindowDrawList(), pos, ImVec2(pos.x + size.x, pos.y + size.y),
                   context.Px(context.theme.geometry.viewport_rounding_px), context.theme);
  return true;
}

void EndDrawer(const ShellContext &context, const DrawerDesc &desc, Drawer &drawer) {
  if (desc.user_size != nullptr && (drawer.slide.value > 0.85f || drawer.drag.active)) {
    const ThemeTokens::Geometry &geometry = context.theme.geometry;
    const f32 gap = context.Px(geometry.content_gap_px);
    const f32 grab = std::max(std::round(context.Px(kGrab)), 6.0f);
    const f32 inset = context.Px(geometry.viewport_rounding_px);
    const ImVec2 min = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const bool upright = desc.edge != Edge::Bottom;
    const f32 right = min.x + size.x;
    ResizeEdge edge{
        .id = "##resize",
        .edge = desc.edge,
        .min = upright ? ImVec2(desc.edge == Edge::Left ? right - grab : min.x, min.y + inset)
                       : ImVec2(min.x + inset, min.y),
        .size = upright ? ImVec2(grab, std::max(size.y - 2.0f * inset, 1.0f))
                        : ImVec2(std::max(size.x - 2.0f * inset, 1.0f), grab),
        .free_edge = desc.edge == Edge::Left    ? right
                     : desc.edge == Edge::Right ? min.x
                                                : min.y,
        .fixed_edge = desc.edge == Edge::Left    ? desc.min.x + gap
                      : desc.edge == Edge::Right ? desc.max.x - gap
                                                 : desc.max.y - gap,
        .smallest = desc.smallest,
        .largest = desc.largest};
    DrawResizeEdge(context, edge, *desc.user_size, drawer.drag);
  }
  ImGui::End();
}

void DrawResizeEdge(const ShellContext &context, const ResizeEdge &spec, f32 &user_size,
                    EdgeDrag &drag) {
  if (spec.size.x < 1.0f || spec.size.y < 1.0f) {
    drag.active = false;
    return;
  }
  const bool upright = spec.edge != Edge::Bottom;
  const f32 sign = spec.edge == Edge::Left ? 1.0f : -1.0f; // which way it grows
  ImGui::SetCursorScreenPos(spec.min);
  ImGui::InvisibleButton(spec.id, spec.size);
  const ImGuiID item_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const f32 mouse_coord = upright ? mouse.x : mouse.y;

  if (ImGui::IsItemActivated()) {
    drag.active = true;
    drag.offset = spec.free_edge - mouse_coord;
  }
  if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    drag.active = true;
    const f32 new_edge = mouse_coord + drag.offset;
    const f32 new_size_px =
        std::clamp((new_edge - spec.fixed_edge) * sign, spec.smallest, spec.largest);
    user_size = new_size_px / std::max(context.scale, 0.25f);
  } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    drag.active = false;
  }

  if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    user_size = 0.0f;
    drag.active = false;
  }

  if (hovered || drag.active) {
    ImGui::SetMouseCursor(upright ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
  }

  const f32 target_t = drag.active ? 1.0f : (hovered ? 0.72f : 0.0f);
  const f32 glow = AnimFloat(item_id, target_t, kHoverSpeed, 0.0f);
  if (glow > 0.01f) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const f32 grip_thick = std::max(std::round(context.Px(drag.active ? 3.0f : 2.0f)), 2.0f);
    const f32 edge_inset = std::round(context.Px(1.5f));
    if (upright) {
      const f32 line_x = sign > 0.0f ? spec.free_edge - edge_inset - grip_thick * 0.5f
                                     : spec.free_edge + edge_inset + grip_thick * 0.5f;
      dl->AddLine(ImVec2(line_x, spec.min.y), ImVec2(line_x, spec.min.y + spec.size.y),
                  Color(context.theme.colors.accent, 0.30f * glow), 1.0f);
      const f32 pill_h = std::clamp(spec.size.y * (drag.active ? 0.36f : 0.26f), context.Px(36.0f),
                                    context.Px(140.0f));
      const f32 pill_y = std::round(spec.min.y + (spec.size.y - pill_h) * 0.5f);
      dl->AddRectFilled(ImVec2(line_x - grip_thick * 0.5f, pill_y),
                        ImVec2(line_x + grip_thick * 0.5f, pill_y + pill_h),
                        Color(context.theme.colors.accent, 0.92f * glow), grip_thick * 0.5f);
    } else {
      const f32 line_y = spec.free_edge + edge_inset + grip_thick * 0.5f;
      dl->AddLine(ImVec2(spec.min.x, line_y), ImVec2(spec.min.x + spec.size.x, line_y),
                  Color(context.theme.colors.accent, 0.30f * glow), 1.0f);
      const f32 pill_w = std::clamp(spec.size.x * (drag.active ? 0.28f : 0.20f), context.Px(44.0f),
                                    context.Px(160.0f));
      const f32 pill_x = std::round(spec.min.x + (spec.size.x - pill_w) * 0.5f);
      dl->AddRectFilled(ImVec2(pill_x, line_y - grip_thick * 0.5f),
                        ImVec2(pill_x + pill_w, line_y + grip_thick * 0.5f),
                        Color(context.theme.colors.accent, 0.92f * glow), grip_thick * 0.5f);
    }
  }
}

} // namespace mosaic::editor
