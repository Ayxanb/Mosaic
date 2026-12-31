#pragma once

// Per-component storage policy (Archetype SoA vs Sparse/DontFragment),
// lazy change-tracking wrapper Mut<T>, and query filter tags.

#include <atomic>
#include <type_traits>

#include <mosaic/base/defines.hpp>

namespace mosaic::ecs {

/// Storage of a component type inside ecs::World.
///
/// - Archetype: contiguous columns grouped by the entity's component set, for bulk iteration.
/// - Sparse: a SparseSet<T> outside the archetypes, so adding and removing never migrates the
///   entity; for high-churn tags, intrusive links and rare markers.
enum class StorageMode : u8 {
  Archetype = 0,
  Sparse = 1,
};

/// Specialize, or declare `static constexpr StorageMode kStorageMode` in the component, to override
/// the storage choice. Empty types default to Sparse.
template <typename T> struct ComponentTraits {
  static constexpr StorageMode kStorage =
      std::is_empty_v<T> ? StorageMode::Sparse : StorageMode::Archetype;
};

/// The storage mode in effect for T; kStorageMode wins over ComponentTraits.
template <typename T> consteval StorageMode ComponentStorageMode() noexcept {
  using Raw = std::remove_cvref_t<T>;
  if constexpr (requires { Raw::kStorageMode; }) {
    return Raw::kStorageMode;
  } else {
    return ComponentTraits<Raw>::kStorage;
  }
}

/// True when `tick` was recorded strictly after `since_tick`, tolerating wraparound. Tick 0 means
/// never recorded, so any recorded tick is newer than 0.
[[nodiscard]] constexpr bool IsTickNewer(u32 tick, u32 since_tick) noexcept {
  if (tick == 0u)
    return false;
  if (since_tick == 0u)
    return true;
  return static_cast<i32>(tick - since_tick) > 0;
}

namespace detail {

/// Atomically advances `target` to `tick` if `tick` is strictly newer.
inline void UpdateMaxChangedTick(std::atomic<u32> &target, u32 tick) noexcept {
  if (tick == 0u)
    return;
  u32 cur = target.load(std::memory_order_acquire);
  while (cur == 0u || IsTickNewer(tick, cur)) {
    if (target.compare_exchange_weak(cur, tick, std::memory_order_release,
                                     std::memory_order_acquire)) {
      return;
    }
  }
}

} // namespace detail

/// The following change tick, skipping 0.
[[nodiscard]] constexpr u32 NextChangeTick(u32 tick) noexcept {
  const u32 next = tick + 1u;
  return next == 0u ? 1u : next;
}

/// Ticks are compared over half the u32 range, so stored ones are clamped to about this age.
inline constexpr u32 kMaxChangeAge = 1u << 30;

/// `tick`, made no older than kMaxChangeAge at `now`; 0 stays 0.
[[nodiscard]] constexpr u32 ClampChangeTick(u32 tick, u32 now) noexcept {
  if (tick == 0u || now - tick <= kMaxChangeAge)
    return tick;
  return now != kMaxChangeAge ? now - kMaxChangeAge : U32_MAX;
}

/// Query data term yielding a detail::MutProxy<T>, which marks a row changed only when Write() is
/// called.
template <typename T> struct Mut {};

/// Query filter requiring Ts without returning them.
template <typename... Ts> struct With {};

/// Query filter rejecting entities that have any of Ts.
template <typename... Ts> struct Without {};

/// Query filter matching entities whose T was added after the query's since tick.
template <typename T> struct Added {
  using ComponentType = std::remove_cvref_t<T>;
};

/// Query filter matching entities whose T was added or mutably accessed after the query's since
/// tick.
template <typename T> struct Changed {
  using ComponentType = std::remove_cvref_t<T>;
};

} // namespace mosaic::ecs
