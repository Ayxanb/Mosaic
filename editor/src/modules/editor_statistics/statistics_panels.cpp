#include "modules/editor_statistics/statistics_panels.hpp"

#include <algorithm>
#include <format>
#include <string>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>

#include "modules/editor_core/scene_report.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/text.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] std::string Count(u64 value) {
  std::string digits = std::to_string(value);
  for (i64 i = static_cast<i64>(digits.size()) - 3; i > 0; i -= 3) {
    digits.insert(static_cast<size_t>(i), 1u, ',');
  }
  return digits;
}

void Row(const char *label, const std::string &value, const char *hint = nullptr) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::TextDisabled("%s", label);
  if (hint != nullptr) {
    ImGui::SetItemTooltip("%s", hint);
  }
  ImGui::TableNextColumn();
  const f32 room = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(value.c_str()).x;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(room, 0.0f));
  ImGui::TextUnformatted(value.c_str());
}

[[nodiscard]] bool BeginRows(const char *id) {
  if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_RowBg)) {
    return false;
  }
  ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
  return true;
}

// Null, after saying so, while nothing measures the scene.
[[nodiscard]] const SceneReport *Measured(const App &app, const ThemeTokens &theme) {
  const auto *report = app.Query<SceneReport>();
  if (report == nullptr) {
    EmptyState(theme, ICON_LC_BOX, "Nothing to measure", "The 3D viewport is not available.");
  }
  return report;
}

void Share(const ThemeTokens &theme, const char *label, u64 bytes, u64 total,
           const std::string &detail) {
  ImGui::TextUnformatted(label);
  if (!detail.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", detail.c_str());
  }
  const std::string size = FormatBytes(bytes);
  ImGui::SameLine();
  const f32 room = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(size.c_str()).x;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(room, 0.0f));
  ImGui::TextUnformatted(size.c_str());

  const f32 fraction =
      total > 0u ? std::min(static_cast<f32>(bytes) / static_cast<f32>(total), 1.0f) : 0.0f;
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ImVec2 extent(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 0.3f);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 rounding = extent.y * 0.5f;
  glm::vec4 track = theme.colors.text_muted;
  track.a *= 0.2f;
  draw_list.AddRectFilled(min, {min.x + extent.x, min.y + extent.y}, ToImU32(track), rounding);
  if (fraction > 0.0f) {
    draw_list.AddRectFilled(min,
                            {min.x + std::max(extent.x * fraction, extent.y), min.y + extent.y},
                            ToImU32(theme.colors.accent), rounding);
  }
  ImGui::Dummy({extent.x, extent.y + ImGui::GetStyle().ItemSpacing.y});
}

} // namespace

void DrawStatistics(const App &app, const ThemeTokens &theme) {
  const SceneReport *const report = Measured(app, theme);
  if (report == nullptr) {
    return;
  }
  ImGui::SeparatorText("Scene");
  if (BeginRows("##scene")) {
    Row("Entities", Count(report->entities));
    Row("Objects", Count(report->objects),
        "Meshes of the scene that are to be drawn, before any are culled.");
    Row("Triangles", Count(report->triangles), "Of those objects, before culling.");
    Row("Materials", Count(report->materials), "Different materials that the objects use.");
    Row("Textures", Count(report->textures), "Different textures that those materials name.");
    ImGui::EndTable();
  }
  ImGui::SeparatorText("Active view");
  if (BeginRows("##view")) {
    Row("Draw calls", Count(report->draw_calls),
        "Commands of the main pass in the last frame. One indirect command can draw many objects.");
    Row("Shadow draw calls", Count(report->shadow_draw_calls),
        "Commands of the shadow passes in the last frame.");
    Row("Resolution", std::format("{} x {}", report->width, report->height));
    ImGui::EndTable();
  }
}

void DrawMemory(const App &app, const ThemeTokens &theme) {
  const SceneReport *const report = Measured(app, theme);
  if (report == nullptr) {
    return;
  }
  const u64 used = report->device_used_bytes;
  const u64 scene = report->geometry_bytes + report->texture_bytes + report->shadow_bytes;
  const u64 total = std::max(used, scene);
  ImGui::SeparatorText("Scene on the GPU");
  Share(theme, "Geometry", report->geometry_bytes, total,
        std::format("{} meshes", Count(report->loaded_meshes)));
  Share(theme, "Textures", report->texture_bytes, total,
        std::format("{} loaded", Count(report->loaded_textures)));
  Share(theme, "Shadow maps", report->shadow_bytes, total, {});
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("Sizes of the data. The driver may round each allocation up.");
  ImGui::PopTextWrapPos();

  ImGui::SeparatorText("Whole editor");
  if (used == 0u) {
    ImGui::TextDisabled("The device does not report its memory.");
    return;
  }
  Share(theme, "Everything else", used > scene ? used - scene : 0u, total, {});
  if (BeginRows("##device")) {
    Row("In use", FormatBytes(used), "What the driver counts for the editor.");
    Row("Budget", FormatBytes(report->device_budget_bytes),
        "What the system lets the editor have at the moment.");
    ImGui::EndTable();
  }
}

} // namespace mosaic::editor
