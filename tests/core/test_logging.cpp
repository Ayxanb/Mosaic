#include <doctest.h>

#include <mosaic/base/check.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/core/profiler.hpp>
#include <mosaic/platform/process.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace mosaic;
using namespace mosaic::logging;

/* The test runner (tests/main.cpp) owns the logger: cases flush and inspect
   but never call Shutdown() without restoring Initialize(). */

namespace {

MOSAIC_LOG_CATEGORY(LogTest, "TestLog", Priority::Trace);

struct CapturingSink : Sink {
  mutable std::mutex mutex;
  std::vector<std::string> lines;
  std::vector<Priority> priorities;

  CapturingSink() { AddSink(this); }
  ~CapturingSink() override { RemoveSink(this); }
  CapturingSink(const CapturingSink &) = delete;
  CapturingSink &operator=(const CapturingSink &) = delete;

  void Write(Priority priority, std::string_view formatted_line) override {
    std::scoped_lock lk(mutex);
    lines.emplace_back(formatted_line);
    priorities.push_back(priority);
  }

  /* Lines containing `needle`, after draining the queue. */
  std::vector<std::string> Matching(std::string_view needle) const {
    Flush();
    std::scoped_lock lk(mutex);
    std::vector<std::string> out;
    for (const std::string &line : lines) {
      if (line.find(needle) != std::string::npos)
        out.push_back(line);
    }
    return out;
  }
};

struct PriorityGuard {
  Priority prev;
  explicit PriorityGuard(Priority next)
      : prev(g_min_priority.exchange(next, std::memory_order_relaxed)) {}
  ~PriorityGuard() { g_min_priority.store(prev, std::memory_order_relaxed); }
};

std::filesystem::path MakeTempLogDir(const char *tag) {
  const auto now_ns = std::chrono::steady_clock::now().time_since_epoch().count();
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      (std::string("mosaic_log_test_") + tag + "_" + std::to_string(now_ns));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir;
}

std::string ReadAll(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/* Holds the sink mutex from its first line on, and never returns. */
struct StuckSink : Sink {
  std::atomic<bool> entered{false};

  void Write(Priority, std::string_view) override {
    entered.store(true, std::memory_order_release);
    for (;;)
      std::this_thread::sleep_for(std::chrono::seconds(1));
  }

  void WaitUntilEntered() const {
    while (!entered.load(std::memory_order_acquire))
      std::this_thread::yield();
  }
};

constexpr int kFatalHookRan = 42;

void ExitOnFatal(const char *message) noexcept {
  const int code = std::string_view(message) == "fatal_marker" ? kFatalHookRan : 1;
#ifdef _WIN32
  /* _Exit still runs the destructors of loaded DLLs, and the job system's aborts while its
     threads are running. */
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#else
  std::_Exit(code);
#endif
}

std::string ReadBreadcrumbs() {
  static char buf[64u * 512u];
  const size_t n = ReadCrashBreadcrumbs(buf, sizeof(buf));
  return std::string(buf, n);
}

} /* namespace */

TEST_CASE("logging: lines written before Initialize reach sinks synchronously") {
  PriorityGuard pg(Priority::Info);
  Shutdown();
  REQUIRE_FALSE(IsInitialized());
  {
    CapturingSink sink;
    MOSAIC_LOG_INFO(LogTest, "sync_fallback_entry {}", 7);
    /* No flush needed: the fallback path writes on the calling thread. */
    std::scoped_lock lk(sink.mutex);
    bool found = false;
    for (size_t i = 0; i < sink.lines.size(); ++i)
      found |= sink.lines[i].find("sync_fallback_entry 7") != std::string::npos &&
               sink.priorities[i] == Priority::Info;
    CHECK(found);
  }
  CHECK(Initialize());
}

TEST_CASE("logging: Flush drains the queue in submission order") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  constexpr int kCount = 128;
  for (int i = 0; i < kCount; ++i)
    MOSAIC_LOG_INFO(LogTest, "order_seq_{}_end", i);

