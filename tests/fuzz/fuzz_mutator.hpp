#pragma once

/* Deterministic PRNG and structured byte mutator for standalone fuzz smoke runs. */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <vector>

namespace mosaic::fuzz {

struct Rng {
  std::uint64_t state;

  explicit constexpr Rng(std::uint64_t seed) noexcept : state(seed ? seed : 1ull) {}

  std::uint64_t NextU64() noexcept {
    std::uint64_t x = state;
    x ^= x >> 12u;
    x ^= x << 25u;
    x ^= x >> 27u;
    state = x;
    return x * 0x2545F4914F6CDD1Dull;
  }

  std::size_t NextIndex(std::size_t bound) noexcept {
    return bound > 0u ? static_cast<std::size_t>(NextU64() % bound) : 0u;
  }
};

inline void MutateBuffer(Rng &rng, std::vector<std::uint8_t> &buf, std::size_t preserve_prefix,
                         std::size_t max_bytes = 512u) {
  const std::uint64_t op = rng.NextU64() % 6u;
  const std::size_t start = std::min(preserve_prefix, buf.size());

  if (op == 0u && buf.size() > start) {
    /* Bit flip */
    const std::size_t pos = start + rng.NextIndex(buf.size() - start);
    buf[pos] ^= static_cast<std::uint8_t>(1u << (rng.NextU64() & 7u));
  } else if (op == 1u && buf.size() > start) {
    /* Byte overwrite with boundary value */
    static constexpr std::uint8_t kEdgeBytes[] = {0x00u, 0x01u, 0x7Fu, 0x80u, 0xFEu, 0xFFu};
    const std::size_t pos = start + rng.NextIndex(buf.size() - start);
    buf[pos] = kEdgeBytes[rng.NextIndex(sizeof(kEdgeBytes))];
  } else if (op == 2u && buf.size() >= start + 4u) {
    /* Inject extreme 32-bit count/offset/CRC values */
    static constexpr std::uint32_t kEdgeU32[] = {0u, 1u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu};
    const std::size_t pos = start + rng.NextIndex(buf.size() - start - 3u);
    const std::uint32_t v = kEdgeU32[rng.NextIndex(sizeof(kEdgeU32) / sizeof(kEdgeU32[0]))];
    buf[pos + 0u] = static_cast<std::uint8_t>(v & 0xFFu);
    buf[pos + 1u] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
    buf[pos + 2u] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
    buf[pos + 3u] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
  } else if (op == 3u && buf.size() > start) {
    /* Truncate payload */
    buf.resize(start + rng.NextIndex(buf.size() - start));
  } else if (op == 4u && buf.size() < max_bytes) {
    /* Append pseudo-random trailing bytes */
    const std::size_t add = 1u + rng.NextIndex(std::min<std::size_t>(32u, max_bytes - buf.size()));
    for (std::size_t i = 0u; i < add; ++i) {
      buf.push_back(static_cast<std::uint8_t>(rng.NextU64() & 0xFFu));
    }
  } else if (buf.size() > 0u) {
    /* Mutate any byte including magic header */
    buf[rng.NextIndex(buf.size())] = static_cast<std::uint8_t>(rng.NextU64() & 0xFFu);
  }
}

template <typename Fn>
inline void RunMutatedCorpus(std::uint64_t seed,
                             std::span<const std::span<const std::uint8_t>> seeds,
                             std::size_t preserve_prefix, std::size_t iterations, Fn &&fn) {
  Rng rng(seed);
  std::vector<std::uint8_t> work;
  for (std::size_t i = 0u; i < iterations; ++i) {
    const auto &base = seeds[i % seeds.size()];
    work.assign(base.begin(), base.end());
    const std::size_t mutations = 1u + (rng.NextU64() % 4u);
    for (std::size_t m = 0u; m < mutations; ++m) {
      MutateBuffer(rng, work, (i % 5u == 0u) ? 0u : preserve_prefix);
    }
    fn(std::span<const std::uint8_t>(work.data(), work.size()));
  }
}

/* RunMutatedCorpus over text seeds, on the first call only. */
template <typename Fn>
inline void RunTextCorpusOnce(std::uint64_t seed, std::initializer_list<std::string_view> texts,
                              std::size_t iterations, Fn &&fn) {
  static bool ran = false;
  if (ran)
    return;
  ran = true;
  std::vector<std::span<const std::uint8_t>> seeds;
  for (const std::string_view text : texts)
    seeds.emplace_back(reinterpret_cast<const std::uint8_t *>(text.data()), text.size());
  RunMutatedCorpus(seed, seeds, 1u, iterations, fn);
}

} /* namespace mosaic::fuzz */
