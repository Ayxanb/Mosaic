#include "modules/editor_shell/dialogs.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <string>
#include <vector>

#include <imgui.h>

#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/recovery.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_theme/card.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kPopup = "##shell_unsaved";
constexpr const char *kName = "##shell_name";
constexpr const char *kRecovery = "##shell_recovery";
constexpr const char *kNotice = "unsaved";
// Pixels at a UI scale of 1.
constexpr f32 kButtonHeight = 32.0f;

[[nodiscard]] std::string Question(const std::vector<std::string> &titles) {
  if (titles.size() == 1u) {
    return "Save changes to \"" + titles.front() + "\"?";
  }
  return "Save changes to " + std::to_string(titles.size()) + " files?";
}

void DrawDetails(const ShellContext &context, const std::vector<std::string> &names,
                 const char *consequence) {
  ImGui::PushTextWrapPos(0.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(context.theme.colors.text_muted));
  for (const std::string &name : names)
    ImGui::BulletText("%s", name.c_str());
  ImGui::TextUnformatted(consequence);
  ImGui::PopStyleColor();
  ImGui::PopTextWrapPos();
  ImGui::Dummy(ImVec2(0.0f, context.Px(6.0f)));
}

// The answers in one row: Escape gives the first, Enter the last. -1 without an answer.
[[nodiscard]] int DrawAnswers(const ShellContext &context, const char *leave, const char *danger,
                              const char *accept) {
  const auto &colors = context.theme.colors;
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  const f32 width = std::floor((ImGui::GetContentRegionAvail().x - 2.0f * gap) / 3.0f);
  const ImVec2 button(width, context.Px(kButtonHeight));
  int answer = -1;
  if (ImGui::Button(leave, button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    answer = 0;
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, WithAlpha(colors.danger, 0.24f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, WithAlpha(colors.danger, 0.38f));
  if (ImGui::Button(danger, button))
    answer = 1;
  ImGui::PopStyleColor(2);
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Button, WithAlpha(colors.accent, 0.32f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, WithAlpha(colors.accent_hover, 0.46f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, WithAlpha(colors.accent, 0.60f));
  if (ImGui::Button(accept, button) ||
      (!ImGui::IsAnyItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
    answer = 2;
  ImGui::PopStyleColor(3);
  if (ImGui::IsWindowAppearing())
    ImGui::SetItemDefaultFocus();
  return answer;
}

} // namespace

void DrawUnsavedDialog(const ShellContext &context, UnsavedChanges &unsaved) {
  const std::vector<std::string> titles = unsaved.Titles();
  if (!BeginCard(context.theme, kPopup, unsaved.IsAsking(), Question(titles)))
    return;
  DrawDetails(context, titles.size() > 1u ? titles : std::vector<std::string>{},
              "What is not saved is lost.");
  constexpr std::array kAnswers{UnsavedAnswer::Cancel, UnsavedAnswer::Discard, UnsavedAnswer::Save};
  if (const int answer = DrawAnswers(context, "Cancel", "Don't save", "Save"); answer >= 0) {
    if (const VoidResult answered = unsaved.Answer(kAnswers[static_cast<size_t>(answer)]);
        !answered)
      context.notices.Post(kNotice, NoticeLevel::Error, "The changes are not saved",
                           answered.error().message);
    else
      context.notices.Dismiss(kNotice);
  }
  EndCard(!unsaved.IsAsking());
}

void DrawRecoveryDialog(const ShellContext &context, Recovery &recovery, bool busy) {
  const Recovery::Session *const found = recovery.Found();
  // Another popup goes first; what was found can wait.
  const bool wanted =
      found != nullptr && !busy &&
      (ImGui::IsPopupOpen(kRecovery) || !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
  if (!BeginCard(context.theme, kRecovery, wanted, "Bring back unsaved changes?"))
    return;
  std::vector<std::string> titles;
  for (const Recovery::Document &document : found->documents)
    titles.push_back(document.title);
  DrawDetails(context, titles, "The editor closed unexpectedly before these were saved.");
  const int answer = DrawAnswers(context, "Not now", "Discard", "Restore");
  if (answer == 0)
    recovery.Later();
  else if (answer == 1)
    recovery.Discard();
  else if (answer == 2)
    recovery.Restore();
  EndCard(answer >= 0);
}

bool DrawNameDialog(const ShellContext &context, bool &open, std::span<char> name) {
  if (!BeginCard(context.theme, kName, open, "Save this layout as a workspace"))
    return false;
  DrawDetails(context, {}, "It keeps the panels as they are now and gets a button in the sidebar.");
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-FLT_MIN);
  const bool entered = ImGui::InputTextWithHint("##name", "Name", name.data(), name.size(),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::Dummy(ImVec2(0.0f, context.Px(6.0f)));
  const f32 width =
      std::floor((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
  const ImVec2 button(width, context.Px(kButtonHeight));
  const bool cancelled =
      ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  ImGui::SameLine();
  const bool named = std::string_view(name.data()).find_first_not_of(' ') != std::string_view::npos;
  ImGui::BeginDisabled(!named);
  const bool saved = ImGui::Button("Save", button);
  ImGui::EndDisabled();
  const bool accepted = named && (saved || entered);
  open = !accepted && !cancelled;
  EndCard(!open);
  return accepted;
}

} // namespace mosaic::editor
