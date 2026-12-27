#include "modules/editor_shell/unsaved_dialog.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPopup = "##shell_unsaved";
constexpr const char *kNotice = "unsaved";
// Lengths at a UI scale of 1.
constexpr f32 kWidth = 420.0f;
constexpr f32 kPadding = 20.0f;
constexpr f32 kButtonHeight = 32.0f;

[[nodiscard]] std::string Question(const std::vector<std::string> &titles) {
  if (titles.size() == 1u) {
    return "Save changes to \"" + titles.front() + "\"?";
  }
  return "Save changes to " + std::to_string(titles.size()) + " files?";
}

} // namespace

void DrawUnsavedDialog(const ShellContext &context, UnsavedChanges &unsaved) {
  constexpr ImGuiID kEnterId = 0x7a1b2c3du;
  if (!unsaved.IsAsking()) {
    ResetAnimFloat(kEnterId, 0.0f);
    return;
  }
  if (!ImGui::IsPopupOpen(kPopup)) {
    ResetAnimFloat(kEnterId, 0.0f);
    ImGui::OpenPopup(kPopup);
  }

  const f32 enter_t = AnimFloat(kEnterId, 1.0f, kOverlaySpeed, 0.0f);
  const f32 eased = EaseOutCubic(enter_t);
  const f32 slide_y = std::round((1.0f - eased) * context.Px(14.0f));

  const f32 padding = context.Px(kPadding);
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  ImGui::SetNextWindowPos(
      ImVec2(std::floor(display.x * 0.5f), std::floor(display.y * 0.42f) + slide_y),
      ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(context.Px(kWidth), display.x - padding), 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.05f, eased));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool visible =
      ImGui::BeginPopupModal(kPopup, nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleVar(2);
  if (!visible) {
    ImGui::PopStyleVar();
    return;
  }

  const ImVec2 min = ImGui::GetWindowPos();
  const ImVec2 size = ImGui::GetWindowSize();
  DrawGlassSurface(*ImGui::GetWindowDrawList(), min, ImVec2(min.x + size.x, min.y + size.y),
                   ImGui::GetStyle().WindowRounding, context.theme, eased);

  const std::vector<std::string> titles = unsaved.Titles();
  ImGui::PushTextWrapPos(0.0f);
  ImGui::PushFont(nullptr, context.theme.typography.base_size_px * 1.15f);
  ImGui::TextUnformatted(Question(titles).c_str());
  ImGui::PopFont();
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(context.theme.colors.text_muted));
  if (titles.size() > 1u) {
    for (const std::string &title : titles)
      ImGui::BulletText("%s", title.c_str());
  }
  ImGui::TextUnformatted("What is not saved is lost.");
  ImGui::PopStyleColor();
  ImGui::PopTextWrapPos();
  ImGui::Dummy(ImVec2(0.0f, context.Px(6.0f)));

  std::optional<UnsavedAnswer> answer;
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  const f32 width = std::floor((ImGui::GetContentRegionAvail().x - 2.0f * gap) / 3.0f);
  const ImVec2 button(width, context.Px(kButtonHeight));
  if (ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    answer = UnsavedAnswer::Cancel;
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, WithAlpha(context.theme.colors.danger, 0.24f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, WithAlpha(context.theme.colors.danger, 0.38f));
  if (ImGui::Button("Don't save", button))
    answer = UnsavedAnswer::Discard;
  ImGui::PopStyleColor(2);
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Button, WithAlpha(context.theme.colors.accent, 0.32f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                        WithAlpha(context.theme.colors.accent_hover, 0.46f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, WithAlpha(context.theme.colors.accent, 0.60f));
  if (ImGui::Button("Save", button) ||
      (!ImGui::IsAnyItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
    answer = UnsavedAnswer::Save;
  ImGui::PopStyleColor(3);
  if (ImGui::IsWindowAppearing())
    ImGui::SetItemDefaultFocus();

  if (answer) {
    if (const VoidResult answered = unsaved.Answer(*answer); !answered)
      context.notices.Post(kNotice, NoticeLevel::Error, "The changes are not saved",
                           answered.error().message);
    else
      context.notices.Dismiss(kNotice);
  }
  if (!unsaved.IsAsking())
    ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
  ImGui::PopStyleVar();
}

} // namespace mosaic::editor
