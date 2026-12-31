#pragma once

#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <mosaic/app/schedule.hpp>
#include <mosaic/base/allocator.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/type_id.hpp>
#include <mosaic/core/frame_allocator.hpp>
#include <mosaic/core/module_id.hpp>

namespace mosaic {

/// Construction parameters for App::Create().
struct AppConfig {
  /// Job system workers. 0 starts no job system and runs every system on the calling thread. If
  /// another owner has already started the job system, its worker count stays in effect.
  u32 worker_threads = 0;
  /// UTF-8 directory path, returned by AppRoot(). The App itself never reads files through it;
  /// modules keep per-title files such as audio preferences there.
  std::string app_root = {};
  /// Frames per second behind FrameBudgetNs(): 0 (uncapped) or in [1, 10000]. The App does not pace
  /// frames; RuntimeHost does.
  f64 target_fps = 0.0;
  /// Non-owning and must outlive the App. Null makes the App own a TaggedHeapAllocator.
  Allocator *allocator = nullptr;
  /// Set by --mosaic-serial. Overrides worker_threads with 0.
  bool serial_mode = false;
  /// Set by --dump-graphs.
  bool dump_graphs = false;
  /// Frame index to capture with RenderDoc, set by --capture-frame; all ones means none.
  u64 capture_frame = ~0ull;
  /// Install the process-wide crash handler unless one is already installed. The App that installed
  /// it uninstalls it.
  bool install_crash_handler = true;
  /// Names the per-user data folder for crash dumps; empty means "Mosaic".
  std::string app_name = {};
  /// Session log file; empty disables the file sink. Existing files rotate to `<name>.1.log` ... at
  /// startup. A file that cannot be opened is a warning, not an error. Ignored, like
  /// log_to_console, when logging is already initialized.
  std::string log_file = {};
  bool log_to_console = true;
  /// Space-joined argv, filled by ParseAppCliArgs() and echoed in the session banner.
  std::string command_line = {};
};

/// Applies --mosaic-serial, --dump-graphs and --capture-frame (N or =N) to `cfg` and records argv
/// in cfg.command_line. Unknown arguments are ignored so consumers can parse their own.
///
/// Fails with InvalidArgument on a null argv with argc > 0, or a missing or non-u64 frame index;
/// `cfg` may then be partly updated.
[[nodiscard]] MOSAIC_APP_API VoidResult ParseAppCliArgs(int argc, const char *const *argv,
                                                        AppConfig &cfg);

/// Owns the schedule, the frame arena, the service table and the resources of one engine instance.
///
/// Not thread-safe: only RecordError() may be called concurrently with other members. Systems that
/// run in parallel may read services but must not register or remove them.
///
/// Moving transfers ownership and leaves the source shut down.
class MOSAIC_APP_API App {
public:
  App(const App &) = delete;
  App &operator=(const App &) = delete;
  App(App &&other) noexcept;
  App &operator=(App &&other) noexcept;
  ~App() noexcept;

  /// Brings up logging, the crash handler and the job system as `cfg` asks, and provides a
  /// cvar::CVarRegistry resource. Whatever this App started is stopped again when it shuts down;
  /// the job system is reference counted across Apps.
  ///
  /// Fails with InvalidArgument for a target_fps that is not finite or out of range.
  [[nodiscard]] static Result<App> Create(const AppConfig &cfg);

