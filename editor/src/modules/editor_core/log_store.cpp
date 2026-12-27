#include "modules/editor_core/log_store.hpp"

namespace mosaic::editor {

LogStore::~LogStore() { Detach(); }

void LogStore::Attach() {
  if (!attached_) {
    logging::AddSink(this);
    attached_ = true;
  }
}

void LogStore::Detach() {
  if (attached_) {
    logging::RemoveSink(this);
    attached_ = false;
  }
}

void LogStore::Write(logging::Priority priority, std::string_view formatted_line) {
  while (!formatted_line.empty() &&
         (formatted_line.back() == '\n' || formatted_line.back() == '\r')) {
    formatted_line.remove_suffix(1u);
  }
  {
    const std::scoped_lock lock(mutex_);
    if (entries_.size() >= kCapacity) {
      entries_.pop_front();
    }
    entries_.push_back(
        {.seq = ++next_seq_, .priority = priority, .text = std::string(formatted_line)});
    size_.store(entries_.size(), std::memory_order_relaxed);
  }
  if (priority == logging::Priority::Warning) {
    warn_count_.fetch_add(1u, std::memory_order_relaxed);
  } else if (priority == logging::Priority::Error || priority == logging::Priority::Fatal) {
    error_count_.fetch_add(1u, std::memory_order_relaxed);
  }
  revision_.fetch_add(1u, std::memory_order_release);
}

void LogStore::Clear() {
  {
    const std::scoped_lock lock(mutex_);
    entries_.clear();
    size_.store(0u, std::memory_order_relaxed);
  }
  warn_count_.store(0u, std::memory_order_relaxed);
  error_count_.store(0u, std::memory_order_relaxed);
  revision_.fetch_add(1u, std::memory_order_release);
}

void LogStore::Snapshot(std::vector<LogEntry> &out) const {
  const std::scoped_lock lock(mutex_);
  out.assign(entries_.begin(), entries_.end());
}

} // namespace mosaic::editor
