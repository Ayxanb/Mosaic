#include "modules/editor_shell/notice_view.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>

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
  const f32 enter_t =
      AnimFloat(ImGui::GetID("##toast_enter") ^ 0x45d9f3bu, 1.0f, kOverlaySpeed, 0.0f);
  const f32 eased = EaseOutCubic(enter_t);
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
  if (notices.empty())
    return;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const f32 gap = context.Px(context.theme.geometry.content_gap_px);
  const f32 margin = 2.0f * gap; // a gap inside the panels, which keep one to the window's edge
  const f32 width = std::min(context.Px(kWidth), display.x - 2.0f * margin);

  // As many of the newest as fit under the title bar.
  std::vector<Card> cards;
  f32 height = 0.0f;
  for (size_t i = notices.size(); i-- > 0u;) {
    const Card card = Measure(context, notices[i], width);
    const f32 next = height + card.height + (cards.empty() ? 0.0f : gap);
    if (!cards.empty() && next > display.y - context.Px(kTitleBarHeight) - 2.0f * margin)
      break;
    height = next;
    cards.push_back(card);
  }
  std::ranges::reverse(cards);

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
  ImVec2 at = ImGui::GetWindowPos();
  for (const Card &card : cards) {
    if (DrawCard(context, card, at, width))
      dismissed = card.notice;
    at.y += card.height + gap;
  }
  ImGui::End();
  // After drawing: the list must not change while it is read.
  if (dismissed != nullptr)
    context.notices.Dismiss(std::string(dismissed->key));
}

} // namespace mosaic::editor
