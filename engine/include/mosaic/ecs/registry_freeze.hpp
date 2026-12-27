#pragma once

// Explicit registration lifecycle for the runtime registries. The application registers
// components, resources and systems during startup and builds the scheduler, then may call
// FreezeRegistries() so that a late registration fails loudly instead of silently changing a
// running pipeline.
//
// Module load, unload and reload reopen registration through RegistryQuiescenceScope: stop new
// work, drain workers, unload, reload, register, rebuild, resume.

#include <mosaic/base/defines.hpp>

namespace mosaic::ecs {

/// Ends the registration phase, for the whole process. Afterwards new component, resource, relation
/// and event ids, resource registrations and SystemScheduler::Clear() are fatal, and
/// SystemScheduler::Register() fails.
MOSAIC_ECS_API void FreezeRegistries() noexcept;
/// Reopens registration. Main thread only, like FreezeRegistries(); prefer RegistryQuiescenceScope.
MOSAIC_ECS_API void UnfreezeRegistries() noexcept;
/// Readable from any thread.
MOSAIC_ECS_API bool RegistriesFrozen() noexcept;

/// Unfreezes the registries for a module load, reload or unload and re-freezes them on exit; does
/// nothing if they were not frozen. The caller must have stopped and drained all workers first.
struct RegistryQuiescenceScope {
  RegistryQuiescenceScope() noexcept : was_frozen_(RegistriesFrozen()) {
    if (was_frozen_)
      UnfreezeRegistries();
  }
  ~RegistryQuiescenceScope() {
    if (was_frozen_)
      FreezeRegistries();
  }

  RegistryQuiescenceScope(const RegistryQuiescenceScope &) = delete;
  RegistryQuiescenceScope &operator=(const RegistryQuiescenceScope &) = delete;

private:
  bool was_frozen_;
};

} // namespace mosaic::ecs
