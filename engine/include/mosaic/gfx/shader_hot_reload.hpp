#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/hash.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/file_watcher.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {

/// The stage as it appears in compiled shader names: "vertex", "fragment", "compute", "hull" or
/// "domain".
[[nodiscard]] MOSAIC_GFX_API const char *ShaderStageName(rhi::ShaderStage stage) noexcept;

/// Payload delivered to subscribers when a watched SPIR-V shader reloads on the GPU device.
struct ShaderReloadEvent {
  std::string name; ///< As subscribed.
  std::string full_path{};
  rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
  rhi::ShaderHandle new_shader{};
};

/// Return true to take ownership of new_shader (after rebuilding a pipeline, say); on false the
/// reloader destroys it. Each subscriber gets its own module.
using ShaderReloadCallback = std::function<bool(const ShaderReloadEvent &)>;

namespace detail {
struct ShaderSubscribers;
} // namespace detail

/// Keeps one callback subscribed; destroying or resetting it unsubscribes. May outlive the
/// reloader.
class MOSAIC_GFX_API ShaderSubscription {
public:
  ShaderSubscription() = default;
  ShaderSubscription(ShaderSubscription &&) noexcept = default;
  ShaderSubscription &operator=(ShaderSubscription &&other) noexcept;
  ~ShaderSubscription() { Reset(); }
  void Reset() noexcept;

private:
  friend class ShaderHotReloader;
  std::weak_ptr<detail::ShaderSubscribers> list_;
  u64 id_ = 0u;
};

/// One shader cooked from a .slang file into `<name>.<stage>.spv`.
struct ShaderSourceRule {
  std::string source; ///< File name inside ShaderRecompileConfig::source_dir.
  std::string name;
  rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
  std::string entry;
};

/// How to turn edited .slang files back into SPIR-V with mosaic-cook.
struct ShaderRecompileConfig {
  std::string source_dir;
  std::string output_dir; ///< Normally the directory given to WatchDirectory.
  std::string cook;       ///< mosaic-cook executable.
  std::string slangc;     ///< Empty lets mosaic-cook find it.
  std::vector<std::string> include_dirs;
  /// Empty takes them from the .spv.json sidecars that mosaic-cook left in output_dir, and then
  /// only the shaders somebody subscribed to are recooked.
  std::vector<ShaderSourceRule> rules;
};

/// Development-time shader hot reload: watches a SPIR-V directory, debounces bursts of writes,
/// creates new shader modules and hands them to subscribers, and optionally recompiles changed
/// .slang sources. A failed compile or load keeps the previous shader and is logged. Without
/// MOSAIC_ENABLE_FILE_WATCHER the watch and recompile calls fail with UnsupportedFormat and nothing
/// ever reloads. Replaced pipelines may still be in use by frames in flight; destroying them
/// through the RHI is safe, since it defers the release until the GPU is done. Call everything from
/// one thread; only the file watchers' own notifications are synchronized.
class MOSAIC_GFX_API ShaderHotReloader {
public:
  ShaderHotReloader();
  ~ShaderHotReloader();

  ShaderHotReloader(const ShaderHotReloader &) = delete;
  ShaderHotReloader &operator=(const ShaderHotReloader &) = delete;
  ShaderHotReloader(ShaderHotReloader &&) = delete;
  ShaderHotReloader &operator=(ShaderHotReloader &&) = delete;

  /// Start watching shader_dir for modified shader binaries. Replaces any active watch on success.
  [[nodiscard]] VoidResult WatchDirectory(PathArg shader_dir);

  /// Watch config.source_dir and recook the rules of a changed .slang file; a change to a file no
  /// rule names (an include) recooks every rule. Cooking blocks the PollAndReload that does it.
  [[nodiscard]] VoidResult WatchSources(ShaderRecompileConfig config);

  /// Recooks as a change of source_file would, without waiting for a file event. Every matching
  /// rule is tried; the first failure is returned.
  [[nodiscard]] VoidResult Recompile(std::string_view source_file);

  /// Calls on_reload whenever the shader reloads; keep the returned subscription. name is the file
  /// relative to the watched directory without the extension of the device's shaders, such as
  /// "ui_quad.vertex"; an absolute path works with ReloadFileNow. Any number of subscribers may
  /// share a shader.
  [[nodiscard]] ShaderSubscription Subscribe(std::string name, rhi::ShaderStage stage,
                                             ShaderReloadCallback on_reload);

  /// Drain pending filesystem events, advance debounce timers by dt_seconds, and reload all ready
  /// shaders; callbacks run here. Returns the number of files at least one subscriber accepted.
  u32 PollAndReload(rhi::RhiDevice &device, f32 dt_seconds);

  /// Read, validate and dispatch one subscribed shader now. True if a subscriber accepted it;
  /// InvalidArgument when nobody subscribed to it.
  [[nodiscard]] Result<bool> ReloadFileNow(rhi::RhiDevice &device, const std::string &name);

  /// Debounce delay in seconds (clamped to >= 0). Default is 0.15s.
  void SetDebounceSeconds(f32 seconds) noexcept;

  /// Reloads accepted since construction or the last Clear().
  [[nodiscard]] u32 TotalReloads() const noexcept;

  /// Stop watching and drop all subscribers, pending events and counters.
  void Clear() noexcept;

private:
  void StopWatchers() noexcept;

  std::string shader_dir_utf8_;
  ShaderRecompileConfig recompile_{};
  bool rules_from_sidecars_ = false;
  std::unique_ptr<platform::FileWatcher> watcher_;
  std::unique_ptr<platform::FileWatcher> source_watcher_;
  std::mutex pending_mutex_;
  std::vector<std::string> raw_changed_names_;
  std::vector<std::string> raw_source_names_;
  std::unordered_map<std::string, f32, base::TransparentStringHash, base::TransparentStringEqual>
      debounced_pending_;
  std::vector<std::string> pending_sources_;
  f32 source_delay_ = 0.0f;
  std::shared_ptr<detail::ShaderSubscribers> subscribers_;
  f32 debounce_seconds_ = 0.15f;
  u32 total_reloads_ = 0u;
};

} // namespace mosaic::gfx
