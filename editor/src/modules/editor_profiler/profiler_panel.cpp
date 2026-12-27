#include "modules/editor_profiler/profiler_panel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <string_view>
#include <utility>

#include <IconsLucide.h>
#include <imgui.h>
#include <implot.h>

#include <mosaic/app/app.hpp>
#include <mosaic/gfx/render_context.hpp>

#include "host/editor_services.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {

namespace {

constexpr f64 kRefreshSeconds = 0.25;
constexpr f32 kMarks[] = {1000.0f / 60.0f, 1000.0f / 120.0f};
constexpr const char *kMarkNames[] = {"60 fps", "120 fps"};
constexpr const char *kCaptureNotice = "profiler.capture";

// Neighbors in these orders stay apart for every kind of color vision.
constexpr ImU32 kDarkColors[FrameHistory::kNamed] = {
    IM_COL32(0x33, 0x8c, 0xed, 0xff), IM_COL32(0xe7, 0x66, 0x24, 0xff),
    IM_COL32(0x00, 0xa8, 0x88, 0xff), IM_COL32(0xd2, 0x8e, 0x05, 0xff),
    IM_COL32(0xe2, 0x4d, 0x8b, 0xff), IM_COL32(0x0a, 0xac, 0x23, 0xff),
    IM_COL32(0x98, 0x87, 0xef, 0xff), IM_COL32(0xeb, 0x62, 0x63, 0xff)};
constexpr ImU32 kLightColors[FrameHistory::kNamed] = {
    IM_COL32(0x25, 0x7d, 0xe0, 0xff), IM_COL32(0xf4, 0x72, 0x30, 0xff),
    IM_COL32(0x00, 0xb8, 0x94, 0xff), IM_COL32(0xf2, 0xa6, 0x00, 0xff),
    IM_COL32(0xee, 0x7f, 0xac, 0xff), IM_COL32(0x00, 0x8a, 0x17, 0xff),
    IM_COL32(0x6a, 0x4c, 0xe2, 0xff), IM_COL32(0xec, 0x46, 0x47, 0xff)};

[[nodiscard]] ImU32 Faded(ImU32 color, f32 alpha) noexcept {
  ImVec4 value = ImGui::ColorConvertU32ToFloat4(color);
  value.w *= alpha;
  return ImGui::ColorConvertFloat4ToU32(value);
}

[[nodiscard]] std::string Format(const char *format, auto... values) {
  char text[160];
  std::snprintf(text, sizeof(text), format, values...);
  return text;
}

[[nodiscard]] std::string Megabytes(u64 bytes) {
  const f64 megabytes = static_cast<f64>(bytes) / (1024.0 * 1024.0);
  return megabytes < 1000.0 ? Format("%.1f MB", megabytes) : Format("%.2f GB", megabytes / 1024.0);
}

// The top of a time axis that has room for `ms`: a round number, so that it rarely changes.
[[nodiscard]] f32 AxisTop(f32 ms, f32 least) noexcept {
  const f32 needed = std::max(ms * 1.1f, least);
  const f32 unit = std::pow(10.0f, std::floor(std::log10(needed)));
  for (const f32 step : {1.0f, 2.0f, 5.0f}) {
    if (needed <= unit * step * 1.0001f) {
      return unit * step;
    }
  }
  return unit * 10.0f;
}

// Text that ends in "..." where it does not fit.
void ClippedText(ImVec2 position, f32 width, ImU32 color, std::string_view text) {
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const char *const begin = text.data();
  const char *end = begin + text.size();
  if (ImGui::CalcTextSize(begin, end).x <= width) {
    draw_list.AddText(position, color, begin, end);
    return;
  }
  const f32 dots = ImGui::CalcTextSize("...").x;
  while (end > begin && ImGui::CalcTextSize(begin, end).x > width - dots) {
    --end;
  }
  draw_list.AddText(position, color, begin, end);
  draw_list.AddText({position.x + ImGui::CalcTextSize(begin, end).x, position.y}, color, "...");
}

} // namespace

