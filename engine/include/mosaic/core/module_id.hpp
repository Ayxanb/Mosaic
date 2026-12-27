#pragma once

// Thread-local registration context: which module the current thread is executing code for.
// ModuleManager and ShadowCopyModuleLoader set it around module callbacks, the system scheduler
// around each system, and parallel queries carry it into their jobs, so free-function
// registrations (ECS resources, anim-graph delegates, deferred commands) can be attributed to
// their owning module for per-module teardown.

#include <mosaic/base/defines.hpp>

namespace mosaic {

/// Per-App id of an activated module; tags what the module registers so deactivation can remove it
/// as a unit.
using ModuleId = u16;

/// The engine's own always-resident module. Hot reload never tears down what it registered. Other
/// modules get ids from App::AllocateModuleId().
inline constexpr ModuleId kEngineModuleId = 0;

/// True for modules that are never unloaded; only the engine module is.
MOSAIC_INLINE bool IsPermanentModule(ModuleId module_id) noexcept {
  return module_id == kEngineModuleId;
}

/// Sets the current module id of this thread and returns the previous one.
MOSAIC_CORE_API ModuleId SetCurrentModuleId(ModuleId id) noexcept;
/// The module this thread is registering for; kEngineModuleId outside any ModuleScope.
MOSAIC_CORE_API ModuleId CurrentModuleId() noexcept;

/// Sets the thread's current module id and restores the previous one on destruction.
struct ModuleScope {
  explicit ModuleScope(ModuleId id) noexcept : prev_(SetCurrentModuleId(id)) {}
  ~ModuleScope() { SetCurrentModuleId(prev_); }

  ModuleScope(const ModuleScope &) = delete;
  ModuleScope &operator=(const ModuleScope &) = delete;

private:
  ModuleId prev_;
};

} // namespace mosaic