  const std::vector<std::string> matched = sink.Matching("order_seq_");
  REQUIRE(matched.size() == static_cast<size_t>(kCount));
  for (int i = 0; i < kCount; ++i)
    CHECK(matched[static_cast<size_t>(i)].find("order_seq_" + std::to_string(i) + "_end") !=
          std::string::npos);
}

TEST_CASE("logging: concurrent producers lose no messages") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  constexpr int kThreads = 6;
  constexpr int kPerThread = 250;
  std::vector<std::thread> workers;
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([t]() {
      for (int i = 0; i < kPerThread; ++i)
        MOSAIC_LOG_INFO(LogTest, "mt_stress_t{}_i{}", t, i);
    });
  }
  for (auto &w : workers)
    w.join();
  CHECK(sink.Matching("mt_stress_t").size() == static_cast<size_t>(kThreads * kPerThread));
}

TEST_CASE("logging: line format carries level, thread, category and error location") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  SetCurrentThreadName("tester");
  MOSAIC_LOG_INFO(LogTest, "format_info_line");
  MOSAIC_LOG_ERROR(LogTest, "format_error_line");

  const auto info = sink.Matching("format_info_line");
  const auto error = sink.Matching("format_error_line");
  REQUIRE(info.size() == 1u);
  REQUIRE(error.size() == 1u);
  CHECK(info[0].find("[INFO]") != std::string::npos);
  CHECK(info[0].find("[tester]") != std::string::npos);
  CHECK(info[0].find("[TestLog]") != std::string::npos);
  CHECK(info[0].find("test_logging.cpp:") == std::string::npos);
  CHECK(error[0].find("[ERROR]") != std::string::npos);
  CHECK(error[0].find("(test_logging.cpp:") != std::string::npos);
  CHECK(error[0].back() == '\n');
  SetCurrentThreadName("main");
}

TEST_CASE("logging: category levels filter without evaluating arguments") {
  PriorityGuard pg(Priority::Trace);
  CapturingSink sink;
  LogCategory cat_quiet("TestQuiet", Priority::Warning);
  LogCategory cat_loud("TestLoud", Priority::Info);

  int evaluations = 0;
  auto side_effect = [&]() { return ++evaluations; };
  MOSAIC_LOG_INFO(cat_quiet, "quiet_filtered_{}", side_effect());
  MOSAIC_LOG_WARN(cat_quiet, "quiet_warn_visible {}", 42);
  MOSAIC_LOG_INFO(cat_loud, "loud_info_visible {}", 99);

  CHECK(evaluations == 0);
  CHECK(sink.Matching("quiet_filtered_").empty());
  const auto warn = sink.Matching("quiet_warn_visible 42");
  const auto info = sink.Matching("loud_info_visible 99");
  REQUIRE(warn.size() == 1u);
  REQUIRE(info.size() == 1u);
  CHECK(warn[0].find("[TestQuiet]") != std::string::npos);
  CHECK(info[0].find("[TestLoud]") != std::string::npos);
}

TEST_CASE("logging: registry lookup and ApplyLevelSpec") {
  PriorityGuard pg(Priority::Trace);
  LogCategory cat("TestSpec", Priority::Info);

  CHECK(FindCategory("TestSpec") == &cat);
  CHECK(FindCategory("testspec") == &cat);
  CHECK(FindCategory("NoSuchCategory") == nullptr);
  bool listed = false;
  for (const std::string &name : CategoryNames())
    listed |= name == "TestSpec";
  CHECK(listed);

  REQUIRE(ApplyLevelSpec("warn, TestSpec:error").has_value());
  CHECK(g_min_priority.load() == Priority::Warning);
  CHECK(cat.GetMinPriority() == Priority::Error);

  REQUIRE(ApplyLevelSpec("TestSpec=debug").has_value());
  CHECK(cat.GetMinPriority() == Priority::Debug);

  /* Invalid specs change nothing, including their valid parts. */
  const VoidResult unknown = ApplyLevelSpec("trace,NoSuchCategory:debug");
  REQUIRE_FALSE(unknown.has_value());
  CHECK(unknown.error().message.find("NoSuchCategory") != std::string::npos);
  CHECK(unknown.error().message.find("TestSpec") != std::string::npos);
  CHECK(g_min_priority.load() == Priority::Warning);
  CHECK_FALSE(ApplyLevelSpec("TestSpec:loud").has_value());
  CHECK_FALSE(ApplyLevelSpec(":info").has_value());
  CHECK(cat.GetMinPriority() == Priority::Debug);

  ResetCategoryLevels();
  CHECK(cat.GetMinPriority() == Priority::Info);
}

