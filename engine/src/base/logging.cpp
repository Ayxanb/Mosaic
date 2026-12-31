#include <mosaic/base/console.hpp>
#include <mosaic/base/logging.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

namespace mosaic::logging {

std::atomic<Priority> g_min_priority{Priority::Info};

namespace {

constexpr u32 kRingCapacity = 2048u;
constexpr u32 kRingMask = kRingCapacity - 1u;
static_assert((kRingCapacity & kRingMask) == 0u, "MPSC ring capacity must be a power of two");

constexpr u32 kMaxCategoryBytes = 32u;
constexpr u32 kMaxThreadBytes = 12u;
constexpr u32 kMaxFileBytes = 48u;
constexpr u32 kMaxMessageBytes = 512u;
constexpr u32 kMaxLineBytes = 720u;

constexpr u32 kBreadcrumbSlots = 64u;
constexpr u32 kBreadcrumbMask = kBreadcrumbSlots - 1u;
constexpr u32 kBreadcrumbLineBytes = 256u;
constexpr u32 kMaxSeqlockRetries = 16u;

constexpr u64 kDefaultMaxFileBytes = 16u * 1024u * 1024u;
constexpr u32 kDefaultMaxBackupFiles = 3u;

using Clock = std::chrono::steady_clock;
/* No value waits without a limit. */
using Deadline = std::optional<Clock::time_point>;
/* How long a fatal error waits for sinks that may never return. */
constexpr std::chrono::seconds kFatalWait{2};

LogCategory g_log_category{"Log"};

/* Category registry */

/* Constant-initialized and trivially destructible so categories in other TUs
   may register during static initialization and unregister during static
   destruction in any order. Registry operations are rare (startup, module
   load/unload, CLI parsing), so a spinlock is sufficient. */
std::atomic_flag g_registry_lock = ATOMIC_FLAG_INIT;
LogCategory *g_registry_head = nullptr;

struct RegistryLock {
  RegistryLock() noexcept {
    while (g_registry_lock.test_and_set(std::memory_order_acquire))
      platform::CpuRelax();
  }
  ~RegistryLock() { g_registry_lock.clear(std::memory_order_release); }
  RegistryLock(const RegistryLock &) = delete;
  RegistryLock &operator=(const RegistryLock &) = delete;
};

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0u; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

std::string_view Trim(std::string_view s) noexcept {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1u);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1u);
  return s;
}

/* Crash breadcrumbs */

/* Seconds east of UTC, captured outside signal context so the breadcrumb
   formatter can print local time without calling localtime_r. */
std::atomic<i32> g_utc_offset_seconds{0};

/* Lock-free static breadcrumb ring readable from crash / signal handlers with
   zero mutexes and zero heap allocations. Each slot uses a multi-writer
   seqlock counter (odd = writer active, even = committed snapshot). */
struct BreadcrumbSlot {
  std::atomic<u64> seq{0};
  std::atomic<u64> timestamp_ms{0};
  std::atomic<u8> priority{static_cast<u8>(Priority::Info)};
  std::atomic<u8> category_len{0};
  std::atomic<u16> msg_len{0};
  std::atomic<char> category[kMaxCategoryBytes]{};
  std::atomic<char> msg[kBreadcrumbLineBytes]{};
};

struct BreadcrumbRing {
  std::atomic<u64> write_index{0};
  BreadcrumbSlot slots[kBreadcrumbSlots];
};

BreadcrumbRing g_crash_breadcrumbs;

void WriteBreadcrumbSlot(u64 timestamp_ms, Priority priority, const char *category,
                         std::string_view message) noexcept {
  const u64 w = g_crash_breadcrumbs.write_index.fetch_add(1u, std::memory_order_relaxed);
  BreadcrumbSlot &slot = g_crash_breadcrumbs.slots[w & kBreadcrumbMask];

  /* Claim exclusive write access on this slot by CAS-transitioning seq from an
     even value `s` to `s + 1` (odd) with acq_rel ordering. */
  u64 s = slot.seq.load(std::memory_order_relaxed);
  for (u32 attempt = 0u;; ++attempt) {
    if (attempt == kMaxSeqlockRetries)
      return;
    if ((s & 1u) != 0u) {
      platform::CpuRelax();
      s = slot.seq.load(std::memory_order_relaxed);
      continue;
    }
    if (slot.seq.compare_exchange_weak(s, s + 1u, std::memory_order_acq_rel,
                                       std::memory_order_relaxed)) {
      break;
    }
  }

  slot.timestamp_ms.store(timestamp_ms, std::memory_order_relaxed);
  slot.priority.store(static_cast<u8>(priority), std::memory_order_relaxed);

  u8 cat_len = 0u;
  if (category != nullptr && category[0] != '\0') {
    cat_len = static_cast<u8>(std::min<size_t>(std::strlen(category), kMaxCategoryBytes - 1u));
    for (u8 i = 0u; i < cat_len; ++i)
      slot.category[i].store(category[i], std::memory_order_relaxed);
  }
  slot.category[cat_len].store('\0', std::memory_order_relaxed);
  slot.category_len.store(cat_len, std::memory_order_relaxed);

  const u16 copy_len =
      static_cast<u16>(std::min<size_t>(message.size(), kBreadcrumbLineBytes - 1u));
  for (u16 i = 0u; i < copy_len; ++i)
    slot.msg[i].store(message.data()[i], std::memory_order_relaxed);
  slot.msg[copy_len].store('\0', std::memory_order_relaxed);
  slot.msg_len.store(copy_len, std::memory_order_relaxed);

  slot.seq.store(s + 2u, std::memory_order_release);
}

/* Queue and logger state */

/* Vyukov bounded MPSC ring slot. Category, thread label and file basename are
   copied inline so an entry never points into a module that may unload before
   the writer drains it. */
struct alignas(64) LogSlot {
  std::atomic<u64> sequence{0};
  u64 timestamp_ms = 0;
  u32 line = 0;
  u32 text_len = 0;
  Priority priority = Priority::Info;
  char category[kMaxCategoryBytes] = {};
  char thread[kMaxThreadBytes] = {};
  char file[kMaxFileBytes] = {};
  char text[kMaxMessageBytes] = {};
};

struct MpscRing {
  alignas(64) std::atomic<u64> enqueue_pos{0};
  alignas(64) std::atomic<u64> dequeue_pos{0};
  alignas(64) std::atomic<u64> flushed_pos{0};
  LogSlot slots[kRingCapacity];

