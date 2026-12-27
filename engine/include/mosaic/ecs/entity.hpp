#pragma once

#include <mosaic/base/defines.hpp>

namespace mosaic::ecs {

/// Versioned entity handle. A recycled slot gets a new version, so stale handles fail
/// World::IsValid(). Handles are only meaningful to the World that issued them and its clones.
struct Entity {
  u32 index = U32_MAX;
  u32 version = 0;

  /// True unless default-constructed; says nothing about whether the entity is alive.
  [[nodiscard]] constexpr bool IsValid() const noexcept { return index != U32_MAX; }
  constexpr bool operator==(const Entity &) const noexcept = default;
};

inline constexpr Entity InvalidEntity{};

} // namespace mosaic::ecs