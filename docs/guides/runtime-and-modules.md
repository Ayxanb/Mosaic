# Runtime & Modules

How a Mosaic program runs: who owns what, what happens in each frame, how engine and game modules are switched on, and how native code is reloaded while the program runs.

## 1. Ownership

One process runs one `App`, and every object has an explicit owner that destroys it in reverse order. There are no hidden singletons ([MANIFESTO.md](../MANIFESTO.md), Axiom 3).

```mermaid
flowchart TD
    Main["main()"] --> State["your state: Assets, EcsRuntime, RhiDevice, RenderContext, ..."]
    Main --> Host["RuntimeHost: window, events, clock"]
    Host --> App["App"]
    App --> Sched["MainSchedule: stages and systems"]
    App --> Services["services and resources"]
    App --> Arena["frame allocator and job system"]
```

`RuntimeHost` (`<mosaic/app/runtime_host.hpp>`) creates the `App` (`<mosaic/app/app.hpp>`). Your graphics and gameplay objects belong to your program. Destroy them in `on_shutdown`, while the `App` and the window still exist.

## 2. The host timeline

`RuntimeHost::Run(cfg, callbacks, argc, argv)` does this:

1. Starts the platform and events, reads the command line (when `cfg.parse_cli` is `true`) and applies the log levels.
2. `App::Create(cfg.app_config)`: starts logging, opens the session log file, installs the crash handler, initializes the `FrameAllocator`, starts the `mosaic::jobsystem` (when `worker_threads > 0` and not in serial mode), and provides a `cvar::CVarRegistry`. The registry starts empty: a module or game registers the variables it reads (`examples/dedicated_server` registers two and loads overrides from a JSON file).
3. Opens the window, unless `cfg.headless` is set.
4. Calls `on_init`.
5. Runs frames until exit is requested or `cfg.max_frames` is reached.
6. Calls `on_shutdown`, shuts down the `App`, closes the window and stops the platform.

`on_shutdown` also runs when `on_init` fails, so it must cope with a half-built state.

`BindCallbacks(state)` fills in the callbacks from the methods `state` has (`OnInit`, `OnFixedUpdate`, `OnUpdate`, `OnRender`, `OnEvent`, `OnResize`, `OnShutdown`). A method that returns `VoidResult` ends the loop on an error, and `Run` returns it. See `examples/hello_2d/src/main.cpp`.

```mermaid
flowchart TD
    A["Poll window events: on_event, on_resize"] --> B["Stage Input"]
    B --> C{"fixed step due?"}
    C -- yes --> D["Stages PreUpdate, Physics, Update"]
    D --> E["on_fixed_update(fixed_dt)"]
    E --> C
    C -- no --> F["Stage FrameUpdate, alpha is set"]
    F --> G["on_update(frame)"]
    G --> H["Stages Render, Present"]
    H --> I["on_render(frame)"]
    I --> J["Frame pacing to target_fps"]
```

Things to know:

- A frame has zero, one or several fixed steps. `cfg.fixed_dt` is the step length, `max_frame_dt` limits how much time one frame may add, and `max_substeps` limits the catch-up. Time beyond the limit is dropped.
- Put simulation in fixed steps, and input handling and camera work in `on_update`. `frame.alpha` (also `app.FixedAlpha()`) is how far you are between two steps, for interpolation.
- With `headless`, no events or input are polled and every frame advances by exactly `fixed_dt`, not by wall time.
- `host.RequestExit(code)` skips the rest of the frame. `Run` does not turn the code into an error; return `host.ExitCode()` from `main`.
- A scheduled system that returns an error ends the loop, and `Run` returns that error.

Each stage declares a `StageCadence` (`FrameBegin`, `Fixed`, `Frame`, `Render`) that decides when the host runs it. The standard stages exist once something calls `RegisterRealtimeStages`, which the engine modules do. You can add systems of your own:

```cpp
#include <mosaic/app/app.hpp>

mosaic::VoidResult AddTickSystem(mosaic::App &app, u64 &ticks) {
  MOSAIC_TRY(mosaic::RegisterRealtimeStages(app.MainSchedule()));
  return app.MainSchedule().AddSystem("Update", "game.tick",
                                      [&ticks](mosaic::App &) -> mosaic::VoidResult {
                                        ++ticks;
                                        return {};
                                      });
}
```

Set `cfg.auto_step_schedule = false` to step the schedule yourself with `app.StepFixed(dt)` or `app.RunStages(cadence, dt)`. Without a host, `App::Create` plus `StepFixed` is the whole loop; see [Hello Headless](../getting-started/hello-headless.md).

## 3. Command-line flags

`ParseRuntimeHostCliArgs` and `ParseAppCliArgs` ignore flags they do not know, so your game can add its own.

