#include "modules/editor_play/output_window.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/base/path_arg.hpp>

#include "modules/editor_play/output_log.hpp"
#include "modules/editor_theme/imgui_style.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] ImVec4 ColorOf(const ThemeTokens &theme, OutputKind kind) {
  switch (kind) {
  case OutputKind::Command:
    return ToImVec4(theme.colors.text_muted);
  case OutputKind::Warning:
    return ToImVec4(theme.colors.warning);
  case OutputKind::Error:
    return ToImVec4(theme.colors.danger);
  case OutputKind::Plain:
    break;
  }
  return ToImVec4(theme.colors.text_primary);
}

// The place that the line names, if its file is there.
[[nodiscard]] std::optional<SourcePlace> Existing(std::string_view line,
                                                  std::span<const std::string> directories) {
  std::optional<SourcePlace> place = FindSourcePlace(line);
  if (!place) {
    return std::nullopt;
  }
  std::error_code ec;
  const fs::path file = PathFromUtf8<fs::path>(place->file);
  if (file.is_absolute()) {
    return fs::is_regular_file(file, ec) ? place : std::nullopt;
  }
  for (const std::string &directory : directories) {
    const fs::path found = (PathFromUtf8<fs::path>(directory) / file).lexically_normal();
    if (fs::is_regular_file(found, ec)) {
      const std::u8string text = found.generic_u8string();
      place->file.assign(text.begin(), text.end());
      return place;
    }
  }
  return std::nullopt;
}

} // namespace

std::optional<SourcePlace> OutputWindow::Draw(const ThemeTokens &theme, ImFont *mono,
                                              OutputLog &log,
                                              std::span<const std::string> directories) {
  std::optional<SourcePlace> clicked;
  if (!open_) {
    follow_ = true;
    return clicked;
  }
  const f32 scale = ImGui::GetStyle().FontScaleMain;
  const ImVec2 display = ImGui::GetMainViewport()->Size;
  const ImVec2 size(std::floor(std::min(820.0f * scale, display.x * 0.8f)),
                    std::floor(std::min(300.0f * scale, display.y * 0.6f)));
  ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowPos(
      {std::floor((display.x - size.x) * 0.25f), std::floor(display.y - size.y - 24.0f * scale)},
      ImGuiCond_FirstUseEver);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool visible =
      ImGui::Begin("Output###output", nullptr,
                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground |
                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  if (visible) {
    const ImVec2 min = ImGui::GetWindowPos();
    const ImVec2 extent = ImGui::GetWindowSize();
    DrawGlassSurface(*ImGui::GetWindowDrawList(), min, {min.x + extent.x, min.y + extent.y},
                     ImGui::GetStyle().WindowRounding, theme);

    const ImGuiStyle &style = ImGui::GetStyle();
    const f32 side = ImGui::GetFrameHeight();
    const f32 buttons = 3.0f * side + 2.0f * style.ItemSpacing.x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Output");
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - buttons);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, style.FramePadding.y));
    if (ImGui::Button(ICON_LC_COPY "##copy", {side, side})) {
      ImGui::SetClipboardText(log.Text().c_str());
    }
    ImGui::SetItemTooltip("Copy all");
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_TRASH_2 "##clear", {side, side})) {
      log.Clear();
    }
    ImGui::SetItemTooltip("Clear");
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_X "##close", {side, side})) {
      open_ = false;
    }
    ImGui::SetItemTooltip("Close");
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginChild("##lines", {0.0f, 0.0f}, ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      // Before new lines move the end: was the view there?
      if (log.Revision() == revision_) {
        follow_ = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
      }
      ImGui::PushFont(mono, 0.0f);
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 1.0f));
      const auto &lines = log.Lines();
      ImGuiListClipper clipper;
      clipper.Begin(static_cast<int>(lines.size()));
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          const OutputLine &line = lines[static_cast<size_t>(i)];
          ImGui::PushStyleColor(ImGuiCol_Text, ColorOf(theme, line.kind));
          ImGui::TextUnformatted(line.text.data(), line.text.data() + line.text.size());
          ImGui::PopStyleColor();
          // Only the line under the mouse is looked at, since that asks the disk.
          if (!ImGui::IsItemHovered()) {
            continue;
          }
          if (std::optional<SourcePlace> place = Existing(line.text, directories)) {
            const ImVec2 min_at = ImGui::GetItemRectMin();
            const ImVec2 max_at = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine({min_at.x, max_at.y}, max_at,
                                                ImGui::GetColorU32(ColorOf(theme, line.kind)));
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Open line %u in the code editor", place->line);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
              clicked = std::move(place);
            }
          }
        }
      }
      ImGui::PopStyleVar();
      ImGui::PopFont();
      if (follow_) {
        ImGui::SetScrollHereY(1.0f);
      }
      revision_ = log.Revision();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
  }
  ImGui::End();
  return clicked;
}

} // namespace mosaic::editor
