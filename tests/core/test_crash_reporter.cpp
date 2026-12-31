#include <doctest.h>

#include <mosaic/core/crash_reporter.hpp>

#include <mosaic/platform/filesystem.hpp>

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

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

#ifndef _WIN32

namespace {

/* Sets a variable, or removes it for a null value, until the end of the scope. */
class ScopedEnv {
public:
  ScopedEnv(const char *name, const char *value) : name_(name) {
    if (const char *old = std::getenv(name))
      old_ = old;
    Set(value);
  }
  ~ScopedEnv() { Set(old_ ? old_->c_str() : nullptr); }
  ScopedEnv(const ScopedEnv &) = delete;
  ScopedEnv &operator=(const ScopedEnv &) = delete;

private:
  void Set(const char *value) const {
    if (value)
      ::setenv(name_, value, 1);
    else
      ::unsetenv(name_);
  }
  const char *name_;
  std::optional<std::string> old_;
};

} /* namespace */

TEST_CASE("crash::Install without a user data directory writes nothing to the working directory") {
  crash::Uninstall();
  {
    const ScopedEnv home("HOME", nullptr);
    const ScopedEnv data("XDG_DATA_HOME", nullptr);
    const ScopedEnv temp("TMPDIR", "/nonexistent/mosaic");
    REQUIRE(platform::fs::UserDataDir("MosaicTests").empty());
    const bool had_folder = std::filesystem::exists("crashes");
    crash::Install("MosaicTests");
    CHECK(crash::IsInstalled());
    CHECK(crash::CrashDumpDir() == "");
    CHECK(std::filesystem::exists("crashes") == had_folder);
    crash::Uninstall();
  }
  crash::Install("MosaicTests");
  CHECK(crash::CrashDumpDir() != "");
}

TEST_CASE("A fatal signal leaves a report that ends with the backtrace") {
  crash::Uninstall();
  /* Sanitizer builds keep a handler that is already there, such as the one of doctest. */
  struct sigaction doctest_handler {};
  struct sigaction no_handler {};
  no_handler.sa_handler = SIG_DFL;
  ::sigaction(SIGABRT, &no_handler, &doctest_handler);
  crash::Install("MosaicTests");
  const std::filesystem::path report = std::filesystem::path(crash::CrashDumpDir()) /
                                       ("crash_" + std::to_string(::getpid()) + ".log");
  const pid_t child = ::fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    ::raise(SIGABRT);
    ::_exit(0);
  }
  int status = 0;
  REQUIRE(::waitpid(child, &status, 0) == child);
  crash::Uninstall();
  ::sigaction(SIGABRT, &doctest_handler, nullptr);
  crash::Install("MosaicTests");
  CHECK(WIFSIGNALED(status));

  std::string text;
  REQUIRE(platform::fs::ReadTextFile(report, &text));
  std::filesystem::remove(report);
  const size_t signal = text.find("Signal: SIGABRT");
  const size_t log = text.find("--- Recent Log Lines ---");
  const size_t backtrace = text.find("--- Backtrace ---");
  REQUIRE(signal != std::string::npos);
  REQUIRE(backtrace != std::string::npos);
  CHECK(signal < log);
  CHECK(log < backtrace);
  CHECK(text.ends_with("=== END CRASH REPORT ===\n"));
}

#endif
