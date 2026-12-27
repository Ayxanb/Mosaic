#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "modules/editor_profiler/frame_history.hpp"

struct ImPlotContext;

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

class ThemeService;
struct EditorFonts;
struct GraphicsServices;

/// Records what every frame costs and draws the page that shows it.
class ProfilerPanel {
public:
  /// All of them must outlive the panel. Notices are posted if `app` has Notifications by then.
  ProfilerPanel(GraphicsServices &graphics, const ThemeService &theme, const EditorFonts &fonts,
                App &app);
  ~ProfilerPanel();
  ProfilerPanel(const ProfilerPanel &) = delete;
  ProfilerPanel &operator=(const ProfilerPanel &) = delete;

  /// Call once for every frame, whether the panel is visible or not.
  void Record();
  /// Reads the frame graph if the panel needs it. Call between two frames: the graph is empty from
  /// BeginFrame until the frame ends.
  void ReadGraph();
  void Draw();

  /// While paused nothing is recorded, so that all charts stand still.
  void SetPaused(bool paused) noexcept {
    paused_ = paused;
    waiting_.Clear();
  }
  [[nodiscard]] bool IsPaused() const noexcept { return paused_; }

  /// Whether RenderDoc was in the process when the panel was made.
  [[nodiscard]] bool CanCapture() const noexcept { return renderdoc_.IsAttached(); }
  /// Captures the frame being built. Whether that worked is posted as a notice.
  [[nodiscard]] VoidResult Capture();

  [[nodiscard]] const FrameHistory &History() const noexcept { return history_; }

private:
  struct PlotContextDeleter {
    void operator()(ImPlotContext *context) const noexcept;
  };

  /// The part of a frame that a transient target is needed for, as positions in Graph::passes.
  struct Target {
    std::string name{};
    u32 width = 0u; // zero for a buffer
    u32 height = 0u;
    u64 buffer_bytes = 0u;
    u32 first = 0u;
    u32 last = 0u;
    u32 slot = 0u; // targets of one slot share their memory
  };
  struct Graph {
    std::vector<std::string> passes{}; // in the order they ran
    std::vector<Target> targets{};
    u32 slots = 0u;
    u64 bytes = 0u;
    u64 unshared_bytes = 0u;
  };

  // The numbers that would be unreadable if they changed with every frame.
  void Refresh();
  void ApplyPlotStyle() const;

  void DrawButtons();
  void DrawTitle(const char *title, const std::string &detail = {});
  void DrawFrameTimes();
  void DrawTimeLine(const char *name, ImU32 color, f32 value, const TimeSummary &summary);
  void DrawPasses();
  void DrawPassChart(ImVec2 size);
  void DrawPassTable(f32 width);
  void DrawGraph();
  void DrawMemory();

  // Opens a chart of the last seconds, up to `top` milliseconds. EndChart must follow if it is
  // true; it finds the frame under the mouse, which DrawPointer marks with a line.
  [[nodiscard]] bool BeginChart(const char *id, ImVec2 size, f32 top);
  void DrawPointer() const;
  void EndChart();

  [[nodiscard]] f32 Px(f32 length) const noexcept { return length * scale_; }
  // The frame under the mouse in one of the charts, or null.
  [[nodiscard]] const FrameHistory::Frame *Pointed() const noexcept;
  [[nodiscard]] ImU32 PlaceColor(u32 place) const noexcept;
  // How many frames of the history share a point of a chart that is `width` wide.
  [[nodiscard]] u32 FramesPerPoint(f32 width) const noexcept;

  GraphicsServices &graphics_;
  const ThemeService &theme_;
  const EditorFonts &fonts_;
  App &app_;
  std::unique_ptr<ImPlotContext, PlotContextDeleter> plots_{};
  FrameHistory history_{};
  FrameQueue waiting_{};
  bool paused_ = false;

  rhi::RenderDocHook renderdoc_{};
  std::optional<u64> captures_before_{}; // while a capture is on its way

  f32 scale_ = 1.0f;
  f64 refreshed_ = -1.0;
  FrameHistory::Frame newest_{}; // as of the last refresh
  f32 frame_average_ms_ = 0.0f;
  TimeSummary cpu_{};
  TimeSummary gpu_{};
  rhi::MemoryBudget memory_{};
  Graph graph_{};
  bool graph_wanted_ = false;

  std::optional<f64> pointed_{};      // seconds before the newest frame
  std::optional<f64> next_pointed_{}; // found by the charts of this frame
  std::vector<f32> x_{};
  std::vector<f32> low_{};
  std::vector<f32> high_{};
  std::vector<u32> picked_{};
};

} // namespace mosaic::editor
