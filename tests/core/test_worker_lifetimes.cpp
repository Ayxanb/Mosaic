#include <doctest.h>

#include <atomic>
#include <memory>
#include <stdexcept>

#include <mosaic/core/jobsystem.hpp>

using namespace mosaic;

#if defined(__cpp_exceptions)
TEST_CASE("Job failure reaches Wait after all submitted work is drained") {
  jobsystem::Counter counter;
  std::atomic<int> completed{0};
  counter.Submit([](const jobsystem::JobArgs &) { throw std::runtime_error("worker failure"); });
  for (int job = 0; job < 32; ++job)
    counter.Submit([&](const jobsystem::JobArgs &) { ++completed; });
  CHECK_THROWS_AS(counter.Wait(), std::runtime_error);
  CHECK(completed == 32);
  CHECK(counter.PendingCount() == 0);
  counter.Submit([&](const jobsystem::JobArgs &) { ++completed; });
  CHECK_NOTHROW(counter.Wait());
  CHECK(completed == 33);
}

#endif

TEST_CASE("Counter completion includes destruction of job captures") {
  struct Capture {
    std::atomic<bool> *destroyed;
    ~Capture() { destroyed->store(true); }
  };
  std::atomic<bool> destroyed{false};
  jobsystem::Counter counter;
  auto capture = std::make_shared<Capture>();
  capture->destroyed = &destroyed;
  counter.Submit([owned = std::move(capture)](const jobsystem::JobArgs &) {});
  counter.Wait();
  CHECK(destroyed);
}

TEST_CASE("Counter scope exit drains work that borrows caller state") {
  std::atomic<int> completed{0};
  {
    jobsystem::Counter counter;
    counter.Dispatch(256, 8, [&](const jobsystem::JobArgs &) { ++completed; });
  }
  CHECK(completed == 256);
}
