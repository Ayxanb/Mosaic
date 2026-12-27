#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <memory>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/modules/abi_hash.hpp>
#include <mosaic/modules/semver.hpp>

namespace mosaic {

class App;

/// A dependency of one module on another, by id.
struct ModuleDep {
  std::string id{};
  /// Accepted versions of the dependency; checked whenever the dependency is part of the plan.
  SemVerRange version{};
  /// An optional dependency is not pulled in by itself; it only orders activation when something
  /// else includes it.
  bool optional = false;
};

/// Static description of an activatable module.
struct ModuleDesc {
  std::string id{};
  SemVer version{};
  /// Host API versions the module accepts.
  SemVerRange host_api{};
  /// Toolchain ABI of the code that filled in the description; must equal the host's.
  u64 abi_hash = kToolchainAbiHash;
  std::vector<ModuleDep> deps{};
  /// Ids that must not be active together with this module; listing one side is enough.
  std::vector<std::string> conflicts{};
  /// Orders modules that are ready at the same time, lowest first, then by id.
  i32 load_order = 0;
  /// Optional. A failing call must undo its own partial work; deactivate is not called for it.
  VoidResult (*activate)(App &) = nullptr;
  /// Optional.
  VoidResult (*deactivate)(App &) = nullptr;
};

/// Modules in activation order.
struct ActivationPlan {
  std::vector<const ModuleDesc *> order;

  /// The activation order reversed.
  [[nodiscard]] MOSAIC_MODULES_API std::vector<const ModuleDesc *> ShutdownOrder() const;
};

/// Validates the module graph and orders `roots` with their required dependencies,
/// deterministically and without side effects. The plan points into `catalog`, which must outlive
/// it.
///
/// Fails with InvalidArgument on an empty or duplicate id, a missing root or dependency, a
/// toolchain or version mismatch, a conflict or a dependency cycle.
[[nodiscard]] MOSAIC_MODULES_API Result<ActivationPlan>
ResolveModuleGraph(std::span<const ModuleDesc> catalog, std::span<const std::string_view> roots,
                   SemVer host_api);

/// Atomic activation and reverse-order teardown of the modules of one App. Not thread-safe.
///
/// Keeps its own copies of the descriptions, so the catalog and plan may be discarded after
/// activation. The destructor and move assignment do not deactivate anything; call DeactivateAll().
class ModuleManager {
public:
  ModuleManager() = default;
  ModuleManager(const ModuleManager &) = delete;
  ModuleManager &operator=(const ModuleManager &) = delete;
  ModuleManager(ModuleManager &&) noexcept = default;
  ModuleManager &operator=(ModuleManager &&) noexcept = default;
  ~ModuleManager() = default;

  /// Activates the modules in `plan` order, each inside a ModuleScope with a new id from `app`. If
  /// one fails, the earlier ones are deactivated in reverse order and its error is returned, with
  /// any rollback errors appended to the message.
  ///
  /// Fails with InvalidArgument while modules are still active or if the plan holds a null entry.
  [[nodiscard]] MOSAIC_MODULES_API VoidResult Activate(App &app, const ActivationPlan &plan);

  /// Resolves every module in `modules` as a root against `host_api`, then Activate().
  [[nodiscard]] MOSAIC_MODULES_API VoidResult ActivateModules(App &app,
                                                              std::span<const ModuleDesc> modules,
                                                              SemVer host_api = kHostApiVersion);

  /// Deactivates in reverse activation order. Every module is attempted and forgotten; the first
  /// error is returned and later ones are logged.
  [[nodiscard]] MOSAIC_MODULES_API VoidResult DeactivateAll(App &app);

  /// The active modules in activation order; invalidated by Activate() and DeactivateAll().
  [[nodiscard]] MOSAIC_MODULES_API std::span<const ModuleDesc *const>
  ActiveModules() const noexcept;

private:
  // Own copies of activated ModuleDesc records so DeactivateAll never
  // dereferences dangling pointers if the caller's catalog went out of scope.
  std::vector<std::unique_ptr<ModuleDesc>> owned_;
  std::vector<const ModuleDesc *> active_;
  // Parallel to active_: the id each module's hooks run under.
  std::vector<ModuleId> ids_;
};

} /* namespace mosaic */