| Flag | Effect |
|---|---|
| `--headless` | Run without a window |
| `--width <px>`, `--height <px>` | Window size |
| `--max-frames <n>` | Exit after `n` frames, for smoke tests |
| `--fixed-dt <sec>` | Fixed step length |
| `--target-fps <fps>` | Frame pacing limit, `0` for none |
| `--log <spec>` | Levels such as `info,Rhi:debug,Audio:warn`; restored on exit |
| `--log-level <level>` | `trace`, `debug`, `info`, `warn`/`warning`, `error` or `fatal` |
| `--mosaic-serial` | No worker threads, for deterministic debugging |
| `--dump-graphs` | Logs the schedule's stage order, and the frame graph each time it changes. The renderer passes `App::DumpGraphs()` to `RenderContextConfig::frame_graph`, as every sample with a `RenderContext` does |
| `--capture-frame <n>` | Sets `App::CaptureFrame()`; the 3D samples use it for a [RenderDoc capture](debugging-and-profiling.md#3-renderdoc-frame-captures) |

Flags with a value also accept `--flag=value`.

## 4. Services and resources

The `App` holds one object per C++ type. Systems and modules find each other through it.

| Call | Who owns the object |
|---|---|
| `app.Provide<T>(&object)` | You. It must outlive the `App` or be removed with `Unprovide<T>()` |
| `app.EmplaceResource<T>(args...)` | The `App`. Destroyed in reverse order of registration |
| `app.Query<T>()` | Looks up `T`; `nullptr` when absent |
| `app.RemoveResource<T>()`, `app.Unprovide<T>()` | Removes it early |

Registering a type twice is an error. `App` is not thread-safe: systems running in parallel may read services but must not add or remove them.

## 5. Modules

A module (`<mosaic/modules/module.hpp>`) is a named unit that can be switched on and off. A `ModuleDesc` holds its `id`, `version`, accepted `host_api` range, toolchain hash, `deps`, `conflicts`, `load_order` and two hooks, `activate` and `deactivate`.

```cpp
#include <array>

#include <mosaic/app/app.hpp>
#include <mosaic/modules/module.hpp>

struct Score {
  u32 points = 0u;
};

mosaic::VoidResult ActivateScore(mosaic::App &app) {
  MOSAIC_TRY(mosaic::RegisterRealtimeStages(app.MainSchedule()));
  MOSAIC_TRY(app.EmplaceResource<Score>());
  auto added = app.MainSchedule().AddSystem("Update", "game.score",
                                            [](mosaic::App &a) -> mosaic::VoidResult {
                                              ++a.Query<Score>()->points;
                                              return {};
                                            });
  if (!added) {
    app.RemoveResource<Score>(); /* a failed activate undoes its own work */
  }
  return added;
}

mosaic::VoidResult DeactivateScore(mosaic::App &app) {
  auto removed = app.MainSchedule().RemoveSystem("Update", "game.score");
  app.RemoveResource<Score>();
  return removed;
}

mosaic::ModuleDesc MakeScoreModuleDesc() {
  return {.id = "game.score",
          .version = {1, 0, 0},
          .host_api = mosaic::HostApiRange(),
          .activate = &ActivateScore,
          .deactivate = &DeactivateScore};
}

mosaic::VoidResult Start(mosaic::App &app, mosaic::ModuleManager &modules) {
  const std::array<mosaic::ModuleDesc, 1> catalog = {MakeScoreModuleDesc()};
  return modules.ActivateModules(app, catalog);
}
```

- `ResolveModuleGraph(catalog, roots, host_api)` only checks and orders: ids, versions, conflicts, cycles and the toolchain hash. It changes nothing.
- `ModuleManager::Activate(app, plan)` activates in dependency order. If one module fails, those before it are deactivated in reverse order and the first error is returned.
- `ModuleManager::DeactivateAll(app)` tears down in reverse order. The destructor does not, so call it in `on_shutdown`.
- Hooks run inside a `ModuleScope`, so `CurrentModuleId()` names the module in both.

The engine's gameplay subsystems are modules too: `mosaic::<domain>::Make*ModuleDesc()` in `<mosaic/<domain>/module.hpp>`, for `input`, `physics`, `audio`, `animation` and `ai`. Provide an `EcsRuntime` (and, where needed, `Assets`) on the `App` before activating them; see [Gameplay Subsystems](gameplay-subsystems.md#turning-a-module-on).

### Activation and rollback

```mermaid
stateDiagram-v2
    [*] --> Inactive
    Inactive --> Resolved: graph is valid
    Resolved --> Activating: start in dependency order
    Activating --> Active: every module started
    Activating --> RollingBack: module k failed
    RollingBack --> Inactive: stop k-1 down to 0
    Active --> Inactive: stop in reverse order
```

## 6. Hot reload

Mosaic has no scripting language. During development you can rebuild a shared library of C++ code and swap it into the running program with `mosaic::ShadowCopyModuleLoader` (`<mosaic/modules/hot_reload.hpp>`). Shipping builds link everything statically.

```mermaid
sequenceDiagram
    participant Loader
    participant Old as old library
    participant New as new library
    Loader->>New: load a copy, check entry point and ABI hash
    Loader->>Old: on_unload, returns a state string
    Loader->>Loader: remove the old registrations
    Loader->>New: on_load(state)
    alt success
        Loader->>Old: unmap
    else failure
        Loader->>Old: on_load(state) again
    end
```

The loader copies `foo.dll` (and `foo.pdb` when present) to `foo.hot.<tag>.*` next to it, so the build can overwrite the original. A failed reload leaves the old build running and returns the error. The path of the `.pdb` embedded in the DLL is not rewritten, so a debugger may still lock the original.

### The module side

A library exports one function. The example adds a component and keeps it across reloads:

```cpp
#include <string>
#include <string_view>

#include <mosaic/app/app.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/serialize/type_registry.hpp>

struct Health {
  i32 value = 100;
};

MOSAIC_REFLECT_BEGIN(Health)
MOSAIC_REFLECT_FIELD(value)
MOSAIC_REFLECT_END()

namespace {

u32 Revision() noexcept { return 1u; }

mosaic::VoidResult OnLoad(mosaic::App &app, std::string_view restored_state) {
  auto *runtime = app.Query<mosaic::ecs::EcsRuntime>();
  auto *types = app.Query<mosaic::serialize::TypeRegistry>();
  MOSAIC_TRY(types->Register<Health>("game.health", "Health", "Game"));
  if (restored_state.empty()) { /* first load only */
    auto &world = runtime->GetWorld();
    world.Add<Health>(world.Create());
  }
  return {};
}

mosaic::Result<std::string> OnUnload(mosaic::App &) {
  return std::string("loaded"); /* non-empty, so the next on_load knows it is a reload */
}

} /* namespace */

extern "C" MOSAIC_HOT_RELOAD_EXPORT mosaic::HotReloadEntry mosaic_hot_reload_query() noexcept {
  return {.abi_hash = mosaic::kToolchainAbiHash,
          .get_revision = &Revision,
          .on_load = &OnLoad,
          .on_unload = &OnUnload};
}
```

`restored_state` is whatever the previous `on_unload` returned. It is empty on the first load, and also after a reload if `on_unload` is null or returns an empty string.

### The host side

`mosaic::serialize::BindEcsHotReload` (`<mosaic/serialize/hot_reload_binding.hpp>`) moves ECS state across the swap. Bind it before the first load:

```cpp
#include <mosaic/app/app.hpp>
#include <mosaic/modules/hot_reload.hpp>
#include <mosaic/serialize/hot_reload_binding.hpp>

mosaic::VoidResult LoadGame(mosaic::App &app, mosaic::ecs::EcsRuntime &runtime,
                           mosaic::serialize::TypeRegistry &types,
                           mosaic::ShadowCopyModuleLoader &loader) {
  const mosaic::ModuleId id = app.AllocateModuleId();
  MOSAIC_TRY(mosaic::serialize::BindEcsHotReload(loader, runtime, types, id));
  return loader.LoadOrReload("game.dll", &app);
}
```

Call `LoadOrReload` again, between steps and on the thread that steps the `App`, after you rebuild. Call `loader.Unload(&app)` before the runtime, the type registry or the `App` are destroyed; a loader destroyed without it leaves the library mapped. `runtime` and `types` must also be `Provide()`d on the `App` so the module can find them.

### What survives a reload

Entities, and components owned by the host or other modules, are not touched.

| The module registers | With | Across a reload |
|---|---|---|
| Component types | `types->Register<T>(...)` | Values are saved by field name and restored onto the same entities. New fields take their defaults; removed fields and types are dropped. A type without `REFLECT` fields comes back default-constructed |
| Systems | `runtime->RegisterSystem(...)` | Removed, then registered again by the new build |
| Resources | `runtime->Resources().Add<T>(mosaic::CurrentModuleId(), ...)` | Destroyed with the old build |
| World lifecycle hooks | `world.RegisterOnComponentAdded<T>(...)` | Removed with the old build |

What does **not** survive on its own:

- Anything in static or global variables of the library.
- Resources the module owns. Put what must survive into the state string.
- Pointers into the library held elsewhere: `App` resources and services, schedule systems, event subscriptions, resources registered as engine-owned. `on_unload` must release them. If `on_unload` returns an error, it must have released nothing, and the reload is aborted. Where there is nothing to abort (`Unload`, or a failed load), the library stays mapped.

A reload is refused while a query is iterating, and when the module's code manages live components of a type that is not in the `TypeRegistry`. Register every component type a module may add.

### Linking a module

The engine must exist once per process. With the static engine build, a module compiles against the engine headers and definitions but **must not link the engine libraries**: each copy would have its own component ids, module ids, job system and logger. So the host links the engine libraries whole and exports its symbols, and the module links against the host executable.

`cmake/HotReload.cmake` is the working setup: `ENABLE_EXPORTS`, `WHOLE_ARCHIVE`, `--export-all-symbols` on MinGW, and `-fno-gnu-unique` for GCC modules.

With `MOSAIC_LINK_MODE=SHARED` none of this is needed: the module links the engine libraries like any other target. The installed SDK has no helper for the static layout.

`examples/dedicated_server` keeps its game rules in such a module: run it with `--rules <path to mosaic_server_rules>`, then change `src/rules.cpp` and rebuild that target while it runs.