TEST_CASE("logging: categories unregister on destruction") {
  {
    LogCategory scoped("TestScoped");
    CHECK(FindCategory("TestScoped") == &scoped);
  }
  CHECK(FindCategory("TestScoped") == nullptr);
}

TEST_CASE("logging: MOSAIC_LOG_ONCE fires once across threads") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  std::vector<std::thread> workers;
  for (int t = 0; t < 8; ++t) {
    workers.emplace_back([]() {
      for (int i = 0; i < 50; ++i)
        MOSAIC_LOG_ONCE(LogTest, Priority::Warning, "once_marker");
    });
  }
  for (auto &w : workers)
    w.join();
  CHECK(sink.Matching("once_marker").size() == 1u);
}

TEST_CASE("logging: MOSAIC_LOG_EVERY_SEC rate-limits a call site") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  for (int i = 0; i < 100; ++i)
    MOSAIC_LOG_EVERY_SEC(LogTest, Priority::Warning, 60u, "every_sec_marker {}", i);
  const auto hits = sink.Matching("every_sec_marker");
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0].find("every_sec_marker 0") != std::string::npos);
}

TEST_CASE("logging: oversized messages are cut with a byte-count marker") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  const Stats before = GetStats();
  const std::string payload(2000u, 'x');
  MOSAIC_LOG_INFO(LogTest, "truncation_marker {}", payload);

  const auto hits = sink.Matching("truncation_marker");
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0].find("...[+") != std::string::npos);
  CHECK(hits[0].find(" bytes]") != std::string::npos);
  CHECK(hits[0].size() < 700u);
  CHECK(GetStats().truncated > before.truncated);
}

TEST_CASE("logging: MOSAIC_LOG_TEXT passes text through without formatting") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  MOSAIC_LOG_TEXT(LogTest, Priority::Warning, "verbatim {braces} marker");
  CHECK(sink.Matching("verbatim {braces} marker").size() == 1u);
}

