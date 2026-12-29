#pragma once

// Resource identity for scheduler-visible capability dependencies:
// ResourceKey (the type's TypeId) ->
// RegisterResourceId -> ResourceId (u32 dense, process-global).
//
// Mirrors component_id.hpp. The two registries are deliberately SEPARATE:
// a component id and a resource id are never compared across spaces.

#include <string_view>
#include <type_traits>

#include <mosaic/base/defines.hpp>

#include <mosaic/base/type_id.hpp>

namespace mosaic::ecs {

using ResourceKey = u64;
using ResourceId = u32;

/// Key of T; const is ignored. Never persist it.
template <typename T> [[nodiscard]] ResourceKey ResourceKeyFor() noexcept {
  return TypeIdOf<std::remove_const_t<T>>();
}

/// Returns the dense process-wide id for `key`, assigning one on first sight. Lives once in the
/// engine library so every module shares one id space. Thread-safe; a new key while the registries
/// are frozen is fatal.
MOSAIC_ECS_API u32 RegisterResourceId(ResourceKey key) noexcept;

/// The runtime id of T, cached after the first call.
template <typename T> MOSAIC_INLINE u32 ResourceIdFor() {
  static const u32 id = RegisterResourceId(ResourceKeyFor<T>());
  return id;
}

} // namespace mosaic::ecs