  void Reset() noexcept {
    enqueue_pos.store(0u, std::memory_order_relaxed);
    dequeue_pos.store(0u, std::memory_order_relaxed);
    flushed_pos.store(0u, std::memory_order_relaxed);
    for (u32 i = 0u; i < kRingCapacity; ++i) {
      slots[i].sequence.store(i, std::memory_order_relaxed);
      slots[i].text_len = 0u;
      slots[i].category[0] = '\0';
    }
  }
};

/* One formatted-entry view shared by the queue and the synchronous path. */
struct EntryView {
  u64 timestamp_ms = 0u;
  Priority priority = Priority::Info;
  const char *category = "";
  const char *thread = "";
  const char *file = "";
  u32 line = 0u;
  std::string_view text;
};

struct LoggerState {
  std::mutex lifecycle;
  std::shared_mutex producers;
  MpscRing ring;

  std::timed_mutex sink_mutex;
  std::ofstream file;
  std::filesystem::path file_path;
  std::vector<Sink *> sinks;

  u64 max_file_bytes = kDefaultMaxFileBytes;
  u32 max_backup_files = kDefaultMaxBackupFiles;
  u64 current_file_bytes = 0u;

  bool to_file = false;
  bool use_colors = true;
  bool initialized = false;
  std::atomic<bool> to_console{true};

  std::atomic<bool> worker_running{false};
  std::atomic<bool> stop_requested{false};
  std::atomic<bool> consumer_sleeping{false};
  std::atomic<u32> flush_waiters{0u};

  std::atomic<u64> stat_lines{0u};
  std::atomic<u64> stat_blocked{0u};
  std::atomic<u64> stat_truncated{0u};

  std::mutex wake_mutex;
  std::condition_variable wake_cv;

  std::mutex flush_mutex;
  std::condition_variable flush_cv;

  std::thread worker_thread;

  LoggerState() { ring.Reset(); }
};

/* Joined explicitly by Shutdown before a DLL is unloaded. Never join a
   worker from static destruction under the Windows loader lock. */
LoggerState &state() {
  static auto *s = new LoggerState;
  return *s;
}

std::atomic<FatalHook> g_fatal_hook{nullptr};
std::atomic_flag g_last_fatal_claimed = ATOMIC_FLAG_INIT;
std::atomic<bool> g_last_fatal_ready{false};
char g_last_fatal[kMaxMessageBytes] = {};

/* Thread labels */

std::atomic<u32> g_next_thread_ordinal{1u};
thread_local char t_thread_name[kMaxThreadBytes] = {};
/* Set while this thread dispatches, so a sink that logs cannot deadlock on the
   queue or the sink mutex it is already inside. */
thread_local bool t_in_logger = false;

const char *CurrentThreadName() noexcept {
  if (t_thread_name[0] == '\0') {
    const u32 ordinal = g_next_thread_ordinal.fetch_add(1u, std::memory_order_relaxed);
    std::snprintf(t_thread_name, sizeof(t_thread_name), "t%u", ordinal);
  }
  return t_thread_name;
}

/* Formatting */

const char *PriorityToCStr(Priority p) noexcept {
  switch (p) {
  case Priority::Trace:
    return "TRACE";
  case Priority::Debug:
    return "DEBUG";
  case Priority::Info:
    return "INFO";
  case Priority::Warning:
    return "WARN";
  case Priority::Error:
    return "ERROR";
  case Priority::Fatal:
    return "FATAL";
  }
  return "?????";
}

u16 PriorityToColor(Priority p) noexcept {
  using platform::console::Color;
  using platform::console::MakeColor;
  switch (p) {
  case Priority::Trace:
    return MakeColor(Color::DarkGray);
  case Priority::Debug:
    return MakeColor(Color::Blue);
  case Priority::Info:
    return MakeColor(Color::Green);
  case Priority::Warning:
    return MakeColor(Color::Yellow);
  case Priority::Error:
    return MakeColor(Color::Red);
  case Priority::Fatal:
    return MakeColor(Color::White, Color::DarkRed);
  }
  return MakeColor(Color::Gray);
}

u64 CurrentWallClockMs() noexcept {
  const auto now = std::chrono::system_clock::now();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch());
  return static_cast<u64>(ms.count());
}

std::tm LocalTime(std::time_t secs) noexcept {
  std::tm tm_val = {};
#ifdef MOSAIC_PLATFORM_WINDOWS
  localtime_s(&tm_val, &secs);
#else
  localtime_r(&secs, &tm_val);
#endif
  return tm_val;
}

std::tm UtcTime(std::time_t secs) noexcept {
  std::tm tm_val = {};
#ifdef MOSAIC_PLATFORM_WINDOWS
  gmtime_s(&tm_val, &secs);
#else
  gmtime_r(&secs, &tm_val);
#endif
  return tm_val;
}

/* Local-minus-UTC offset in seconds for `secs`, derived from the broken-down
   fields so DST is honoured without mktime round-trips. */
i32 UtcOffsetSeconds(std::time_t secs) noexcept {
  const std::tm local = LocalTime(secs);
  const std::tm utc = UtcTime(secs);
  i32 day_delta = local.tm_yday - utc.tm_yday;
  if (day_delta > 1)
    day_delta = -1; /* local is in the previous year */
  else if (day_delta < -1)
    day_delta = 1; /* local is in the next year */
  return ((day_delta * 24 + (local.tm_hour - utc.tm_hour)) * 60 + (local.tm_min - utc.tm_min)) * 60;
}

void RefreshUtcOffset() noexcept {
  g_utc_offset_seconds.store(UtcOffsetSeconds(std::time(nullptr)), std::memory_order_relaxed);
}

/* "2026-12-21T10:28:00.123+04:00" */
size_t FormatIsoTimestamp(char *out, size_t cap, u64 timestamp_ms) noexcept {
  const auto secs = static_cast<std::time_t>(timestamp_ms / 1000u);
  const std::tm t = LocalTime(secs);
  const i32 offset_min = UtcOffsetSeconds(secs) / 60;
  const char sign = offset_min < 0 ? '-' : '+';
  const i32 abs_min = offset_min < 0 ? -offset_min : offset_min;
  const int n =
      /* The moduli bound each field's width for -Wformat-truncation; in range they change nothing.
       */
      std::snprintf(out, cap, "%04u-%02u-%02uT%02u:%02u:%02u.%03u%c%02u:%02u",
                    static_cast<u32>(t.tm_year + 1900) % 10000u,
                    static_cast<u32>(t.tm_mon + 1) % 100u, static_cast<u32>(t.tm_mday) % 100u,
                    static_cast<u32>(t.tm_hour) % 100u, static_cast<u32>(t.tm_min) % 100u,
                    static_cast<u32>(t.tm_sec) % 100u, static_cast<u32>(timestamp_ms % 1000u), sign,
                    static_cast<u32>(abs_min / 60) % 100u, static_cast<u32>(abs_min % 60));
  return n > 0 ? std::min<size_t>(static_cast<size_t>(n), cap - 1u) : 0u;
}