  /// Registers a non-owned service under T; the caller keeps it alive until Unprovide() or the App
  /// is destroyed. Fails with InvalidArgument on null or when T is already registered.
  template <typename T> [[nodiscard]] VoidResult Provide(T *service) {
    if (service == nullptr) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument, "Cannot provide null service"});
    }
    const TypeId key = TypeIdOf<T>();
    auto [it, inserted] = services_.emplace(key, static_cast<void *>(service));
    if (!inserted) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument, "Service already registered"});
    }
    return {};
  }

  /// Constructs and registers an App-owned resource, destroyed in reverse registration order by
  /// Shutdown() or ~App() after detached jobs have finished. Fails with InvalidArgument when T is
  /// already registered and DeviceFailure when the allocator returns null. The pointer stays valid
  /// until the resource is removed.
  template <typename T, typename... Args>
  [[nodiscard]] Result<T *> EmplaceResource(Args &&...args) {
    const TypeId key = TypeIdOf<T>();
    if (services_.find(key) != services_.end()) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument, "Service already registered"});
    }
    Allocator *alloc = allocator_;
    T *instance = nullptr;
    if (alloc != nullptr) {
      void *mem = alloc->Allocate(sizeof(T), alignof(T), AllocTag::App);
      if (mem == nullptr) {
        return std::unexpected(
            Error{ErrorCategory::DeviceFailure, "Allocator failed for App-owned resource"});
      }
      instance = ::new (mem) T(std::forward<Args>(args)...);
    } else {
      instance = new T(std::forward<Args>(args)...);
    }
    services_.emplace(key, static_cast<void *>(instance));
    owned_resources_.push_back(OwnedResource{
        key,
        static_cast<void *>(instance),
        alloc,
        [](void *ptr, Allocator *res_alloc) noexcept {
          if (res_alloc != nullptr) {
            static_cast<T *>(ptr)->~T();
            res_alloc->Deallocate(ptr, sizeof(T), AllocTag::App);
          } else {
            delete static_cast<T *>(ptr);
          }
        },
    });
    return instance;
  }

  /// Destroys and unregisters an App-owned resource. Returns false, leaving the registration, if T
  /// is not an owned resource.
  template <typename T> bool RemoveResource() noexcept {
    const TypeId key = TypeIdOf<T>();
    for (auto it = owned_resources_.begin(); it != owned_resources_.end(); ++it) {
      if (it->type_id == key) {
        OwnedResource entry = *it;
        owned_resources_.erase(it);
        services_.erase(key);
        if (entry.ptr != nullptr && entry.deleter != nullptr) {
          entry.deleter(entry.ptr, entry.alloc);
        }
        return true;
      }
    }
    return false;
  }

  /// Unregisters T; destroys it first if the App owns it.
  template <typename T> void Unprovide() noexcept {
    if (!RemoveResource<T>()) {
      services_.erase(TypeIdOf<T>());
    }
  }

  /// The service or resource registered under T, or null.
  template <typename T> [[nodiscard]] T *Query() noexcept {
    const auto it = services_.find(TypeIdOf<T>());
    if (it == services_.end()) {
      return nullptr;
    }
    return static_cast<T *>(it->second);
  }

  template <typename T> [[nodiscard]] const T *Query() const noexcept {
    const auto it = services_.find(TypeIdOf<T>());
    if (it == services_.end()) {
      return nullptr;
    }
    return static_cast<const T *>(it->second);
  }

  /// Type-erased Query() for stores that forward lookups to this App.
  [[nodiscard]] void *QueryById(TypeId type) const noexcept {
    const auto it = services_.find(type);
    return it == services_.end() ? nullptr : it->second;
  }

  /// Returns an id no other module activated on this App has had; ids start at 1 and are never
  /// reused. Running out is fatal.
  [[nodiscard]] ModuleId AllocateModuleId() noexcept {
    MOSAIC_CHECK(next_module_id_ != 0u, "App: module ids exhausted");
    return next_module_id_++;
  }

  /// The schedule StepFixed() and RunStages() run.
  [[nodiscard]] Schedule &MainSchedule() noexcept { return main_schedule_; }
  [[nodiscard]] const Schedule &MainSchedule() const noexcept { return main_schedule_; }

  /// Scratch memory reset once per frame; see BeginFrame().
  [[nodiscard]] FrameAllocator &FrameArena() noexcept { return *frame_allocator_; }
  [[nodiscard]] const FrameAllocator &FrameArena() const noexcept { return *frame_allocator_; }

  [[nodiscard]] const std::string &AppRoot() const noexcept { return app_root_; }
  /// Nanoseconds per frame for target_fps; 0 when uncapped.
  [[nodiscard]] u64 FrameBudgetNs() const noexcept { return frame_budget_ns_; }
  /// Fixed steps that completed without error.
  [[nodiscard]] u64 StepCount() const noexcept { return step_count_; }
  /// Under a host, the index given to the last BeginFrame(). Without one, each fixed step is its
  /// own frame and this counts the frames begun.
  [[nodiscard]] u64 FrameIndex() const noexcept { return frame_index_; }
  [[nodiscard]] u32 WorkerThreads() const noexcept { return worker_threads_; }
  [[nodiscard]] f64 TargetFps() const noexcept { return target_fps_; }
  /// dt of the last step or stage run, in seconds.
  [[nodiscard]] f64 LastDeltaSeconds() const noexcept { return last_dt_seconds_; }
  /// Publishes the host clock to systems. A non-finite or non-positive step is stored as unset;
  /// alpha is clamped to [0, 1], and a non-finite alpha becomes 1.
  void SetFixedTimestepState(f64 fixed_dt_seconds, f64 fixed_alpha) noexcept;
  /// The published fixed step in seconds, or LastDeltaSeconds() while unset.
  [[nodiscard]] f64 FixedDeltaSeconds() const noexcept;
  /// Interpolation factor between the previous and current fixed step, in [0, 1]; 1 until a host
  /// publishes another value.
  [[nodiscard]] f64 FixedAlpha() const noexcept;
  [[nodiscard]] Allocator *GetAllocator() const noexcept { return allocator_; }
  [[nodiscard]] bool SerialMode() const noexcept { return serial_mode_; }
  [[nodiscard]] bool ParallelEnabled() const noexcept {
    return !serial_mode_ && worker_threads_ > 0u;
  }
  [[nodiscard]] bool DumpGraphs() const noexcept { return dump_graphs_; }
  [[nodiscard]] u64 CaptureFrame() const noexcept { return capture_frame_; }

  /// Starts a host-driven frame: resets the frame arena and the per-worker arenas once, so fixed
  /// substeps within the frame do not reset scratch memory again. Allocations from earlier frames
  /// follow FrameAllocator's lifetime rules.
  void BeginFrame(u64 frame_index);
  /// Ends the host-driven frame; later steps reset the arenas themselves again.
  void EndFrame() noexcept;

  /// Runs every stage once, as one frame holding one fixed step, compiling the schedule first if it
  /// changed. Then drains main-thread jobs, also when a system failed.
  ///
  /// Fails with InvalidArgument unless dt_seconds is finite and positive, or after Shutdown();
  /// otherwise returns the compile error or the first system error.
  [[nodiscard]] VoidResult StepFixed(f64 dt_seconds);
  /// Runs the stages of one cadence; RuntimeHost drives frames through this. Only
  /// StageCadence::Fixed advances StepCount() and, outside a host frame, resets the arenas.
  ///
  /// `dt_seconds` is the fixed step for Fixed and the frame time (possibly 0) for the others.
  /// Errors are as for StepFixed().
  [[nodiscard]] VoidResult RunStages(StageCadence cadence, f64 dt_seconds);

  /// Keeps the first recorded error for Shutdown() to return. Thread-safe.
  void RecordError(Error err);

  /// Waits for detached jobs, destroys owned resources and stops what Create() started. Returns the
  /// recorded error, if any. Later calls only repeat that result.
  [[nodiscard]] VoidResult Shutdown() noexcept;

