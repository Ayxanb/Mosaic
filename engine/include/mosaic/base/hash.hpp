#pragma once

// Canonical non-cryptographic hash primitives (FNV-1a 64-bit, SplitMix64,
// compile-time type-signature hashing, and transparent string map functors).
// Use these rather than reimplementing inline FNV-1a or SplitMix64 loops.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include <mosaic/base/defines.hpp>

namespace mosaic::base {

inline constexpr u64 kFnv1a64Offset = 14695981039346656037ull;
inline constexpr u64 kFnv1a64Prime = 1099511628211ull;

/// FNV-1a. Pass a previous result as `seed` to hash in pieces.
[[nodiscard]] constexpr u64 Fnv1a64(std::string_view s, u64 seed = kFnv1a64Offset) noexcept {
  u64 h = seed;
  for (unsigned char c : s) {
    h ^= static_cast<u64>(c);
    h *= kFnv1a64Prime;
  }
  return h;
}

/// Fnv1a64 over raw bytes; a null pointer or zero size returns `seed`.
[[nodiscard]] inline u64 Fnv1a64Bytes(const void *data, u64 size,
                                      u64 seed = kFnv1a64Offset) noexcept {
  u64 h = seed;
  if (!data || size == 0)
    return h;
  const auto *bytes = static_cast<const unsigned char *>(data);
  for (u64 i = 0; i < size; ++i) {
    h ^= static_cast<u64>(bytes[i]);
    h *= kFnv1a64Prime;
  }
  return h;
}

/// Bit mixer (SplitMix64 finalizer with its increment).
[[nodiscard]] constexpr u64 SplitMix64(u64 x) noexcept {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

/// Order-dependent combination of two hashes.
[[nodiscard]] constexpr u64 HashCombine64(u64 seed, u64 value) noexcept {
  return seed ^ (SplitMix64(value) + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2));
}

/// Hash of integer cell coordinates.
[[nodiscard]] constexpr u64 HashGrid3D(i32 x, i32 y, i32 z) noexcept {
  const u64 h = (static_cast<u64>(static_cast<u32>(x)) * 73856093ull) ^
                (static_cast<u64>(static_cast<u32>(y)) * 19349663ull) ^
                (static_cast<u64>(static_cast<u32>(z)) * 83492791ull);
  return SplitMix64(h);
}

/// Hash of the compiler's spelling of T: stable within one toolchain only, so never persist it.
template <typename T> [[nodiscard]] constexpr u64 TypeNameHash() noexcept {
#if defined(__clang__) || defined(__GNUC__)
  return Fnv1a64(__PRETTY_FUNCTION__);
#elif defined(_MSC_VER)
  return Fnv1a64(__FUNCSIG__);
#else
#error "Unsupported compiler for TypeNameHash"
#endif
}

/// Transparent hash and equality functors for heterogeneous string lookups in std::unordered_map /
/// std::unordered_set without temporary std::string allocations when probing with std::string_view
/// or const char *.
struct TransparentStringHash {
  using is_transparent = void;

  [[nodiscard]] size_t operator()(std::string_view s) const noexcept {
    return static_cast<size_t>(Fnv1a64(s));
  }
  [[nodiscard]] size_t operator()(const std::string &s) const noexcept {
    return static_cast<size_t>(Fnv1a64(std::string_view{s}));
  }
  [[nodiscard]] size_t operator()(const char *s) const noexcept {
    return static_cast<size_t>(Fnv1a64(s != nullptr ? std::string_view{s} : std::string_view{}));
  }
};

struct TransparentStringEqual {
  using is_transparent = void;

  [[nodiscard]] bool operator()(std::string_view a, std::string_view b) const noexcept {
    return a == b;
  }
  [[nodiscard]] bool operator()(const std::string &a, const std::string &b) const noexcept {
    return a == b;
  }
  [[nodiscard]] bool operator()(const std::string &a, std::string_view b) const noexcept {
    return std::string_view{a} == b;
  }
  [[nodiscard]] bool operator()(std::string_view a, const std::string &b) const noexcept {
    return a == std::string_view{b};
  }
  [[nodiscard]] bool operator()(const char *a, std::string_view b) const noexcept {
    return (a != nullptr ? std::string_view{a} : std::string_view{}) == b;
  }
  [[nodiscard]] bool operator()(std::string_view a, const char *b) const noexcept {
    return a == (b != nullptr ? std::string_view{b} : std::string_view{});
  }
  [[nodiscard]] bool operator()(const std::string &a, const char *b) const noexcept {
    return std::string_view{a} == (b != nullptr ? std::string_view{b} : std::string_view{});
  }
  [[nodiscard]] bool operator()(const char *a, const std::string &b) const noexcept {
    return (a != nullptr ? std::string_view{a} : std::string_view{}) == std::string_view{b};
  }
  [[nodiscard]] bool operator()(const char *a, const char *b) const noexcept {
    return (a != nullptr ? std::string_view{a} : std::string_view{}) ==
           (b != nullptr ? std::string_view{b} : std::string_view{});
  }
};

template <typename V>
using StringMap = std::unordered_map<std::string, V, TransparentStringHash, TransparentStringEqual>;

} // namespace mosaic::base