void ProfilerPanel::PlotContextDeleter::operator()(ImPlotContext *context) const noexcept {
  ImPlot::DestroyContext(context);
}

ProfilerPanel::ProfilerPanel(GraphicsServices &graphics, const ThemeService &theme,
                             const EditorFonts &fonts, App &app)
    : graphics_(graphics), theme_(theme), fonts_(fonts), app_(app), plots_(ImPlot::CreateContext()),
      renderdoc_(rhi::RenderDocHook::TryAttach()) {}

ProfilerPanel::~ProfilerPanel() = default;

void ProfilerPanel::Record() {
  if (captures_before_ && graphics_.capture == nullptr) {
    const bool written = renderdoc_.CaptureCount() > *captures_before_;
    captures_before_.reset();
    if (auto *notices = app_.Query<Notifications>()) {
      notices->Post(kCaptureNotice, written ? NoticeLevel::Success : NoticeLevel::Error,
                    written ? "Frame captured" : "The frame was not captured",
                    written ? "It is in RenderDoc's list of captures." : "");
    }
  }
  const FrameTimes &times = graphics_.times;
  const u64 frame_idx = graphics_.render.FrameIndex();
  if (!paused_ && times.frame_ms > 0.0f && frame_idx > 0u) {
    // The frame being built has the current index, and the times are of the one before.
    waiting_.Push({.frame = frame_idx - 1u, .frame_ms = times.frame_ms, .cpu_ms = times.cpu_ms});
    const std::optional<u64> gpu_frame = graphics_.render.LastGpuTimingsFrame();
    const auto timings = graphics_.render.LastGpuTimings();
    while (const auto entry = waiting_.Take(gpu_frame)) {
      const std::span<const rhi::GpuPassTiming> matched =
          (gpu_frame && entry->frame == *gpu_frame) ? timings
                                                    : std::span<const rhi::GpuPassTiming>{};
      history_.Record(entry->frame_ms, entry->cpu_ms, matched);
    }
  }
}

VoidResult ProfilerPanel::Capture() {
  if (!CanCapture()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "RenderDoc is not loaded in the editor"});
  }
  captures_before_ = renderdoc_.CaptureCount();
  graphics_.capture = &renderdoc_;
  return {};
}

const FrameHistory::Frame *ProfilerPanel::Pointed() const noexcept {
  if (!pointed_ || history_.Size() == 0u) {
    return nullptr;
  }
  return &history_.At(history_.Nearest(history_.At(history_.Size() - 1u).time - *pointed_));
}

ImU32 ProfilerPanel::PlaceColor(u32 place) const noexcept {
  const bool dark = theme_.Current().polarity == ThemePolarity::Dark;
  return (dark ? kDarkColors : kLightColors)[place];
}

u32 ProfilerPanel::FramesPerPoint(f32 width) const noexcept {
  const f32 frames = static_cast<f32>(history_.Size());
  return std::max(static_cast<u32>(std::ceil(frames / std::max(width / scale_, 1.0f))), 1u);
}

void ProfilerPanel::Refresh() {
  const f64 now = ImGui::GetTime();
  if (refreshed_ >= 0.0 && (paused_ || now - refreshed_ < kRefreshSeconds)) {
    return;
  }
  refreshed_ = now;
  cpu_ = history_.Summarize(&FrameHistory::Frame::cpu_ms);
  gpu_ = history_.Summarize(&FrameHistory::Frame::gpu_ms);
  frame_average_ms_ = history_.Summarize(&FrameHistory::Frame::frame_ms).average;
  if (history_.Size() > 0u) {
    newest_ = history_.At(history_.Size() - 1u);
  }
  memory_ = graphics_.device.QueryMemoryBudget();
  graph_wanted_ = true;
}

