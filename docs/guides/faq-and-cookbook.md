# FAQ & Cookbook

## Questions

**Is there an editor?** Yes. Mosaic includes a first-party desktop editor in [`editor/`](../../editor/README.md) (workspaces, themes and Theme Studio, command palette, 3D viewport with gizmos and picking, outliner, reflection-driven inspector, asset browser, Lookdev material graph, animation graph, behavior tree viewer, profiler, console, Play-in-Editor, and hot-reloadable C++ game code). It builds strictly against the public Mosaic SDK so the core engine library (`engine/`) stays editor-free.

**Is there networking?** Not yet—built-in transport and state replication are planned for a future release (see [Roadmap](../ROADMAP.md)). Today, headless presets (`win-mingw-headless`, `linux-gcc14-headless`) and `examples/dedicated_server` provide the server simulation loop, spatial interest queries, CVars, and hot-reloadable rules while you bring your own transport layer.

**Is there a scripting language?** No, by design. Mosaic is pure C++23 with zero embedded scripting VMs ([Manifesto](../MANIFESTO.md) Axiom #7): gameplay code uses C++23 modules with development hot-reload (`ShadowCopyModuleLoader`), and mods/content use `.zip` packs + `pack.json` + RFC 7396 JSON Merge Patch. For the full inventory of what is supported today vs. planned or out of scope, see [What Mosaic Currently Supports](../reference/capabilities.md) and [what Mosaic does not do](../getting-started/mental-model.md#what-mosaic-does-not-do).

**The program fails with "Failed to locate default engine Pack #0".** `MountEngineDefaults` needs `content/engine/` next to the executable or under the current directory. Pass `argv[0]`, and in your own project copy it after building; see [Install & Build](../getting-started/install-and-build.md#2-your-games-cmakeliststxt).

**The program stops at startup on an older GPU.** Graphical builds require Vulkan 1.4 SDK headers to compile, and at run time the renderer needs a Vulkan 1.3 or newer GPU/driver with a specific feature set (using Vulkan 1.4 features when present); see [platform and GPU support](../getting-started/install-and-build.md#platform-and-gpu-support). The log names what failed.

**Where are the logs?** For `RuntimeHost` programs, `logs/<app_name>.log` in the user data directory: under `%LOCALAPPDATA%` on Windows and `$XDG_DATA_HOME` or `~/.local/share` on Linux.

**I moved an entity and nothing changed.** Write `TransformComponent` and set `dirty = true`. World matrices are updated by `mosaic::world::UpdateTransforms`.

**A physics body jumps back to where it was.** The simulation owns it. Move it with `physics::Scene::Teleport`.

**The program aborts when I add a component.** `World::Add` requires that the entity does not have it yet; `World::Set` adds or replaces.

**My program crashes while iterating a query.** Do not create, destroy, add or remove while iterating. Record into a `CommandBuffer` and flush afterwards; see [ECS & Scene](ecs-and-scene.md).

**My jobs all run on one thread.** The job system starts only when `AppConfig::worker_threads` is above zero; see [Memory & Threading](memory-and-threading.md#2-the-job-system).

**Is it a race?** Run with `--mosaic-serial`. If the problem goes away, check the `reads` and `writes` your systems declare, then try the `linux-clang-tsan` preset.

**A mod's JSON change is ignored.** Read the file with `ResolvePatchedJson`, not `ReadText`, and check that the mod uses the same virtual path and ranks higher (a higher `load_order`, or a dependency on the pack it patches); see [Assets & Modding](assets-and-modding.md#3-rfc-7396-json-merge-patch-composition).

**Can I use exceptions, `dynamic_cast` or `typeid`?** Not in engine code, which is built with `-fno-exceptions -fno-rtti`. Return `Result<T>`.

## Command-line flags

| Flag | Effect |
|---|---|
| `--headless` | no window |
| `--width`, `--height` | window size |
| `--max-frames N` | exit after `N` frames |
| `--fixed-dt S` | fixed step length in seconds |
| `--target-fps N` | frame rate cap; `0` removes it |
| `--log=SPEC`, `--log-level=LEVEL` | log verbosity, for example `--log=info,Audio:warn` |
| `--mosaic-serial` | no worker threads, systems one at a time |
| `--dump-graphs` | logs the stage order and sets `App::DumpGraphs()` for your renderer's frame graph |
| `--capture-frame N` | sets `App::CaptureFrame()`; the 3D samples use it for a RenderDoc capture |

`RuntimeHost` and `App` read these from the `argv` you pass them. A graphical program still needs its renderer code to cope with `--headless`.

## Cookbook

| I want to | Recipe |
|---|---|
| Run a server loop | [Hello Headless](../getting-started/hello-headless.md#3-a-server-loop-with-entities) |
| Draw sprites and buttons | [Hello 2D](../getting-started/hello-2d.md) |
| Write a system that destroys entities | [ECS & Scene](ecs-and-scene.md) |
| Spawn prefabs and save the world | [ECS & Scene](ecs-and-scene.md#recipe-register-a-component-spawn-a-prefab-save-and-load) |
| Ship a mod | [Assets & Modding](assets-and-modding.md#worked-example-the-fps-overdrive-mod) |
| Drop physics objects | [Gameplay Subsystems](gameplay-subsystems.md#recipe-drop-a-crate-onto-a-floor) |
| Blend animations | [Gameplay Subsystems](gameplay-subsystems.md#recipe-blend-idle-walk-and-run-by-speed) |
| Find slow frames | [Debugging & Profiling](debugging-and-profiling.md#recipe-find-slow-frames) |

### Write a save file safely

`UserDataDir` gives a writable per-user folder, and `WriteFileAtomic` replaces the file in one step, so a crash cannot leave half a save.

```cpp
#include <span>
#include <string>
#include <vector>

#include <mosaic/ecs/world.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/serialize/world_serializer.hpp>
#include <mosaic/serialize/type_registry.hpp>

mosaic::VoidResult SaveGame(const mosaic::ecs::World &world,
                           const mosaic::serialize::TypeRegistry &types) {
  const std::string root = mosaic::platform::fs::UserDataDir("MyGame");
  if (root.empty()) {
    return std::unexpected(
        mosaic::Error{mosaic::ErrorCategory::IoFailure, "No user data directory"});
  }
  std::vector<u8> bytes;
  mosaic::serialize::SaveWorldToBlob(world, types, bytes);
  const std::string path = root + "/save.mosw";
  return mosaic::platform::fs::WriteFileAtomic(path, std::as_bytes(std::span(bytes)));
}
```
