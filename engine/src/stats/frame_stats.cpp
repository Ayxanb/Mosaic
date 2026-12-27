#include <mosaic/stats/frame_stats.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace mosaic::stats {

namespace {

f32 InterpolatedPercentile(const std::array<f32, FrameTimeHistory::kHistoryCapacity> &sorted,
                           u32 count, f64 fraction) noexcept {
  if (count == 0u) {
    return 0.0f;
  }
  if (count == 1u) {
    return sorted[0];
  }
  const f64 pos = fraction * static_cast<f64>(count - 1u);
  const auto lo = static_cast<std::size_t>(std::floor(pos));
  const auto hi = static_cast<std::size_t>(std::ceil(pos));
  if (lo == hi) {
    return sorted[lo];
  }
  const f64 t = pos - static_cast<f64>(lo);
  return static_cast<f32>(static_cast<f64>(sorted[lo]) +
                          t * (static_cast<f64>(sorted[hi]) - static_cast<f64>(sorted[lo])));
}

} /* anonymous namespace */

void FrameTimeHistory::PushFrameMs(f32 frame_ms, f32 budget_ms) noexcept {
  if (!std::isfinite(frame_ms) || frame_ms < 0.0f) {
    return;
  }
  samples_[write_index_] = (frame_ms == 0.0f) ? 0.0f : frame_ms;
  write_index_ = (write_index_ + 1u) % kHistoryCapacity;
  if (count_ < kHistoryCapacity) {
    ++count_;
  }
  if (std::isfinite(budget_ms) && frame_ms > budget_ms) {
    ++budget_overruns_;
  }
}

FrameTimePercentiles FrameTimeHistory::ComputePercentiles() const noexcept {
  FrameTimePercentiles out{};
  out.sample_count = count_;
  out.budget_overruns = budget_overruns_;
  if (count_ == 0u) {
    return out;
  }

  std::array<f32, kHistoryCapacity> sorted{};
  f64 sum = 0.0;
  for (u32 i = 0u; i < count_; ++i) {
    const f32 v = samples_[i];
    sorted[i] = v;
    sum += static_cast<f64>(v);
  }

  std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count_));

  out.min_ms = sorted[0];
  out.max_ms = sorted[count_ - 1u];
  out.avg_ms = static_cast<f32>(sum / static_cast<f64>(count_));
  out.p50_ms = InterpolatedPercentile(sorted, count_, 0.50);
  out.p95_ms = InterpolatedPercentile(sorted, count_, 0.95);
  out.p99_ms = InterpolatedPercentile(sorted, count_, 0.99);
  out.fps = (out.avg_ms > 0.0f) ? (1000.0f / out.avg_ms) : 0.0f;
  return out;
}

void FrameTimeHistory::Reset() noexcept {
  samples_.fill(0.0f);
  write_index_ = 0u;
  count_ = 0u;
  budget_overruns_ = 0u;
}

} /* namespace mosaic::stats */
