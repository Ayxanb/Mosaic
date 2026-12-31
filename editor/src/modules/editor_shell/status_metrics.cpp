#include "modules/editor_shell/status_metrics.hpp"

#include <format>
#include <string>

#include <mosaic/app/app.hpp>

#include "host/editor_services.hpp"
#include "modules/editor_core/command_registry.hpp"
#include "modules/editor_core/scene_report.hpp"

namespace mosaic::editor {

f32 DrawStatusMetrics(const ShellContext &context, const GraphicsServices *graphics,
                      bool frame_time, ImVec2 right, ImU32 color) {
  const auto *items = context.app.Query<StatusItems>();
  if (items == nullptr) {
    return right.x;
  }
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  f32 x = right.x;
  const auto add = [&](const std::string &text) {
    x -= ImGui::CalcTextSize(text.c_str()).x;
    draw_list.AddText({x, right.y}, color, text.c_str());
    x -= context.Px(16.0f);
  };
  // From the right, so the order on screen is resolution, memory, frame time.
  if (frame_time && graphics != nullptr && graphics->times.frame_ms > 0.0f) {
    const f32 ms = graphics->times.frame_ms;
    add(std::format("{:.1f} ms ({:.0f} fps)", ms, 1000.0f / ms));
  }
  const auto *report = context.app.Query<SceneReport>();
  if (report == nullptr) {
    return x;
  }
  if (items->gpu_memory && report->device_used_bytes > 0u) {
    add(std::format("GPU {}", FormatBytes(report->device_used_bytes)));
  }
  if (items->resolution && report->width > 0u) {
    add(std::format("{} x {}", report->width, report->height));
  }
  return x;
}

void DrawStatusMenu(const ShellContext &context) {
  constexpr const char *kMenu = "##status_items";
  if (ImGui::IsWindowHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
    ImGui::OpenPopup(kMenu);
  }
  if (!ImGui::BeginPopup(kMenu)) {
    return;
  }
  const auto *items = context.app.Query<StatusItems>();
  if (items != nullptr) {
    for (const StatusItem &item : kStatusItems) {
      if (ImGui::MenuItem(item.title, nullptr, items->*item.shown)) {
        RunCommand(context, item.command);
      }
    }
    ImGui::Separator();
  }
  if (ImGui::MenuItem("Hide Status Bar")) {
    RunCommand(context, "view.status_bar");
  }
  ImGui::EndPopup();
}

} // namespace mosaic::editor
