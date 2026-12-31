#include "modules/editor_console/console_panel.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <string_view>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>

#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/search_field.hpp"
#include "modules/editor_theme/text.hpp"
#include "modules/editor_theme/theme_service.hpp"
#include "modules/editor_theme/ui_motion.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] bool ContainsIgnoreCase(std::string_view haystack, std::string_view needle) noexcept {
  if (needle.empty()) {
    return true;
  }
  const auto eq = [](char a, char b) {
    return std::tolower(static_cast<unsigned char>(a)) ==
           std::tolower(static_cast<unsigned char>(b));
  };
  return std::ranges::search(haystack, needle, eq).begin() != haystack.end();
}

// The chip that a line belongs to.
[[nodiscard]] size_t KindOf(logging::Priority priority) noexcept {
  return priority < logging::Priority::Warning    ? ConsolePanel::kInfo
         : priority == logging::Priority::Warning ? ConsolePanel::kWarning
                                                  : ConsolePanel::kError;
}
void FilterChip(const char *id, const std::string &label, bool &enabled, const glm::vec4 &accent,
                const ThemeTokens &theme) {
  const ImGuiStyle &style = ImGui::GetStyle();
  const ImVec2 text_size = ImGui::CalcTextSize(label.c_str());
  const ImVec2 size(text_size.x + style.FramePadding.x * 2.0f, ImGui::GetFrameHeight());
  ImGui::PushID(id);
  const bool pressed = ImGui::InvisibleButton("##chip", size);
  const ImGuiID chip_id = ImGui::GetItemID();
  const bool hovered = ImGui::IsItemHovered();
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  ImGui::PopID();
  if (pressed) {
    enabled = !enabled;
  }

  const f32 hover_t = HoverFade(chip_id, hovered);
  const f32 on_t = SelectFade(chip_id, enabled);
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const f32 rounding = size.y * 0.5f;

  const ImVec4 off_bg = VeilColor(theme, 0.05f);
  const ImVec4 on_bg = WithAlpha(accent, 0.17f);
  draw_list.AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(LerpColor(off_bg, on_bg, on_t)),
                          rounding);
  if (hover_t > 0.01f) {
    draw_list.AddRectFilled(
        min, max, ImGui::ColorConvertFloat4ToU32(VeilColor(theme, 0.07f * hover_t)), rounding);
  }
  const ImVec4 off_border = VeilColor(theme, 0.10f);
  const ImVec4 on_border = WithAlpha(accent, 0.44f);
  draw_list.AddRect(
      min, max, ImGui::ColorConvertFloat4ToU32(LerpColor(off_border, on_border, on_t)), rounding);

  const ImVec4 text_col = LerpColor(theme.colors.text_muted, accent, on_t);
  const ImVec2 text_pos(std::floor(min.x + (size.x - text_size.x) * 0.5f),
                        std::floor(min.y + (size.y - text_size.y) * 0.5f));
  draw_list.AddText(text_pos, ImGui::ColorConvertFloat4ToU32(text_col), label.c_str());
}

} // namespace

void ConsolePanel::Rebuild(const LogStore &store) {
  store.Snapshot(snapshot_);
  filtered_.clear();
  filtered_.reserve(snapshot_.size());
  for (size_t i = 0u; i < snapshot_.size(); ++i) {
    const LogEntry &entry = snapshot_[i];
    if (show_[KindOf(entry.priority)] && ContainsIgnoreCase(entry.text, search_.data())) {
      filtered_.push_back(i);
    }
  }
  seen_revision_ = store.Revision();
  seen_show_ = show_;
  seen_search_ = search_.data();
}

