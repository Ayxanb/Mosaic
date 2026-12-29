#include <doctest.h>

#include <mosaic/stats/frame_stats.hpp>

#include <cmath>
#include <limits>

using namespace mosaic;

TEST_CASE("FrameTimeHistory reports percentiles, overruns, and evicts old samples") {
  stats::FrameTimeHistory history;
  CHECK(history.ComputePercentiles().sample_count == 0u);

  for (u32 i = 1u; i <= 101u; ++i)
    history.PushFrameMs(static_cast<f32>(i), 100.0f);
  const stats::FrameTimePercentiles p = history.ComputePercentiles();
  CHECK(p.sample_count == 101u);
  CHECK(p.min_ms == doctest::Approx(1.0f));
  CHECK(p.max_ms == doctest::Approx(101.0f));
  CHECK(p.avg_ms == doctest::Approx(51.0f));
  CHECK(p.p50_ms == doctest::Approx(51.0f));
  CHECK(p.p95_ms == doctest::Approx(96.0f));
  CHECK(p.p99_ms == doctest::Approx(100.0f));
  CHECK(p.budget_overruns == 1u);

  for (u32 i = 0u; i < stats::FrameTimeHistory::kHistoryCapacity; ++i)
    history.PushFrameMs(5.0f);
  const stats::FrameTimePercentiles full = history.ComputePercentiles();
  CHECK(full.sample_count == stats::FrameTimeHistory::kHistoryCapacity);
  CHECK(full.max_ms == doctest::Approx(5.0f));
  CHECK(full.fps == doctest::Approx(200.0f));

  history.Reset();
  CHECK(history.ComputePercentiles().sample_count == 0u);
}

TEST_CASE("FrameTimeHistory ignores NaN, Inf, and negative samples") {
  stats::FrameTimeHistory history;

  history.PushFrameMs(10.0f, 16.0f);
  history.PushFrameMs(std::numeric_limits<f32>::quiet_NaN(), 16.0f);
  history.PushFrameMs(std::numeric_limits<f32>::infinity(), 16.0f);
  history.PushFrameMs(-std::numeric_limits<f32>::infinity(), 16.0f);
  history.PushFrameMs(-5.0f, 16.0f);
  history.PushFrameMs(20.0f, 16.0f);
  history.PushFrameMs(30.0f, std::numeric_limits<f32>::quiet_NaN());

  const stats::FrameTimePercentiles p = history.ComputePercentiles();
  CHECK(p.sample_count == 3u);
  CHECK(p.budget_overruns == 1u);
  CHECK(std::isfinite(p.min_ms));
  CHECK(std::isfinite(p.max_ms));
  CHECK(std::isfinite(p.avg_ms));
  CHECK(std::isfinite(p.p50_ms));
  CHECK(std::isfinite(p.p95_ms));
  CHECK(std::isfinite(p.p99_ms));
  CHECK(p.min_ms == doctest::Approx(10.0f));
  CHECK(p.p50_ms == doctest::Approx(20.0f));
  CHECK(p.max_ms == doctest::Approx(30.0f));
}