size_t FormatLogLine(char *out, size_t cap, const EntryView &e) noexcept {
  if (cap < 2u)
    return 0u;

  const std::tm tm_val = LocalTime(static_cast<std::time_t>(e.timestamp_ms / 1000u));
  const unsigned ms = static_cast<unsigned>(e.timestamp_ms % 1000u);
  const int prefix_ret = std::snprintf(out, cap, "[%02d:%02d:%02d.%03u] [%s] [%s] [%s] ",
                                       tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec, ms,
                                       PriorityToCStr(e.priority), e.thread, e.category);

  size_t pos = 0u;
  if (prefix_ret > 0)
    pos = std::min<size_t>(static_cast<size_t>(prefix_ret), cap - 2u);

  const size_t avail = (cap - 2u) - pos;
  const size_t msg_copy = std::min<size_t>(e.text.size(), avail);
  if (msg_copy > 0u) {
    std::memcpy(out + pos, e.text.data(), msg_copy);
    pos += msg_copy;
  }

  if (e.file != nullptr && e.file[0] != '\0') {
    const int loc_ret = std::snprintf(out + pos, (cap - 1u) - pos, " (%s:%u)", e.file, e.line);
    if (loc_ret > 0)
      pos = std::min<size_t>(pos + static_cast<size_t>(loc_ret), cap - 2u);
  }

  out[pos++] = '\n';
  out[pos] = '\0';
  return pos;
}

/* Async-signal-safe lazy formatter for crash breadcrumbs: avoids localtime_r
   and snprintf so ReadCrashBreadcrumbs remains safe inside signal handlers.
   Local time comes from the offset cached by RefreshUtcOffset. */
size_t FormatBreadcrumbLine(char *out, size_t cap, u64 timestamp_ms, Priority priority,
                            const char *category, u8 cat_len, const char *message,
                            u16 msg_len) noexcept {
  if (cap < 2u)
    return 0u;
  const size_t max_body = cap - 2u;
  size_t pos = 0u;

  auto append_char = [&](char ch) noexcept {
    if (pos < max_body)
      out[pos++] = ch;
  };
  auto append_str = [&](const char *str, size_t len) noexcept {
    const size_t avail = max_body - pos;
    const size_t n = std::min<size_t>(len, avail);
    if (n > 0u) {
      std::memcpy(out + pos, str, n);
      pos += n;
    }
  };
  auto append_2d = [&](u32 v) noexcept {
    append_char(static_cast<char>('0' + (v / 10u) % 10u));
    append_char(static_cast<char>('0' + (v % 10u)));
  };
  auto append_3d = [&](u32 v) noexcept {
    append_char(static_cast<char>('0' + (v / 100u) % 10u));
    append_char(static_cast<char>('0' + (v / 10u) % 10u));
    append_char(static_cast<char>('0' + (v % 10u)));
  };

  const i64 offset_ms =
      static_cast<i64>(g_utc_offset_seconds.load(std::memory_order_relaxed)) * 1000;
  const i64 local_ms = static_cast<i64>(timestamp_ms) + offset_ms;
  const u64 total_ms = local_ms > 0 ? static_cast<u64>(local_ms) : 0u;
  const u64 total_secs = total_ms / 1000u;
  const u32 ms = static_cast<u32>(total_ms % 1000u);
  const u32 day_secs = static_cast<u32>(total_secs % 86400u);
  const u32 hour = day_secs / 3600u;
  const u32 min = (day_secs % 3600u) / 60u;
  const u32 sec = day_secs % 60u;

  append_char('[');
  append_2d(hour);
  append_char(':');
  append_2d(min);
  append_char(':');
  append_2d(sec);
  append_char('.');
  append_3d(ms);
  append_str("] [", 3u);

  const char *prio_str = PriorityToCStr(priority);
  append_str(prio_str, std::strlen(prio_str));
  append_str("] ", 2u);

  if (cat_len > 0u) {
    append_char('[');
    append_str(category, cat_len);
    append_str("] ", 2u);
  }

  append_str(message, msg_len);
  out[pos++] = '\n';
  out[pos] = '\0';
  return pos;
}

/* Copies `src` into `dst[cap]` NUL-terminated, truncating. */
void CopyTruncated(char *dst, size_t cap, const char *src) noexcept {
  if (cap == 0u)
    return;
  size_t n = 0u;
  if (src != nullptr) {
    n = std::min<size_t>(std::strlen(src), cap - 1u);
    std::memcpy(dst, src, n);
  }
  dst[n] = '\0';
}

const char *Basename(const char *path) noexcept {
  if (path == nullptr)
    return "";
  const char *base = path;
  for (const char *p = path; *p != '\0'; ++p) {
    if (*p == '/' || *p == '\\')
      base = p + 1;
  }
  return base;
}

/* Writes `text` into `buf[kMaxMessageBytes]`, replacing the tail with
   "...[+N bytes]" when it does not fit. The cut never splits a UTF-8 sequence.
   Returns the stored length. */
size_t StoreWithTruncationMarker(char *buf, std::string_view text, size_t total_len,
                                 LoggerState &s) noexcept {
  constexpr size_t kCap = kMaxMessageBytes - 1u;
  if (total_len <= kCap) {
    const size_t n = std::min(text.size(), kCap);
    if (n > 0u && text.data() != buf)
      std::memmove(buf, text.data(), n);
    buf[n] = '\0';
    return n;
  }
  s.stat_truncated.fetch_add(1u, std::memory_order_relaxed);
  /* The marker is at most 32 bytes ("...[+<20 digits> bytes]"), so keeping
     kCap - 32 bytes of text always leaves room for it. */
  constexpr size_t kMarkerReserve = 32u;
  size_t keep = std::min(text.size(), kCap - kMarkerReserve);
  while (keep > 0u && (static_cast<unsigned char>(text[keep]) & 0xC0u) == 0x80u)
    --keep;
  char marker[kMarkerReserve + 1u];
  const int marker_ret = std::snprintf(marker, sizeof(marker), "...[+%llu bytes]",
                                       static_cast<unsigned long long>(total_len - keep));
  const size_t marker_len =
      marker_ret > 0 ? std::min<size_t>(static_cast<size_t>(marker_ret), kMarkerReserve) : 0u;
  if (keep > 0u && text.data() != buf)
    std::memmove(buf, text.data(), keep);
  std::memcpy(buf + keep, marker, marker_len);
  buf[keep + marker_len] = '\0';
  return keep + marker_len;
}

