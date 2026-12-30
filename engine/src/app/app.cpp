#include "mosaic/app/app.hpp"

#include <charconv>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <mosaic/base/version.hpp>
#include <mosaic/core/crash_reporter.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/base/logging.hpp>

#include "app_log.hpp"

namespace mosaic {

namespace {

constexpr f64 kMinTargetFps = 1.0;
constexpr f64 kMaxTargetFps = 10000.0;
constexpr f64 kNanosecondsPerSecond = 1'000'000'000.0;

constexpr std::string_view kFlagSerial = "--mosaic-serial";
constexpr std::string_view kFlagDumpGraphs = "--dump-graphs";
constexpr std::string_view kFlagCaptureFrame = "--capture-frame";
constexpr std::string_view kFlagCapturePrefix = "--capture-frame=";

constexpr std::string_view CompilerName() noexcept {
#if defined(__clang__)
  return "Clang " __clang_version__;
#elif defined(__GNUC__)
  return "GCC " __VERSION__;
#elif defined(_MSC_VER)
  return "MSVC";
#else
  return "unknown compiler";
#endif
}

constexpr std::string_view OsName() noexcept {
#if defined(_WIN32)
  return "Windows";
#elif defined(__linux__)
  return "Linux";
#elif defined(__APPLE__)
  return "macOS";
#else
  return "unknown OS";
#endif
}

/* Session banner: everything a bug report needs to identify the build and host. */
void LogSessionBanner(const AppConfig &cfg, u32 workers) {
  const EngineVersion version = GetEngineVersion();
  MOSAIC_LOG_INFO(logcat::LogApp, "Mosaic {} ({}, git {}) built with {}", version.string,
                  MOSAIC_BUILD_CONFIG, version.git_sha, CompilerName());
  std::error_code ec;
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  MOSAIC_LOG_INFO(logcat::LogApp, "Host: {}, {} hardware threads, {} job workers; cwd '{}'",
                  OsName(), std::thread::hardware_concurrency(), workers,
                  ec ? std::string("?") : cwd.generic_string());
  if (!cfg.command_line.empty()) {
    MOSAIC_LOG_INFO(logcat::LogApp, "Command line: {}", cfg.command_line);
  }
  const std::string log_path = logging::LogFilePath();
  if (!log_path.empty()) {
    MOSAIC_LOG_INFO(logcat::LogApp, "Log file: '{}'", log_path);
  }
}

Result<u64> ParseUnsignedFrameIndex(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "--capture-frame requires an unsigned integer value"});
  }
  for (char ch : text) {
    if (ch < '0' || ch > '9') {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "--capture-frame expects a non-negative integer value"});
    }
  }
  u64 value = 0u;
  auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "--capture-frame value is out of range for u64"});
  }
  return value;
}

std::mutex s_jobsystem_mutex;
u32 s_jobsystem_refs = 0u;
bool s_jobsystem_owned = false;

u32 AcquireJobSystem(u32 worker_count) {
  std::lock_guard<std::mutex> lock(s_jobsystem_mutex);
  if (s_jobsystem_refs == 0u) {
    if (mosaic::jobsystem::GetWorkerCount() == 0u) {
      mosaic::jobsystem::Initialize(worker_count);
      s_jobsystem_owned = true;
    } else {
      s_jobsystem_owned = false;
    }
  }
  ++s_jobsystem_refs;
  return mosaic::jobsystem::GetWorkerCount();
}

void ReleaseJobSystem() noexcept {
  std::lock_guard<std::mutex> lock(s_jobsystem_mutex);
  if (s_jobsystem_refs == 0u) {
    return;
  }
  --s_jobsystem_refs;
  if (s_jobsystem_refs == 0u && s_jobsystem_owned) {
    mosaic::jobsystem::Shutdown();
    s_jobsystem_owned = false;
  }
}

} /* namespace */

