#pragma once

#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>

namespace mosaic::editor {

/// Values by path, the least recently used of which make room when their sizes pass the limit.
/// The cache releases nothing itself: every value that leaves it is returned to the caller.
template <typename T> class ByteCache {
public:
  explicit ByteCache(u64 limit) noexcept : limit_(limit) {}

  [[nodiscard]] u64 Bytes() const noexcept { return bytes_; }
  [[nodiscard]] size_t Count() const noexcept { return entries_.size(); }

  /// Marks the value as used; null when `key` has none. Valid until the value leaves the cache.
  [[nodiscard]] T *Find(std::string_view key) {
    const auto found = places_.find(key);
    if (found == places_.end()) {
      return nullptr;
    }
    entries_.splice(entries_.begin(), entries_, found->second);
    return &found->second->value;
  }

  /// Returns what left to make room, a previous value of `key` included. A value larger than the
  /// limit is returned at once.
  [[nodiscard]] std::vector<T> Insert(std::string key, T value, u64 bytes) {
    std::vector<T> out;
    if (auto old = Erase(key)) {
      out.push_back(std::move(*old));
    }
    if (bytes > limit_) {
      out.push_back(std::move(value));
      return out;
    }
    while (bytes_ + bytes > limit_) {
      bytes_ -= entries_.back().bytes;
      out.push_back(std::move(entries_.back().value));
      places_.erase(entries_.back().key);
      entries_.pop_back();
    }
    entries_.push_front({std::move(key), std::move(value), bytes});
    places_.emplace(entries_.front().key, entries_.begin());
    bytes_ += bytes;
    return out;
  }

  [[nodiscard]] std::optional<T> Erase(std::string_view key) {
    const auto found = places_.find(key);
    if (found == places_.end()) {
      return std::nullopt;
    }
    const auto entry = found->second;
    places_.erase(found);
    bytes_ -= entry->bytes;
    std::optional<T> value(std::move(entry->value));
    entries_.erase(entry);
    return value;
  }

  [[nodiscard]] std::vector<T> Clear() {
    std::vector<T> out;
    for (Entry &entry : entries_) {
      out.push_back(std::move(entry.value));
    }
    entries_.clear();
    places_.clear();
    bytes_ = 0u;
    return out;
  }

private:
  struct Entry {
    std::string key;
    T value;
    u64 bytes;
  };

  std::list<Entry> entries_{}; // most recently used first
  std::unordered_map<std::string, typename std::list<Entry>::iterator, base::TransparentStringHash,
                     base::TransparentStringEqual>
      places_{};
  u64 limit_;
  u64 bytes_ = 0u;
};

} // namespace mosaic::editor
