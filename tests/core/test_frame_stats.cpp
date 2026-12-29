#include <doctest.h>

#include <mosaic/stats/frame_stats.hpp>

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
