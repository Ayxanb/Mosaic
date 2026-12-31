# Debugging, Profiling & Troubleshooting

## 1. Logging & Crash Breadcrumbs

Headers: `<mosaic/base/logging.hpp>` (macros, categories, lifecycle, sinks, file rotation, level specs, breadcrumbs), `<mosaic/core/crash_reporter.hpp>`.

### Lifecycle and output

- `App::Create` initializes the logger unless something already has (for example the test runner), and shuts it down last in its teardown. Before `Initialize` and after `Shutdown`, lines are written synchronously to the console, so nothing is lost at startup.
- `RuntimeHost` writes each session to `UserDataDir(app_name)/logs/<app_name>.log` (`%LOCALAPPDATA%` on Windows, `$XDG_DATA_HOME` or `~/.local/share` on Linux), in every build configuration including shipping. `AppConfig::app_name` defaults to the host title. On startup the previous log is rotated to `<app_name>.log.1`, `.2`, `.3`. Set `RuntimeHostConfig::default_log_file = false` or `AppConfig::log_file` to change this.
- Each session begins with a banner: engine version, build config, git hash, compiler, OS, hardware threads, working directory, command line and log path.
- Line format: `[HH:MM:SS.mmm] [LEVEL] [thread] [Category] message`. Errors and fatals also get ` (file.cpp:123)`. Messages longer than 511 bytes end with `...[+N bytes]`.
- On Windows, lines also go to the debugger output window when a debugger is attached.
- The Vulkan pipeline cache lives at `UserDataDir(DeviceDesc::app_name)/cache/pipeline.gcache`; pass the host title as `app_name` to keep it beside the logs. Delete the file to force pipelines to recompile.
- Crash reports (written under `UserDataDir(app_name)/crashes` — minidumps on Windows, async-signal-safe crash logs with backtraces on POSIX; call `crash::InstallThreadStack()` on POSIX worker threads) include the last 64 lines from the lock-free breadcrumb ring (`ReadCrashBreadcrumbs`). The ring is safe to read in signal handlers.

```mermaid
flowchart LR
    C["MOSAIC_LOG_* call"] --> L{"category level allows it?"}
    L -->|no| X["arguments not evaluated"]
    L -->|yes| Q["queue"] --> T["logger thread"] --> S["console, log file, debugger"]
    Q --> B["breadcrumb ring, copied into crash dumps"]
```

### Categories and levels

Every log call names a category. Each module declares its own in a private header (`engine/src/<module>/<module>_log.hpp`, namespace `mosaic::logcat`):

```cpp
MOSAIC_LOG_CATEGORY(LogAudio, "Audio", ::mosaic::logging::Priority::Trace);
MOSAIC_LOG_WARN(logcat::LogAudio, "Audio engine init failed: {} ({}); continuing in silent mode", desc, code);
```

Your game declares its own category the same way:

```cpp
#include <mosaic/base/logging.hpp>

MOSAIC_LOG_CATEGORY(LogGame, "Game", ::mosaic::logging::Priority::Info);

void ReportWave(u32 wave, u32 enemies) {
  MOSAIC_LOG_INFO(LogGame, "Wave {} started with {} enemies", wave, enemies);
  if (enemies == 0u) {
    MOSAIC_LOG_EVERY_SEC(LogGame, ::mosaic::logging::Priority::Warning, 5, "Wave {} is empty", wave);
  }
}
```

- Change levels for a session with `--log=<spec>`, for example `--log=info,Rhi:debug,Audio:warn`. A bare level sets the global floor; `Category:level` sets one category. `--log-level=<level>` is the bare-level form. Unknown categories are rejected with the list of valid names. At runtime, call `logging::ApplyLevelSpec`.
- `MOSAIC_LOG_TRACE` and `MOSAIC_LOG_DEBUG` are compiled out of release builds. Disabled calls never evaluate their arguments.
- `MOSAIC_LOG_ONCE(cat, prio, ...)` logs the first time a call site is reached. `MOSAIC_LOG_EVERY_SEC(cat, prio, secs, ...)` rate-limits a call site. Use them for anything that can repeat every frame.
- `MOSAIC_LOG_TEXT(cat, prio, text)` passes already-formatted text (driver or OS messages) through unchanged.
- `MOSAIC_LOG_FATAL` never returns: it flushes, writes a crash dump when the crash reporter is installed, and aborts. `MOSAIC_CHECK` failures take the same path in every build. `MOSAIC_ASSERT` is the C `assert`, removed from release builds, and `MOSAIC_VERIFY` only logs and returns `false`.