VoidResult ParseAppCliArgs(int argc, const char *const *argv, AppConfig &cfg) {
  if (argc <= 0) {
    return {};
  }
  if (argv == nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "argv cannot be null when argc > 0"});
  }

  cfg.command_line.clear();
  for (int i = 0; i < argc; ++i) {
    if (argv[i] != nullptr) {
      if (!cfg.command_line.empty()) {
        cfg.command_line.push_back(' ');
      }
      cfg.command_line.append(argv[i]);
    }
  }

  for (int i = 0; i < argc; ++i) {
    if (argv[i] == nullptr) {
      continue;
    }
    const std::string_view arg(argv[i]);
    if (arg == kFlagSerial) {
      cfg.serial_mode = true;
      cfg.worker_threads = 0u;
      continue;
    }
    if (arg == kFlagDumpGraphs) {
      cfg.dump_graphs = true;
      continue;
    }
    if (arg == kFlagCaptureFrame) {
      if (i + 1 >= argc || argv[i + 1] == nullptr) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "--capture-frame requires a frame index argument"});
      }
      ++i;
      const Result<u64> parsed = ParseUnsignedFrameIndex(std::string_view(argv[i]));
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      cfg.capture_frame = *parsed;
      continue;
    }
    if (arg.starts_with(kFlagCapturePrefix)) {
      const std::string_view value_text = arg.substr(kFlagCapturePrefix.size());
      const Result<u64> parsed = ParseUnsignedFrameIndex(value_text);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      cfg.capture_frame = *parsed;
      continue;
    }
    /* Ignore unknown flags gracefully so consumers can parse their own CLI
     * options. */
  }

  return {};
}

App::App(u32 worker_threads, std::string app_root, f64 target_fps, u64 frame_budget_ns,
         bool serial_mode, bool dump_graphs, u64 capture_frame,
         std::unique_ptr<TaggedHeapAllocator> owned_allocator, Allocator *allocator,
         bool jobsystem_acquired, bool crash_handler_installed, bool logging_initialized,
         std::unique_ptr<FrameAllocator> frame_allocator) noexcept
    : worker_threads_(worker_threads), app_root_(std::move(app_root)), target_fps_(target_fps),
      frame_budget_ns_(frame_budget_ns), serial_mode_(serial_mode), dump_graphs_(dump_graphs),
      capture_frame_(capture_frame), owned_allocator_(std::move(owned_allocator)),
      allocator_(allocator), jobsystem_acquired_(jobsystem_acquired),
      crash_handler_installed_(crash_handler_installed), logging_initialized_(logging_initialized),
      frame_allocator_(std::move(frame_allocator)) {}

App::App(App &&other) noexcept
    : worker_threads_(other.worker_threads_), app_root_(std::move(other.app_root_)),
      target_fps_(other.target_fps_), frame_budget_ns_(other.frame_budget_ns_),
      step_count_(other.step_count_), frame_index_(other.frame_index_),
      last_dt_seconds_(other.last_dt_seconds_), fixed_dt_seconds_(other.fixed_dt_seconds_),
      fixed_alpha_(other.fixed_alpha_), serial_mode_(other.serial_mode_),
      dump_graphs_(other.dump_graphs_), capture_frame_(other.capture_frame_),
      host_frame_active_(other.host_frame_active_),
      owned_allocator_(std::move(other.owned_allocator_)), allocator_(other.allocator_),
      jobsystem_acquired_(other.jobsystem_acquired_),
      crash_handler_installed_(other.crash_handler_installed_),
      logging_initialized_(other.logging_initialized_),
      frame_allocator_(std::move(other.frame_allocator_)),
      main_schedule_(std::move(other.main_schedule_)), services_(std::move(other.services_)),
      owned_resources_(std::move(other.owned_resources_)), next_module_id_(other.next_module_id_),
      shutdown_(other.shutdown_) {
  {
    std::lock_guard lock(other.error_mutex_);
    recorded_error_ = std::move(other.recorded_error_);
    other.recorded_error_.reset();
  }
  other.allocator_ = nullptr;
  other.jobsystem_acquired_ = false;
  other.crash_handler_installed_ = false;
  other.logging_initialized_ = false;
  other.host_frame_active_ = false;
  other.shutdown_ = true;
}

App &App::operator=(App &&other) noexcept {
  if (this != &other) {
    (void)Shutdown();
    /* Destroy frame arena and schedule before replacing owned_allocator_ so any
     * allocations backed by this App's allocator finish while it is alive. */
    services_.clear();
    main_schedule_ = Schedule{};
    frame_allocator_.reset();

    worker_threads_ = other.worker_threads_;
    app_root_ = std::move(other.app_root_);
    target_fps_ = other.target_fps_;
    frame_budget_ns_ = other.frame_budget_ns_;
    step_count_ = other.step_count_;
    frame_index_ = other.frame_index_;
    last_dt_seconds_ = other.last_dt_seconds_;
    fixed_dt_seconds_ = other.fixed_dt_seconds_;
    fixed_alpha_ = other.fixed_alpha_;
    serial_mode_ = other.serial_mode_;
    dump_graphs_ = other.dump_graphs_;
    capture_frame_ = other.capture_frame_;
    host_frame_active_ = other.host_frame_active_;
    owned_allocator_ = std::move(other.owned_allocator_);
    allocator_ = other.allocator_;
    jobsystem_acquired_ = other.jobsystem_acquired_;
    crash_handler_installed_ = other.crash_handler_installed_;
    logging_initialized_ = other.logging_initialized_;
    frame_allocator_ = std::move(other.frame_allocator_);
    main_schedule_ = std::move(other.main_schedule_);
    services_ = std::move(other.services_);
    owned_resources_ = std::move(other.owned_resources_);
    next_module_id_ = other.next_module_id_;
    {
      std::scoped_lock lock(error_mutex_, other.error_mutex_);
      recorded_error_ = std::move(other.recorded_error_);
      other.recorded_error_.reset();
    }
    shutdown_ = other.shutdown_;
    other.allocator_ = nullptr;
    other.jobsystem_acquired_ = false;
    other.crash_handler_installed_ = false;
    other.logging_initialized_ = false;
    other.host_frame_active_ = false;
    other.shutdown_ = true;
  }
  return *this;
}

