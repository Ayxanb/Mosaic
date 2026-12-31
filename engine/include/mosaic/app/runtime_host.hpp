#pragma once

#include <cmath>
#include <concepts>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <mosaic/app/app.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/window.hpp>

namespace mosaic {

class RuntimeHost;

/// Platform event forwarded to RuntimeHostCallbacks::on_event.
using RuntimeEvent = std::variant<events::Quit, events::WindowResized, events::WindowMoved,
                                  events::WindowFocusGained, events::WindowFocusLost,
                                  events::WindowClosed, events::KeyPressed, events::KeyReleased,
                                  events::MouseButtonPressed, events::MouseButtonReleased,
                                  events::MouseMoved, events::MouseLeft, events::MouseScrolled>;

/// Parameters of one RuntimeHost::Run() session.
struct RuntimeHostConfig {
  std::string title = "Mosaic Application";
  u32 width = 1280u;
  u32 height = 720u;
  /// No window, events or input polling; each frame advances by exactly fixed_dt instead of wall
  /// time.
  bool headless = false;
  bool resizable = true;
  /// Flags the window is opened with, besides Resizable, which `resizable` decides.
  window::Flags window_flags = window::Flags::None;
  /// Simulation step in seconds; finite and positive.
  f64 fixed_dt = 1.0 / 60.0;
  /// Longest wall-clock frame, in seconds, that is fed to the simulation.
  f64 max_frame_dt = 0.25;
  /// Fixed steps per frame before the backlog is dropped; at least 1.
  u32 max_substeps = 8u;
  /// Frame pacing limit; 0 falls back to app_config.target_fps, and 0 there is uncapped.
  f64 target_fps = 0.0;
  /// The same limit while the window is minimized, when presenting no longer waits for the display;
  /// 0 adds none.
  f64 minimized_fps = 60.0;
  /// Exit after this many frames; 0 runs until asked to exit.
  u64 max_frames = 0u;
  /// Every frame advances exactly fixed_dt and sees no keyboard, mouse or gamepad action input, so
  /// that frame n is the same on every run. For captures and tests.
  bool fixed_frame_time = false;
  /// Apply ParseRuntimeHostCliArgs() and ParseAppCliArgs() to the argv given to Run().
  bool parse_cli = true;
  /// Runs App::MainSchedule() each frame by StageCadence. Set false to step the schedule yourself.
  bool auto_step_schedule = true;
  /// Level spec applied for the session (see logging::ApplyLevelSpec), e.g. "info,Rhi:debug". Set
  /// by `--log=<spec>`; `--log-level=<level>` is the bare-level form. Empty keeps the current
  /// levels. After Run() the global and category levels are what they were before it.
  std::string log_spec = {};
  /// When app_config.log_file is empty, the session log goes to
  /// `UserDataDir(app_name)/logs/<app_name>.log`. Set false for no file.
  bool default_log_file = true;
  /// An empty app_name takes the title.
  AppConfig app_config = {};
};

/// Timing and window metrics of the current frame. Times are in seconds, sizes are the values from
/// the window or its last resize event.
struct RuntimeFrameState {
  /// Frame time after clamping to max_frame_dt.
  f64 frame_dt = 0.0;
  f64 fixed_dt = 1.0 / 60.0;
  /// Fraction of a fixed step left in the accumulator, in [0, 1).
  f64 alpha = 0.0;
  /// Sum of frame_dt, including time dropped by the substep cap.
  f64 elapsed_seconds = 0.0;
  u64 frame_index = 0u;
  u64 fixed_step_count = 0u;
  u32 substeps_this_frame = 0u;
  u32 window_width = 0u;
  u32 window_height = 0u;
  bool window_minimized = false;
};

/// Lifecycle and per-frame hooks of RuntimeHost::Run(), all optional and all called on the thread
/// running it. A frame runs on_fixed_update after the Fixed stages of each substep, on_update after
/// the Frame stages and on_render after the Render stages. on_shutdown runs whenever on_init was
/// entered, even if it failed, or when there is no on_init only after the loop exits normally.
struct RuntimeHostCallbacks {
  std::function<VoidResult(RuntimeHost &)> on_init;
  std::function<void(RuntimeHost &, f64 fixed_dt)> on_fixed_update;
  std::function<void(RuntimeHost &, const RuntimeFrameState &)> on_update;
  std::function<void(RuntimeHost &, const RuntimeFrameState &)> on_render;
  std::function<void(RuntimeHost &, const RuntimeEvent &)> on_event;
  std::function<void(RuntimeHost &, u32 width, u32 height)> on_resize;
  std::function<void(RuntimeHost &)> on_shutdown;
};

/// Fixed-timestep accumulator that bounds catch-up by clamping the frame time and capping substeps.
struct FixedTimestepClock {
  f64 fixed_dt = 1.0 / 60.0;
  f64 max_frame_dt = 0.25;
  u32 max_substeps = 8u;
  f64 accumulator = 0.0;
  f64 alpha = 0.0;
  f64 last_clamped_dt = 0.0;
  f64 elapsed_seconds = 0.0;
  u64 total_steps = 0u;