### Where to log

Log where an error is **handled or dropped**, never where it is created. A function that returns `Result` does not also log the same failure; the caller decides whether it matters. A missing optional file, for example, is Debug at the consumer rather than an Error in the filesystem layer. Log lifecycle events at module boundaries (device selected, pack mounted, module loaded, shader reloaded), and never log per-frame at Info.

### Levels

| Level | Meaning |
|---|---|
| Fatal | The process cannot continue; it aborts. |
| Error | Something the user or game asked for failed, and a feature is now broken. |
| Warn | The engine degraded or used a fallback, but continues. |
| Info | Lifecycle events, about once per session or per load. |
| Debug | Per-asset or per-operation detail. |
| Trace | Per-frame detail. |

### Message style

1. Use the category for the subsystem; never put a `[Tag]` prefix in the text.
2. Shape: `<Action> failed for '<subject>': <reason> (<native code>)[; <consequence>]`, for example `Pipeline cache save failed for 'cache.bin': disk full (VK_ERROR_OUT_OF_HOST_MEMORY); next launch compiles pipelines from scratch`.
3. Start with a capital letter and leave off the trailing period.
4. Quote paths and IDs with single quotes.
5. Give native codes by name: `VkResultName`, `Win32ErrorText`, `ma_result_description`, `SDL_GetError`.
6. Say what the engine does next ("continuing without X", "using defaults").
7. Print entities as `{index}v{version}`.
8. Keep personal data out of messages.

## 2. Profiling

- **CPU Scopes (Tracy):** Enable `-DMOSAIC_ENABLE_TRACY=ON`, then instrument with `MOSAIC_PROFILE_ZONE()`, `MOSAIC_PROFILE_ZONE_N("name")`, `MOSAIC_PROFILE_ZONE_NC("name", color)`, `MOSAIC_PROFILE_SCOPE("name")`, `MOSAIC_PROFILE_FRAME()`, `MOSAIC_PROFILE_PLOT("name", value)`, and `MOSAIC_PROFILE_MESSAGE(text, len)` (`<mosaic/core/profiler.hpp>`; zone/plot names must have static lifetime). Compiles to zero-cost no-ops when `MOSAIC_ENABLE_TRACY=OFF`.
- **Frame Metrics:** `<mosaic/stats/frame_stats.hpp>` provides `FrameTimeHistory` (`p50`, `p95`, `p99`, budget overruns).
- **GPU Pass Timestamps:** Enable `RenderContextConfig::enable_gpu_profiler = true` and read `render_ctx.LastGpuTimings()`; they are a few frames old, and `LastGpuTimingsFrame()` tells which frame they measured. `LastPresentMs()` is the time that `EndFrame` waited to present. Use `mosaic::gfx::ScopedGpuTimestamp` (`<mosaic/gfx/rhi_pass_utils.hpp>`) strictly outside `BeginRendering` / `EndRendering`.

### Recipe: find slow frames

`FrameTimeHistory` needs no profiler build. Push one sample per frame and print percentiles now and then; averages hide the spikes that players notice.

