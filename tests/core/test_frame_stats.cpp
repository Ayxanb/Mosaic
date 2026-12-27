#include <doctest.h>

#include <mosaic/stats/frame_stats.hpp>

#include <cmath>
#include <limits>
#include <string>

using namespace mosaic;

TEST_CASE("FrameStats::ResetCounters clears per-frame counters but keeps timings") {
  stats::FrameStats s;
  s.draw_calls = 42;
  s.instances = 7;
  s.triangles = 1000;
  s.batches_culled = 3;
  s.objects_submitted = 5;
  s.objects_skipped = 2;
  s.lights_total = 4;
  s.entities_total = 100;
  s.shadow_skip = stats::ShadowSkip::NO_LIGHTS;
  s.cpu_frame_ms = 16.6f;
  s.gpu_geometry_ms = 3.2f;

  s.ResetCounters();

  CHECK(s.draw_calls == 0);
  CHECK(s.instances == 0);
  CHECK(s.triangles == 0);
  CHECK(s.batches_culled == 0);
  CHECK(s.objects_submitted == 0);
  CHECK(s.objects_skipped == 0);
  CHECK(s.lights_total == 0);
  CHECK(s.entities_total == 0);
  CHECK(s.shadow_skip == stats::ShadowSkip::RENDERED);

  /* Timings are last-frame measurements the HUD still needs to read this frame
   * - not reset. */
  CHECK(s.cpu_frame_ms == doctest::Approx(16.6f));
  CHECK(s.gpu_geometry_ms == doctest::Approx(3.2f));
}

TEST_CASE("stats::ToString names every ShadowSkip reason") {
  CHECK(std::string(stats::ToString(stats::ShadowSkip::RENDERED)) == "rendered");
  CHECK(std::string(stats::ToString(stats::ShadowSkip::NO_TARGETS)) == "no render targets");
  CHECK(std::string(stats::ToString(stats::ShadowSkip::NO_LIGHTS)) == "no lights in context");
  CHECK(std::string(stats::ToString(stats::ShadowSkip::NO_OPAQUE_GEOMETRY)).find("opaque") !=
        std::string::npos);
  CHECK(std::string(stats::ToString(stats::ShadowSkip::INVALID_PSO)).find("PSO") !=
        std::string::npos);
  CHECK(std::string(stats::ToString(stats::ShadowSkip::NO_CASTERS)).find("casting") !=
        std::string::npos);
}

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
