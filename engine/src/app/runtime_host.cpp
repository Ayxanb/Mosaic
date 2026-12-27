#include <mosaic/app/runtime_host.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <mosaic/core/cvar.hpp>
#include <mosaic/core/logging.hpp>
#include <mosaic/core/profiler.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/platform.hpp>

#include "app_log.hpp"

namespace mosaic {

namespace {

constexpr f64 kNanosecondsPerSecond = 1'000'000'000.0;
constexpr u64 kFramePaceSpinThresholdNs = 1'000'000u; /* 1 ms hybrid spin window */

constexpr std::string_view kFlagHeadless = "--headless";
constexpr std::string_view kFlagWidth = "--width";
constexpr std::string_view kFlagWidthEq = "--width=";
constexpr std::string_view kFlagHeight = "--height";
constexpr std::string_view kFlagHeightEq = "--height=";
constexpr std::string_view kFlagMaxFrames = "--max-frames";
constexpr std::string_view kFlagMaxFramesEq = "--max-frames=";
constexpr std::string_view kFlagFixedDt = "--fixed-dt";
constexpr std::string_view kFlagFixedDtEq = "--fixed-dt=";
constexpr std::string_view kFlagTargetFps = "--target-fps";
constexpr std::string_view kFlagTargetFpsEq = "--target-fps=";
constexpr std::string_view kFlagLogLevel = "--log-level";
constexpr std::string_view kFlagLogLevelEq = "--log-level=";
constexpr std::string_view kFlagLog = "--log";
constexpr std::string_view kFlagLogEq = "--log=";

Result<u64> ParseUnsignedInteger(std::string_view text, std::string_view flag_name) {
  if (text.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::string(flag_name) + " requires an unsigned integer value"});
  }
  for (const char ch : text) {
    if (ch < '0' || ch > '9') {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                std::string(flag_name) + " expects a non-negative integer value"});
    }
  }
  u64 value = 0u;
  auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, std::string(flag_name) + " value is out of range"});
  }
  return value;
}

Result<u32> ParsePositiveDimension(std::string_view text, std::string_view flag_name) {
  const Result<u64> parsed = ParseUnsignedInteger(text, flag_name);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  if (*parsed == 0u || *parsed > static_cast<u64>(U32_MAX)) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::string(flag_name) + " must be in [1, 4294967295]"});
  }
  return static_cast<u32>(*parsed);
}

Result<f64> ParseFiniteDouble(std::string_view text, std::string_view flag_name) {
  if (text.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::string(flag_name) + " requires a numeric value"});
  }
  f64 value = 0.0;
  if (!cvar::detail::ParseFloat(text, value)) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument,
              std::string(flag_name) + " expects a finite floating-point value"});
  }
  return value;
}

constexpr f64 kMinFps = 1.0;
constexpr f64 kMaxFps = 10000.0;

VoidResult ValidateConfig(const RuntimeHostConfig &cfg) {
  if (!std::isfinite(cfg.fixed_dt) || cfg.fixed_dt <= 0.0) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "fixed_dt must be finite and greater than 0"});
  }
  if (!std::isfinite(cfg.max_frame_dt) || cfg.max_frame_dt <= 0.0) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "max_frame_dt must be finite and greater than 0"});
  }
  if (cfg.max_substeps == 0u) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "max_substeps must be >= 1"});
  }
  if (!std::isfinite(cfg.target_fps) || cfg.target_fps < 0.0 ||
      (cfg.target_fps > 0.0 && (cfg.target_fps < kMinFps || cfg.target_fps > kMaxFps))) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "target_fps must be 0 (uncapped) or in [1.0, 10000.0]"});
  }
  if (!std::isfinite(cfg.minimized_fps) || cfg.minimized_fps < 0.0 ||
      (cfg.minimized_fps > 0.0 && (cfg.minimized_fps < kMinFps || cfg.minimized_fps > kMaxFps))) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "minimized_fps must be 0 (uncapped) or in [1.0, 10000.0]"});
  }
  if (!cfg.headless && (cfg.width == 0u || cfg.height == 0u)) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "window width and height must be > 0 in windowed mode"});
  }
  return {};
}

template <typename Fn> struct ScopeExit {
  Fn fn;
  bool active = true;

  explicit ScopeExit(Fn &&f) noexcept : fn(std::forward<Fn>(f)) {}
  ScopeExit(const ScopeExit &) = delete;
  ScopeExit &operator=(const ScopeExit &) = delete;
  ~ScopeExit() noexcept {
    if (active) {
      fn();
    }
  }
  void Dismiss() noexcept { active = false; }
};

} /* namespace */