void ConsolePanel::Draw() {
  auto *store = app_.Query<LogStore>();
  const ThemeTokens &theme = app_.Query<ThemeService>()->Current();
  const auto *fonts = app_.Query<EditorFonts>();
  const std::array colors{theme.colors.text_primary, theme.colors.warning, theme.colors.danger};
  FilterChip("info", ICON_LC_INFO " Info", show_[kInfo], colors[kInfo], theme);
  ImGui::SameLine();
  FilterChip("warn", std::format(ICON_LC_TRIANGLE_ALERT " Warn ({})", store->WarnCount()),
             show_[kWarning], colors[kWarning], theme);
  ImGui::SameLine();
  FilterChip("error", std::format(ICON_LC_CIRCLE_X " Error ({})", store->ErrorCount()),
             show_[kError], colors[kError], theme);
  ImGui::SameLine();
  ImGui::Checkbox("Auto-scroll", &auto_scroll_);
  ImGui::SameLine();
  if (ImGui::Button(ICON_LC_COPY " Copy")) {
    std::string combined;
    for (const size_t idx : filtered_) {
      combined += snapshot_[idx].text;
      combined.push_back('\n');
    }
    ImGui::SetClipboardText(combined.c_str());
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_LC_TRASH_2 " Clear")) {
    store->Clear();
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x, 80.0f));
  SearchField("##console_search", "Filter logs", search_, ImGuiInputTextFlags_EscapeClearsAll);

  const bool dirty =
      seen_revision_ != store->Revision() || seen_show_ != show_ || seen_search_ != search_.data();
  if (dirty) {
    Rebuild(*store);
  }

  ImGui::Separator();
  if (filtered_.empty()) {
    if (snapshot_.empty())
      EmptyState(theme, ICON_LC_TERMINAL, "Nothing to report",
                 "What the editor and the game log appears here.");
    else
      EmptyState(theme, ICON_LC_SEARCH_X, "No matching lines",
                 "Clear the filter, or turn on more kinds of messages.");
    return;
  }
  if (ImGui::BeginChild("##console_lines", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    if (fonts && fonts->mono) {
      ImGui::PushFont(fonts->mono, 0.0f);
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(filtered_.size()));
    while (clipper.Step()) {
      ImDrawList &draw_list = *ImGui::GetWindowDrawList();
      const f32 full_w = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const LogEntry &entry = snapshot_[filtered_[static_cast<size_t>(row)]];
        ImGui::PushID(static_cast<int>(entry.seq & 0x7FFFFFFFu));
        const ImVec2 line_min = ImGui::GetCursorScreenPos();
        const f32 line_h = ImGui::GetTextLineHeightWithSpacing();
        const size_t kind = KindOf(entry.priority);
        const glm::vec4 &color = colors[kind];
        if (kind != kInfo) {
          draw_list.AddRectFilled(line_min, ImVec2(line_min.x + full_w, line_min.y + line_h),
                                  WithAlphaU32(color, 0.065f));
          draw_list.AddRectFilled(line_min, ImVec2(line_min.x + 2.5f, line_min.y + line_h),
                                  WithAlphaU32(color, 0.75f));
        }
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ToImU32(color));
        ImGui::TextUnformatted(entry.text.data(), entry.text.data() + entry.text.size());
        ImGui::PopStyleColor();
        const bool line_hovered = ImGui::IsItemHovered();
        const f32 hover_t = HoverFade(ImGui::GetID("##line_h"), line_hovered);
        if (hover_t > 0.01f) {
          draw_list.AddRectFilled(
              line_min, ImVec2(line_min.x + full_w, line_min.y + line_h),
              ImGui::ColorConvertFloat4ToU32(VeilColor(theme, 0.05f * hover_t)));
        }
        if (ImGui::BeginPopupContextItem("##line_menu")) {
          if (ImGui::MenuItem(ICON_LC_COPY "  Copy line")) {
            ImGui::SetClipboardText(entry.text.c_str());
          }
          ImGui::EndPopup();
        }
        ImGui::PopID();
      }
    }
    if (auto_scroll_ && dirty && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 24.0f) {
      ImGui::SetScrollHereY(1.0f);
    }
    if (fonts && fonts->mono) {
      ImGui::PopFont();
    }
  }
  ImGui::EndChild();
}

} // namespace mosaic::editor
