# Mosaic Examples

Runnable onboarding and playable samples built with the Mosaic engine. All compiled executables are placed under `build/<preset>/bin/` (see [Install & Build](../docs/getting-started/install-and-build.md)).

## Sample Index

### Headless & Server

| Directory | Binary | Purpose |
|---|---|---|
| `headless/` | `mosaic_headless` | Minimal zero-graphics `App` + `Schedule` loop ([Hello Headless](../docs/getting-started/hello-headless.md)) |
| `dedicated_server/` | `mosaic_dedicated_server` | Headless server with streamed/cached zones, CVars, spatial interest queries, checkpoint replay, and hot-reloadable rules |

### Minimal Graphical Onboarding

| Directory | Binary | Purpose |
|---|---|---|
| `hello_2d/` | `mosaic_hello_2d` | Tilemap, camera, sprites, particles, and retained widgets with a style sheet, using `mosaic::gfx_2d` and `mosaic::ui` ([Hello 2D](../docs/getting-started/hello-2d.md)) |
| `hello_3d/` | `mosaic_hello_3d` | Minimal lit 3D scene using `RuntimeHost`, `RenderContext`, `GpuScene`, `EcsRenderSync`, and `Forward3DPipeline` ([Hello 3D](../docs/getting-started/hello-3d.md)) |

### Playable 3D Samples

| Directory | Binary | Purpose |
|---|---|---|
| `vulkan_sandbox/` | `mosaic_vulkan_sandbox` | Feature sandbox exercising the Vulkan 1.4 bindless RHI and composable 3D passes |
| `fps_sample/` | `mosaic_fps_sample` | First-person arena sample with physics, weapons, lighting toggles, and mod support (`--mod overdrive_patch`) |
| `tps_sample/` | `mosaic_tps_sample` | Third-person orbit-camera sample with unified movement, animation, and live rendering toggles |

`common/` holds shared helpers reused by the samples.

## Quick Run

```powershell
# Windows (Vulkan graphical build)
./build/win-mingw-debug/bin/mosaic_hello_2d.exe
./build/win-mingw-debug/bin/mosaic_hello_3d.exe
./build/win-mingw-debug/bin/mosaic_vulkan_sandbox.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe --mod overdrive_patch
./build/win-mingw-debug/bin/mosaic_tps_sample.exe
```

```bash
# Linux (headless)
./build/linux-gcc14-headless/bin/mosaic_headless

# Linux (Vulkan graphical build)
./build/linux-vulkan-debug/bin/mosaic_hello_2d
```

Graphical samples support `--screenshot <file.png>` for frame capture (for example, to generate documentation previews under `docs/media/`).

## Sample Controls (`fps_sample` & `tps_sample`)

Both playable 3D samples share unified movement and live rendering toggles:

| Input | `mosaic_fps_sample` | `mosaic_tps_sample` |
|---|---|---|
| `W` / `A` / `S` / `D` | Move character | Move character |
| `Mouse` / `Scroll` | Look | Orbit camera / zoom distance |
| `Shift` / `Space` / `C` | Sprint / Jump / Crouch | Sprint / Jump / Crouch |
| `LMB` / `RMB` | Primary fire / Physics projectile that goes off after 3 s | Primary fire / Physics projectile |
| Gamepad `RB` / `LB` / `A` | Fire / Projectile / Jump, with rumble | - |
| `E` | - | Upper body gesture |
| `R` | Reset arena state | Reset arena state |
| `F1` | Debug draw | Debug draw |
| `F2` / `F3` / `F4` | Bloom / Clustered lights / SSAO | Bloom / Clustered lights / SSAO |
| `F5` / `F6` | GPU culling / Shadows | GPU culling / Image-based lighting |
| `F7` or `O` | `F7`: World passes showcase (water, decals, outline, 3D particles) | Sun orbit |
| `F8` | Tessellation (when supported) | Lighting preset (also `L`) |
| `F9` | Anti-aliasing mode | Anti-aliasing mode (also `T`) |
| `F10` | Sharpen strength | - |
| `F11` or `V` | - | Tessellation |
| `M` | Parallax mapping | Parallax mapping (also `F12`) |
| `[` / `]`, `H`, `P` | - | Sharpen less / more, HUD, next viewpoint |
| `Esc` | Unlock cursor (press again to exit) | Unlock cursor (press again to exit) |