  /// Sets the parameters and clears the accumulated state. Non-finite or non-positive arguments are
  /// replaced by the defaults, and a cap of 0 by 1.
  void Reset(f64 step_dt = 1.0 / 60.0, f64 max_dt = 0.25, u32 max_steps = 8u) noexcept {
    fixed_dt = (std::isfinite(step_dt) && step_dt > 0.0) ? step_dt : (1.0 / 60.0);
    max_frame_dt = (std::isfinite(max_dt) && max_dt > 0.0) ? max_dt : 0.25;
    max_substeps = (max_steps > 0u) ? max_steps : 1u;
    accumulator = 0.0;
    alpha = 0.0;
    last_clamped_dt = 0.0;
    elapsed_seconds = 0.0;
    total_steps = 0u;
  }

  /// Adds `raw_dt` seconds (non-finite or negative counts as 0) and returns the number of fixed
  /// steps now due. When the cap is hit, remaining whole steps are discarded, so alpha stays in [0,
  /// 1).
  [[nodiscard]] u32 Advance(f64 raw_dt) noexcept {
    const f64 step = (std::isfinite(fixed_dt) && fixed_dt > 0.0) ? fixed_dt : (1.0 / 60.0);
    const f64 clamp_dt = (std::isfinite(max_frame_dt) && max_frame_dt > 0.0) ? max_frame_dt : 0.25;
    const u32 cap = (max_substeps > 0u) ? max_substeps : 1u;

    f64 clamped = 0.0;
    if (std::isfinite(raw_dt) && raw_dt > 0.0) {
      clamped = (raw_dt > clamp_dt) ? clamp_dt : raw_dt;
    }

    last_clamped_dt = clamped;
    elapsed_seconds += clamped;
    accumulator += clamped;

    u32 substeps = 0u;
    while (accumulator >= step && substeps < cap) {
      accumulator -= step;
      ++substeps;
    }

    // Drop excess backlog if the substep cap was reached so the accumulator
    // cannot diverge and alpha remains strictly in [0, 1).
    if (substeps == cap && accumulator >= step) {
      accumulator = 0.0;
    }

    total_steps += substeps;
    alpha = accumulator / step;
    if (alpha < 0.0) {
      alpha = 0.0;
    } else if (alpha >= 1.0) {
      alpha = std::nextafter(1.0, 0.0);
    }
    return substeps;
  }
};

/// Applies --headless, --width, --height, --max-frames, --fixed-dt, --target-fps, --log-level and
/// --log (value as the next argument or after '=') to `cfg` without global side effects; unknown
/// arguments are ignored.
///
/// Fails with InvalidArgument on a missing or out-of-range value; `cfg` may then be partly updated.
/// Category names in --log are only validated when Run() applies the spec.
[[nodiscard]] MOSAIC_APP_API VoidResult ParseRuntimeHostCliArgs(int argc, const char *const *argv,
                                                                RuntimeHostConfig &cfg);

/// Fixed-timestep main loop for windowed and headless applications. Run() owns the App and the
/// window, so GetApp() is valid only from on_init until Run() returns.
class MOSAIC_APP_API RuntimeHost {
public:
  RuntimeHost() = default;
  RuntimeHost(const RuntimeHost &) = delete;
  RuntimeHost &operator=(const RuntimeHost &) = delete;
  RuntimeHost(RuntimeHost &&) = delete;
  RuntimeHost &operator=(RuntimeHost &&) = delete;
  ~RuntimeHost() = default;

  /// Initializes platform, events, the App and the window, loops until exit is requested or
  /// max_frames is reached, and tears everything down again. Must be called from the main thread.
  ///
  /// Returns the first setup error (invalid argument, level spec, App, window, on_init) or, after
  /// the loop, the error recorded on the App, which includes a failing scheduled system.
  [[nodiscard]] VoidResult Run(const RuntimeHostConfig &cfg, RuntimeHostCallbacks callbacks,
                               int argc = 0, const char *const *argv = nullptr);

