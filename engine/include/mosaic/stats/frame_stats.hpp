#pragma once

// Rolling frame-time history and its percentiles: a plain, unsynchronized value the application
// owns.

#include <mosaic/base/defines.hpp>

#include <array>

namespace mosaic::stats {

/// Times in milliseconds over the retained window; budget_overruns counts since the last Reset.
struct FrameTimePercentiles {
  f32 avg_ms = 0.0f;
  f32 min_ms = 0.0f;
  f32 max_ms = 0.0f;
  f32 p50_ms = 0.0f;
  f32 p95_ms = 0.0f;
  f32 p99_ms = 0.0f;
  f32 fps = 0.0f;
  u32 sample_count = 0u;
  u64 budget_overruns = 0u;
};

/// Rolling window of the last kHistoryCapacity frame times. Not synchronized.
class MOSAIC_STATS_API FrameTimeHistory {
public:
  static constexpr u32 kHistoryCapacity = 240u;

  /// Adds a sample; values above budget_ms count as overruns.
  void PushFrameMs(f32 frame_ms, f32 budget_ms = 16.6667f) noexcept;
  /// Percentiles are linearly interpolated; all zero without samples. Sorts a stack copy of the
  /// window.
  [[nodiscard]] FrameTimePercentiles ComputePercentiles() const noexcept;
  void Reset() noexcept;

private:
  std::array<f32, kHistoryCapacity> samples_{};
  u32 write_index_ = 0u;
  u32 count_ = 0u;
  u64 budget_overruns_ = 0u;
};

} // namespace mosaic::stats
