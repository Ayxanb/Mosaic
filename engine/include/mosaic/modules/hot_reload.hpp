#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/core/module_id.hpp>
#include <mosaic/modules/abi_hash.hpp>

// Put on the `extern "C"` mosaic_hot_reload_query definition of a module.
#if defined(_WIN32)
#define MOSAIC_HOT_RELOAD_EXPORT __declspec(dllexport)
#else
#define MOSAIC_HOT_RELOAD_EXPORT __attribute__((visibility("default")))
#endif

namespace mosaic {

class App;

/// Entry points of a hot-reloadable library, returned by its `extern "C"` mosaic_hot_reload_query
/// function. get_revision is required, the other callbacks may be null.
///
/// on_unload releases what on_load set up outside the ECS binding and returns the state handed to
/// the next on_load; an error means nothing was released.
///
/// There are no default member initializers because a type returned by an `extern "C"` function has
/// to stay trivial.
struct HotReloadEntry {
  // No default member initializers: the type is returned by an `extern "C"`
  // function, so it has to stay trivial.
  u64 abi_hash;
  u32 (*get_revision)() noexcept;
  VoidResult (*on_load)(App &, std::string_view restored_state);
  Result<std::string> (*on_unload)(App &);
};

using HotReloadQueryFn = HotReloadEntry (*)() noexcept;

/// Host-side steps around a swap, called only when the loader was given an App. `image` is the
/// library being removed, valid for platform::AddressInLibrary. Any member may be empty.
struct ReloadHooks {
  /// on_load and on_unload run inside a ModuleScope with this id.
  ModuleId module_id = kEngineModuleId;
  /// Paired with `end` around everything in a load, reload or unload that changes the host.
  std::function<void(App &)> begin;
  /// May refuse a reload. Must change nothing.
  std::function<VoidResult(App &, void *image)> check_unload;
  /// Removes everything that points into `image`. Runs after its on_unload, and also to clean up
  /// after a new library whose load failed.
  std::function<void(App &, void *image)> before_unload;
  /// Runs after a successful on_load; an error rejects that library.
  std::function<VoidResult(App &)> after_reload;
  std::function<void(App &)> end;
};

/// Development-time loader that loads a copy of a library (foo.dll -> foo.hot.<tag>.dll, with
/// foo.pdb when present) so the build can overwrite the original. A new library is loaded and its
/// ABI hash checked while the old one is still running; the old one is unmapped only after the new
/// one has loaded, so a failed reload leaves it loaded and working. Not thread-safe.
class ShadowCopyModuleLoader {
public:
  ShadowCopyModuleLoader() = default;
  /// Deletes stale shadow copies in `shadow_dir`. Copies are always made next to the source
  /// library, not in this directory.
  explicit MOSAIC_MODULES_API ShadowCopyModuleLoader(std::string_view shadow_dir);
  /// Unload(nullptr): a module loaded with an App and not unloaded stays mapped, because the host
  /// may still point into it.
  MOSAIC_MODULES_API ~ShadowCopyModuleLoader() noexcept;

  ShadowCopyModuleLoader(const ShadowCopyModuleLoader &) = delete;
  ShadowCopyModuleLoader &operator=(const ShadowCopyModuleLoader &) = delete;

  void SetHooks(ReloadHooks hooks) noexcept { hooks_ = std::move(hooks); }

  /// Deletes shadow copies left in `directory`, skipping files that cannot be removed, and returns
  /// how many were deleted.
  static MOSAIC_MODULES_API u32 SweepOrphanedShadows(std::string_view directory) noexcept;

  /// Waits for detached jobs, then loads or swaps. `app` must be the same on every call while a
  /// module is loaded, and is required when hooks are set; without an App no module callback except
  /// get_revision runs.
  ///
  /// Fails with IoFailure when the library cannot be copied or loaded, InvalidArgument for a
  /// changed App, a missing entry point or an ABI mismatch, and otherwise with the error of
  /// check_unload, on_unload, on_load or after_reload. A failed load restarts the previous build
  /// with the saved state; if that fails too, nothing is left loaded.
  [[nodiscard]] MOSAIC_MODULES_API VoidResult LoadOrReload(std::string_view source_library_path,
                                                           App *app = nullptr);
  /// Stops and unmaps the module. Passing null, or another App, for a module that was loaded with
  /// an App runs no module code and leaves the library mapped. It also stays mapped when on_unload
  /// fails, because the host may still point into it.
  MOSAIC_MODULES_API void Unload(App *app = nullptr) noexcept;

  /// get_revision() of the loaded module; 0 when none.
  [[nodiscard]] u32 CurrentRevision() const noexcept { return current_revision_; }
  /// Successful LoadOrReload() calls, the first load included.
  [[nodiscard]] u32 ReloadCount() const noexcept { return reload_count_; }
  [[nodiscard]] bool IsLoaded() const noexcept { return handle_ != nullptr; }

private:
  struct Image {
    void *handle = nullptr;
    std::string shadow_path;
    HotReloadEntry entry{};
  };

  [[nodiscard]] Result<Image> OpenImage(std::string_view source_library_path);
  [[nodiscard]] VoidResult Start(Image &image, App *app, std::string_view state);
  [[nodiscard]] Result<std::string> Stop(App &app);
  static void Close(Image &image) noexcept;
  void Adopt(Image image) noexcept;

  // Identity of the App the module was loaded with; never dereferenced.
  std::uintptr_t host_tag_ = 0;
  void *handle_ = nullptr;
  std::string shadow_path_;
  std::string swept_directory_;
  HotReloadEntry current_entry_{};
  ReloadHooks hooks_{};
  u32 current_revision_ = 0;
  u32 reload_count_ = 0;
};

} /* namespace mosaic */