  [[nodiscard]] App &GetApp() noexcept { return *app_; }
  [[nodiscard]] const App &GetApp() const noexcept { return *app_; }
  [[nodiscard]] window::WindowHandle GetWindow() const noexcept { return window_handle_; }
  /// The platform window handle, or null when there is no window.
  [[nodiscard]] void *GetNativeWindowHandle() const noexcept;
  [[nodiscard]] bool HasWindow() const noexcept { return window_handle_.IsValid(); }
  [[nodiscard]] const RuntimeHostConfig &Config() const noexcept { return config_; }
  [[nodiscard]] const RuntimeFrameState &FrameState() const noexcept { return frame_state_; }
  [[nodiscard]] bool IsExitRequested() const noexcept { return exit_requested_; }
  /// Ends the loop: the current frame's remaining stages and callbacks are skipped.
  void RequestExit(i32 exit_code = 0) noexcept {
    exit_requested_ = true;
    exit_code_ = exit_code;
  }
  /// The code passed to RequestExit(); 0 otherwise. Run() does not turn it into an error.
  [[nodiscard]] i32 ExitCode() const noexcept { return exit_code_; }

private:
  RuntimeHostConfig config_ = {};
  RuntimeFrameState frame_state_ = {};
  std::optional<App> app_;
  window::WindowHandle window_handle_ = {};
  bool exit_requested_ = false;
  i32 exit_code_ = 0;
};

namespace detail {
template <typename Call> void RunHostHook(RuntimeHost &host, Call &&call) {
  if constexpr (std::same_as<std::invoke_result_t<Call>, VoidResult>) {
    if (VoidResult result = std::forward<Call>(call)(); !result) {
      host.GetApp().RecordError(std::move(result.error()));
      host.RequestExit(1);
    }
  } else {
    static_assert(std::is_void_v<std::invoke_result_t<Call>>,
                  "a RuntimeHost hook returns void or VoidResult");
    std::forward<Call>(call)();
  }
}
} // namespace detail

/// Callbacks that forward to the methods of `state` called OnInit, OnFixedUpdate, OnUpdate,
/// OnRender, OnEvent, OnResize and OnShutdown; it needs only those it uses. Their parameters are
/// those of RuntimeHostCallbacks. OnInit returns VoidResult, the others void or VoidResult: an
/// error is recorded on the App, so Run() returns it, and ends the loop with exit code 1. The
/// methods must be public and not overloaded, and `state` must outlive Run().
template <typename State> [[nodiscard]] RuntimeHostCallbacks BindCallbacks(State &state) {
  RuntimeHostCallbacks out{};
  if constexpr (requires { &State::OnInit; }) {
    out.on_init = [&state](RuntimeHost &host) -> VoidResult { return state.OnInit(host); };
  }
  if constexpr (requires { &State::OnFixedUpdate; }) {
    out.on_fixed_update = [&state](RuntimeHost &host, f64 fixed_dt) {
      detail::RunHostHook(host, [&] { return state.OnFixedUpdate(host, fixed_dt); });
    };
  }
  if constexpr (requires { &State::OnUpdate; }) {
    out.on_update = [&state](RuntimeHost &host, const RuntimeFrameState &frame) {
      detail::RunHostHook(host, [&] { return state.OnUpdate(host, frame); });
    };
  }
  if constexpr (requires { &State::OnRender; }) {
    out.on_render = [&state](RuntimeHost &host, const RuntimeFrameState &frame) {
      detail::RunHostHook(host, [&] { return state.OnRender(host, frame); });
    };
  }
  if constexpr (requires { &State::OnEvent; }) {
    out.on_event = [&state](RuntimeHost &host, const RuntimeEvent &event) {
      detail::RunHostHook(host, [&] { return state.OnEvent(host, event); });
    };
  }
  if constexpr (requires { &State::OnResize; }) {
    out.on_resize = [&state](RuntimeHost &host, u32 width, u32 height) {
      detail::RunHostHook(host, [&] { return state.OnResize(host, width, height); });
    };
  }
  if constexpr (requires { &State::OnShutdown; }) {
    out.on_shutdown = [&state](RuntimeHost &host) {
      detail::RunHostHook(host, [&] { return state.OnShutdown(host); });
    };
  }
  return out;
}

} // namespace mosaic
