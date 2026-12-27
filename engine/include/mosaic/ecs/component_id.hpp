#pragma once

// Unified component identity: one process-global pipeline
// ComponentKey (u64) -> RegisterComponentId -> ComponentId (u32) ->
// ComponentStorage.
//
// ComponentKey is the stable FNV-1a hash of the component's canonical compiler
// signature; it is used for runtime addressing only and is NEVER persisted.
// Persistent identity is the stable_name string carried by
// serialize::ComponentTypeDesc (REFLECTED chunk, hot-reload blobs, prefab
// override records).
//
// The registry stores key->id ONLY - no type-erased function pointers - so game
// DLLs can be unloaded/reloaded without leaving dangling code in a
// process-global table.

#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/hash.hpp>

namespace mosaic::ecs {

using ComponentKey = u64;
using ComponentId = u32;

/// FNV-1a hash of `name`.
[[nodiscard]] constexpr ComponentKey MakeComponentKey(std::string_view name) noexcept {
  return base::Fnv1a64(name);
}

/// Key of T from its compiler type signature. A runtime address only; never persist it.
template <typename T> [[nodiscard]] constexpr ComponentKey ComponentKeyFor() noexcept {
  return base::TypeNameHash<T>();
}

/// Returns the dense process-wide id for `key`, assigning one on first sight. Lives once in the
/// engine library so every module shares one id space. Thread-safe; a new key while the registries
/// are frozen is fatal.
MOSAIC_ECS_API u32 RegisterComponentId(ComponentKey key) noexcept;

inline constexpr u32 kInvalidComponentId = U32_MAX;

/// Makes the stable key MakeComponentKey(stable_name) resolve to the runtime id of the same
/// component type; serialize::RegisterComponentType does this. The stable key is the persistent
/// identity.
MOSAIC_ECS_API void BindComponentKey(ComponentKey stable_key, u32 id) noexcept;

/// Runtime id bound to a stable key, or kInvalidComponentId if never bound.
MOSAIC_ECS_API u32 ComponentIdForKey(ComponentKey stable_key) noexcept;

/// The runtime id of T, cached after the first call and equal across all modules.
template <typename T> MOSAIC_INLINE u32 ComponentIdFor() {
  static const u32 id = RegisterComponentId(ComponentKeyFor<T>());
  return id;
}

} // namespace mosaic::ecs