/* Sinks and file rotation (sink_mutex held) */

void ReportSinkFailure(const char *what, const std::filesystem::path &path,
                       const std::error_code &ec) noexcept {
  char buf[640];
  const std::string utf8 = std::string(PathArg(path).Utf8());
  std::snprintf(buf, sizeof(buf), "[Log] %s '%s' failed%s%s; file logging disabled\n", what,
                utf8.c_str(), ec ? ": " : "", ec ? ec.message().c_str() : "");
  platform::console::WriteError(buf, platform::console::MakeColor(platform::console::Color::Red));
}

std::filesystem::path MakeBackupPath(const std::filesystem::path &base, u32 index) {
  std::filesystem::path out = base;
  out += ".";
  out += std::to_string(index);
  return out;
}

/* Shifts `<path>.1..N-1` up by one, drops the oldest, and moves `<path>` to
   `<path>.1`. With zero backups the current file is simply truncated by the
   following open. */
std::error_code ShiftBackupsLocked(const LoggerState &s) {
  std::error_code ec;
  if (s.max_backup_files == 0u)
    return ec;
  std::filesystem::remove(MakeBackupPath(s.file_path, s.max_backup_files), ec);
  ec.clear();
  for (u32 i = s.max_backup_files; i > 1u; --i) {
    const auto src = MakeBackupPath(s.file_path, i - 1u);
    if (std::filesystem::exists(src, ec)) {
      std::filesystem::rename(src, MakeBackupPath(s.file_path, i), ec);
      if (ec)
        return ec;
    }
    ec.clear();
  }
  if (std::filesystem::exists(s.file_path, ec)) {
    std::filesystem::rename(s.file_path, MakeBackupPath(s.file_path, 1u), ec);
    return ec;
  }
  ec.clear();
  return ec;
}

/* Starts a fresh file at s.file_path: rotates a non-empty previous file, then
   writes the session header. On failure the file sink is disabled. */
bool OpenSessionFileLocked(LoggerState &s, const char *reason) {
  if (s.file.is_open()) {
    s.file.flush();
    s.file.close();
  }
  s.current_file_bytes = 0u;

  std::error_code ec;
  if (s.file_path.has_parent_path())
    std::filesystem::create_directories(s.file_path.parent_path(), ec);
  ec.clear();
  const std::filesystem::file_status status = std::filesystem::status(s.file_path, ec);
  if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status)) {
    ReportSinkFailure("Opening log file (not a regular file)", s.file_path, {});
    s.to_file = false;
    return false;
  }
  ec.clear();
  const bool has_previous = std::filesystem::is_regular_file(status) &&
                            std::filesystem::file_size(s.file_path, ec) > 0u && !ec;
  ec.clear();
  if (has_previous) {
    ec = ShiftBackupsLocked(s);
    if (ec) {
      ReportSinkFailure("Rotating log file", s.file_path, ec);
      s.to_file = false;
      return false;
    }
  }

  s.file.open(s.file_path, std::ios::out | std::ios::trunc | std::ios::binary);
  if (!s.file.is_open()) {
    ReportSinkFailure("Opening log file", s.file_path, {});
    s.to_file = false;
    return false;
  }

  char stamp[48];
  FormatIsoTimestamp(stamp, sizeof(stamp), CurrentWallClockMs());
  char header[128];
  const int n = std::snprintf(header, sizeof(header), "Log opened %s (%s)\n", stamp, reason);
  if (n > 0) {
    const size_t len = std::min<size_t>(static_cast<size_t>(n), sizeof(header) - 1u);
    s.file.write(header, static_cast<std::streamsize>(len));
    s.current_file_bytes = len;
  }
  s.to_file = true;
  return true;
}

/* Not locked when the deadline passes first. Waits for a duration, because the
   try_lock_until of libstdc++ 14 does not compile for a steady clock under TSan. */
std::unique_lock<std::timed_mutex> LockSinks(LoggerState &s, Deadline deadline) {
  return deadline ? std::unique_lock(s.sink_mutex, *deadline - Clock::now())
                  : std::unique_lock(s.sink_mutex);
}

void DispatchFormatted(LoggerState &s, Priority priority, std::string_view line,
                       Deadline deadline = {}) {
  const auto lk = LockSinks(s, deadline);
  if (!lk)
    return;

  if (s.to_console.load(std::memory_order_relaxed)) {
    const u16 color = s.use_colors ? PriorityToColor(priority)
                                   : platform::console::MakeColor(platform::console::Color::Gray);
    if (priority >= Priority::Error)
      platform::console::WriteError(line, color);
    else
      platform::console::Write(line, color);
  }
  platform::console::WriteDebugger(line);

  if (s.to_file && s.file.is_open()) {
    if (s.max_file_bytes > 0u && s.current_file_bytes > 0u &&
        s.current_file_bytes + line.size() > s.max_file_bytes) {
      OpenSessionFileLocked(s, "size rotation");
    }
    if (s.to_file && s.file.is_open()) {
      s.file.write(line.data(), static_cast<std::streamsize>(line.size()));
      s.current_file_bytes += line.size();
      if (priority >= Priority::Warning)
        s.file.flush();
    }
  }

  for (Sink *sink : s.sinks) {
    if (sink != nullptr)
      sink->Write(priority, line);
  }
}

void DispatchEntry(LoggerState &s, const EntryView &e, Deadline deadline) {
  char line_buf[kMaxLineBytes];
  const size_t line_len = FormatLogLine(line_buf, sizeof(line_buf), e);
  if (line_len == 0u)
    return;
  t_in_logger = true;
  DispatchFormatted(s, e.priority, std::string_view(line_buf, line_len), deadline);
  t_in_logger = false;
}

/* Writer thread */