void ProfilerPanel::ReadGraph() {
  if (!std::exchange(graph_wanted_, false)) {
    return;
  }
  const gfx::FrameGraph &graph = graphics_.render.LastFrameGraph();
  graph_.passes.clear();
  graph_.targets.clear();
  for (const u32 pass : graph.Compiled().executed_pass_indices) {
    graph_.passes.push_back(graph.Passes()[pass].name);
  }
  // Columns come in the order in which their memory is first used.
  std::vector<gfx::ResourceLifetime> lives = graph.Compiled().resource_lifetimes;
  std::ranges::stable_sort(lives, {}, &gfx::ResourceLifetime::first_exec_order);
  std::vector<u32> slots;
  for (const gfx::ResourceLifetime &life : lives) {
    if (life.last_exec_order >= graph_.passes.size()) {
      continue;
    }
    auto found = std::ranges::find(slots, life.alias_slot);
    if (found == slots.end()) {
      found = slots.insert(slots.end(), life.alias_slot);
    }
    const gfx::GraphResourceDesc &resource = graph.Resources()[life.resource_id];
    graph_.targets.push_back({.name = resource.name,
                              .width = resource.width,
                              .height = resource.height,
                              .buffer_bytes = resource.buffer_bytes,
                              .first = life.first_exec_order,
                              .last = life.last_exec_order,
                              .slot = static_cast<u32>(found - slots.begin())});
  }
  graph_.slots = static_cast<u32>(slots.size());
  graph_.bytes = graphics_.render.Targets().EstimatedBytes();
  graph_.unshared_bytes = graphics_.render.Targets().UnaliasedBytes();
}

void ProfilerPanel::ApplyPlotStyle() const {
  const ThemeTokens::Colors &colors = theme_.Current().colors;
  ImPlotStyle &style = ImPlot::GetStyle();
  const ImVec4 none(0.0f, 0.0f, 0.0f, 0.0f);
  ImVec4 grid = ToImVec4(colors.text_muted);
  grid.w = 0.14f;
  for (const int color : {ImPlotCol_FrameBg, ImPlotCol_PlotBg, ImPlotCol_PlotBorder,
                          ImPlotCol_AxisTick, ImPlotCol_AxisBg}) {
    style.Colors[color] = none;
  }
  style.Colors[ImPlotCol_AxisGrid] = grid;
  style.Colors[ImPlotCol_AxisText] = ToImVec4(colors.text_muted);
  style.PlotBorderSize = 0.0f;
  style.MinorAlpha = 0.0f;
  style.MajorTickLen = {0.0f, 0.0f};
  style.MinorTickLen = {0.0f, 0.0f};
  style.PlotPadding = {0.0f, Px(6.0f)};
  style.LabelPadding = {Px(6.0f), Px(4.0f)};
  style.PlotMinSize = {Px(60.0f), Px(40.0f)};
}

void ProfilerPanel::Draw() {
  scale_ = ImGui::GetStyle().FontScaleMain;
  ImPlot::SetCurrentContext(plots_.get());
  ApplyPlotStyle();
  Refresh();
  next_pointed_.reset();
  DrawButtons();
  if (history_.Size() == 0u) {
    ImGui::TextDisabled("No frame has been recorded yet");
    return;
  }
  DrawFrameTimes();
  DrawPasses();
  DrawGraph();
  DrawMemory();
  pointed_ = next_pointed_;
}

void ProfilerPanel::DrawButtons() {
  if (ImGui::Button(paused_ ? ICON_LC_PLAY "  Resume" : ICON_LC_PAUSE "  Pause")) {
    SetPaused(!paused_);
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!CanCapture());
  if (ImGui::Button(ICON_LC_CAMERA "  Capture frame")) {
    (void)Capture(); // cannot fail while the button is enabled
  }
  ImGui::EndDisabled();
  if (!CanCapture() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Start the editor from RenderDoc to capture frames");
  }
}

void ProfilerPanel::DrawTitle(const char *title, const std::string &detail) {
  ImGui::Dummy({0.0f, Px(8.0f)});
  ImGui::PushFont(fonts_.ui_bold, 0.0f);
  ImGui::TextUnformatted(title);
  ImGui::PopFont();
  if (detail.empty()) {
    return;
  }
  const f32 width = ImGui::CalcTextSize(detail.c_str()).x;
  ImGui::SameLine(0.0f, Px(12.0f));
  if (width > ImGui::GetContentRegionAvail().x) {
    ImGui::NewLine();
  }
  ImGui::TextDisabled("%s", detail.c_str());
}