App::~App() noexcept { (void)Shutdown(); }

void App::ReleaseJobSystemIfAcquired() noexcept {
  if (!jobsystem_acquired_) {
    return;
  }
  jobsystem_acquired_ = false;
  mosaic::jobsystem::DetachedCounter().Wait();
  ReleaseJobSystem();
}

void App::ReleaseCrashHandlerIfInstalled() noexcept {
  if (!crash_handler_installed_) {
    return;
  }
  crash_handler_installed_ = false;
  crash::Uninstall();
}

void App::ReleaseLoggingIfInitialized() noexcept {
  if (!logging_initialized_) {
    return;
  }
  logging_initialized_ = false;
  logging::Shutdown();
}

void App::DestroyOwnedResources() noexcept {
  while (!owned_resources_.empty()) {
    OwnedResource entry = owned_resources_.back();
    owned_resources_.pop_back();
    services_.erase(entry.type_id);
    if (entry.ptr != nullptr && entry.deleter != nullptr) {
      entry.deleter(entry.ptr, entry.alloc);
    }
  }
}

void App::BeginFrame(u64 frame_index) {
  host_frame_active_ = true;
  frame_index_ = frame_index;
  if (frame_allocator_) {
    frame_allocator_->BeginFrame(frame_index);
  }
  ResetWorkerFrameArenas(frame_index);
}

void App::EndFrame() noexcept { host_frame_active_ = false; }

void App::SetFixedTimestepState(f64 fixed_dt_seconds, f64 fixed_alpha) noexcept {
  fixed_dt_seconds_ =
      (std::isfinite(fixed_dt_seconds) && fixed_dt_seconds > 0.0) ? fixed_dt_seconds : 0.0;
  if (std::isfinite(fixed_alpha)) {
    fixed_alpha_ = (fixed_alpha < 0.0) ? 0.0 : (fixed_alpha > 1.0 ? 1.0 : fixed_alpha);
  } else {
    fixed_alpha_ = 1.0;
  }
}

f64 App::FixedDeltaSeconds() const noexcept {
  return fixed_dt_seconds_ > 0.0 ? fixed_dt_seconds_ : last_dt_seconds_;
}

f64 App::FixedAlpha() const noexcept { return fixed_alpha_; }

void App::ResetFrameArenasIfStandalone() {
  if (host_frame_active_) {
    return;
  }
  const u64 frame_idx = frame_index_++;
  if (frame_allocator_) {
    frame_allocator_->BeginFrame(frame_idx);
  }
  ResetWorkerFrameArenas(frame_idx);
}