bool TryDrainOne(LoggerState &s) {
  const u64 pos = s.ring.dequeue_pos.load(std::memory_order_relaxed);
  LogSlot &slot = s.ring.slots[pos & kRingMask];
  const u64 seq = slot.sequence.load(std::memory_order_acquire);
  const i64 diff = static_cast<i64>(seq) - static_cast<i64>(pos + 1u);
  if (diff != 0)
    return false;

  char line_buf[kMaxLineBytes];
  const EntryView view{slot.timestamp_ms,
                       slot.priority,
                       slot.category,
                       slot.thread,
                       slot.file,
                       slot.line,
                       std::string_view(slot.text, slot.text_len)};
  const size_t line_len = FormatLogLine(line_buf, sizeof(line_buf), view);
  const Priority prio = slot.priority;

  s.ring.dequeue_pos.store(pos + 1u, std::memory_order_relaxed);
  slot.sequence.store(pos + kRingCapacity, std::memory_order_release);

  if (line_len > 0u)
    DispatchFormatted(s, prio, std::string_view(line_buf, line_len));

  s.ring.flushed_pos.store(pos + 1u, std::memory_order_release);
  return true;
}

void NotifyFlushWaiters(LoggerState &s) {
  if (s.flush_waiters.load(std::memory_order_acquire) > 0u) {
    {
      std::scoped_lock lk(s.sink_mutex);
      if (s.file.is_open())
        s.file.flush();
    }
    std::scoped_lock lk(s.flush_mutex);
    s.flush_cv.notify_all();
  }
}

void FlushThreadMain() {
  LoggerState &s = state();
  t_in_logger = true;
  CopyTruncated(t_thread_name, sizeof(t_thread_name), "log");
  for (;;) {
    bool drained_any = false;
    while (TryDrainOne(s)) {
      drained_any = true;
    }

    if (drained_any) {
      {
        std::scoped_lock lk(s.sink_mutex);
        if (s.file.is_open())
          s.file.flush();
      }
      NotifyFlushWaiters(s);
    } else if (s.flush_waiters.load(std::memory_order_acquire) > 0u) {
      /* A producer may have incremented enqueue_pos but not yet stored the
         slot sequence. Spin briefly before sleeping so Flush() does not
         stall on a 2ms timeout. */
      if (s.ring.dequeue_pos.load(std::memory_order_relaxed) <
          s.ring.enqueue_pos.load(std::memory_order_acquire)) {
        platform::CpuRelax();
        std::this_thread::yield();
        continue;
      }
      NotifyFlushWaiters(s);
    }

    if (s.stop_requested.load(std::memory_order_acquire)) {
      if (s.ring.dequeue_pos.load(std::memory_order_relaxed) >=
          s.ring.enqueue_pos.load(std::memory_order_acquire)) {
        break;
      }
      platform::CpuRelax();
      continue;
    }

    s.consumer_sleeping.store(true, std::memory_order_seq_cst);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const u64 deq = s.ring.dequeue_pos.load(std::memory_order_relaxed);
    const u64 enq = s.ring.enqueue_pos.load(std::memory_order_acquire);
    if (deq < enq || s.stop_requested.load(std::memory_order_acquire) ||
        s.flush_waiters.load(std::memory_order_acquire) > 0u) {
      s.consumer_sleeping.store(false, std::memory_order_relaxed);
      continue;
    }

    std::unique_lock lk(s.wake_mutex);
    s.wake_cv.wait_for(lk, std::chrono::milliseconds(2), [&]() {
      return s.stop_requested.load(std::memory_order_acquire) ||
             s.flush_waiters.load(std::memory_order_acquire) > 0u ||
             s.ring.dequeue_pos.load(std::memory_order_relaxed) <
                 s.ring.enqueue_pos.load(std::memory_order_acquire);
    });
    s.consumer_sleeping.store(false, std::memory_order_relaxed);
  }
}

void WakeConsumer(LoggerState &s) {
  /* Dekker fence pairs with ConsumerMain()'s consumer_sleeping store and
     enqueue_pos re-check so producers cannot miss a sleeping consumer on
     weakly ordered architectures. */
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (s.consumer_sleeping.load(std::memory_order_seq_cst)) {
    std::scoped_lock lk(s.wake_mutex);
    s.wake_cv.notify_one();
  }
}

bool TryEnqueue(LoggerState &s, const EntryView &e) noexcept {
  u64 pos = s.ring.enqueue_pos.load(std::memory_order_relaxed);
  for (;;) {
    LogSlot &slot = s.ring.slots[pos & kRingMask];
    const u64 seq = slot.sequence.load(std::memory_order_acquire);
    const i64 diff = static_cast<i64>(seq) - static_cast<i64>(pos);
    if (diff == 0) {
      if (s.ring.enqueue_pos.compare_exchange_weak(pos, pos + 1u, std::memory_order_relaxed)) {
        slot.timestamp_ms = e.timestamp_ms;
        slot.priority = e.priority;
        slot.line = e.line;
        CopyTruncated(slot.category, sizeof(slot.category), e.category);
        CopyTruncated(slot.thread, sizeof(slot.thread), e.thread);
        CopyTruncated(slot.file, sizeof(slot.file), e.file);
        const u32 copy_len =
            static_cast<u32>(std::min<size_t>(e.text.size(), kMaxMessageBytes - 1u));
        if (copy_len > 0u)
          std::memcpy(slot.text, e.text.data(), copy_len);
        slot.text[copy_len] = '\0';
        slot.text_len = copy_len;
        slot.sequence.store(pos + 1u, std::memory_order_release);
        return true;
      }
    } else if (diff < 0) {
      return false;
    } else {
      pos = s.ring.enqueue_pos.load(std::memory_order_relaxed);
    }
  }
}

void FlushUntil(Deadline deadline) {
  if (t_in_logger)
    return;
  LoggerState &s = state();
  if (!s.worker_running.load(std::memory_order_acquire)) {
    const auto lk = LockSinks(s, deadline);
    if (lk && s.file.is_open())
      s.file.flush();
    return;
  }

  const u64 target = s.ring.enqueue_pos.load(std::memory_order_acquire);
  s.flush_waiters.fetch_add(1u, std::memory_order_acq_rel);
  {
    std::scoped_lock lk(s.wake_mutex);
    s.wake_cv.notify_one();
  }
  {
    const auto drained = [&]() {
      return s.ring.flushed_pos.load(std::memory_order_acquire) >= target ||
             !s.worker_running.load(std::memory_order_acquire);
    };
    std::unique_lock lk(s.flush_mutex);
    if (deadline)
      s.flush_cv.wait_until(lk, *deadline, drained);
    else
      s.flush_cv.wait(lk, drained);
  }
  s.flush_waiters.fetch_sub(1u, std::memory_order_acq_rel);
}

