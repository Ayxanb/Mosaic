#include <doctest.h>

#include <mosaic/core/crash_reporter.hpp>

#include <string>
#include <thread>
#include <vector>

using namespace mosaic;

/* GPU-free behavioral coverage for the crash reporter under Mosaic's
   -fno-exceptions -fno-rtti build. Breadcrumb coverage lives in
   test_logging.cpp: dumps read the logging crash breadcrumb ring. */

TEST_CASE("crash::DescribeCurrentException reports exceptions disabled cleanly") {
  CHECK(crash::DescribeCurrentException() == "<exceptions disabled>");
}

TEST_CASE("crash::Install is idempotent and thread-safe across repeated calls") {
  constexpr int kThreads = 6;
  std::vector<std::thread> threads;
  threads.reserve(kThreads);

  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([t]() {
      crash::Install("MosaicTests");
      crash::InstallThreadStack();
      crash::InstallThreadStack();
      if (t % 2 == 0) {
        crash::Install("MosaicTestsDuplicate");
      }
    });
  }
  for (auto &th : threads) {
    th.join();
  }

  /* Subsequent direct call must remain a safe no-op and preserve dump dir. */
  const std::string dir_first = crash::CrashDumpDir();
  crash::Install("MosaicTestsAgain");
  CHECK(crash::CrashDumpDir() == dir_first);
}