bool ProfilerPanel::BeginChart(const char *id, ImVec2 size, f32 top) {
  ImGui::PushFont(fonts_.mono, theme_.Current().typography.base_size_px * 0.8f);
  if (!ImPlot::BeginPlot(id, size,
                         ImPlotFlags_CanvasOnly | ImPlotFlags_NoInputs | ImPlotFlags_NoFrame)) {
    ImGui::PopFont();
    return false;
  }
  constexpr f64 kTimes[] = {-FrameHistory::kSeconds, -FrameHistory::kSeconds / 2.0, 0.0};
  constexpr const char *kTimeNames[] = {"-10 s", "-5 s", "now"};
  ImPlot::SetupAxis(ImAxis_X1, nullptr, ImPlotAxisFlags_NoGridLines);
  ImPlot::SetupAxisTicks(ImAxis_X1, kTimes, 3, kTimeNames);
  ImPlot::SetupAxisFormat(ImAxis_Y1, "%g");
  ImPlot::SetupAxesLimits(-FrameHistory::kSeconds, 0.0, 0.0, top, ImPlotCond_Always);
  ImPlot::SetupFinish();
  return true;
}

void ProfilerPanel::DrawPointer() const {
  if (pointed_) {
    const ImVec2 min = ImPlot::GetPlotPos();
    const f32 x = std::floor(ImPlot::PlotToPixels(-*pointed_, 0.0).x) + 0.5f;
    ImPlot::GetPlotDrawList()->AddLine({x, min.y}, {x, min.y + ImPlot::GetPlotSize().y},
                                       ToImU32(theme_.Current().colors.text_muted), 1.0f);
  }
}

void ProfilerPanel::EndChart() {
  const ImVec2 min = ImPlot::GetPlotPos();
  const ImVec2 size = ImPlot::GetPlotSize();
  const ImVec2 max(min.x + size.x, min.y + size.y);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  if (ImGui::IsWindowHovered() && mouse.x >= min.x && mouse.x < max.x && mouse.y >= min.y &&
      mouse.y < max.y) {
    next_pointed_ = std::clamp(-ImPlot::PixelsToPlot(mouse).x, 0.0, FrameHistory::kSeconds);
  }
  ImPlot::EndPlot();
  ImGui::PopFont();
}

void ProfilerPanel::DrawTimeLine(const char *name, ImU32 color, f32 value,
                                 const TimeSummary &summary) {
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const f32 middle = std::floor(at.y + ImGui::GetTextLineHeight() * 0.5f);
  draw_list.AddLine({at.x, middle}, {at.x + Px(12.0f), middle}, color, Px(2.0f));
  ImGui::Dummy({Px(12.0f), ImGui::GetTextLineHeight()});
  ImGui::SameLine(0.0f, Px(6.0f));
  ImGui::TextUnformatted(name);
  ImGui::PushFont(fonts_.mono, 0.0f);
  ImGui::SameLine(0.0f, Px(8.0f));
  ImGui::Text("%5.2f ms", value);
  ImGui::PushFont(nullptr, theme_.Current().typography.base_size_px * 0.85f);
  ImGui::SameLine(0.0f, Px(12.0f));
  ImGui::TextDisabled("average %5.2f  99%% %5.2f", summary.average, summary.p99);
  ImGui::PopFont();
  ImGui::PopFont();
}