private:
  struct OwnedResource {
    TypeId type_id = 0;
    void *ptr = nullptr;
    Allocator *alloc = nullptr;
    void (*deleter)(void *, Allocator *) noexcept = nullptr;
  };

  App(u32 worker_threads, std::string app_root, f64 target_fps, u64 frame_budget_ns,
      bool serial_mode, bool dump_graphs, u64 capture_frame,
      std::unique_ptr<TaggedHeapAllocator> owned_allocator, Allocator *allocator,
      bool jobsystem_acquired, bool crash_handler_installed, bool logging_initialized,
      std::unique_ptr<FrameAllocator> frame_allocator) noexcept;

  void DestroyOwnedResources() noexcept;
  void ReleaseJobSystemIfAcquired() noexcept;
  void ReleaseCrashHandlerIfInstalled() noexcept;
  void ReleaseLoggingIfInitialized() noexcept;
  void ResetFrameArenasIfStandalone();
  [[nodiscard]] VoidResult PrepareStep(f64 dt_seconds, bool allow_zero_dt);

  u32 worker_threads_ = 0;
  std::string app_root_;
  f64 target_fps_ = 0.0;
  u64 frame_budget_ns_ = 0;
  u64 step_count_ = 0;
  u64 frame_index_ = 0;
  f64 last_dt_seconds_ = 0.0;
  f64 fixed_dt_seconds_ = 0.0;
  f64 fixed_alpha_ = 1.0;
  bool serial_mode_ = false;
  bool dump_graphs_ = false;
  u64 capture_frame_ = ~0ull;
  bool host_frame_active_ = false;

  // Declared before frame_allocator_ and owned_resources_ so reverse
  // member destruction tears down all allocations before owned_allocator_.
  std::unique_ptr<TaggedHeapAllocator> owned_allocator_;
  Allocator *allocator_ = nullptr;

  bool jobsystem_acquired_ = false;
  bool crash_handler_installed_ = false;
  bool logging_initialized_ = false;
  std::unique_ptr<FrameAllocator> frame_allocator_;
  Schedule main_schedule_;
  std::unordered_map<TypeId, void *> services_;
  std::vector<OwnedResource> owned_resources_;
  ModuleId next_module_id_ = 1u; // kEngineModuleId is 0
  std::mutex error_mutex_;
  std::optional<Error> recorded_error_;
  bool shutdown_ = false;
};

} // namespace mosaic
