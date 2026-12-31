#include "modules/editor_theme/text.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kWidest = 22.0f; // of the text, in font sizes
constexpr f32 kAbove = 0.28f;  // share of the free height

// Every line in the middle of `width`.
void CenteredLines(const char *text, f32 width) {
  const f32 left = ImGui::GetCursorPosX();
  const char *const end = text + std::strlen(text);
  const f32 room = std::min(width, kWidest * ImGui::GetFontSize());
  while (text < end) {
    const char *stop =
        ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), text, end, room);
    stop = std::max(stop, text + 1);
    ImGui::SetCursorPosX(
        left + std::max(std::floor((width - ImGui::CalcTextSize(text, stop).x) * 0.5f), 0.0f));
    ImGui::TextUnformatted(text, stop);
    for (text = stop; text < end && *text == ' ';)
      ++text;
  }
}

} // namespace

void PushTextSize(f32 size, ImFont *font) {
  ImGui::PushFont(font, std::round(ImGui::GetStyle().FontSizeBase * size * 2.0f) * 0.5f);
}

void WarningNote(const ThemeTokens &theme, const char *text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme.colors.warning));
  ImGui::TextWrapped("%s", text);
  ImGui::PopStyleColor();
}

bool EmptyState(const ThemeTokens &theme, const char *icon, const char *title, const char *hint,
                const char *action, f32 below) {
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const f32 line = ImGui::GetFontSize();
  // Its own, since lists pack their rows closer than text reads well.
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(line * 0.5f, line * 0.4f));
  const f32 height = line * (kSymbolText + 4.0f + (action != nullptr ? 2.5f : 0.0f));
  ImGui::Dummy(ImVec2(0.0f, std::max((room.y - height - below) * kAbove, 0.0f)));

  ImGui::PushStyleColor(ImGuiCol_Text, WithAlpha(theme.colors.text_muted, 0.6f));
  PushTextSize(kSymbolText * 0.75f);
  CenteredLines(icon, room.x);
  ImGui::PopFont();
  ImGui::PopStyleColor();
  ImGui::Dummy(ImVec2(0.0f, line * 0.2f));
  CenteredLines(title, room.x);
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme.colors.text_muted));
  CenteredLines(hint, room.x);
  ImGui::PopStyleColor();
  if (action == nullptr) {
    ImGui::PopStyleVar();
    return false;
  }
  ImGui::Dummy(ImVec2(0.0f, line * 0.3f));
  const f32 width = std::min(ImGui::CalcTextSize(action).x +
                                 2.0f * (ImGui::GetStyle().FramePadding.x + line * 0.4f),
                             room.x);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::floor((room.x - width) * 0.5f));
  const bool pressed = ImGui::Button(action, ImVec2(width, line * 2.0f));
  ImGui::PopStyleVar();
  return pressed;
}

} // namespace mosaic::editor