void ProfilerPanel::DrawFrameTimes() {
  using Frame = FrameHistory::Frame;
  const Frame *const pointed = Pointed();
  const Frame &newest = history_.At(history_.Size() - 1u);
  const Frame &shown = pointed != nullptr ? *pointed : newest_;
  const f32 frame_ms = pointed != nullptr ? pointed->frame_ms : frame_average_ms_;
  const std::string rate =
      Format("%.0f fps", 1000.0f / std::max(frame_ms, 0.001f)) +
      (pointed != nullptr ? Format(", %.2f s ago", newest.time - shown.time) : std::string());
  DrawTitle("Frame", rate);

  const std::array colors{PlaceColor(0u), PlaceColor(1u)};
  const f32 width = ImGui::GetContentRegionAvail().x;
  DrawTimeLine("CPU", colors[0], shown.cpu_ms, cpu_);
  if (width > Px(620.0f)) {
    ImGui::SameLine(std::floor(width * 0.5f));
  }
  DrawTimeLine("GPU", colors[1], shown.gpu_ms, gpu_);

  // One long frame would press all others flat, so it may leave the chart at the top.
  const f32 top = AxisTop(std::max(cpu_.p99, gpu_.p99), 20.0f);
  if (!BeginChart("##frame", {-1.0f, Px(150.0f)}, top)) {
    return;
  }
  ImDrawList &draw_list = *ImPlot::GetPlotDrawList();
  const ImVec2 min = ImPlot::GetPlotPos();
  const ImVec2 size = ImPlot::GetPlotSize();
  const ImU32 muted = ToImU32(theme_.Current().colors.text_muted);
  f32 drawn = min.y - Px(100.0f);
  ImPlot::PushPlotClipRect();
  for (size_t mark = 0u; mark < std::size(kMarks); ++mark) {
    const f32 y = std::floor(ImPlot::PlotToPixels(0.0, kMarks[mark]).y) + 0.5f;
    const f32 line = ImGui::GetTextLineHeight();
    if (std::abs(y - drawn) < line * 1.2f) {
      continue; // both do not fit
    }
    drawn = y;
    for (f32 x = min.x; x < min.x + size.x; x += Px(10.0f)) {
      draw_list.AddLine({x, y}, {x + Px(6.0f), y}, Faded(muted, 0.6f), 1.0f);
    }
    draw_list.AddText({min.x + Px(4.0f), y - line - Px(1.0f)}, muted, kMarkNames[mark]);
  }
  ImPlot::PopPlotClipRect();

  DrawPointer();

  const u32 per_point = FramesPerPoint(size.x);
  f32 Frame::*const times[] = {&Frame::cpu_ms, &Frame::gpu_ms};
  for (size_t line = 0u; line < std::size(times); ++line) {
    x_.clear();
    high_.clear();
    u64 group = U64_MAX;
    for (u32 i = 0u; i < history_.Size(); ++i) {
      const Frame &frame = history_.At(i);
      // Frames keep their group while they move through the chart, or it would flicker.
      const u64 next = (history_.Dropped() + i) / per_point;
      if (next != group) {
        group = next;
        x_.push_back(static_cast<f32>(frame.time - newest.time));
        high_.push_back(frame.*times[line]);
      } else {
        high_.back() = std::max(high_.back(), frame.*times[line]);
      }
    }
    ImPlotSpec spec;
    spec.LineColor = ImGui::ColorConvertU32ToFloat4(colors[line]);
    spec.LineWeight = Px(1.5f);
    ImPlot::PlotLine(line == 0u ? "CPU" : "GPU", x_.data(), high_.data(),
                     static_cast<int>(x_.size()), spec);
    if (pointed != nullptr) {
      const ImVec2 dot = ImPlot::PlotToPixels(pointed->time - newest.time, pointed->*times[line]);
      ImPlot::PushPlotClipRect(Px(6.0f));
      draw_list.AddCircleFilled(dot, Px(4.0f), colors[line]);
      ImPlot::PopPlotClipRect();
    }
  }
  EndChart();
}

