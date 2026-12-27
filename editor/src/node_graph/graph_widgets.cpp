#include "node_graph/graph_widgets.hpp"

#include <cfloat>
#include <cmath>

#include <imgui.h>

#include "modules/editor_theme/imgui_style.hpp"

namespace mosaic::editor {

void FieldHeading(const ThemeTokens &theme, f32 scale, std::string_view title) {
  ImGui::Dummy({0.0f, 6.0f * scale});
  ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme.colors.text_muted));
  ImGui::TextUnformatted(title.data(), title.data() + title.size());
  ImGui::PopStyleColor();
}

void FieldLabel(const char *label) {
  const f32 start = ImGui::GetCursorPosX();
  const f32 width = ImGui::GetContentRegionAvail().x;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  ImGui::SameLine();
  ImGui::SetCursorPosX(start + std::floor(width * 0.42f));
  ImGui::SetNextItemWidth(-FLT_MIN);
}

bool QuietButton(const char *label, const char *tooltip) {
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  const bool pressed = ImGui::Button(label);
  ImGui::PopStyleColor();
  if (tooltip != nullptr) {
    ImGui::SetItemTooltip("%s", tooltip);
  }
  return pressed;
}

} // namespace mosaic::editor
