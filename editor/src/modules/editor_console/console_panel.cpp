#include "modules/editor_console/console_panel.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <string_view>

#include <IconsLucide.h>
#include <imgui.h>

#include <mosaic/app/app.hpp>

#include "host/ui_frame.hpp"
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

[[nodiscard]] ImU32 ColorFor(logging::Priority priority, const ThemeTokens &theme) noexcept {
  if (priority == logging::Priority::Warning) {
    return ToImU32(theme.colors.warning);
  }
  if (priority == logging::Priority::Error || priority == logging::Priority::Fatal) {
    return ToImU32(theme.colors.danger);
  }
  return ToImU32(theme.colors.text_primary);
}

bool FilterChip(const char *id, const std::string &label, bool &enabled, const glm::vec4 &accent,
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

  const f32 hover_t = AnimFloat(chip_id ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, kHoverSpeed);
  const f32 on_t = AnimFloat(chip_id ^ 0xc2b2ae35u, enabled ? 1.0f : 0.0f, kSelectSpeed);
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
  return pressed;
}

} // namespace

bool ConsolePanel::Passes(const LogEntry &entry) const noexcept {
  const bool is_warn = entry.priority == logging::Priority::Warning;
  const bool is_err =
      entry.priority == logging::Priority::Error || entry.priority == logging::Priority::Fatal;
  if (is_warn && !show_warn_) {
    return false;
  }
  if (is_err && !show_error_) {
    return false;
  }
  if (!is_warn && !is_err && !show_info_) {
    return false;
  }
  return ContainsIgnoreCase(entry.text, search_.data());
}

void ConsolePanel::Rebuild(const LogStore &store) {
  store.Snapshot(snapshot_);
  filtered_.clear();
  filtered_.reserve(snapshot_.size());
  for (size_t i = 0u; i < snapshot_.size(); ++i) {
    if (Passes(snapshot_[i])) {
      filtered_.push_back(i);
    }
  }
  seen_revision_ = store.Revision();
  seen_info_ = show_info_;
  seen_warn_ = show_warn_;
  seen_error_ = show_error_;
  last_search_ = search_.data();
  has_snapshot_ = true;
}

void ConsolePanel::Draw(UiFrame &frame) {
  auto *store = app_.Query<LogStore>();
  auto *theme_service = app_.Query<ThemeService>();
  if (!store || !theme_service) {
    ImGui::TextDisabled("Log store unavailable.");
    return;
  }
  const ThemeTokens &theme = theme_service->Current();
  const auto *fonts = app_.Query<EditorFonts>();
  (void)frame;

  const u32 warns = store->WarnCount();
  const u32 errors = store->ErrorCount();
  FilterChip("info", ICON_LC_INFO " Info", show_info_, theme.colors.text_primary, theme);
  ImGui::SameLine();
  FilterChip("warn", std::format(ICON_LC_TRIANGLE_ALERT " Warn ({})", warns), show_warn_,
             theme.colors.warning, theme);
  ImGui::SameLine();
  FilterChip("error", std::format(ICON_LC_CIRCLE_X " Error ({})", errors), show_error_,
             theme.colors.danger, theme);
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

  const bool dirty = !has_snapshot_ || seen_revision_ != store->Revision() ||
                     seen_info_ != show_info_ || seen_warn_ != show_warn_ ||
                     seen_error_ != show_error_ || last_search_ != search_.data();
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
        const bool is_warn = entry.priority == logging::Priority::Warning;
        const bool is_err = entry.priority == logging::Priority::Error ||
                            entry.priority == logging::Priority::Fatal;
        if (is_warn || is_err) {
          const glm::vec4 &sev = is_err ? theme.colors.danger : theme.colors.warning;
          draw_list.AddRectFilled(line_min, ImVec2(line_min.x + full_w, line_min.y + line_h),
                                  WithAlphaU32(sev, 0.065f));
          draw_list.AddRectFilled(line_min, ImVec2(line_min.x + 2.5f, line_min.y + line_h),
                                  WithAlphaU32(sev, 0.75f));
        }
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ColorFor(entry.priority, theme));
        ImGui::TextUnformatted(entry.text.data(), entry.text.data() + entry.text.size());
        ImGui::PopStyleColor();
        const bool line_hovered = ImGui::IsItemHovered();
        const f32 hover_t = AnimFloat(ImGui::GetID("##line_h") ^ 0x9e3779b9u,
                                      line_hovered ? 1.0f : 0.0f, kHoverSpeed);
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
