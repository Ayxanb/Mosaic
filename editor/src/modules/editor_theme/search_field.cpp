#include "modules/editor_theme/search_field.hpp"

#include <cmath>

#include <IconsLucide.h>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

bool SearchField(const char *label, const char *hint, std::span<char> text,
                 ImGuiInputTextFlags flags) {
  const ImVec2 padding = ImGui::GetStyle().FramePadding;
  const f32 icon = ImGui::CalcTextSize(ICON_LC_SEARCH "  ").x;
  // The icon stands in the padding. ImGui pads both sides alike.
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x + icon, padding.y));
  const bool edited = ImGui::InputTextWithHint(label, hint, text.data(), text.size(), flags);
  ImGui::PopStyleVar();
  const ImVec2 min = ImGui::GetItemRectMin();
  ImGui::GetWindowDrawList()->AddText(
      ImVec2(std::floor(min.x + padding.x), std::floor(min.y + padding.y)),
      ImGui::GetColorU32(ImGuiCol_TextDisabled), ICON_LC_SEARCH);
  return edited;
}

} // namespace mosaic::editor