TEST_CASE("logging: SetLogFile starts a session and rotates the previous one") {
  PriorityGuard pg(Priority::Info);
  const std::filesystem::path dir = MakeTempLogDir("session");
  const std::filesystem::path log_path = dir / "logs" / "game.log";

  REQUIRE(SetLogFile(log_path).has_value());
  CHECK(std::filesystem::path(LogFilePath()) == log_path);
  MOSAIC_LOG_INFO(LogTest, "first_session_line");
  Flush();
  REQUIRE(SetLogFile(log_path).has_value());
  MOSAIC_LOG_INFO(LogTest, "second_session_line");
  Flush();
  REQUIRE(SetLogFile("").has_value());
  CHECK(LogFilePath().empty());

  const std::string current = ReadAll(log_path);
  const std::string previous = ReadAll(dir / "logs" / "game.log.1");
  CHECK(current.starts_with("Log opened "));
  CHECK(current.find("second_session_line") != std::string::npos);
  CHECK(current.find("first_session_line") == std::string::npos);
  CHECK(previous.find("first_session_line") != std::string::npos);

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_CASE("logging: size rotation caps backup files") {
  PriorityGuard pg(Priority::Info);
  const std::filesystem::path dir = MakeTempLogDir("rotate");
  const std::filesystem::path log_path = dir / "engine.log";

  SetLogFileRotation(256u, 3u);
  REQUIRE(SetLogFile(log_path).has_value());
  for (int i = 0; i < 40; ++i)
    MOSAIC_LOG_INFO(LogTest, "rotation_payload_line_{:03}_abcdefghijklmnopqrstuvwxyz", i);
  Flush();
  REQUIRE(SetLogFile("").has_value());
  SetLogFileRotation(16u * 1024u * 1024u, 3u);

  std::error_code ec;
  CHECK(std::filesystem::exists(log_path, ec));
  CHECK(std::filesystem::exists(dir / "engine.log.1", ec));
  CHECK(std::filesystem::exists(dir / "engine.log.2", ec));
  CHECK(std::filesystem::exists(dir / "engine.log.3", ec));
  CHECK_FALSE(std::filesystem::exists(dir / "engine.log.4", ec));
  std::filesystem::remove_all(dir, ec);
}

TEST_CASE("logging: SetLogFile reports an unopenable path") {
  const std::filesystem::path dir = MakeTempLogDir("badpath");
  /* A directory cannot be opened as the log file. */
  const VoidResult res = SetLogFile(dir);
  CHECK_FALSE(res.has_value());
  CHECK(LogFilePath().empty());
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_CASE("logging: ParsePriority accepts names case-insensitively") {
  CHECK(ParsePriority("TRACE").value() == Priority::Trace);
  CHECK(ParsePriority("Warning").value() == Priority::Warning);
  CHECK(ParsePriority("warn").value() == Priority::Warning);
  CHECK_FALSE(ParsePriority("verbose").has_value());
  /* Lowercase, so names round-trip through ParsePriority and level specs. */
  CHECK(PriorityName(Priority::Error) == "error");
  CHECK(ParsePriority(PriorityName(Priority::Fatal)).value() == Priority::Fatal);
}

TEST_CASE("logging: crash breadcrumbs hold recent lines oldest first") {
  PriorityGuard pg(Priority::Info);
  MOSAIC_LOG_INFO(LogTest, "crumb_marker_alpha");
  MOSAIC_LOG_INFO(LogTest, "crumb_marker_beta");
  MOSAIC_LOG_ERROR(LogTest, "crumb_marker_gamma");

  const std::string text = ReadBreadcrumbs();
  const size_t a = text.find("crumb_marker_alpha");
  const size_t b = text.find("crumb_marker_beta");
  const size_t c = text.find("crumb_marker_gamma");
  REQUIRE(a != std::string::npos);
  REQUIRE(b != std::string::npos);
  REQUIRE(c != std::string::npos);
  CHECK(a < b);
  CHECK(b < c);
  CHECK(text.find("[TestLog]") != std::string::npos);
}

TEST_CASE("logging: ReadCrashBreadcrumbs handles null, zero and tiny buffers") {
  CHECK(ReadCrashBreadcrumbs(nullptr, 64u) == 0u);
  char sentinel[8] = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'};
  CHECK(ReadCrashBreadcrumbs(sentinel, 0u) == 0u);
  CHECK(sentinel[0] == 'A');

  RecordCrashBreadcrumb(Priority::Info, LogTest, "tiny_buffer_entry");
  char small_buf[40];
  std::memset(small_buf, 0x5A, sizeof(small_buf));
  const size_t n = ReadCrashBreadcrumbs(small_buf, 32u);
  CHECK(n <= 31u);
  CHECK(small_buf[n] == '\0');
  for (size_t i = 32u; i < sizeof(small_buf); ++i)
    CHECK(small_buf[i] == static_cast<char>(0x5A));
}

TEST_CASE("logging: crash breadcrumb ring wraps keeping the newest 64 in order") {
  constexpr int kCapacity = 64;
  constexpr int kTotal = 96;
  for (int i = 0; i < kTotal; ++i)
    RecordCrashBreadcrumb(Priority::Info, LogTest, "wrap_entry_" + std::to_string(i) + "_end");

  const std::string dump = ReadBreadcrumbs();
  for (int i = 0; i < kTotal - kCapacity; ++i)
    CHECK(dump.find("wrap_entry_" + std::to_string(i) + "_end") == std::string::npos);
  size_t prev = 0u;
  for (int i = kTotal - kCapacity; i < kTotal; ++i) {
    const size_t pos = dump.find("wrap_entry_" + std::to_string(i) + "_end");
    REQUIRE(pos != std::string::npos);
    CHECK(pos >= prev);
    prev = pos;
  }
}

TEST_CASE("logging: crash breadcrumbs are race-free with concurrent writers and a reader") {
  std::atomic<bool> done{false};
  std::atomic<bool> reader_ok{true};
  std::atomic<u32> reads{0u};
  std::thread reader([&]() {
    static char buf[64u * 512u];
    while (!done.load(std::memory_order_acquire)) {
      const size_t n = ReadCrashBreadcrumbs(buf, sizeof(buf));
      if (n >= sizeof(buf) || buf[n] != '\0' || std::strlen(buf) != n)
        reader_ok.store(false, std::memory_order_relaxed);
      reads.fetch_add(1u, std::memory_order_relaxed);
    }
  });
  std::vector<std::thread> writers;
  for (int w = 0; w < 4; ++w) {
    writers.emplace_back([w]() {
      for (int i = 0; i < 64; ++i)
        RecordCrashBreadcrumb(Priority::Info, LogTest,
                              "mt_crumb_w" + std::to_string(w) + "_" + std::to_string(i));
    });
  }
  for (auto &th : writers)
    th.join();
  done.store(true, std::memory_order_release);
  reader.join();

  CHECK(reader_ok.load());
  CHECK(reads.load() > 0u);
  CHECK(ReadBreadcrumbs().find("mt_crumb_w") != std::string::npos);
}

/* The child cases end their process, so they are skipped here and started by the case below. */
TEST_CASE("logging child: fatal error with a stuck writer thread" * doctest::skip()) {
  StuckSink sink;
  AddSink(&sink);
  SetFatalHook(ExitOnFatal);
  MOSAIC_LOG_WARN(LogTest, "stuck_marker");
  sink.WaitUntilEntered();
  MOSAIC_LOG_FATAL(LogTest, "fatal_marker");
}

TEST_CASE("logging child: fatal error with a stuck writer thread and a full queue" *
          doctest::skip()) {
  StuckSink sink;
  AddSink(&sink);
  SetFatalHook(ExitOnFatal);
  std::thread([] {
    for (;;)
      MOSAIC_LOG_WARN(LogTest, "stuck_marker");
  }).detach();
  while (GetStats().blocked_enqueues == 0u)
    std::this_thread::yield();
  MOSAIC_LOG_FATAL(LogTest, "fatal_marker");
}

TEST_CASE("logging child: fatal error without a writer thread" * doctest::skip()) {
  Shutdown();
  StuckSink sink;
  AddSink(&sink);
  SetFatalHook(ExitOnFatal);
  std::thread([] { MOSAIC_LOG_WARN(LogTest, "stuck_marker"); }).detach();
  sink.WaitUntilEntered();
  MOSAIC_LOG_FATAL(LogTest, "fatal_marker");
}

TEST_CASE("logging child: fatal error raised by a sink" * doctest::skip()) {
  struct FatalSink : Sink {
    void Write(Priority, std::string_view) override { MOSAIC_LOG_FATAL(LogTest, "fatal_marker"); }
  };
  Shutdown();
  FatalSink sink;
  AddSink(&sink);
  SetFatalHook(ExitOnFatal);
  MOSAIC_LOG_WARN(LogTest, "nested_marker");
}

TEST_CASE("logging: a fatal error reaches the crash hook although a sink is stuck") {
  std::vector<std::pair<std::string, platform::Process>> children;
  for (const std::string name :
       {"logging child: fatal error with a stuck writer thread",
        "logging child: fatal error with a stuck writer thread and a full queue",
        "logging child: fatal error without a writer thread",
        "logging child: fatal error raised by a sink"}) {
    auto child = platform::Process::Start({.program = platform::GetExecutablePath(),
                                           .args = {"--test-case=" + name, "--no-skip"},
                                           .capture_output = true});
    REQUIRE(child.has_value());
    children.emplace_back(name, std::move(*child));
  }
  const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  for (auto &[name, child] : children) {
    CAPTURE(name);
    std::optional<i32> code;
    while (!(code = child.TryWait()) && std::chrono::steady_clock::now() < give_up)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK_MESSAGE(code == kFatalHookRan, child.ReadOutput());
  }
}

TEST_CASE("logging: MOSAIC_VERIFY failure is logged once with its location") {
  PriorityGuard pg(Priority::Info);
  CapturingSink sink;
  const int value = 3;
  const bool ok = MOSAIC_VERIFY(value == 4, "verify_marker");
  CHECK_FALSE(ok);

  const auto hits = sink.Matching("verify_marker");
  REQUIRE(hits.size() == 1u);
  CHECK(hits[0].find("[ERROR]") != std::string::npos);
  CHECK(hits[0].find("value == 4") != std::string::npos);
  CHECK(hits[0].find("(test_logging.cpp:") != std::string::npos);

  const std::string crumbs = ReadBreadcrumbs();
  const size_t first = crumbs.find("verify_marker");
  REQUIRE(first != std::string::npos);
  CHECK(crumbs.find("verify_marker", first + 1u) == std::string::npos);
}

TEST_CASE("logging: RateLimitAllow rejects out-of-order future timestamps without underflow") {
  const u64 now_ms = static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count()) +
                     1u;
  const u64 future_ms = now_ms + 60'000u;
  std::atomic<u64> last_ms{future_ms};

  CHECK_FALSE(mosaic::logging::detail::RateLimitAllow(last_ms, 1000u));
  CHECK(last_ms.load(std::memory_order_relaxed) == future_ms);

  /* Fresh call site allows exactly one thread across a concurrent burst. */
  std::atomic<u64> shared_last{0u};
  std::atomic<u32> allowed{0u};
  std::vector<std::thread> racers;
  for (int i = 0; i < 8; ++i) {
    racers.emplace_back([&]() {
      for (int k = 0; k < 64; ++k) {
        if (mosaic::logging::detail::RateLimitAllow(shared_last, 60'000u))
          allowed.fetch_add(1u, std::memory_order_relaxed);
      }
    });
  }
  for (auto &th : racers)
    th.join();
  CHECK(allowed.load() == 1u);
}

TEST_CASE(
    "logging: duplicate LogCategory instances synchronize levels on construction and update") {
  LogCategory first("TestDupSync", Priority::Info);
  first.SetMinPriority(Priority::Error);

  /* A second instance with the same name (as across shared libraries) inherits
     the active level and stays synchronized on FindCategory()->SetMinPriority(). */
  LogCategory second("TestDupSync", Priority::Trace);
  CHECK(second.GetMinPriority() == Priority::Error);

  LogCategory *found = FindCategory("TestDupSync");
  REQUIRE(found != nullptr);
  found->SetMinPriority(Priority::Warning);
  CHECK(first.GetMinPriority() == Priority::Warning);
  CHECK(second.GetMinPriority() == Priority::Warning);
}

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-pragma"
#endif
namespace old_macro_names {
struct Sample {
  i32 first = 1;
  i32 second = 2;
};
} // namespace old_macro_names

REFLECT_BEGIN(::old_macro_names::Sample)
REFLECT_FIELD(first)
REFLECT_FIELD(second)
REFLECT_END()

TEST_CASE("The macro names without the prefix still work") {
  PROFILE_ZONE();
  CapturingSink sink;
  LOG_INFO(LogTest, "{}", "old name");
  CHECK(sink.Matching("old name").size() == 1u);
  i32 sum = 0;
  const old_macro_names::Sample sample;
  mosaic::Reflect<old_macro_names::Sample>::ForEachField(
      sample, [&](const char *, const i32 &value, mosaic::FieldMeta) { sum += value; });
  CHECK(sum == 3);
}
#ifdef __clang__
#pragma clang diagnostic pop
#endif