void ProfilerPanel::DrawPasses() {
  DrawTitle("GPU passes",
            Pointed() != nullptr ? "of the frame at the line" : "average of the last 10 s");
  if (gpu_.average <= 0.0f && gpu_.p99 <= 0.0f) {
    ImGui::TextDisabled("The device reports no times of passes");
    return;
  }
  const f32 width = ImGui::GetContentRegionAvail().x;
  const f32 rows = (ImGui::GetTextLineHeight() + Px(4.0f)) * (FrameHistory::kNamed + 1u);
  if (width < Px(560.0f)) {
    DrawPassChart({-1.0f, Px(150.0f)});
    DrawPassTable(width);
    return;
  }
  const f32 table = std::floor(std::min(width * 0.42f, Px(320.0f)));
  const f32 gap = Px(16.0f);
  DrawPassChart({width - table - gap, rows + Px(8.0f)});
  ImGui::SameLine(0.0f, gap);
  DrawPassTable(table);
}

void ProfilerPanel::DrawPassChart(ImVec2 size) {
  using Frame = FrameHistory::Frame;
  if (!BeginChart("##passes", size, AxisTop(gpu_.p99, 0.5f))) {
    return;
  }
  const f64 now = history_.At(history_.Size() - 1u).time;
  // Of the frames that share a point the longest one is shown, so that its parts belong together.
  const u32 per_point = FramesPerPoint(ImPlot::GetPlotSize().x);
  picked_.clear();
  x_.clear();
  u64 group = U64_MAX;
  for (u32 i = 0u; i < history_.Size(); ++i) {
    const u64 next = (history_.Dropped() + i) / per_point;
    if (next != group) {
      group = next;
      picked_.push_back(i);
      x_.push_back(static_cast<f32>(history_.At(i).time - now));
    } else if (history_.At(i).gpu_ms > history_.At(picked_.back()).gpu_ms) {
      picked_.back() = i;
    }
  }
  const int count = static_cast<int>(picked_.size());
  low_.assign(picked_.size(), 0.0f);
  high_.assign(picked_.size(), 0.0f);
  const ImVec4 surface = ToImVec4(theme_.Current().glass_overlays.surface);
  const ImVec4 muted = ToImVec4(theme_.Current().colors.text_muted);
  for (u32 place = 0u; place <= FrameHistory::kNamed; ++place) {
    const bool rest = place == FrameHistory::kNamed;
    const u32 slot = rest ? FrameHistory::kNone : history_.Named()[place];
    if (!rest && slot == FrameHistory::kNone) {
      continue;
    }
    for (size_t i = 0u; i < picked_.size(); ++i) {
      const Frame &frame = history_.At(picked_[i]);
      high_[i] = low_[i] + (rest ? history_.Rest(frame) : frame.passes[slot]);
    }
    ImGui::PushID(static_cast<int>(place));
    ImPlotSpec fill;
    fill.FillColor = rest ? muted : ImGui::ColorConvertU32ToFloat4(PlaceColor(place));
    fill.FillAlpha = rest ? 0.45f : 0.9f;
    ImPlot::PlotShaded("##fill", x_.data(), low_.data(), high_.data(), count, fill);
    ImPlotSpec edge;
    edge.LineColor = {surface.x, surface.y, surface.z, 0.5f};
    edge.LineWeight = 1.0f;
    ImPlot::PlotLine("##edge", x_.data(), high_.data(), count, edge);
    ImGui::PopID();
    std::swap(low_, high_);
  }
  DrawPointer();
  EndChart();
}

