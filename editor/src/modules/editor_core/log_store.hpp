#pragma once

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/logging.hpp>

namespace mosaic::editor {

struct LogEntry {
  u64 seq = 0u;
  logging::Priority priority = logging::Priority::Info;
  std::string text{};
};

/// Bounded ring-buffer sink capturing engine and editor log lines for the Console panel.
/// Write() may be called from the logger thread; all other methods are thread-safe.
class LogStore final : public logging::Sink {
public:
  static constexpr size_t kCapacity = 2000u;

  LogStore() = default;
  LogStore(const LogStore &) = delete;
  LogStore &operator=(const LogStore &) = delete;
  ~LogStore() override;

  void Attach();
  void Detach();

  void Write(logging::Priority priority, std::string_view formatted_line) override;
  void Clear();
  void Snapshot(std::vector<LogEntry> &out) const;

  [[nodiscard]] u32 WarnCount() const noexcept {
    return warn_count_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] u32 ErrorCount() const noexcept {
    return error_count_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] u64 Revision() const noexcept { return revision_.load(std::memory_order_acquire); }
  [[nodiscard]] size_t Size() const noexcept { return size_.load(std::memory_order_relaxed); }

private:
  mutable std::mutex mutex_{};
  std::deque<LogEntry> entries_{};
  u64 next_seq_ = 0u;
  std::atomic<u32> warn_count_{0u};
  std::atomic<u32> error_count_{0u};
  std::atomic<u64> revision_{0u};
  std::atomic<size_t> size_{0u};
  bool attached_ = false;
};

} // namespace mosaic::editor
