#include "modules/editor_shell/shortcut_editor.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "modules/editor_theme/card.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

constexpr const char *kCard = "##shell_shortcuts";
// Lengths at a UI scale of 1.
constexpr f32 kWidth = 560.0f;
constexpr f32 kListHeight = 360.0f;
constexpr f32 kKeysWidth = 150.0f;
constexpr f32 kButtonHeight = 32.0f;

[[nodiscard]] bool Matches(const CommandDesc &command, const char *search) {
  if (search[0] == '\0')
    return true;
  const auto contains = [search](const std::string &text) {
    return ImStristr(text.c_str(), text.c_str() + text.size(), search, nullptr) != nullptr;
  };
  return contains(command.title) || contains(command.category) || contains(ShortcutText(&command));
}

} // namespace

void ShortcutEditor::Press(CommandRegistry &commands, const KeyChord &chord) {
  // A modifier alone has no name yet; its key is still to come.
  if (waiting_.empty() || FormatKeyChord(chord).empty())
    return;
  pressed_ = true;
  const std::string id = std::exchange(waiting_, {});
  if (chord == KeyChord{.key = input::Keys::Escape})
    return;
  const CommandDesc *const before = commands.FindByShortcut(chord);
  message_ = before != nullptr && before->id != id
                 ? FormatKeyChord(chord) + " no longer runs \"" + before->title + "\"."
                 : std::string();
  commands.SetShortcut(id, chord);
  changed_ = true;
}

void ShortcutEditor::DrawRow(const ShellContext &context, const CommandDesc &command) {
  const f32 side = ImGui::GetFrameHeight();
  const f32 gap = ImGui::GetStyle().ItemSpacing.x;
  const f32 keys = context.Px(kKeysWidth);
  const f32 left = ImGui::GetCursorPosX();
  const f32 right = left + ImGui::GetContentRegionAvail().x;
  ImGui::PushID(command.id.c_str());

  const ImVec2 at = ImGui::GetCursorScreenPos();
  const f32 text_end = at.x + (right - left) - keys - 2.0f * (side + gap) - gap;
  ImGui::AlignTextToFramePadding();
  ImGui::PushClipRect(at, ImVec2(text_end, at.y + side), true);
  ImGui::TextUnformatted(command.title.c_str());
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(context.theme.colors.text_muted));
  ImGui::TextUnformatted(command.category.c_str());
  ImGui::PopStyleColor();
  ImGui::PopClipRect();

  const bool waits = waiting_ == command.id;
  const std::string shortcut = ShortcutText(&command);
  const std::string label = (waits              ? "Press keys..."
                             : shortcut.empty() ? "Add"
                                                : shortcut) +
                            "##keys";
  ImGui::SameLine(right - keys - 2.0f * (side + gap));
  const glm::vec4 &accent = context.theme.colors.accent;
  if (waits)
    ImGui::PushStyleColor(ImGuiCol_Button, WithAlpha(accent, 0.32f));
  else if (shortcut.empty())
    ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(context.theme.colors.text_muted));
  const bool clicked = ImGui::Button(label.c_str(), ImVec2(keys, 0.0f));
  if (waits || shortcut.empty())
    ImGui::PopStyleColor();
  if (clicked) {
    waiting_ = waits ? std::string() : command.id;
    message_.clear();
  }

  // Only what applies is there; the places stay the same.
  const auto button = [&](const char *id, const char *icon, f32 x, const char *tip) {
    ImGui::SameLine(x);
    const bool hit = IconButton(context, id, icon, ImVec2(side, side));
    ImGui::SetItemTooltip("%s", tip);
    return hit;
  };
  std::optional<std::optional<KeyChord>> next;
  if (command.shortcut &&
      button("##none", ICON_LC_X, right - 2.0f * side - gap, "Remove the shortcut"))
    next.emplace(std::nullopt);
  if (command.shortcut != command.default_shortcut) {
    const std::string tip = command.default_shortcut
                                ? "Back to " + FormatKeyChord(*command.default_shortcut)
                                : std::string("Back to no shortcut");
    if (button("##default", ICON_LC_ROTATE_CCW, right - side, tip.c_str()))
      next.emplace(command.default_shortcut);
  }
  ImGui::PopID();
  if (next) {
    waiting_.clear();
    message_.clear();
    context.commands.SetShortcut(command.id, *next);
    changed_ = true;
  }
}

bool ShortcutEditor::Draw(const ShellContext &context) {
  const bool pressed = std::exchange(pressed_, false);
  if (!BeginCard(context.theme, kCard, open_, "Keyboard shortcuts", kWidth))
    return std::exchange(changed_, false);

  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(context.theme.colors.text_muted));
  ImGui::TextUnformatted(!waiting_.empty() ? "Press the new keys, or Escape to keep the old ones."
                         : !message_.empty()
                             ? message_.c_str()
                             : "Click a shortcut to change it, then press the new keys.");
  ImGui::PopStyleColor();
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-FLT_MIN);
  SearchField("##search", "Search commands and keys", search_);

  if (ImGui::BeginChild("##commands", ImVec2(0.0f, context.Px(kListHeight)), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoNav)) {
    std::vector<const CommandDesc *> rows;
    for (const CommandDesc &command : context.commands.All()) {
      if (Matches(command, search_.data()))
        rows.push_back(&command);
    }
    std::ranges::stable_sort(
        rows, {}, [](const CommandDesc *row) -> const std::string & { return row->category; });
    if (rows.empty())
      ImGui::TextDisabled("No command has this name or shortcut.");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()), ImGui::GetFrameHeightWithSpacing());
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        DrawRow(context, *rows[static_cast<size_t>(i)]);
    }
  }
  ImGui::EndChild();
  ImGui::Dummy(ImVec2(0.0f, context.Px(4.0f)));

  const f32 width =
      std::floor((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
  const ImVec2 button(width, context.Px(kButtonHeight));
  const bool any_changed =
      std::ranges::any_of(context.commands.All(), [](const CommandDesc &command) {
        return command.shortcut != command.default_shortcut;
      });
  ImGui::BeginDisabled(!any_changed);
  if (ImGui::Button("Reset all", button)) {
    context.commands.ResetShortcuts();
    waiting_.clear();
    message_.clear();
    changed_ = true;
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  const bool done = ImGui::Button("Done", button) ||
                    (!pressed && waiting_.empty() && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
  if (done) {
    open_ = false;
    waiting_.clear();
    message_.clear();
    search_[0] = '\0';
  }
  EndCard(!open_);
  return std::exchange(changed_, false);
}

} // namespace mosaic::editor
