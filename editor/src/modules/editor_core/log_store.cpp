#include "modules/editor_core/log_store.hpp"

namespace mosaic::editor {

LogStore::~LogStore() { logging::RemoveSink(this); }

void LogStore::Attach() { logging::AddSink(this); }

void LogStore::Write(logging::Priority priority, std::string_view formatted_line) {
  while (!formatted_line.empty() &&
         (formatted_line.back() == '\n' || formatted_line.back() == '\r')) {
    formatted_line.remove_suffix(1u);
  }
  {
    const std::scoped_lock lock(mutex_);
    if (entries_.size() >= kCapacity) {
      if (std::atomic<u32> *const count = CounterOf(entries_.front().priority)) {
        count->fetch_sub(1u, std::memory_order_relaxed);
      }
      entries_.pop_front();
    }
    entries_.push_back(
        {.seq = ++next_seq_, .priority = priority, .text = std::string(formatted_line)});
    if (std::atomic<u32> *const count = CounterOf(priority)) {
      count->fetch_add(1u, std::memory_order_relaxed);
    }
  }
  revision_.fetch_add(1u, std::memory_order_release);
}

void LogStore::Clear() {
  {
    const std::scoped_lock lock(mutex_);
    entries_.clear();
    warn_count_.store(0u, std::memory_order_relaxed);
    error_count_.store(0u, std::memory_order_relaxed);
  }
  revision_.fetch_add(1u, std::memory_order_release);
}

std::atomic<u32> *LogStore::CounterOf(logging::Priority priority) noexcept {
  switch (priority) {
  case logging::Priority::Warning:
    return &warn_count_;
  case logging::Priority::Error:
  case logging::Priority::Fatal:
    return &error_count_;
  default:
    return nullptr;
  }
}

void LogStore::Snapshot(std::vector<LogEntry> &out) const {
  const std::scoped_lock lock(mutex_);
  out.assign(entries_.begin(), entries_.end());
}

} // namespace mosaic::editor