/* Common producer path for formatted and verbatim messages. */
void Submit(const LogCategory &cat, Priority priority, detail::SourceLoc loc,
            std::string_view message) {
  const u64 ts_ms = CurrentWallClockMs();

  /* Record raw fields into the lock-free crash breadcrumb ring without
     formatting on the producer thread; ReadCrashBreadcrumbs formats lazily. */
  WriteBreadcrumbSlot(ts_ms, priority, cat.name, message);

  if (priority == Priority::Fatal) {
    if (!g_last_fatal_claimed.test_and_set(std::memory_order_acq_rel)) {
      const size_t n = std::min<size_t>(message.size(), sizeof(g_last_fatal) - 1u);
      std::memcpy(g_last_fatal, message.data(), n);
      g_last_fatal[n] = '\0';
      g_last_fatal_ready.store(true, std::memory_order_release);
    }
  }

  LoggerState &s = state();
  s.stat_lines.fetch_add(1u, std::memory_order_relaxed);
  if (t_in_logger)
    return; /* a sink logged from inside dispatch: keep only the breadcrumb */

  const EntryView entry{ts_ms,
                        priority,
                        cat.name != nullptr ? cat.name : "",
                        CurrentThreadName(),
                        priority >= Priority::Error ? Basename(loc.file) : "",
                        loc.line,
                        message};

  Deadline deadline;
  if (priority == Priority::Fatal)
    deadline = Clock::now() + kFatalWait;

  if (s.worker_running.load(std::memory_order_acquire)) {
    bool enqueued = false;
    bool counted_block = false;
    while (s.worker_running.load(std::memory_order_acquire)) {
      std::shared_lock producers(s.producers);
      if (!s.worker_running.load(std::memory_order_acquire))
        break;
      if (TryEnqueue(s, entry)) {
        enqueued = true;
        break;
      }
      if (!counted_block) {
        s.stat_blocked.fetch_add(1u, std::memory_order_relaxed);
        counted_block = true;
      }
      if (deadline && Clock::now() >= *deadline)
        return;
      WakeConsumer(s);
      platform::CpuRelax();
      std::this_thread::yield();
    }
    if (enqueued) {
      WakeConsumer(s);
      if (priority >= Priority::Error)
        FlushUntil(deadline);
      return;
    }
  }

  /* Synchronous direct path before Initialize() / after Shutdown(). */
  DispatchEntry(s, entry, deadline);
}

/* Bounded stack-buffer output iterator for std::vformat_to: writes at most
   `capacity` chars but counts every char produced so truncation is
   detectable. */
struct BoundedCharWriter {
  using iterator_category = std::output_iterator_tag;
  using value_type = void;
  using difference_type = std::ptrdiff_t;
  using pointer = void;
  using reference = void;

  char *dst = nullptr;
  size_t capacity = 0u;
  size_t *produced = nullptr;

  BoundedCharWriter &operator=(char ch) noexcept {
    if (*produced < capacity)
      dst[*produced] = ch;
    ++(*produced);
    return *this;
  }
  BoundedCharWriter &operator*() noexcept { return *this; }
  BoundedCharWriter &operator++() noexcept { return *this; }
  BoundedCharWriter operator++(int) noexcept { return *this; }
};

std::string_view PriorityNameView(Priority p) noexcept {
  switch (p) {
  case Priority::Trace:
    return "trace";
  case Priority::Debug:
    return "debug";
  case Priority::Info:
    return "info";
  case Priority::Warning:
    return "warn";
  case Priority::Error:
    return "error";
  case Priority::Fatal:
    return "fatal";
  }
  return "info";
}

} /* namespace */

/* LogCategory */

LogCategory::LogCategory(const char *category_name, Priority default_level) noexcept
    : name(category_name != nullptr ? category_name : ""), default_priority(default_level),
      min_priority(default_level) {
  RegistryLock lock;
  /* Inherit the active priority of any already-registered duplicate instance
     (for example across shared-library boundaries with hidden visibility). */
  for (LogCategory *c = g_registry_head; c != nullptr; c = c->next_registered) {
    if (EqualsIgnoreCase(c->name, name)) {
      min_priority.store(c->GetMinPriority(), std::memory_order_relaxed);
      break;
    }
  }
  next_registered = g_registry_head;
  g_registry_head = this;
}

LogCategory::~LogCategory() {
  RegistryLock lock;
  for (LogCategory **link = &g_registry_head; *link != nullptr; link = &(*link)->next_registered) {
    if (*link == this) {
      *link = next_registered;
      break;
    }
  }
}

void LogCategory::SetMinPriority(Priority p) noexcept {
  min_priority.store(p, std::memory_order_relaxed);
  RegistryLock lock;
  for (LogCategory *c = g_registry_head; c != nullptr; c = c->next_registered) {
    if (EqualsIgnoreCase(c->name, name))
      c->min_priority.store(p, std::memory_order_relaxed);
  }
}

LogCategory *FindCategory(std::string_view name) noexcept {
  RegistryLock lock;
  for (LogCategory *c = g_registry_head; c != nullptr; c = c->next_registered) {
    if (EqualsIgnoreCase(c->name, name))
      return c;
  }
  return nullptr;
}

std::vector<std::string> CategoryNames() {
  std::vector<std::string> names;
  {
    RegistryLock lock;
    for (LogCategory *c = g_registry_head; c != nullptr; c = c->next_registered)
      names.emplace_back(c->name);
  }
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}

void ResetCategoryLevels() noexcept {
  RegistryLock lock;
  for (LogCategory *c = g_registry_head; c != nullptr; c = c->next_registered)
    c->min_priority.store(c->default_priority, std::memory_order_relaxed);
}

Result<Priority> ParsePriority(std::string_view text) {
  const std::string_view t = Trim(text);
  if (EqualsIgnoreCase(t, "trace"))
    return Priority::Trace;
  if (EqualsIgnoreCase(t, "debug"))
    return Priority::Debug;
  if (EqualsIgnoreCase(t, "info"))
    return Priority::Info;
  if (EqualsIgnoreCase(t, "warn") || EqualsIgnoreCase(t, "warning"))
    return Priority::Warning;
  if (EqualsIgnoreCase(t, "error"))
    return Priority::Error;
  if (EqualsIgnoreCase(t, "fatal"))
    return Priority::Fatal;
  return std::unexpected(Error{ErrorCategory::InvalidArgument,
                               "Unknown log level '" + std::string(t) +
                                   "' (expected trace, debug, info, warn, error or fatal)"});
}