void ProfilerPanel::DrawPassTable(f32 width) {
  using Frame = FrameHistory::Frame;
  const Frame *const pointed = Pointed();
  struct Row {
    std::string_view name;
    f32 average = 0.0f; // which orders the rows, so that they stay while the mouse moves
    f32 ms = 0.0f;
    ImU32 color = 0u;
  };
  std::array<Row, FrameHistory::kNamed + 1u> rows{};
  size_t count = 0u;
  f32 named = 0.0f;
  u32 others = 0u;
  for (u32 slot = 0u; slot < FrameHistory::kPasses; ++slot) {
    others += history_.HasPass(slot) ? 1u : 0u;
  }
  for (u32 place = 0u; place < FrameHistory::kNamed; ++place) {
    const u32 slot = history_.Named()[place];
    if (!history_.HasPass(slot)) {
      continue;
    }
    const f32 average = history_.PassAverage(slot);
    rows[count++] = {.name = history_.PassName(slot),
                     .average = average,
                     .ms = pointed != nullptr ? pointed->passes[slot] : average,
                     .color = PlaceColor(place)};
    named += average;
    --others;
  }
  std::sort(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(count),
            [](const Row &a, const Row &b) { return a.average > b.average; });
  const std::string other_name = Format("%u others", others);
  if (others > 0u) {
    rows[count++] = {.name = other_name,
                     .ms = pointed != nullptr ? history_.Rest(*pointed)
                                              : std::max(gpu_.average - named, 0.0f),
                     .color = Faded(ToImU32(theme_.Current().colors.text_muted), 0.6f)};
  }
  const f32 total = std::max(pointed != nullptr ? pointed->gpu_ms : gpu_.average, 1.0e-6f);

  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(Px(6.0f), Px(2.0f)));
  if (ImGui::BeginTable("##pass_table", 3, ImGuiTableFlags_NoSavedSettings, {width, 0.0f})) {
    ImGui::PushFont(fonts_.mono, 0.0f);
    const f32 number = ImGui::CalcTextSize("00.00 ms").x;
    const f32 share = ImGui::CalcTextSize("100%").x;
    ImGui::PopFont();
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, number);
    ImGui::TableSetupColumn("share", ImGuiTableColumnFlags_WidthFixed, share);
    for (const Row &row : std::span(rows).first(count)) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const ImVec2 at = ImGui::GetCursorScreenPos();
      const f32 line = ImGui::GetTextLineHeight();
      const f32 swatch = Px(10.0f);
      const f32 y = std::floor(at.y + (line - swatch) * 0.5f);
      ImGui::GetWindowDrawList()->AddRectFilled({at.x, y}, {at.x + swatch, y + swatch}, row.color,
                                                Px(3.0f));
      const f32 indent = swatch + Px(8.0f);
      ClippedText({at.x + indent, at.y}, ImGui::GetContentRegionAvail().x - indent,
                  ImGui::GetColorU32(ImGuiCol_Text), row.name);
      ImGui::Dummy({0.0f, line});
      ImGui::PushFont(fonts_.mono, 0.0f);
      ImGui::TableNextColumn();
      ImGui::Text("%5.2f ms", row.ms);
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%3.0f%%", 100.0f * row.ms / total);
      ImGui::PopFont();
    }
    ImGui::EndTable();
  }
  ImGui::PopStyleVar();
}