```cpp
#include <mosaic/base/logging.hpp>
#include <mosaic/core/profiler.hpp>
#include <mosaic/stats/frame_stats.hpp>

MOSAIC_LOG_CATEGORY(LogPerf, "Perf", ::mosaic::logging::Priority::Info);

void TrackFrame(mosaic::stats::FrameTimeHistory &history, u64 frame_index, f64 frame_dt) {
  MOSAIC_PROFILE_SCOPE("TrackFrame");
  history.PushFrameMs(static_cast<f32>(frame_dt * 1000.0), 16.6f);
  const auto p = history.ComputePercentiles();
  if (frame_index % 120u == 0u) { /* percentiles cover the last 240 frames */
    MOSAIC_LOG_INFO(LogPerf, "p50 {} ms, p99 {} ms, {} over budget", p.p50_ms, p.p99_ms,
             p.budget_overruns);
  }
}
```

Work from the outside in:

```mermaid
flowchart TD
    A["p99 over budget"] --> B{"GPU timings near the frame time?"}
    B -->|yes| C["GPU bound: RenderDoc capture, fewer or cheaper passes"]
    B -->|no| D["CPU bound: Tracy zones"]
    D --> E["rerun with --mosaic-serial to see each system alone"]
```

## 3. RenderDoc Frame Captures

Header: `<mosaic/rhi/renderdoc_hook.hpp>`.
`--capture-frame <N>` sets `App::CaptureFrame()`. Your render code compares it with the frame index, as `examples/fps_sample/` does, when launched under RenderDoc.
On that frame, pass the attached `RenderDocHook` to `RenderContext::EndFrame(device, frame, &hook)`; the capture spans recording, submit, and present. Code that records outside `RenderContext` wraps the frame in `ScopedFrameCapture`.

## 4. Sanitizers & Validation

- **Vulkan Validation:** Set `rhi::DeviceDesc::validation = true` during debug runs to catch barrier, layout, and timestamp errors. The samples turn it on in debug builds only.
- **AddressSanitizer + UBSan (Linux):**
  ```bash
  python3 scripts/verify.py --preset linux-clang-asan-ubsan
  ```
- **ThreadSanitizer (Linux):**
  ```bash
  python3 scripts/verify.py --preset linux-clang-tsan
  ```
- **Deterministic Single-Threaded Debugging:** Pass `--mosaic-serial` to any `RuntimeHost` / `App` binary to force `worker_threads = 0`.

## 5. Common Errors & Pitfalls

| Symptom | Likely Cause | Fix |
|---|---|---|
| `MountEngineDefaults()` fails | Working directory or executable moved away from `content/engine/` | Ensure `content/engine/pack.json` and compiled `assets/shaders/*.spv` sit beside `bin/` or pass `argv[0]` |
| Compile error: missing `world_renderer.hpp` / `scene_renderer.hpp` | Following outdated pre-refactor snippets | Use `RenderContext` + `GpuScene` + composable passes ([Hello 3D](../getting-started/hello-3d.md)) |
| Inverted raycast / geometry missing behind camera | Hand-rolled OpenGL projection instead of Reverse-Z | Always use `ReverseZPerspective()`, `ReverseZOrtho()`, and `ScreenPointToRay()` |
| Validation error: timestamp inside render pass | `BeginTimestamp` called between `BeginRendering` and `EndRendering` | Move `ScopedGpuTimestamp` outside dynamic rendering scopes |
| Physics entity snaps back after setting `TransformComponent` | Direct write overwritten by `BeginFixedStep` | Call `physics_scene.Teleport(world, entity, pos, rot)` |
| Crash or assertion inside `Query` iteration | Adding/removing components while iterating | Defer mutations with `ecs::CommandBuffer` |
| Shutdown validation errors / use-after-free | Wrong teardown order | Call `render_ctx.WaitIdle(*rhi)` → `rhi->CollectGarbage()` → destroy passes/buffers/textures/`GpuScene`/`RenderContext` → `rhi.reset()` |
| `check_comments.py` fails | Assistant name, session/workstream tag, or bare `TODO` in a comment | Describe the code instead, or track the work as `TODO(#123)` |
| `check_tree_hygiene.py` reports the SLOC ceiling | First-party `engine/` code (without comments and blanks) exceeded the budget in [AGENTS.md](../../AGENTS.md) | Remove dead/duplicate code before adding new helpers |
