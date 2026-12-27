# Hello Headless

This tutorial runs Mosaic with no window, GPU or audio device: the shape of a dedicated server or a simulation tool. It takes two steps. First you build and run the smallest possible program, then you grow it into a server loop with entities.

Read [the mental model](mental-model.md) first if `App`, `Schedule` or `Result<T>` are new to you.

## 1. Build and run the example

The headless presets build no graphics modules, so you need no Vulkan SDK, SDL3 or Slang.

```powershell
# Windows
python scripts/verify.py --build-only --preset win-mingw-headless --target mosaic_headless
./build/win-mingw-headless/bin/mosaic_headless.exe
```

```bash
# Linux
python3 scripts/verify.py --build-only --preset linux-gcc14-headless --target mosaic_headless
./build/linux-gcc14-headless/bin/mosaic_headless
```

The program logs a few lines and exits with code `0`. The `mosaic_headless` target exists only when `MOSAIC_ENABLE_GFX=OFF`, which the two headless presets set.

## 2. What the program does

This is the whole of `examples/headless/main.cpp`:

<!-- excerpt: examples/headless/main.cpp -->
```cpp
#include <mosaic/app/app.hpp>
int main() {
  mosaic::AppConfig cfg{};
  cfg.serial_mode = true;
  auto app = mosaic::App::Create(cfg);
  if (!app || !app->MainSchedule().Compile())
    return 1;
  if (!app->StepFixed(1.0 / 60.0))
    return 2;
  return app->Shutdown() ? 0 : 3;
}
```

1. `AppConfig::serial_mode` keeps all work on the calling thread.
2. `App::Create` returns `Result<App>`: an `App`, or an `Error` saying why it could not be built.
3. `Compile()` orders the stages of the schedule. This one is empty.
4. `StepFixed` runs every stage once, as one frame of `1/60` seconds.
5. `Shutdown()` releases what the `App` owns, in reverse order.

The program links only `mosaic::app`.

## 3. A server loop with entities

A real server wants a fixed-rate loop, command-line flags and a world. `RuntimeHost` provides the loop and the flags, and `ecs::EcsRuntime` provides the world and runs systems on the host's schedule. Save this as `main.cpp` in your own project:

```cpp
#include <memory>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>

struct Velocity {
  f32 vx = 0.0f;
};

class MoveSystem final : public mosaic::ecs::System {
public:
  [[nodiscard]] mosaic::ecs::SystemDescription Describe() const override {
    mosaic::ecs::SystemDescription desc;
    desc.name = "game.move";
    desc.phase = mosaic::ecs::SystemPhase::Update;
    desc.reads = mosaic::ecs::ComponentIds<Velocity>();
    desc.writes = mosaic::ecs::ComponentIds<mosaic::ecs::TransformComponent>();
    return desc;
  }

  void Execute(mosaic::ecs::SystemContext &ctx) override {
    for (auto [entity, transform, velocity] :
         ctx.world->View<mosaic::ecs::TransformComponent, const Velocity>()) {
      transform.position.x += velocity.vx * ctx.dt;
      transform.dirty = true;
    }
  }
};

int main(int argc, char **argv) {
  mosaic::RuntimeHostConfig cfg{};
  cfg.title = "MyHeadlessServer";
  cfg.headless = true;
  cfg.max_frames = 120u;

  mosaic::ecs::EcsRuntime ecs{};
  mosaic::RuntimeHostCallbacks callbacks{};
  callbacks.on_init = [&ecs](mosaic::RuntimeHost &host) -> mosaic::VoidResult {
    auto &world = ecs.GetWorld();
    const auto ship = world.Create();
    mosaic::ecs::AddTransform(world, ship);
    world.Add<Velocity>(ship).vx = 2.0f;

    MOSAIC_TRY(ecs.RegisterSystem(std::make_unique<MoveSystem>()));
    return ecs.AttachTo(host.GetApp());
  };

  mosaic::RuntimeHost host;
  if (auto run = host.Run(cfg, std::move(callbacks), argc, argv); !run) {
    return 1;
  }
  return host.ExitCode();
}
```

Link it against `mosaic::app` and `mosaic::ecs`. [Install & Build](install-and-build.md#use-mosaic-from-your-own-project) shows the CMake project around it.

- In headless mode every frame advances exactly `fixed_dt` (default `1/60` s) without waiting for the wall clock, so `max_frames = 120` simulates two seconds as fast as the machine allows. Set `cfg.target_fps = 60.0` for a real-time server, and `max_frames = 0` to run until something calls `host.RequestExit()`.
- `reads` and `writes` tell the scheduler which systems may run at the same time.
- Writing `TransformComponent` needs `dirty = true`; see [ECS & Scene](../guides/ecs-and-scene.md).
- No worker threads start unless you ask for them with `cfg.app_config.worker_threads`; see [Memory & Threading](../guides/memory-and-threading.md).
- `RuntimeHost` reads flags such as `--max-frames`, `--fixed-dt`, `--target-fps` and `--log-level` from `argv`.

## Next steps

- [ECS & Scene](../guides/ecs-and-scene.md): queries, command buffers, prefabs and saving the world.
- [Runtime & Modules](../guides/runtime-and-modules.md): the host callbacks and the module system.