std::string_view PriorityName(Priority p) noexcept { return PriorityNameView(p); }

VoidResult ApplyLevelSpec(std::string_view spec) {
  struct Assignment {
    std::string_view category; /* empty = global floor */
    Priority level;
  };
  std::vector<Assignment> assignments;

  std::string_view rest = spec;
  while (!rest.empty()) {
    const size_t comma = rest.find(',');
    const std::string_view item = Trim(rest.substr(0u, comma));
    rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1u);
    if (item.empty())
      continue;

    const size_t sep = item.find_first_of(":=");
    const std::string_view cat_name =
        sep == std::string_view::npos ? std::string_view{} : Trim(item.substr(0u, sep));
    const std::string_view level_text =
        sep == std::string_view::npos ? item : item.substr(sep + 1u);

    Result<Priority> level = ParsePriority(level_text);
    if (!level)
      return std::unexpected(std::move(level.error()));
    if (sep != std::string_view::npos) {
      if (cat_name.empty())
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Log level spec item '" + std::string(item) + "' is missing a category name"});
      if (FindCategory(cat_name) == nullptr) {
        std::string known;
        for (const std::string &n : CategoryNames()) {
          if (!known.empty())
            known += ", ";
          known += n;
        }
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Unknown log category '" + std::string(cat_name) + "' (known: " + known + ")"});
      }
    }
    assignments.push_back({cat_name, *level});
  }

  for (const Assignment &a : assignments) {
    if (a.category.empty()) {
      g_min_priority.store(a.level, std::memory_order_relaxed);
      continue;
    }
    RegistryLock lock;
    for (LogCategory *c = g_registry_head; c != nullptr; c = c->next_registered) {
      if (EqualsIgnoreCase(c->name, a.category))
        c->min_priority.store(a.level, std::memory_order_relaxed);
    }
  }
  return {};
}

/* Lifecycle and configuration */

bool Initialize() {
  auto &s = state();
  std::lock_guard lifecycle(s.lifecycle);
  {
    std::scoped_lock lk(s.sink_mutex);
    if (s.initialized)
      return true;

    RefreshUtcOffset();
    s.ring.Reset();
    s.stop_requested.store(false, std::memory_order_relaxed);
    s.consumer_sleeping.store(false, std::memory_order_relaxed);
    s.initialized = true;
    s.worker_running.store(true, std::memory_order_release);
    s.worker_thread = std::thread(FlushThreadMain);
  }
  MOSAIC_LOG_DEBUG(g_log_category, "Logger started");
  return true;
}

void Shutdown() {
  auto &s = state();
  std::lock_guard lifecycle(s.lifecycle);
  const bool was_running = s.worker_running.load(std::memory_order_acquire);
  if (was_running) {
    const Stats st = GetStats();
    if (st.blocked_enqueues > 0u || st.truncated > 0u) {
      MOSAIC_LOG_INFO(
          g_log_category,
          "Logger stats: {} lines, {} producer waits on a full queue, {} truncated messages",
          st.lines, st.blocked_enqueues, st.truncated);
    }
    MOSAIC_LOG_DEBUG(g_log_category, "Logger stopping");
    Flush();
    {
      std::unique_lock producers(s.producers);
      s.worker_running.store(false, std::memory_order_release);
    }
    s.stop_requested.store(true, std::memory_order_release);
    {
      std::scoped_lock lk(s.wake_mutex);
      s.wake_cv.notify_one();
    }
    if (s.worker_thread.joinable())
      s.worker_thread.join();
    while (TryDrainOne(s)) {
    }
    {
      std::scoped_lock lk(s.flush_mutex);
      s.flush_cv.notify_all();
    }
  }

  std::scoped_lock lk(s.sink_mutex);
  if (s.file.is_open()) {
    s.file.flush();
    s.file.close();
  }
  s.to_file = false;
  s.file_path.clear();
  s.current_file_bytes = 0u;
  s.initialized = false;
  s.sinks.clear();
}

bool IsInitialized() noexcept { return state().worker_running.load(std::memory_order_acquire); }

void Flush() { FlushUntil({}); }

void AddSink(Sink *sink) {
  if (sink == nullptr)
    return;
  std::scoped_lock lk(state().sink_mutex);
  state().sinks.push_back(sink);
}

void RemoveSink(Sink *sink) {
  if (sink == nullptr)
    return;
  Flush();
  std::scoped_lock lk(state().sink_mutex);
  auto &v = state().sinks;
  v.erase(std::remove(v.begin(), v.end(), sink), v.end());
}

VoidResult SetLogFile(PathArg path_arg) {
  const auto path = PathFromUtf8<std::filesystem::path>(path_arg.Utf8());
  auto &s = state();
  if (s.worker_running.load(std::memory_order_acquire))
    Flush();

  RefreshUtcOffset();
  std::scoped_lock lk(s.sink_mutex);
  if (s.file.is_open()) {
    s.file.flush();
    s.file.close();
  }
  s.current_file_bytes = 0u;
  s.file_path = path;
  s.to_file = false;
  if (path.empty())
    return {};

  if (!OpenSessionFileLocked(s, "session start")) {
    s.file_path.clear();
    return std::unexpected(Error{ErrorCategory::IoFailure,
                                 "Cannot open log file '" + std::string(path_arg.Utf8()) + "'"});
  }
  return {};
}

std::string LogFilePath() {
  auto &s = state();
  std::scoped_lock lk(s.sink_mutex);
  return s.to_file ? std::string(PathArg(s.file_path).Utf8()) : std::string{};
}

void SetLogFileRotation(u64 max_bytes, u32 max_backup_files) {
  auto &s = state();
  std::scoped_lock lk(s.sink_mutex);
  s.max_file_bytes = max_bytes;
  s.max_backup_files = max_backup_files;
}

void SetConsoleOutput(bool enabled) noexcept {
  state().to_console.store(enabled, std::memory_order_relaxed);
}

