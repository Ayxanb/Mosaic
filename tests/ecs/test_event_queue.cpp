#include <doctest.h>

#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/event_queue.hpp>
#include <thread>
#include <vector>

using namespace mosaic;
using ecs::EventNameHash;
using ecs::EventQueue;

namespace {

struct DamageEvent {
  static constexpr std::string_view kEventName = "test::DamageEvent";
  u32 target = 0;
  f32 amount = 0.0f;
};

struct SpawnEvent {
  static constexpr std::string_view kEventName = "test::SpawnEvent";
  i32 kind = 0;
};

} /* namespace */

TEST_CASE("EventQueue: publish is invisible until the next SwapBuffers") {
  EventQueue q;
  q.Publish(DamageEvent{.target = 7, .amount = 2.5f});

  CHECK(q.Read<DamageEvent>().empty());

  q.SwapBuffers();
  auto evs = q.Read<DamageEvent>();
  REQUIRE(evs.size() == 1);
  CHECK(evs[0].target == 7);
  CHECK(evs[0].amount == doctest::Approx(2.5f));
}

TEST_CASE("EventQueue: events survive exactly one frame") {
  EventQueue q;
  q.Publish(DamageEvent{.target = 1});
  q.SwapBuffers();
  CHECK(q.Read<DamageEvent>().size() == 1);

  q.SwapBuffers();
  CHECK(q.Read<DamageEvent>().empty());
}

TEST_CASE("EventQueue: publish order is preserved within a frame") {
  EventQueue q;
  for (u32 i = 0; i < 100; ++i)
    q.Publish(DamageEvent{.target = i});
  q.SwapBuffers();

  auto evs = q.Read<DamageEvent>();
  REQUIRE(evs.size() == 100);
  for (u32 i = 0; i < 100; ++i)
    CHECK(evs[i].target == i);
}

TEST_CASE("EventQueue: channels are independent per event type") {
  EventQueue q;
  q.Publish(DamageEvent{.target = 3});
  q.Publish(SpawnEvent{.kind = -1});
  q.SwapBuffers();

  CHECK(q.Read<DamageEvent>().size() == 1);
  REQUIRE(q.Read<SpawnEvent>().size() == 1);
  CHECK(q.Read<SpawnEvent>()[0].kind == -1);
}

TEST_CASE("EventQueue: publishing while reading last frame's events") {
  EventQueue q;
  q.Publish(DamageEvent{.target = 1});
  q.SwapBuffers();

  /* A consumer system reacting to last frame's event publishes a new one -
     the read span must not see it, and it must arrive next frame. */
  auto evs = q.Read<DamageEvent>();
  REQUIRE(evs.size() == 1);
  q.Publish(DamageEvent{.target = evs[0].target + 1});
  CHECK(q.Read<DamageEvent>().size() == 1);

  q.SwapBuffers();
  auto next = q.Read<DamageEvent>();
  REQUIRE(next.size() == 1);
  CHECK(next[0].target == 2);
}

TEST_CASE("EventQueue: Clear drops both buffers") {
  EventQueue q;
  q.Publish(DamageEvent{});
  q.SwapBuffers();
  q.Publish(DamageEvent{});
  q.Clear();

  CHECK(q.Read<DamageEvent>().empty());
  q.SwapBuffers();
  CHECK(q.Read<DamageEvent>().empty());
}

TEST_CASE("EventQueue: EventNameHash is the DLL-stable channel identity") {
  /* FNV-1a 64 known-answer + the empty-string offset basis; two modules
     hashing the same stable name must land on the same channel. */
  CHECK(EventNameHash("") == 14695981039346656037ull); /* code-hygiene: allow */
  CHECK(EventNameHash("test::DamageEvent") == EventNameHash("test::DamageEvent"));
  CHECK(EventNameHash("test::DamageEvent") != EventNameHash("test::SpawnEvent"));
}

TEST_CASE("EventQueue: concurrent publishers lose no events") {
  EventQueue q;
  constexpr u32 kThreads = 8, kPerThread = 500;
  std::vector<std::thread> workers;
  for (u32 t = 0; t < kThreads; ++t)
    workers.emplace_back([&q, t] {
      for (u32 i = 0; i < kPerThread; ++i)
        q.Publish(DamageEvent{.target = t});
    });
  for (std::thread &w : workers)
    w.join();
  q.SwapBuffers();

  auto evs = q.Read<DamageEvent>();
  REQUIRE(evs.size() == kThreads * kPerThread);
  u32 per_thread[kThreads] = {};
  for (const DamageEvent &e : evs) {
    REQUIRE(e.target < kThreads);
    ++per_thread[e.target];
  }
  for (u32 t = 0; t < kThreads; ++t)
    CHECK(per_thread[t] == kPerThread);
}

TEST_CASE("EventQueue: move transfers pending and readable events") {
  EventQueue q;
  q.Publish(DamageEvent{.target = 1});
  q.SwapBuffers();
  q.Publish(DamageEvent{.target = 2});

  EventQueue moved = std::move(q);
  CHECK(moved.Read<DamageEvent>().size() == 1);
  moved.SwapBuffers();
  auto evs = moved.Read<DamageEvent>();
  REQUIRE(evs.size() == 1);
  CHECK(evs[0].target == 2);
}

TEST_CASE("EventQueue: jobsystem worker-local concurrent publish and lock-free "
          "read") {
  REQUIRE(jobsystem::Initialize(4));
  EventQueue q;
  q.Publish(DamageEvent{.target = 999u, .amount = 1.0f});
  q.SwapBuffers();

  constexpr u32 kEvents = 4000u;
  jobsystem::ParallelFor(0u, kEvents, 64u, [&](u32 i) {
    /* Concurrent lock-free read of previous frame while publishing next frame.
     */
    const auto prev = q.Read<DamageEvent>();
    CHECK(prev.size() == 1u);
    q.Publish(DamageEvent{.target = i, .amount = 2.0f});
  });

  q.SwapBuffers();
  const auto next = q.Read<DamageEvent>();
  REQUIRE(next.size() == kEvents);
}
