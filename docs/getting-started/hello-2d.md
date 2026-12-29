# Hello 2D

This tutorial runs `examples/hello_2d`: a panel with a button, a checkbox and a slider in front of a tile map, with an animated sprite and a particle emitter. It then walks through how it is put together. The 2D stack (`mosaic::gfx_2d`) links no 3D pass.

The code blocks below are copied from `examples/hello_2d/`, and `scripts/check_docs.py` fails when they drift from it.

## 1. Build and run

You need a GPU and driver with Vulkan 1.3 and the Vulkan SDK headers `1.4.321` or newer; see [Install & Build](install-and-build.md). CMake downloads the Slang shader compiler if a matching one is not installed.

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

Click the button and watch the counter. The checkbox stops the particles, and the slider zooms the camera; `Tab` and `Space` work too. `Esc` quits. Add `--max-frames 120` to have it close by itself.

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
```

`main` hands the struct to `BindCallbacks`, which connects its `OnInit`, `OnUpdate`, `OnRender`, `OnResize` and `OnShutdown` methods to the host. A method may return a `VoidResult`; an error then ends the loop, and `Run` returns it:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
mosaic::RuntimeHost host;
if (auto run = host.Run(cfg, mosaic::BindCallbacks(state), argc, argv); !run) {
  std::fprintf(stderr, "%s\n", run.error().message.c_str());
  return 1;
}
```

`OnInit` mounts two content packs: the engine's own, which holds the compiled shaders, and the sample's, which holds a style sheet. The build copies both next to the program:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));
const std::string exe = mosaic::platform::GetExecutablePath();
MOSAIC_TRY(assets.MountPack(exe.substr(0u, exe.find_last_of("/\\") + 1u) + "content/hello_2d"));
```

It then creates the `RhiDevice` for the host's window, the `RenderContext` that owns the swapchain, and the 2D pass. Each step returns a `Result`, and `MOSAIC_TRY` returns its error to the caller, so a failure stops the program with a message instead of crashing later.

## 4. UI and sprites are entities

There is no separate UI tree. A panel, a button, a sprite and a particle emitter are entities with a component in the `World`. The button:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
const auto button = world.Create();
auto &btn = world.Add<mosaic::ecs::ButtonComponent>(button);
btn.anchor = {0.5f, 0.5f};
btn.pivot = {0.5f, 0.5f};
btn.position = {0.0f, 0.0f};
btn.text = "CLICK ME";
btn.style_class = "button";
```

`anchor` is a point on the screen (`0.5, 0.5` is the centre), `pivot` is the point of the widget placed there, and `position` is in pixels. Widgets have no look of their own: colors and sizes come from the class named by `style_class`, in `examples/hello_2d/ui/style.json`:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
mosaic::ui::UIStyleSheet style;
MOSAIC_TRY_ASSIGN(const std::string style_json, assets.ReadText("ui/style.json"));
MOSAIC_TRY(style.LoadJson(style_json));
(void)style.ApplyToWorld(world);
```

A value you set on the component wins over the sheet. `UIStyleSheet::ApplyMergePatch` lets a mod change single properties.

| Component | What it draws |
|---|---|
| `mosaic::ecs::SpriteComponent` | A colored or textured quad, sorted by `layer` |
| `mosaic::ecs::SpriteAnimationComponent` | Sprite-sheet playback, advanced by `StepSpriteAnimations` |
| `mosaic::ecs::TilemapComponent` | A grid of tiles from one tileset texture |
| `mosaic::ecs::ParticleEmitterComponent` | 2D particles, advanced by `StepParticles2D` |
| `mosaic::ecs::PanelComponent`, `UIRectComponent` | Anchored panels and 9-slice frames |
| `mosaic::ecs::ButtonComponent`, `UICheckboxComponent`, `UISliderComponent`, `UITextInputComponent` | Controls that `StepUI` updates |

`UICanvasComponent` with `UIVerticalBoxComponent`, `UIHorizontalBoxComponent`, `UIGridBoxComponent` and `UIScrollBoxComponent` arranges widgets for you. Layout results go to `UILayoutBoxComponent`; the position, size, anchor and pivot you authored are not overwritten.

`Renderer2DInput::scene` configures how those components are drawn (`Scene2DDesc` in `gfx_2d/renderer_2d.hpp`):

- `camera` moves and zooms world space: tilemaps, particles and sprites with `screen_space = false`. Widgets stay in screen space. Sprites and tilemaps also take the scale and Z rotation of their `TransformComponent`.
- `resolve_texture` and `resolve_font` turn the `texture_path`, `tileset_path` and `font_path` of a component into a bindless texture or a font atlas. `HudFontAtlas::Upload` records on your encoder, so several fonts share one submission.
- Emitters with `additive = true` (the default) add their color to what is behind them.

## 5. Update each frame

The 2D systems are functions you call. `StepUI` places the widgets for the current window size, moves the keyboard focus, updates the controls and reports what happened. You read a control's value from its component:

<!-- excerpt: examples/hello_2d/src/main.cpp -->
```cpp
i32 mx = 0;
i32 my = 0;
mosaic::input::GetMousePosition(&mx, &my);
const glm::vec2 viewport{static_cast<f32>(frame.window_width),
                         static_cast<f32>(frame.window_height)};
const mosaic::ui::UIFrameResult ui = mosaic::ui::StepUI(
    world, {.viewport_px = viewport,
            .mouse_px = {static_cast<f32>(mx), static_cast<f32>(my)},
            .mouse_down = mosaic::input::IsButtonDown(mosaic::input::Buttons::Left),
            .shift_held = mosaic::input::IsKeyDown(mosaic::input::Keys::Shift),
            .key_events = mosaic::input::DrainRawKeyEvents()});
click_count += ui.clicked_count;
camera.zoom = world.Get<mosaic::ecs::UISliderComponent>(zoom_slider).value;
world.Get<mosaic::ecs::ParticleEmitterComponent>(emitter).playing =
    world.Get<mosaic::ecs::UICheckboxComponent>(particles_box).checked;

mosaic::gfx_2d::StepParticles2D(world, dt);
```

A game with text fields also passes `text_codepoints` (`input::DrainTextInput()`) and `composition` (`&input::GetTextComposition()`).

## 6. Draw and shut down

`RenderContext::RenderFrame` begins a frame, calls your function to describe what to draw, and submits and presents it. It does not call the function while there is nothing to draw into, for example when the window is minimized. `OnRender` hands the swapchain image, the `World` and the camera to the 2D pass, which can clear the screen, as here, or draw over a 3D frame. `OnResize` resizes the swapchain.

`OnShutdown` releases GPU objects in this order: wait for the GPU, collect garbage, destroy the pass and the texture, destroy the context, destroy the device.

The full program is `examples/hello_2d/src/main.cpp`, under 300 lines.

## Next steps

- [ECS & Scene](../guides/ecs-and-scene.md): hierarchies and prefabs for your UI and sprites.
- [Rendering & Shaders](../guides/rendering-and-shaders.md): drawing 2D over a 3D frame.