void SetCurrentThreadName(std::string_view name) noexcept {
  const size_t n = std::min<size_t>(name.size(), sizeof(t_thread_name) - 1u);
  std::memcpy(t_thread_name, name.data(), n);
  t_thread_name[n] = '\0';
}

void SetFatalHook(FatalHook hook) noexcept { g_fatal_hook.store(hook, std::memory_order_release); }

Stats GetStats() noexcept {
  const LoggerState &s = state();
  return Stats{s.stat_lines.load(std::memory_order_relaxed),
               s.stat_blocked.load(std::memory_order_relaxed),
               s.stat_truncated.load(std::memory_order_relaxed)};
}

void RecordCrashBreadcrumb(Priority priority, const LogCategory &cat,
                           std::string_view message) noexcept {
  WriteBreadcrumbSlot(CurrentWallClockMs(), priority, cat.name, message);
}

size_t ReadCrashBreadcrumbs(char *out_buffer, size_t out_capacity) noexcept {
  if (out_buffer == nullptr || out_capacity == 0u)
    return 0u;

  const u64 total = g_crash_breadcrumbs.write_index.load(std::memory_order_acquire);
  const u64 start = total > kBreadcrumbSlots ? (total - kBreadcrumbSlots) : 0u;

  size_t written = 0u;
  char cat_buf[kMaxCategoryBytes];
  char msg_buf[kBreadcrumbLineBytes];
  char line_buf[kBreadcrumbLineBytes + kMaxCategoryBytes + 64u];

  for (u64 i = start; i < total; ++i) {
    const BreadcrumbSlot &slot = g_crash_breadcrumbs.slots[i & kBreadcrumbMask];

    /* Seqlock read with bounded retries so a thread killed mid-write cannot
       livelock a signal handler, and an acquire fence before the relaxed
       seq2 load so payload reads cannot reorder past seq2. */
    u64 ts_ms = 0u;
    Priority prio = Priority::Info;
    u8 cat_len = 0u;
    u16 msg_len = 0u;
    bool valid = false;
    for (u32 attempt = 0u; attempt < kMaxSeqlockRetries; ++attempt) {
      const u64 seq1 = slot.seq.load(std::memory_order_acquire);
      if (seq1 == 0u)
        break;
      if ((seq1 & 1u) != 0u)
        continue;

      ts_ms = slot.timestamp_ms.load(std::memory_order_relaxed);
      prio = static_cast<Priority>(slot.priority.load(std::memory_order_relaxed));
      cat_len = static_cast<u8>(
          std::min<u32>(slot.category_len.load(std::memory_order_relaxed), kMaxCategoryBytes - 1u));
      for (u8 j = 0u; j < cat_len; ++j)
        cat_buf[j] = slot.category[j].load(std::memory_order_relaxed);
      cat_buf[cat_len] = '\0';

      msg_len = static_cast<u16>(
          std::min<u32>(slot.msg_len.load(std::memory_order_relaxed), kBreadcrumbLineBytes - 1u));
      for (u16 j = 0u; j < msg_len; ++j)
        msg_buf[j] = slot.msg[j].load(std::memory_order_relaxed);
      msg_buf[msg_len] = '\0';

      std::atomic_thread_fence(std::memory_order_acquire);
      const u64 seq2 = slot.seq.load(std::memory_order_relaxed);
      if (seq1 == seq2) {
        valid = true;
        break;
      }
    }
    if (!valid)
      continue;

    const size_t line_len = FormatBreadcrumbLine(line_buf, sizeof(line_buf), ts_ms, prio, cat_buf,
                                                 cat_len, msg_buf, msg_len);
    if (line_len == 0u)
      continue;

    const size_t remaining = (out_capacity - 1u) - written;
    if (remaining == 0u)
      break;

    const size_t copy_len = std::min<size_t>(line_len, remaining);
    std::memcpy(out_buffer + written, line_buf, copy_len);
    written += copy_len;

    if (copy_len > 0u && line_buf[copy_len - 1u] != '\n' && written < out_capacity - 1u) {
      out_buffer[written++] = '\n';
    }
  }

  out_buffer[written] = '\0';
  return written;
}

/* Producer entry points */

namespace detail {

void LogV(const LogCategory &cat, Priority priority, SourceLoc loc, std::string_view fmt,
          std::format_args args) {
  if (!cat.IsEnabled(priority) && priority != Priority::Fatal)
    return;

  char msg_buf[kMaxMessageBytes];
  size_t produced = 0u;
  BoundedCharWriter writer{msg_buf, sizeof(msg_buf) - 1u, &produced};
#if MOSAIC_HAS_EXCEPTIONS
  try {
    (void)std::vformat_to(writer, fmt, args);
  } catch (const std::format_error &) {
    produced = 0u;
    (void)std::format_to(writer, "{} [format error]", fmt);
  }
#else
  (void)std::vformat_to(writer, fmt, args);
#endif
  const size_t stored = std::min(produced, sizeof(msg_buf) - 1u);
  const size_t len =
      StoreWithTruncationMarker(msg_buf, std::string_view(msg_buf, stored), produced, state());
  Submit(cat, priority, loc, std::string_view(msg_buf, len));
}

void LogText(const LogCategory &cat, Priority priority, SourceLoc loc, std::string_view text) {
  if (!cat.IsEnabled(priority) && priority != Priority::Fatal)
    return;
  char msg_buf[kMaxMessageBytes];
  const size_t len = StoreWithTruncationMarker(msg_buf, text, text.size(), state());
  Submit(cat, priority, loc, std::string_view(msg_buf, len));
}

void FatalTerminate() noexcept {
  FlushUntil(Clock::now() + kFatalWait);
  if (const FatalHook hook = g_fatal_hook.load(std::memory_order_acquire); hook != nullptr)
    hook(g_last_fatal_ready.load(std::memory_order_acquire) ? g_last_fatal : "");
#if defined(MOSAIC_DEBUG) || !defined(NDEBUG)
  MOSAIC_DEBUG_BREAK(); /* let a debugger stop at the failure before aborting */
#endif
  std::abort();
}

bool RateLimitAllow(std::atomic<u64> &last_ms, u32 interval_ms) noexcept {
  const u64 now = static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count()) +
                  1u;
  u64 prev = last_ms.load(std::memory_order_relaxed);
  if (prev != 0u && (now <= prev || now - prev < interval_ms))
    return false;
  return last_ms.compare_exchange_strong(prev, now, std::memory_order_relaxed);
}

} /* namespace detail */

} /* namespace mosaic::logging */
