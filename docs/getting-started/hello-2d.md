# Hello 2D

This tutorial runs `examples/hello_2d`, a window with a panel, an animated sprite, a button that counts clicks and a particle emitter, then walks through how it is put together. The 2D stack (`mosaic::gfx_2d`) links no 3D pass.

The code blocks below are copied from `examples/hello_2d/`, and `scripts/check_docs.py` fails when they drift from it.

## 1. Build and run

You need a GPU and driver with Vulkan 1.3 and the Vulkan 1.4 SDK headers; see [Install & Build](install-and-build.md). CMake downloads the Slang shader compiler if a matching one is not installed.

```powershell
# Windows
python scripts/verify.py --build-only --preset win-mingw-debug --target mosaic_hello_2d
./build/win-mingw-debug/bin/mosaic_hello_2d.exe
```

```bash
# Linux
python3 scripts/verify.py --build-only --preset linux-vulkan-debug --target mosaic_hello_2d
./build/linux-vulkan-debug/bin/mosaic_hello_2d
```

Click the button and watch the counter. `Esc` quits. Add `--max-frames 120` to have it close by itself.

## 2. CMake

`mosaic_apply_common_target` and `mosaic_apply_config_opt` are helpers of the Mosaic source tree; a project outside it needs only `add_executable` and `target_link_libraries`.

<!-- excerpt: examples/hello_2d/CMakeLists.txt -->
```cmake
target_link_libraries(mosaic_hello_2d PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::ecs
  mosaic::platform
  mosaic::rhi
  mosaic::gfx_2d
  mosaic::ui
  mosaic::math
  mosaic::core
)
```

## 3. The program owns its state

The host owns the window and the loop. Everything else is a plain struct that `main` creates:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
struct Hello2DState {
  const char *argv0 = nullptr;
  mosaic::Assets assets{};
  mosaic::ecs::World world{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_2d::Renderer2DPass pass_2d{};
  mosaic::ecs::Entity sprite = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity emitter = mosaic::ecs::InvalidEntity;
  u32 click_count = 0u;
  f32 elapsed = 0.0f;
```

`main` wires the struct's methods to the host callbacks and runs:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
  mosaic::RuntimeHostCallbacks callbacks{};
  callbacks.on_init = [&state](mosaic::RuntimeHost &host) { return state.OnInit(host); };
  callbacks.on_update = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    state.OnUpdate(host, frame);
  };
  callbacks.on_resize = [&state](mosaic::RuntimeHost &host, u32 w, u32 h) {
    state.OnResize(host, w, h);
  };
  callbacks.on_render = [&state](mosaic::RuntimeHost &host,
                                 const mosaic::RuntimeFrameState &frame) {
    state.OnRender(host, frame);
  };
  callbacks.on_shutdown = [&state](mosaic::RuntimeHost &host) { state.OnShutdown(host); };

  mosaic::RuntimeHost host;
  if (auto res = host.Run(cfg, std::move(callbacks), argc, argv); !res) {
    std::fprintf(stderr, "RuntimeHost::Run failed: %s\n", res.error().message.c_str());
    return 1;
  }
```

`OnInit` first mounts the engine's own content pack, which holds the compiled shaders:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
    MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));
```

It then creates the `RhiDevice` for the host's window, the `RenderContext` that owns the swapchain, and the 2D pass. Each step returns a `Result`, so a failure stops the program with a message instead of crashing later.

## 4. UI and sprites are entities

There is no separate UI tree. A panel, a button, a sprite and a particle emitter are entities with a component in the `World`. The button:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
    const auto button = world.Create();
    auto &btn = world.Add<mosaic::ecs::ButtonComponent>(button);
    btn.anchor = {0.5f, 0.5f};
    btn.pivot = {0.5f, 0.5f};
    btn.position = {0.0f, 36.0f};
    btn.size_px = {200.0f, 44.0f};
    btn.font_size = 20.0f;
    btn.text = "CLICK ME";
```

`anchor` is a point on the screen (`0.5, 0.5` is the centre), `pivot` is the point of the widget placed there, and `position` and `size_px` are in pixels.

| Component | What it draws |
|---|---|
| `mosaic::ecs::SpriteComponent` | A colored or textured quad, sorted by `layer` |
| `mosaic::ecs::SpriteAnimationComponent` | Sprite-sheet playback, advanced by `StepSpriteAnimations` |
| `mosaic::ecs::ParticleEmitterComponent` | 2D particles, advanced by `StepParticles2D` |
| `mosaic::ecs::PanelComponent`, `UIRectComponent` | Anchored panels and 9-slice frames |
| `mosaic::ecs::ButtonComponent` | A button with hover and press colors |

`Renderer2DInput::scene` configures how those components are drawn (`Scene2DDesc` in `gfx_2d/renderer_2d.hpp`):

- `camera` moves and zooms world space: tilemaps, particles and sprites with `screen_space = false`. Widgets stay in screen space. Sprites and tilemaps also take the scale and Z rotation of their `TransformComponent`.
- `resolve_texture` and `resolve_font` turn the `texture_path`, `tileset_path` and `font_path` of a component into a bindless texture or a font atlas. `HudFontAtlas::Upload` records on your encoder, so several fonts share one submission.
- Emitters with `additive = true` (the default) add their color to what is behind them.

Layout results go to `UILayoutBoxComponent`; the position, size, anchor and pivot you authored are not overwritten.

## 5. Update each frame

The 2D systems are functions you call. `UpdateUILayoutAndButtons` places the widgets for the current window size and reports the clicks:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
    i32 mx = 0;
    i32 my = 0;
    mosaic::input::GetMousePosition(&mx, &my);
    const bool mouse_down = mosaic::input::IsButtonDown(mosaic::input::Buttons::Left);
    const glm::vec2 viewport{static_cast<f32>(frame.window_width),
                             static_cast<f32>(frame.window_height)};
    const auto ui_res = mosaic::ui::UpdateUILayoutAndButtons(
        world, viewport, {static_cast<f32>(mx), static_cast<f32>(my)}, mouse_down);
    click_count += ui_res.clicked_count;

    mosaic::gfx_2d::StepParticles2D(world, dt);
```

## 6. Draw and shut down

`OnRender` begins a frame on the `RenderContext`, hands the swapchain image and the `World` to the 2D pass, and ends the frame. The pass can clear the screen, as here, or draw over a 3D frame. `OnResize` resizes the swapchain.

`OnShutdown` releases GPU objects in this order: wait for the GPU, collect garbage, destroy the pass, destroy the context, destroy the device.

The full program is `examples/hello_2d/src/main.cpp`, about 200 lines.

## Next steps

- [ECS & Scene](../guides/ecs-and-scene.md): hierarchies and prefabs for your UI and sprites.
- [Rendering & Shaders](../guides/rendering-and-shaders.md): drawing 2D over a 3D frame.
