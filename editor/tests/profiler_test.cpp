#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include "modules/editor_profiler/frame_history.hpp"

namespace {

size_t g_allocations = 0u; // counts what this program allocates, for "recording allocates nothing"

} // namespace

void *operator new(std::size_t size) {
  ++g_allocations;
  if (void *memory = std::malloc(size)) {
    return memory;
  }
  std::abort();
}
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }

namespace {

using namespace mosaic;
using namespace mosaic::editor;

[[nodiscard]] rhi::GpuPassTiming Pass(const std::string &name, f64 ms) {
  rhi::GpuPassTiming timing{.gpu_ms = ms};
  std::snprintf(timing.name, sizeof(timing.name), "%s", name.c_str());
  return timing;
}

[[nodiscard]] u32 SlotOf(const FrameHistory &history, std::string_view name) {
  for (u32 slot = 0u; slot < FrameHistory::kPasses; ++slot) {
    if (history.PassName(slot) == name) {
      return slot;
    }
  }
  return FrameHistory::kNone;
}

[[nodiscard]] u32 PlaceOf(const FrameHistory &history, std::string_view name) {
  const auto &named = history.Named();
  const auto found = std::ranges::find(named, SlotOf(history, name));
  return found == named.end() || *found == FrameHistory::kNone
             ? FrameHistory::kNone
             : static_cast<u32>(found - named.begin());
}

TEST_CASE("frames are held for ten seconds") {
  FrameHistory history;
  CHECK(history.Size() == 0u);
  CHECK(history.Nearest(1.0) == FrameHistory::kNone);
  CHECK(history.Summarize(&FrameHistory::Frame::cpu_ms).average == 0.0f);
  for (u32 i = 0u; i < 300u; ++i) {
    history.Record(100.0f, static_cast<f32>(i), {});
  }
  CHECK(history.Size() >= 100u);
  CHECK(history.Size() <= 102u);
  CHECK(history.Dropped() + history.Size() == 300u);
  CHECK(history.At(history.Size() - 1u).cpu_ms == 299.0f);
  CHECK(history.At(0u).cpu_ms == static_cast<f32>(300u - history.Size()));
}

TEST_CASE("the ring wraps when frames are too many") {
  FrameHistory history;
  const std::vector passes{Pass("A", 0.5), Pass("B", 0.25)};
  const u32 count = FrameHistory::kCapacity * 2u + 7u;
  for (u32 i = 0u; i < count; ++i) {
    history.Record(1.0f, static_cast<f32>(i), passes);
  }
  REQUIRE(history.Size() == FrameHistory::kCapacity);
  for (u32 i = 0u; i < history.Size(); ++i) {
    REQUIRE(history.At(i).cpu_ms == static_cast<f32>(count - FrameHistory::kCapacity + i));
  }
  CHECK(history.PassAverage(SlotOf(history, "A")) == doctest::Approx(0.5));
  CHECK(history.PassAverage(SlotOf(history, "B")) == doctest::Approx(0.25));
}

TEST_CASE("the frame closest to a time is found") {
  FrameHistory history;
  for (u32 i = 0u; i < 20u; ++i) {
    history.Record(100.0f, 0.0f, {}); // at 0.1, 0.2, ... 2.0
  }
  CHECK(history.Nearest(-1.0) == 0u);
  CHECK(history.Nearest(0.52) == 4u);
  CHECK(history.Nearest(0.58) == 5u);
  CHECK(history.Nearest(99.0) == 19u);
}

TEST_CASE("average and percentile") {
  FrameHistory history;
  for (u32 i = 0u; i < 200u; ++i) {
    // 1 to 200 in an order that is not sorted
    history.Record(1.0f, static_cast<f32>((i * 77u) % 200u + 1u), {});
  }
  const TimeSummary summary = history.Summarize(&FrameHistory::Frame::cpu_ms);
  CHECK(summary.average == doctest::Approx(100.5));
  CHECK(summary.p99 == 198.0f);
  FrameHistory one;
  one.Record(1.0f, 3.0f, {});
  CHECK(one.Summarize(&FrameHistory::Frame::cpu_ms).p99 == 3.0f);
}

TEST_CASE("passes come and go") {
  FrameHistory history;
  history.Record(10.0f, 1.0f, std::vector{Pass("Sky", 1.0), Pass("Blur", 2.0), Pass("Blur", 3.0)});
  CHECK(history.At(0u).gpu_ms == doctest::Approx(6.0));
  const u32 blur = SlotOf(history, "Blur");
  REQUIRE(blur != FrameHistory::kNone);
  CHECK(history.At(0u).passes[blur] == doctest::Approx(5.0));
  // Another order does not mix them up.
  history.Record(10.0f, 1.0f, std::vector{Pass("Blur", 1.0), Pass("Sky", 4.0)});
  CHECK(SlotOf(history, "Blur") == blur);
  CHECK(history.At(1u).passes[blur] == doctest::Approx(1.0));
  // Forgotten with the last frame that had it, and not before.
  for (u32 i = 0u; i < 9u; ++i) {
    history.Record(1000.0f, 1.0f, std::vector{Pass("Sky", 1.0)});
  }
  CHECK(SlotOf(history, "Blur") == blur);
  for (u32 i = 0u; i < 3u; ++i) {
    history.Record(1000.0f, 1.0f, std::vector{Pass("Sky", 1.0)});
  }
  CHECK(SlotOf(history, "Blur") == FrameHistory::kNone);
  CHECK_FALSE(history.HasPass(blur));
}

TEST_CASE("many short-lived passes do not use up the slots") {
  FrameHistory history;
  for (u32 i = 0u; i < 400u; ++i) {
    history.Record(1000.0f, 1.0f, std::vector{Pass("Pass " + std::to_string(i), 1.0)});
    REQUIRE(SlotOf(history, "Pass " + std::to_string(i)) != FrameHistory::kNone);
  }
  // More at once than there are slots: the times still add up.
  std::vector<rhi::GpuPassTiming> many;
  for (u32 i = 0u; i < FrameHistory::kPasses + 10u; ++i) {
    many.push_back(Pass("Many " + std::to_string(i), 1.0));
  }
  history.Record(1000.0f, 1.0f, many);
  CHECK(history.At(history.Size() - 1u).gpu_ms == doctest::Approx(FrameHistory::kPasses + 10.0));
}

TEST_CASE("the biggest eight are named and the rest is one") {
  FrameHistory history;
  std::vector<rhi::GpuPassTiming> passes;
  for (u32 i = 0u; i < 12u; ++i) {
    passes.push_back(Pass("P" + std::to_string(i), 1.0 + i));
  }
  for (u32 i = 0u; i < 40u; ++i) {
    history.Record(1.0f, 1.0f, passes);
  }
  for (u32 i = 0u; i < 12u; ++i) {
    CHECK((PlaceOf(history, "P" + std::to_string(i)) != FrameHistory::kNone) == (i >= 4u));
  }
  CHECK(history.Rest(history.At(0u)) == doctest::Approx(1.0 + 2.0 + 3.0 + 4.0));
}

TEST_CASE("a pass keeps its color") {
  FrameHistory history;
  std::vector<rhi::GpuPassTiming> passes;
  for (u32 i = 0u; i < 9u; ++i) {
    passes.push_back(Pass("P" + std::to_string(i), 10.0 - i));
  }
  history.Record(100.0f, 1.0f, passes);
  std::vector<u32> places;
  for (u32 i = 0u; i < 8u; ++i) {
    places.push_back(PlaceOf(history, "P" + std::to_string(i)));
    CHECK(places.back() != FrameHistory::kNone);
  }
  const auto run = [&](u32 frames) {
    for (u32 i = 0u; i < frames; ++i) {
      history.Record(100.0f, 1.0f, passes);
    }
  };
  // Another order of cost does not repaint anything.
  for (u32 i = 0u; i < 8u; ++i) {
    passes[i].gpu_ms = 3.0 + i;
  }
  run(160u);
  for (u32 i = 0u; i < 8u; ++i) {
    CHECK(PlaceOf(history, "P" + std::to_string(i)) == places[i]);
  }
  // A little more than the last of them is not enough to take its place, much more is.
  passes[8].gpu_ms = 3.3;
  run(160u);
  CHECK(PlaceOf(history, "P8") == FrameHistory::kNone);
  passes[8].gpu_ms = 20.0;
  run(160u);
  CHECK(PlaceOf(history, "P8") == places[0]);
  CHECK(PlaceOf(history, "P0") == FrameHistory::kNone);
  for (u32 i = 1u; i < 8u; ++i) {
    CHECK(PlaceOf(history, "P" + std::to_string(i)) == places[i]);
  }
  // The one that comes back gets its color again.
  passes[8].gpu_ms = 0.1;
  run(160u);
  CHECK(PlaceOf(history, "P0") == places[0]);
}

TEST_CASE("recording is cheap and allocates nothing") {
  FrameHistory history;
  std::vector<rhi::GpuPassTiming> passes;
  for (u32 i = 0u; i < rhi::kMaxGpuPassTimings; ++i) {
    passes.push_back(Pass("A pass with a longer name " + std::to_string(i), 0.1 * i));
  }
  const u32 count = FrameHistory::kCapacity * 3u;
  const size_t before = g_allocations;
  const auto start = std::chrono::steady_clock::now();
  for (u32 i = 0u; i < count; ++i) {
    history.Record(4.0f, 1.0f, passes);
  }
  const auto end = std::chrono::steady_clock::now();
  CHECK(g_allocations == before);
  const f64 each = std::chrono::duration<f64, std::milli>(end - start).count() / count;
  MESSAGE("recording a frame of ", passes.size(), " passes takes ", each, " ms");
  CHECK(each < 0.05);
}

TEST_CASE("frames wait for the times of their passes") {
  FrameQueue queue;
  CHECK_FALSE(queue.Take(5u).has_value());
  for (u64 frame = 10u; frame < 13u; ++frame) {
    queue.Push({.frame = frame, .cpu_ms = static_cast<f32>(frame)});
  }
  CHECK_FALSE(queue.Take(std::nullopt).has_value());
  CHECK_FALSE(queue.Take(9u).has_value());
  CHECK(queue.Take(10u)->cpu_ms == 10.0f);
  CHECK_FALSE(queue.Take(10u).has_value());
  // A frame that was never measured does not hold up the others.
  CHECK(queue.Take(12u)->frame == 11u);
  CHECK(queue.Take(12u)->frame == 12u);
  CHECK_FALSE(queue.Take(12u).has_value());

  // Without any measurement, a frame goes on once there is no room for more.
  u64 taken = 0u;
  for (u64 frame = 0u; frame < 40u; ++frame) {
    queue.Push({.frame = frame});
    while (const auto entry = queue.Take(std::nullopt)) {
      CHECK(entry->frame == taken++);
    }
  }
  CHECK(taken == 33u);
  queue.Clear();
  CHECK_FALSE(queue.Take(100u).has_value());
}

} // namespace