Result<App> App::Create(const AppConfig &cfg) {
  if (!std::isfinite(cfg.target_fps)) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "target_fps must be finite"});
  }
  if (cfg.target_fps < 0.0) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "target_fps cannot be negative"});
  }

  u64 frame_budget_ns = 0;
  f64 normalized_fps = 0.0;
  if (cfg.target_fps > 0.0) {
    if (cfg.target_fps < kMinTargetFps || cfg.target_fps > kMaxTargetFps) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "target_fps must be 0 (uncapped) or in [1.0, 10000.0]"});
    }
    normalized_fps = cfg.target_fps;
    frame_budget_ns = static_cast<u64>(std::llround(kNanosecondsPerSecond / normalized_fps));
  }

  const auto create_start = std::chrono::steady_clock::now();

  /* Logging comes up first and goes down last so every other subsystem can
   * report during its own init and teardown. */
  bool logging_initialized = false;
  if (!logging::IsInitialized()) {
    logging_initialized = logging::Initialize();
    logging::SetConsoleOutput(cfg.log_to_console);
    logging::SetCurrentThreadName("main");
    if (!cfg.log_file.empty()) {
      if (auto opened = logging::SetLogFile(cfg.log_file); !opened) {
        MOSAIC_LOG_WARN(logcat::LogApp, "Log file '{}' unavailable: {}; logging to console only",
                        cfg.log_file, opened.error().message);
      }
    }
  }
  /* Releases logging if Create fails before App takes ownership. */
  struct LoggingGuard {
    bool active;
    ~LoggingGuard() {
      if (active)
        logging::Shutdown();
    }
  } logging_guard{logging_initialized};
  if (logging_initialized) {
    LogSessionBanner(cfg, cfg.serial_mode ? 0u : cfg.worker_threads);
  }

  bool crash_handler_installed = false;
  if (cfg.install_crash_handler && !crash::IsInstalled()) {
    crash::Install(cfg.app_name.c_str());
    crash_handler_installed = crash::IsInstalled();
  }

  std::unique_ptr<TaggedHeapAllocator> owned_allocator;
  Allocator *active_allocator = cfg.allocator;
  if (active_allocator == nullptr) {
    owned_allocator = std::make_unique<TaggedHeapAllocator>();
    active_allocator = owned_allocator.get();
  }

  u32 effective_workers = cfg.serial_mode ? 0u : cfg.worker_threads;
  bool jobsystem_acquired = false;
  if (effective_workers > 0u) {
    effective_workers = AcquireJobSystem(effective_workers);
    jobsystem_acquired = true;
  }
  auto frame_allocator = std::make_unique<FrameAllocator>();
  App app(effective_workers, cfg.app_root, normalized_fps, frame_budget_ns, cfg.serial_mode,
          cfg.dump_graphs, cfg.capture_frame, std::move(owned_allocator), active_allocator,
          jobsystem_acquired, crash_handler_installed, logging_initialized,
          std::move(frame_allocator));
  logging_guard.active = false;
  auto registry = app.EmplaceResource<cvar::CVarRegistry>();
  if (!registry)
    return std::unexpected(registry.error());
  const auto elapsed = std::chrono::steady_clock::now() - create_start;
  MOSAIC_LOG_INFO(logcat::LogApp, "App ready in {} ms",
                  std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
  return app;
}

VoidResult App::PrepareStep(f64 dt_seconds, bool allow_zero_dt) {
  if (!std::isfinite(dt_seconds) || dt_seconds < 0.0 || (dt_seconds == 0.0 && !allow_zero_dt)) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "dt_seconds must be finite and greater than 0"});
  }
  if (shutdown_) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Cannot step App after Shutdown"});
  }
  if (!main_schedule_.IsCompiled()) {
    MOSAIC_TRY(main_schedule_.Compile());
  }
  last_dt_seconds_ = dt_seconds;
  return {};
}

VoidResult App::StepFixed(f64 dt_seconds) {
  MOSAIC_TRY(PrepareStep(dt_seconds, false));
  ResetFrameArenasIfStandalone();
  VoidResult res = main_schedule_.RunAll(*this);
  (void)mosaic::jobsystem::DrainMainThread();
  if (!res) {
    return res;
  }

  ++step_count_;
  return {};
}

VoidResult App::RunStages(StageCadence cadence, f64 dt_seconds) {
  const bool fixed = cadence == StageCadence::Fixed;
  MOSAIC_TRY(PrepareStep(dt_seconds, !fixed));
  if (fixed) {
    ResetFrameArenasIfStandalone();
  }
  VoidResult res = main_schedule_.Run(*this, cadence);
  (void)mosaic::jobsystem::DrainMainThread();
  if (!res) {
    return res;
  }

  if (fixed) {
    ++step_count_;
  }
  return {};
}

void App::RecordError(Error err) {
  std::lock_guard lock(error_mutex_);
  if (!recorded_error_.has_value()) {
    recorded_error_ = std::move(err);
  }
}

VoidResult App::Shutdown() noexcept {
  if (shutdown_) {
    std::lock_guard lock(error_mutex_);
    if (recorded_error_.has_value()) {
      return std::unexpected(*recorded_error_);
    }
    return {};
  }
  shutdown_ = true;
  MOSAIC_LOG_INFO(logcat::LogApp, "Shutting down after {} fixed steps", step_count_);
  ReleaseJobSystemIfAcquired();
  ResetWorkerFrameArenas(0u);
  ResetWorkerFrameArenas(1u);
  DestroyOwnedResources();
  ReleaseCrashHandlerIfInstalled();
  ReleaseLoggingIfInitialized();
  std::lock_guard lock(error_mutex_);
  if (recorded_error_.has_value()) {
    return std::unexpected(*recorded_error_);
  }
  return {};
}

} /* namespace mosaic */