void ProfilerPanel::DrawGraph() {
  DrawTitle("Frame graph", Format("%zu passes, %zu transient targets", graph_.passes.size(),
                                  graph_.targets.size()));
  if (graph_.passes.empty()) {
    ImGui::TextDisabled("No frame graph has run yet");
    return;
  }
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled(
      "All targets of the pool take %s, and would take %s without sharing. Each bar "
      "is the life of a transient target; those in one column share memory.",
      Megabytes(graph_.bytes).c_str(), Megabytes(graph_.unshared_bytes).c_str());
  ImGui::PopTextWrapPos();
  ImGui::Dummy({0.0f, Px(2.0f)});

  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  const ThemeTokens::Colors &colors = theme_.Current().colors;
  const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 muted = ToImU32(colors.text_muted);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const f32 width = ImGui::GetContentRegionAvail().x;
  const f32 row = std::floor(ImGui::GetTextLineHeight() + Px(5.0f));
  const f32 height = row * static_cast<f32>(graph_.passes.size());
  f32 names = 0.0f;
  for (const std::string &pass : graph_.passes) {
    names = std::max(names, ImGui::CalcTextSize(pass.c_str()).x);
  }
  names = std::floor(std::min(names + Px(24.0f), width * 0.62f));
  const f32 lane =
      std::min((width - names) / static_cast<f32>(std::max(graph_.slots, 1u)), Px(28.0f));
  ImGui::InvisibleButton("##graph", {std::max(width, 1.0f), height});
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const bool hovered = ImGui::IsItemHovered();
  const u32 hovered_pass =
      hovered ? std::min(static_cast<u32>(std::max(mouse.y - origin.y, 0.0f) / row),
                         static_cast<u32>(graph_.passes.size() - 1u))
              : U32_MAX;

  for (u32 pass = 0u; pass < graph_.passes.size(); ++pass) {
    const f32 y = origin.y + row * static_cast<f32>(pass);
    if (pass == hovered_pass) {
      draw_list.AddRectFilled({origin.x - Px(4.0f), y}, {origin.x + width, y + row},
                              Faded(muted, 0.12f), Px(4.0f));
    }
    const f32 line = std::floor(y + Px(2.5f));
    ClippedText({origin.x, line}, names - Px(16.0f), text, graph_.passes[pass]);
  }
  const Target *hovered_target = nullptr;
  const ImU32 accent = ToImU32(colors.accent);
  const f32 bar = std::min(lane - Px(2.0f), Px(12.0f));
  for (const Target &target : graph_.targets) {
    const f32 left = origin.x + names + lane * static_cast<f32>(target.slot);
    const f32 top = origin.y + row * static_cast<f32>(target.first);
    const f32 bottom = origin.y + row * static_cast<f32>(target.last + 1u);
    const bool over =
        hovered && mouse.x >= left && mouse.x < left + lane && mouse.y >= top && mouse.y < bottom;
    if (over) {
      hovered_target = &target;
    }
    draw_list.AddRectFilled({left, top + Px(2.0f)}, {left + bar, bottom - Px(2.0f)},
                            Faded(accent, over ? 1.0f : 0.65f), Px(3.0f));
  }
  if (hovered_target != nullptr) {
    const auto sharing = std::ranges::count(graph_.targets, hovered_target->slot, &Target::slot);
    std::string tip = hovered_target->name + "\n";
    tip += hovered_target->width > 0u
               ? Format("%u x %u\n", hovered_target->width, hovered_target->height)
               : Megabytes(hovered_target->buffer_bytes) + "\n";
    tip +=
        hovered_target->first == hovered_target->last
            ? "Only in " + graph_.passes[hovered_target->first]
            : graph_.passes[hovered_target->first] + " to " + graph_.passes[hovered_target->last];
    if (sharing > 1) {
      tip += Format("\nShares its memory with %d more", static_cast<int>(sharing - 1));
    }
    ImGui::SetTooltip("%s", tip.c_str());
  }
}

void ProfilerPanel::DrawMemory() {
  const u64 used = memory_.device_used_bytes;
  const u64 budget = memory_.device_budget_bytes;
  DrawTitle("Memory", budget > 0u ? Megabytes(used) + " used of " + Megabytes(budget) +
                                        " that the system lets the editor use"
                                  : std::string());
  if (budget == 0u) {
    ImGui::TextDisabled("The device does not report its memory");
    return;
  }
  const f32 share = std::clamp(static_cast<f32>(used) / static_cast<f32>(budget), 0.0f, 1.0f);
  const ThemeTokens::Colors &colors = theme_.Current().colors;
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ImVec2 size(ImGui::GetContentRegionAvail().x, Px(8.0f));
  const f32 rounding = size.y * 0.5f;
  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.AddRectFilled(min, {min.x + size.x, min.y + size.y},
                          Faded(ToImU32(colors.text_muted), 0.2f), rounding);
  const bool scarce = share > 0.9f;
  draw_list.AddRectFilled(min, {min.x + std::max(size.x * share, size.y), min.y + size.y},
                          ToImU32(scarce ? colors.warning : colors.accent), rounding);
  ImGui::Dummy(size);
  if (scarce) {
    ImGui::TextUnformatted(ICON_LC_TRIANGLE_ALERT "  Device memory is almost used up");
  }
  ImGui::Dummy({0.0f, Px(4.0f)});
}

} // namespace mosaic::editor
