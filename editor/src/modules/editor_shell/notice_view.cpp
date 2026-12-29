#include "modules/editor_shell/notice_view.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "modules/editor_core/notifications.hpp"
#include "modules/editor_shell/title_bar.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

// Lengths at a UI scale of 1.
constexpr f32 kWidth = 380.0f;
constexpr f32 kPadding = 12.0f;
constexpr f32 kIconColumn = 28.0f;
constexpr f32 kCloseSize = 22.0f;
constexpr f32 kDetailGap = 4.0f;
constexpr f32 kDetailLines = 8.0f;

struct Card {
  const Notice *notice = nullptr;
  f32 text_width = 0.0f;
  f32 title_height = 0.0f;
  f32 detail_height = 0.0f;
  f32 height = 0.0f;
  f32 rise = 0.0f; // of its lower edge above that of the stack
  bool leaving = false;
};

[[nodiscard]] Card Measure(const ShellContext &context, const Notice &notice, f32 width) {
  Card card{.notice = &notice};
  card.text_width = width - context.Px(2.0f * kPadding + kIconColumn);
  if (notice.level == NoticeLevel::Error)
    card.text_width -= context.Px(kCloseSize);
  const auto wrapped = [&](const std::string &text) {
    return ImGui::CalcTextSize(text.data(), text.data() + text.size(), false, card.text_width).y;
  };
  card.title_height = std::max(wrapped(notice.title), ImGui::GetFontSize());
  if (!notice.detail.empty()) {
    card.detail_height = std::min(wrapped(notice.detail), kDetailLines * ImGui::GetFontSize());
  }
  card.height = context.Px(2.0f * kPadding) + card.title_height;
  if (card.detail_height > 0.0f)
    card.height += context.Px(kDetailGap) + card.detail_height;
  card.height = std::ceil(card.height);
  return card;
}

/// Text that can be selected and copied, wrapped to `width`.
void SelectableText(const char *id, const std::string &text, f32 width, f32 height,
                    const glm::vec4 &color) {
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(color));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  // ImGui wants a buffer to type into even for a read-only field, which never writes.
  char *const buffer = const_cast<char *>(text.c_str()); // code-hygiene: allow
  // The field wraps short of its width by a scroll bar.
  ImGui::InputTextMultiline(id, buffer, text.size() + 1u,
                            ImVec2(width + ImGui::GetStyle().ScrollbarSize, height + 1.0f),
                            ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap |
                                ImGuiInputTextFlags_NoHorizontalScroll);
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(3);
}

/// Returns whether the close button was pressed.
[[nodiscard]] bool DrawCard(const ShellContext &context, const Card &card, ImVec2 base_min,
                            f32 width) {
  const Notice &notice = *card.notice;
  const ThemeTokens &theme = context.theme;
  ImGui::PushID(notice.key.c_str());
  const f32 eased =
      card.leaving
          ? 1.0f - std::clamp(notice.age_seconds / Notifications::kLeaveSeconds, 0.0f, 1.0f)
          : Presence(ImGui::GetID("##toast_enter"), true);
  const f32 slide_x = std::round((1.0f - eased) * context.Px(22.0f));
  const ImVec2 min(base_min.x + slide_x, base_min.y);
  const ImVec2 max(min.x + width, min.y + card.height);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  DrawGlassSurface(draw_list, min, max, context.Px(theme.geometry.viewport_rounding_px), theme,
                   eased);

  const char *icon = ICON_LC_INFO;
  glm::vec4 color = theme.colors.accent;
  switch (notice.level) {
  case NoticeLevel::Info:
    break;
  case NoticeLevel::Success:
    icon = ICON_LC_CIRCLE_CHECK;
    color = theme.colors.success;
    break;
  case NoticeLevel::Warning:
    icon = ICON_LC_TRIANGLE_ALERT;
    color = theme.colors.warning;
    break;
  case NoticeLevel::Error:
    icon = ICON_LC_CIRCLE_X;
    color = theme.colors.danger;
    break;
  }
  // Crisp left severity accent bar.
  const f32 bar_w = std::max(context.Px(3.0f), 2.5f);
  const f32 bar_inset = context.Px(8.0f);
  if (max.y - min.y > 2.0f * bar_inset + 2.0f) {
    draw_list.AddRectFilled(ImVec2(min.x + 1.0f, min.y + bar_inset),
                            ImVec2(min.x + 1.0f + bar_w, max.y - bar_inset),
                            WithAlphaU32(color, color.a * eased), bar_w * 0.5f);
  }

  const f32 padding = context.Px(kPadding);
  draw_list.AddText(ImVec2(min.x + padding, min.y + padding), WithAlphaU32(color, color.a * eased),
                    icon);

  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.05f, eased));
  const f32 x = min.x + padding + context.Px(kIconColumn);
  ImGui::SetCursorScreenPos(ImVec2(x, min.y + padding));
  SelectableText("##title", notice.title, card.text_width, card.title_height,
                 theme.colors.text_primary);
  if (card.detail_height > 0.0f) {
    ImGui::SetCursorScreenPos(
        ImVec2(x, min.y + padding + card.title_height + context.Px(kDetailGap)));
    SelectableText("##detail", notice.detail, card.text_width, card.detail_height,
                   theme.colors.text_muted);
  }
  bool close = false;
  if (notice.level == NoticeLevel::Error) {
    const f32 size = context.Px(kCloseSize);
    ImGui::SetCursorScreenPos(ImVec2(max.x - size - context.Px(6.0f), min.y + context.Px(8.0f)));
    close = IconButton(context, "##close", ICON_LC_X, ImVec2(size, size));
  }
  ImGui::PopStyleVar();
  ImGui::PopID();
  return close;
}

} // namespace

