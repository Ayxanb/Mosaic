# The Mental Model

Five minutes on how Mosaic fits together, before any tutorial.

## The shape of a program

Your game is an ordinary C++ program that links only the modules it uses. You own `main()`. A `RuntimeHost` runs the loop and calls your callbacks, and it owns an `App`.

```mermaid
flowchart TD
    Main["your main()"] --> Host["RuntimeHost: window, events, fixed timestep"]
    Host --> App["App: schedule, services, frame memory"]
    Main --> Ecs["ecs::EcsRuntime: World and systems"]
    Main --> Assets["Assets: mounted packs"]
    Main --> Gfx["RhiDevice and renderer (graphical builds only)"]
    Ecs -. "AttachTo(app)" .-> App
```

A frame runs in this order:

```mermaid
flowchart LR
    E["window events, on_event, on_resize"] --> B["FrameBegin stages"]
    B --> F["for each fixed step: Fixed stages, then on_fixed_update"]
    F --> S["Frame stages"]
    S --> U["on_update"]
    U --> R["Render stages"]
    R --> D["on_render"]
```

Simulation belongs in the fixed steps, which always see the same `fixed_dt`. A frame may run zero, one or several of them. Rendering happens once per frame and can blend between the last two states with `RuntimeFrameState::alpha`.

## Vocabulary

Mosaic uses nine words consistently ([MANIFESTO.md](../MANIFESTO.md)). This is where each lives in the code.

| Word | Meaning | C++ |
|---|---|---|
| **App** | The explicit runtime instance | `mosaic::App` (`<mosaic/app/app.hpp>`) |
| **Module** | A unit of capability that can be activated and deactivated | `mosaic::ModuleDesc`, `mosaic::ModuleManager` (`<mosaic/modules/module.hpp>`) |
| **World** | Entities and their components | `mosaic::ecs::World` (`<mosaic/ecs/world.hpp>`) |
| **Schedule** | Ordered stages of work | `mosaic::Schedule` (`<mosaic/app/schedule.hpp>`); ECS systems inside it run on `ecs::SystemScheduler` |
| **Pass** | One unit of GPU work with declared reads and writes | declared in `mosaic::gfx::FrameGraph` (`<mosaic/gfx/frame_graph.hpp>`) |
| **Pack** | A content directory or `.zip` with a `pack.json` | `mosaic::PackManifest` (`<mosaic/assets/pack_manifest.hpp>`), `mosaic::ZipPack` |
| **Patch** | A JSON Merge Patch from a higher pack | applied by `mosaic::Assets::ResolvePatchedJson` |
| **Assets** | The virtual file system over all packs | `mosaic::Assets` (`<mosaic/assets/assets.hpp>`) |
| **Scene** | Entities and hierarchy loaded from data | `mosaic::scene::InstantiateScene`, `mosaic::scene::PrefabRegistry` |

Nothing is a global singleton that you reach for: you create these objects and pass them to what needs them. There is one active `App` per process.

## Coordinates, angles and depth

| Topic | Rule |
|---|---|
| Axes | Right-handed: `+X` right, `+Y` up, `-Z` forward |
| Angles | Radians everywhere. Use `glm::radians` to write degrees |
| Camera | Yaw and pitch of zero look along `-Z`; positive yaw turns left |
| Quaternions | `glm::quat(w, x, y, z)`, `w` first |
| Models | glTF data is `+Y` up, counter-clockwise front faces, top-left UV origin. Characters face `+Z`, so turn them by `pi` when drawing |
| Depth | Reverse-Z in `[0, 1]`: near is `1.0`, far is `0.0`, clear depth is `0.0`, "closer" is `GREATER` |
| Projections | Always `ReverseZPerspective` or `ReverseZOrtho` (`<mosaic/gfx_3d/depth_convention.hpp>`); do not build your own |
| Picking | `ScreenPointToRay` takes pixels with a top-left origin |

## Errors in three tools

Mosaic is compiled without C++ exceptions and RTTI.

**1. `Result<T>` for things that can fail at run time**, such as a missing file or a lost device. `Result<T>` is `std::expected<T, mosaic::Error>` and `VoidResult` is the same for functions that return nothing. An `Error` has a `category`, a `message` and the source `location`.

**2. `MOSAIC_TRY` to pass an error up.** `MOSAIC_TRY(expr)` returns from the current function if `expr` failed. `MOSAIC_TRY_ASSIGN(lhs, expr)` also unwraps the value.

```cpp
#include <string>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/json.hpp>

mosaic::Result<std::string> ReadLevelName(const mosaic::Assets &assets) {
  MOSAIC_TRY_ASSIGN(const std::string text, assets.ReadText("data/level.json"));
  auto parsed = mosaic::JsonValue::Parse(text);
  if (!parsed) {
    return std::unexpected(std::move(parsed.error()).WithContext("data/level.json"));
  }
  const auto name = parsed->Find("name");
  if (!name) {
    return std::unexpected(
        mosaic::Error{mosaic::ErrorCategory::ParseFailure, "data/level.json has no 'name'"});
  }
  MOSAIC_TRY_ASSIGN(const std::string_view value, name->AsString());
  return std::string(value);
}
```

`MOSAIC_TRY_ASSIGN` expands to more than one statement, so do not use it as the body of an `if` without braces.

**3. Assertions for programmer mistakes**, which are not errors to handle.

| Macro | In release builds | On failure |
|---|---|---|
| `MOSAIC_ASSERT(cond, msg)` | removed (when `NDEBUG` is set) | the C `assert` aborts |
| `MOSAIC_CHECK(cond, msg)` | kept | logs, writes a crash dump if the reporter is installed, aborts |
| `MOSAIC_VERIFY(cond, msg)` | kept | logs an error and evaluates to `false` so you can fall back |

## What Mosaic does not do

Know this before you build on it.

- **No editor inside the engine library.** The engine itself stays editor-free; a separate companion desktop editor built strictly against the public Mosaic SDK lives in [`editor/`](../../editor/README.md).
- **No networking.** Headless builds suit servers, but transport and replication are yours.
- **No scripting language.** Gameplay is C++; data packs change data only.
- **One graphics API.** The renderer runs on Vulkan, plus a Null backend that draws nothing. `mosaic-cook` can emit DXIL and Metal shader code, but no engine backend consumes it.
- **Windows and Linux only.** There are no console or mobile ports, and macOS is neither built in CI nor supported.
- **Version 0.2.0, before 1.0.0.** A minor release may break the API; see [Versioning and ABI](../reference/versioning-and-abi.md). Modules must be built with the same toolchain as the host.

The [module catalog](../reference/module-catalog.md) says which modules are used by the samples and which are only unit-tested.

## Next

[Install & Build](install-and-build.md), then [Hello Headless](hello-headless.md) or [Hello 2D](hello-2d.md).
