#pragma once

// Small-buffer-optimized dynamic bitset used by the ECS DAG scheduler for
// O(words) component/resource conflict detection and transitive closure.
// Up to 256 bits stay inline with zero heap allocations; higher bit indices
// promote transparently to a dynamic word vector.

#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::ecs::detail {

class DynamicBitset {
public:
  static constexpr u32 kInlineWords = 4; // 256 bits inline

  DynamicBitset() = default;

  void Set(u32 bit) {
    const u32 word = bit >> 6u;
    EnsureWord(word);
    MutableWords()[word] |= (u64{1} << (bit & 63u));
  }

  void ClearBit(u32 bit) noexcept {
    const u32 word = bit >> 6u;
    const auto words = MutableWords();
    if (word < words.size())
      words[word] &= ~(u64{1} << (bit & 63u));
  }

  [[nodiscard]] MOSAIC_INLINE bool Test(u32 bit) const noexcept {
    const u32 word = bit >> 6u;
    const auto words = Words();
    if (word >= words.size())
      return false;
    return (words[word] & (u64{1} << (bit & 63u))) != 0u;
  }

  void Reset() noexcept {
    inline_words_.fill(0u);
    std::fill(heap_words_.begin(), heap_words_.end(), u64{0});
  }

  [[nodiscard]] MOSAIC_INLINE bool Any() const noexcept {
    for (const u64 w : Words())
      if (w != 0u)
        return true;
    return false;
  }

  [[nodiscard]] MOSAIC_INLINE bool Intersects(const DynamicBitset &other) const noexcept {
    const auto a = Words();
    const auto b = other.Words();
    const size_t n = std::min(a.size(), b.size());
    u64 acc = 0u;
    for (size_t i = 0; i < n; ++i)
      acc |= (a[i] & b[i]);
    return acc != 0u;
  }

  void OrWith(const DynamicBitset &other) {
    const auto other_words = other.Words();
    if (other_words.size() > Words().size())
      EnsureWord(static_cast<u32>(other_words.size() - 1));
    auto dst = MutableWords();
    const auto src = other.Words();
    for (size_t i = 0; i < src.size(); ++i)
      dst[i] |= src[i];
  }

  [[nodiscard]] u32 Count() const noexcept {
    u32 total = 0u;
    for (const u64 w : Words())
      total += static_cast<u32>(std::popcount(w));
    return total;
  }

  [[nodiscard]] bool IsInline() const noexcept { return heap_words_.empty(); }

private:
  void EnsureWord(u32 word_index) {
    if (word_index < kInlineWords && heap_words_.empty())
      return;
    if (heap_words_.empty()) {
      heap_words_.resize(static_cast<size_t>(word_index) + 1u, 0u);
      for (u32 i = 0; i < kInlineWords; ++i)
        heap_words_[i] = inline_words_[i];
    } else if (word_index >= heap_words_.size()) {
      heap_words_.resize(static_cast<size_t>(word_index) + 1u, 0u);
    }
  }

  [[nodiscard]] MOSAIC_INLINE std::span<const u64> Words() const noexcept {
    if (!heap_words_.empty())
      return heap_words_;
    return inline_words_;
  }

  [[nodiscard]] MOSAIC_INLINE std::span<u64> MutableWords() noexcept {
    if (!heap_words_.empty())
      return heap_words_;
    return inline_words_;
  }

  std::array<u64, kInlineWords> inline_words_{};
  std::vector<u64> heap_words_;
};

} // namespace mosaic::ecs::detail
