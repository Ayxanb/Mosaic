#pragma once

// Out-of-table (DontFragment) entity relation identity and built-in tags.
// Relations connect entities without entering archetype signatures, so
// multi-target relationships (ChildOf, Targeting, Owns, ...) never cause
// archetype fragmentation.

#include <string_view>

#include <mosaic/base/defines.hpp>

#include <mosaic/base/hash.hpp>

namespace mosaic::ecs {

using RelationKey = u64;
using RelationId = u32;

inline constexpr RelationId kInvalidRelationId = U32_MAX;

template <typename Rel> [[nodiscard]] constexpr RelationKey RelationKeyFor() noexcept {
  return base::TypeNameHash<Rel>();
}

/// Dense process-wide id for `key`; stores no pointers into modules. Thread-safe; a new key while
/// the registries are frozen is fatal.
MOSAIC_ECS_API RelationId RegisterRelationId(RelationKey key) noexcept;

template <typename Rel> MOSAIC_INLINE RelationId RelationIdFor() {
  static const RelationId id = RegisterRelationId(RelationKeyFor<Rel>());
  return id;
}

/// Built-in parent-child relation tag.
struct ChildOf {};

} // namespace mosaic::ecs