VoidResult ParseRuntimeHostCliArgs(int argc, const char *const *argv, RuntimeHostConfig &cfg) {
  if (argc <= 0) {
    return {};
  }
  if (argv == nullptr) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "argv cannot be null when argc > 0"});
  }

  for (int i = 0; i < argc; ++i) {
    if (argv[i] == nullptr) {
      continue;
    }
    const std::string_view arg(argv[i]);

    if (arg == kFlagHeadless) {
      cfg.headless = true;
      continue;
    }

    auto read_next_value = [&](std::string_view flag_name) -> Result<std::string_view> {
      if (i + 1 >= argc || argv[i + 1] == nullptr) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument, std::string(flag_name) + " requires a value"});
      }
      ++i;
      return std::string_view(argv[i]);
    };

    if (arg == kFlagWidth || arg.starts_with(kFlagWidthEq)) {
      const Result<std::string_view> val =
          (arg == kFlagWidth) ? read_next_value(kFlagWidth)
                              : Result<std::string_view>(arg.substr(kFlagWidthEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      const Result<u32> parsed = ParsePositiveDimension(*val, kFlagWidth);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      cfg.width = *parsed;
      continue;
    }

    if (arg == kFlagHeight || arg.starts_with(kFlagHeightEq)) {
      const Result<std::string_view> val =
          (arg == kFlagHeight) ? read_next_value(kFlagHeight)
                               : Result<std::string_view>(arg.substr(kFlagHeightEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      const Result<u32> parsed = ParsePositiveDimension(*val, kFlagHeight);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      cfg.height = *parsed;
      continue;
    }

    if (arg == kFlagMaxFrames || arg.starts_with(kFlagMaxFramesEq)) {
      const Result<std::string_view> val =
          (arg == kFlagMaxFrames) ? read_next_value(kFlagMaxFrames)
                                  : Result<std::string_view>(arg.substr(kFlagMaxFramesEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      const Result<u64> parsed = ParseUnsignedInteger(*val, kFlagMaxFrames);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      cfg.max_frames = *parsed;
      continue;
    }

    if (arg == kFlagFixedDt || arg.starts_with(kFlagFixedDtEq)) {
      const Result<std::string_view> val =
          (arg == kFlagFixedDt) ? read_next_value(kFlagFixedDt)
                                : Result<std::string_view>(arg.substr(kFlagFixedDtEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      const Result<f64> parsed = ParseFiniteDouble(*val, kFlagFixedDt);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (*parsed <= 0.0) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument, "--fixed-dt must be > 0"});
      }
      cfg.fixed_dt = *parsed;
      continue;
    }

    if (arg == kFlagTargetFps || arg.starts_with(kFlagTargetFpsEq)) {
      const Result<std::string_view> val =
          (arg == kFlagTargetFps) ? read_next_value(kFlagTargetFps)
                                  : Result<std::string_view>(arg.substr(kFlagTargetFpsEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      const Result<f64> parsed = ParseFiniteDouble(*val, kFlagTargetFps);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if (*parsed < 0.0) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument, "--target-fps must be >= 0"});
      }
      cfg.target_fps = *parsed;
      cfg.app_config.target_fps = *parsed; /* so 0 on the command line means uncapped */
      continue;
    }

    if (arg == kFlagLogLevel || arg.starts_with(kFlagLogLevelEq)) {
      const Result<std::string_view> val =
          (arg == kFlagLogLevel) ? read_next_value(kFlagLogLevel)
                                 : Result<std::string_view>(arg.substr(kFlagLogLevelEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      if (const Result<logging::Priority> level = logging::ParsePriority(*val); !level) {
        return std::unexpected(level.error());
      }
      cfg.log_spec = std::string(*val);
      continue;
    }

    /* Category names are validated when the spec is applied in Run. */
    if (arg == kFlagLog || arg.starts_with(kFlagLogEq)) {
      const Result<std::string_view> val =
          (arg == kFlagLog) ? read_next_value(kFlagLog)
                            : Result<std::string_view>(arg.substr(kFlagLogEq.size()));
      if (!val) {
        return std::unexpected(val.error());
      }
      cfg.log_spec = std::string(*val);
      continue;
    }

    /* Ignore unknown flags so applications can parse their own CLI options. */
  }

  return {};
}

void *RuntimeHost::GetNativeWindowHandle() const noexcept {
  if (!window_handle_.IsValid()) {
    return nullptr;
  }
  return window::GetNativeHandle(window_handle_);
}

VoidResult RuntimeHost::Run(const RuntimeHostConfig &cfg, RuntimeHostCallbacks callbacks, int argc,
                            const char *const *argv) {
  config_ = cfg;
  frame_state_ = {};
  window_handle_ = {};
  exit_requested_ = false;
  exit_code_ = 0;

  if (!platform::Initialize()) {
    return std::unexpected(
        Error{ErrorCategory::DeviceFailure, "Failed to initialize platform layer"});
  }
  ScopeExit platform_guard([]() noexcept { platform::Shutdown(); });

  (void)events::Initialize();
  ScopeExit events_sys_guard([]() noexcept { events::Shutdown(); });

  if (config_.parse_cli && argc > 0) {
    VoidResult cli_res = ParseRuntimeHostCliArgs(argc, argv, config_);
    if (!cli_res) {
      return cli_res;
    }
    VoidResult app_cli_res = ParseAppCliArgs(argc, argv, config_.app_config);
    if (!app_cli_res) {
      return app_cli_res;
    }
  }

  VoidResult valid_res = ValidateConfig(config_);
  if (!valid_res) {
    return valid_res;
  }

  AppConfig &app_config = config_.app_config;
  if (app_config.app_name.empty()) {
    app_config.app_name = config_.title;
  }
  if (config_.target_fps == 0.0) {
    config_.target_fps = app_config.target_fps;
  }
  app_config.target_fps = config_.target_fps;

  if (config_.default_log_file && app_config.log_file.empty()) {
    const std::string data_dir = platform::fs::UserDataDir(app_config.app_name);
    if (!data_dir.empty()) {
      std::string file_name = data_dir.substr(data_dir.find_last_of("/\\") + 1u);
      app_config.log_file = data_dir + "/logs/" + file_name + ".log";
    }
  }

  Result<App> created_app = App::Create(app_config);
  if (!created_app) {
    return std::unexpected(created_app.error());
  }
  app_.emplace(std::move(*created_app));

  ScopeExit window_guard([this]() noexcept {
    if (window_handle_.IsValid()) {
      window::Close(window_handle_);
      window_handle_ = {};
    }
  });

  ScopeExit app_guard([this]() noexcept {
    if (app_.has_value()) {
      (void)app_->Shutdown();
      app_.reset();
    }
  });

  /* Apply log-level overrides only after App::Create() has ensured logging is
   * initialized, and restore them before App::Shutdown() can tear logging down. */
  const logging::Priority prev_log_priority =
      logging::g_min_priority.load(std::memory_order_relaxed);
  const bool restore_log_priority = !config_.log_spec.empty();
  std::vector<std::pair<std::string, logging::Priority>> prev_category_levels;
  if (restore_log_priority) {
    for (std::string &name : logging::CategoryNames()) {
      if (const logging::LogCategory *category = logging::FindCategory(name))
        prev_category_levels.emplace_back(std::move(name), category->GetMinPriority());
    }
    if (VoidResult applied = logging::ApplyLevelSpec(config_.log_spec); !applied) {
      return applied;
    }
  }
  auto restore_log_levels = [&]() noexcept {
    if (restore_log_priority) {
      logging::g_min_priority.store(prev_log_priority, std::memory_order_relaxed);
      for (const auto &[name, level] : prev_category_levels) {
        if (logging::LogCategory *category = logging::FindCategory(name))
          category->SetMinPriority(level);
      }
    }
  };
  ScopeExit log_level_guard([&]() noexcept { restore_log_levels(); });

  if (!config_.headless) {
    window::Desc desc;
    desc.title = config_.title;
    desc.width = config_.width;
    desc.height = config_.height;
    desc.flags = config_.window_flags & ~window::Flags::Resizable;
    if (config_.resizable)
      desc.flags |= window::Flags::Resizable;

    window_handle_ = window::Open(desc);
    if (!window_handle_.IsValid()) {
      return std::unexpected(Error{ErrorCategory::DeviceFailure, "Failed to open primary window"});
    }

    const u32 actual_w = window::GetWidth(window_handle_);
    const u32 actual_h = window::GetHeight(window_handle_);
    frame_state_.window_width = (actual_w > 0u) ? actual_w : config_.width;
    frame_state_.window_height = (actual_h > 0u) ? actual_h : config_.height;
    frame_state_.window_minimized = window::IsMinimized(window_handle_);
  }

  ScopeExit events_guard([this]() noexcept { events::UnregisterAll(this); });

  (void)events::Register<events::Quit>(this, [this, &callbacks](const events::Quit &ev) -> bool {
    exit_requested_ = true;
    if (callbacks.on_event) {
      callbacks.on_event(*this, RuntimeEvent{ev});
    }
    return false;
  });

  (void)events::Register<events::WindowResized>(
      this, [this, &callbacks](const events::WindowResized &ev) -> bool {
        if (!window_handle_.IsValid() || ev.window_id == window_handle_.index) {
          frame_state_.window_width = ev.width;
          frame_state_.window_height = ev.height;
          frame_state_.window_minimized = ev.is_minimized;
          if (callbacks.on_resize) {
            callbacks.on_resize(*this, ev.width, ev.height);
          }
        }
        if (callbacks.on_event) {
          callbacks.on_event(*this, RuntimeEvent{ev});
        }
        return false;
      });

  (void)events::Register<events::WindowClosed>(
      this, [this, &callbacks](const events::WindowClosed &ev) -> bool {
        if (window_handle_.IsValid() && ev.window_id == window_handle_.index) {
          exit_requested_ = true;
        }
        if (callbacks.on_event) {
          callbacks.on_event(*this, RuntimeEvent{ev});
        }
        return false;
      });

  if (callbacks.on_event) {
    auto forward_event = [this, &callbacks](const auto &ev) -> bool {
      callbacks.on_event(*this, RuntimeEvent{ev});
      return false;
    };
    (void)events::Register<events::WindowMoved>(this, forward_event);
    (void)events::Register<events::WindowFocusGained>(this, forward_event);
    (void)events::Register<events::WindowFocusLost>(this, forward_event);
    (void)events::Register<events::KeyPressed>(this, forward_event);
    (void)events::Register<events::KeyReleased>(this, forward_event);
    (void)events::Register<events::MouseButtonPressed>(this, forward_event);
    (void)events::Register<events::MouseButtonReleased>(this, forward_event);
    (void)events::Register<events::MouseMoved>(this, forward_event);
    (void)events::Register<events::MouseLeft>(this, forward_event);
    (void)events::Register<events::MouseScrolled>(this, forward_event);
  }

  frame_state_.fixed_dt = config_.fixed_dt;

  /* Guarantee on_shutdown runs if on_init was entered and fails partway
   * through, before events, App, window, and platform tear down in reverse. */
  bool init_entered = false;
  ScopeExit shutdown_guard([this, &callbacks, &init_entered]() noexcept {
    if (init_entered && callbacks.on_shutdown) {
      callbacks.on_shutdown(*this);
    }
  });

  if (callbacks.on_init) {
    init_entered = true;
    VoidResult init_res = callbacks.on_init(*this);
    if (!init_res) {
      return init_res;
    }
  }

  /* Frame graphs belong to the renderer, which passes App::DumpGraphs() to FrameGraphConfig. */
  if (app_->DumpGraphs() && app_->MainSchedule().Compile()) {
    for (const std::string &stage : app_->MainSchedule().CompiledOrder())
      LOG_INFO(logcat::LogApp, "Schedule stage: {}", stage);
  }

  FixedTimestepClock clock;
  clock.Reset(config_.fixed_dt, config_.max_frame_dt, config_.max_substeps);

  const auto frame_budget_ns = [](f64 fps) {
    return fps > 0.0 ? static_cast<u64>(std::llround(kNanosecondsPerSecond / fps)) : u64{0};
  };
  const u64 target_budget_ns = frame_budget_ns(config_.target_fps);
  const u64 minimized_budget_ns =
      std::max(target_budget_ns, frame_budget_ns(config_.minimized_fps));

  u64 prev_ns = platform::GetTimeNS();
  u64 next_frame_deadline_ns = (target_budget_ns > 0u) ? (prev_ns + target_budget_ns) : 0u;

  const auto run_stages = [this](StageCadence cadence, f64 dt) {
    if (exit_requested_ || !config_.auto_step_schedule) {
      return;
    }
    if (VoidResult res = app_->RunStages(cadence, dt); !res) {
      app_->RecordError(std::move(res.error()));
      exit_requested_ = true;
    }
  };

  const bool had_gamepad_capture = input::IsGamepadCaptured();
  if (config_.fixed_frame_time) {
    input::SetCaptureGamepad(true);
  }
  ScopeExit capture_guard(
      [had_gamepad_capture]() noexcept { input::SetCaptureGamepad(had_gamepad_capture); });

  while (!exit_requested_) {
    if (config_.max_frames > 0u && frame_state_.frame_index >= config_.max_frames) {
      break;
    }

    app_->BeginFrame(frame_state_.frame_index);
    ScopeExit frame_guard([this]() noexcept { app_->EndFrame(); });

    const u64 frame_start_ns = platform::GetTimeNS();
    const u64 delta_ns = (frame_start_ns >= prev_ns) ? (frame_start_ns - prev_ns) : 0u;
    prev_ns = frame_start_ns;
    const f64 raw_dt = (config_.headless || config_.fixed_frame_time)
                           ? config_.fixed_dt
                           : static_cast<f64>(delta_ns) / kNanosecondsPerSecond;

    if (!config_.headless) {
      input::Update();
      window::PollEvents();
      if (config_.fixed_frame_time) {
        input::internal::ResetState();
        input::internal::ProcessMouseMove(-1, -1); /* over no widget */
      }
      if (!window::IsAlive(window_handle_)) {
        exit_requested_ = true;
      } else {
        frame_state_.window_minimized = window::IsMinimized(window_handle_);
      }
      if (exit_requested_) {
        break;
      }
    }

    const u32 substeps = clock.Advance(raw_dt);
    frame_state_.frame_dt = clock.last_clamped_dt;
    frame_state_.fixed_dt = clock.fixed_dt;
    frame_state_.alpha = clock.alpha;
    frame_state_.elapsed_seconds = clock.elapsed_seconds;
    frame_state_.substeps_this_frame = substeps;

    app_->SetFixedTimestepState(clock.fixed_dt, 1.0);
    run_stages(StageCadence::FrameBegin, frame_state_.frame_dt);
    for (u32 s = 0u; s < substeps && !exit_requested_; ++s) {
      ++frame_state_.fixed_step_count;
      run_stages(StageCadence::Fixed, clock.fixed_dt);
      if (exit_requested_) {
        break;
      }
      if (callbacks.on_fixed_update) {
        callbacks.on_fixed_update(*this, clock.fixed_dt);
      }
    }

    app_->SetFixedTimestepState(clock.fixed_dt, clock.alpha);
    run_stages(StageCadence::Frame, frame_state_.frame_dt);

    if (!exit_requested_ && callbacks.on_update) {
      callbacks.on_update(*this, frame_state_);
    }

    run_stages(StageCadence::Render, frame_state_.frame_dt);

    if (!exit_requested_ && callbacks.on_render) {
      callbacks.on_render(*this, frame_state_);
    }

    ++frame_state_.frame_index;

    const u64 budget_ns = frame_state_.window_minimized ? minimized_budget_ns : target_budget_ns;
    if (!exit_requested_ && budget_ns > 0u) {
      u64 now_ns = platform::GetTimeNS();
      if (now_ns < next_frame_deadline_ns) {
        const u64 remaining_ns = next_frame_deadline_ns - now_ns;
        if (remaining_ns > kFramePaceSpinThresholdNs) {
          platform::SleepNS(remaining_ns - kFramePaceSpinThresholdNs);
        }
        while (platform::GetTimeNS() < next_frame_deadline_ns) {
          platform::CpuRelax();
        }
        next_frame_deadline_ns += budget_ns;
      } else {
        /* Advance cumulative deadline; resync if a stall pushed us more than
         * one full frame behind to avoid an uncapped catch-up burst. */
        next_frame_deadline_ns += budget_ns;
        if (next_frame_deadline_ns < now_ns) {
          next_frame_deadline_ns = now_ns + budget_ns;
        }
      }
    }
    PROFILE_FRAME();
  }

  if (callbacks.on_shutdown) {
    callbacks.on_shutdown(*this);
  }
  shutdown_guard.Dismiss();

  events::UnregisterAll(this);
  events_guard.Dismiss();

  restore_log_levels();
  log_level_guard.Dismiss();

  VoidResult shutdown_res = {};
  if (app_.has_value()) {
    shutdown_res = app_->Shutdown();
    app_.reset();
  }
  app_guard.Dismiss();

  if (window_handle_.IsValid()) {
    window::Close(window_handle_);
    window_handle_ = {};
  }
  window_guard.Dismiss();

  events::Shutdown();
  events_sys_guard.Dismiss();

  platform::Shutdown();
  platform_guard.Dismiss();

  return shutdown_res;
}

} /* namespace mosaic */
