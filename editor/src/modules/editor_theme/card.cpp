#include "modules/editor_theme/card.hpp"

#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <imgui_internal.h>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/text.hpp"
#include "modules/editor_theme/theme_tokens.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

// Pixels at a UI scale of 1.
constexpr f32 kPadding = 20.0f;
constexpr f32 kSlide = 14.0f;

// ImGui keeps a popup open that is no longer drawn, and it would hold back every other one.
void Forget(const char *popup) {
  const ImGuiID id = ImGui::GetID(popup);
  const ImVector<ImGuiPopupData> &open = ImGui::GetCurrentContext()->OpenPopupStack;
  for (int i = 0; i < open.Size; ++i) {
    if (open[i].PopupId == id) {
      ImGui::ClosePopupToLevel(i, true);
      return;
    }
  }
}

} // namespace

bool BeginCard(const ThemeTokens &theme, const char *popup, bool wanted, const std::string &title,
               f32 width) {
  const f32 scale = ImGui::GetStyle().FontScaleMain;
  if (!wanted) {
    Forget(popup);
    // The answer counts at once; only the empty card fades where it was.
    const ImGuiWindow *const last = ImGui::FindWindowByName(popup);
    const f32 leaving = Presence(ImHashStr(popup), false);
    if (last != nullptr && leaving > 0.0f)
      DrawGlassSurface(*ImGui::GetForegroundDrawList(), last->Pos,
                       ImVec2(last->Pos.x + last->Size.x, last->Pos.y + last->Size.y),
                       ImGui::GetStyle().WindowRounding, theme, leaving);
    return false;
  }
  if (!ImGui::IsPopupOpen(popup))
    ImGui::OpenPopup(popup);
  const f32 eased = Presence(ImHashStr(popup), true);
  const f32 slide_y = std::round((1.0f - eased) * kSlide * scale);

  const f32 padding = kPadding * scale;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  ImGui::SetNextWindowPos(
      ImVec2(std::floor(display.x * 0.5f), std::floor(display.y * 0.42f) + slide_y),
      ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(width * scale, display.x - padding), 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.05f, eased));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool visible =
      ImGui::BeginPopupModal(popup, nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleVar(2);
  if (!visible) {
    ImGui::PopStyleVar();
    return false;
  }
  const ImVec2 min = ImGui::GetWindowPos();
  const ImVec2 size = ImGui::GetWindowSize();
  DrawGlassSurface(*ImGui::GetWindowDrawList(), min, ImVec2(min.x + size.x, min.y + size.y),
                   ImGui::GetStyle().WindowRounding, theme, eased);
  ImGui::PushTextWrapPos(0.0f);
  PushTextSize(kTitleText);
  ImGui::TextUnformatted(title.c_str());
  ImGui::PopFont();
  ImGui::PopTextWrapPos();
  return true;
}

void EndCard(bool close) {
  if (close)
    ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
  ImGui::PopStyleVar();
}

} // namespace mosaic::editor