void DrawNotices(const ShellContext &context) {
  const std::span<const Notice> notices = context.notices.Active();
  const std::span<const Notice> leaving =
      ReducedMotion() ? std::span<const Notice>() : context.notices.Leaving();
  if (notices.empty() && leaving.empty())
    return;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 gap = context.Px(context.theme.geometry.content_gap_px);
  const f32 margin = 2.0f * gap; // a gap inside the panels, which keep one to the window's edge
  const f32 width = std::min(context.Px(kWidth), display.x - 2.0f * margin);
  const f32 room = display.y - context.Px(kTitleBarHeight) - 2.0f * margin;

  // As many of the newest as fit under the title bar, from the bottom up. When one goes, those
  // above it glide down.
  std::vector<Card> cards;
  f32 stacked = 0.0f;
  f32 height = 1.0f;
  const auto add = [&](const Notice &notice, bool is_leaving) {
    Card card = Measure(context, notice, width);
    card.leaving = is_leaving;
    if (!is_leaving && stacked > 0.0f && stacked + card.height > room)
      return false;
    const ImGuiID id = ImHashStr(notice.key.c_str(), 0, ImHashStr("##toast_rise"));
    // One that leaves stays where it is.
    card.rise = is_leaving ? AnimFloat(id, 0.0f, 0.0f) : AnimFloat(id, stacked, kSlideSpeed);
    if (!is_leaving)
      stacked += card.height + gap;
    height = std::max(height, card.rise + card.height);
    cards.push_back(card);
    return true;
  };
  for (const Notice &notice : leaving)
    (void)add(notice, true);
  for (size_t i = notices.size(); i-- > 0u && add(notices[i], false);) {
  }
  height = std::ceil(height);

  ImGui::SetNextWindowPos(ImVec2(display.x - margin - width, display.y - margin - height));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
  ImGui::Begin("##shell_notices", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar(3);

  const Notice *dismissed = nullptr;
  const ImVec2 bottom(ImGui::GetWindowPos().x, ImGui::GetWindowPos().y + height);
  for (const Card &card : cards) {
    const ImVec2 at(bottom.x, std::round(bottom.y - card.rise - card.height));
    ImGui::BeginDisabled(card.leaving);
    if (DrawCard(context, card, at, width) && !card.leaving)
      dismissed = card.notice;
    ImGui::EndDisabled();
  }
  ImGui::End();
  // After drawing: the list must not change while it is read.
  if (dismissed != nullptr)
    context.notices.Dismiss(std::string(dismissed->key));
}

} // namespace mosaic::editor
