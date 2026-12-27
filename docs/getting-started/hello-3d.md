# Hello 3D

This tutorial runs `examples/hello_3d`, a window with a lit cube on a floor, a sky and a line of text, then walks through how it is put together. It draws with `mosaic::gfx_3d::Forward3DPipeline`, the ready-made forward renderer.

The code blocks marked as excerpts are copied from `examples/hello_3d/`, and `scripts/check_docs.py` fails when they drift from it.

## 1. Build and run

You need a GPU and driver with Vulkan 1.3 and the Vulkan 1.4 SDK headers; see [Install & Build](install-and-build.md).

```powershell
# Windows
python scripts/verify.py --build-only --preset win-mingw-debug --target mosaic_hello_3d
./build/win-mingw-debug/bin/mosaic_hello_3d.exe
```

```bash
# Linux
python3 scripts/verify.py --build-only --preset linux-vulkan-debug --target mosaic_hello_3d
./build/linux-vulkan-debug/bin/mosaic_hello_3d
```

`W`, `A`, `S` and `D` move the cube and `Esc` quits. Add `--max-frames 120` to have it close by itself.

## 2. CMake

`mosaic_apply_common_target` and `mosaic_apply_config_opt` are helpers of the Mosaic source tree; a project outside it needs only `add_executable` and `target_link_libraries`.

<!-- excerpt: examples/hello_3d/CMakeLists.txt -->
```cmake
target_link_libraries(mosaic_hello_3d PRIVATE
  mosaic::app
  mosaic::assets
  mosaic::ecs
  mosaic::platform
  mosaic::rhi
  mosaic::gfx_3d
  mosaic::math
  mosaic::core
)
```

The 3D renderer is the target `mosaic::gfx_3d`. Its headers live under `<mosaic/gfx_3d/...>` (shared frame-graph/context/shader helpers live under `<mosaic/gfx/...>`).

## 3. The program owns everything

There are no global engine objects. The host owns the window and the loop. Everything else is a member of one struct that `main` creates:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
struct Hello3DState {
  const char *argv0 = nullptr;
  mosaic::Assets assets{};
  mosaic::ecs::EcsRuntime ecs{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_3d::GpuScene gpu_scene{};
  mosaic::gfx_3d::Forward3DPipeline pipeline{};
  mosaic::gfx::ScreenshotOption screenshot{};
  std::vector<mosaic::gfx_3d::GpuLight> lights{};
  mosaic::ecs::Entity cube = mosaic::ecs::InvalidEntity;
  f32 spin_angle = 0.0f;
```

| Member | What it is |
|---|---|
| `mosaic::Assets` | The virtual file system that reads content packs |
| `mosaic::ecs::EcsRuntime` | The `World` of entities and its systems |
| `mosaic::rhi::RhiDevice` | The GPU device |
| `mosaic::gfx::RenderContext` | The swapchain and the frame loop |
| `mosaic::gfx_3d::GpuScene` | Meshes and materials on the GPU, and this frame's draw list |
| `mosaic::gfx_3d::Forward3DPipeline` | The render passes |
| `mosaic::gfx::ScreenshotOption` | The `--screenshot` command line option |

[Runtime & Modules](../guides/runtime-and-modules.md) explains the host and its callbacks.

## 4. Start up

`OnInit` returns a `VoidResult`, so any failure stops the program with a message. It first mounts the engine's own content pack, which holds the compiled shaders:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
MOSAIC_TRY(assets.MountEngineDefaults(argv0 != nullptr ? argv0 : ""));
```

Then it creates the device for the host's window:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
const mosaic::rhi::DeviceDesc dev_desc{
    .presentation_window = host.GetWindow(),
    .validation = false,
    .app_name = host.Config().title,
};
auto dev_res = mosaic::rhi::RhiDevice::Create(dev_desc);
if (!dev_res) {
  return std::unexpected(dev_res.error());
}
rhi = std::move(*dev_res);
```

`RhiDevice::Create` returns a `Result`, and `MOSAIC_TRY_ASSIGN` is the short form of the four lines that unwrap it. The `RenderContext` creates the swapchain, and the pipeline creates its shaders and buffers:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
const mosaic::gfx::RenderContextConfig ctx_cfg{
    .width = host.FrameState().window_width,
    .height = host.FrameState().window_height,
    .vsync = true,
    .enable_gpu_profiler = false,
    .create_swapchain = true,
};
MOSAIC_TRY(render_ctx.Initialize(*rhi, ctx_cfg));
```

`CreatePipeline` is a separate function because shader hot reload calls it again:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
/* Only the sky and the HUD on top of forward PBR, tone mapped in the shader. */
mosaic::VoidResult CreatePipeline() {
  MOSAIC_TRY_ASSIGN(pipeline,
                    mosaic::gfx_3d::Forward3DPipeline::Create(*rhi, assets,
                                                              {.shadows = false,
                                                               .clustered_lights = false,
                                                               .gpu_culling = false,
                                                               .ssao = false,
                                                               .hdr_post = false,
                                                               .debug_draw = false}));
  return {};
}
```

`Forward3DConfig` decides which features exist. A feature that is off creates no GPU resources and cannot be turned on later. All of them are on by default; this example keeps the sky and the HUD.

## 5. Put things in the scene

Meshes and materials live in the `GpuScene`. Each call returns a handle:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
/* Upload unit box and ground plane meshes plus two PBR materials. */
auto box_res = gpu_scene.UploadMesh(*rhi, mosaic::assets::MakeBoxMesh(1.0f, 1.0f, 1.0f));
if (!box_res) {
  return std::unexpected(box_res.error());
}
auto floor_res =
    gpu_scene.UploadMesh(*rhi, mosaic::assets::MakePlaneMesh(16.0f, 16.0f, 1u, 1u));
if (!floor_res) {
  return std::unexpected(floor_res.error());
}
auto cube_mat_res = gpu_scene.CreateMaterial({
    .base_color = {0.22f, 0.68f, 0.96f, 1.0f},
    .metallic = 0.15f,
    .roughness = 0.35f,
});
```

`MakeBoxMesh` and `MakePlaneMesh` generate geometry in code. To load a model instead, use `mosaic::assets::LoadMesh` (see [Assets & Modding](../guides/assets-and-modding.md)), or let the scene name it (see [Rendering & Shaders](../guides/rendering-and-shaders.md#meshes-and-materials-named-by-a-scene)).

An entity is drawn when it has a transform and a `RenderMeshRefComponent` with those handles:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
/* Rotating hero cube entity. */
cube = world.Create();
auto &cube_tr = mosaic::ecs::AddTransform(world, cube);
cube_tr.position = {0.0f, 1.0f, 0.0f};
world.Add<mosaic::ecs::RenderMeshRefComponent>(
    cube, mosaic::ecs::RenderMeshRefComponent{.mesh = *box_res, .material = *cube_mat_res});
```

The camera is a component too. This one has no transform, so its own `position`, `yaw` and `pitch` are used. Angles are radians:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
/* Primary Reverse-Z camera (EcsRenderSync builds view/proj automatically). */
const auto cam = world.Create();
auto &cc = world.Add<mosaic::ecs::CameraComponent>(cam);
cc.position = {0.0f, 2.2f, 5.5f};
cc.pitch = glm::radians(-16.0f);
cc.near_plane = 0.1f;
cc.far_plane = 200.0f;
```

So is the sun. A directional light shines along its entity's `-Z` axis:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
/* Directional sun light entity. */
const auto sun = world.Create();
auto &sun_tr = mosaic::ecs::AddTransform(world, sun);
sun_tr.rotation = glm::quat(glm::vec3(glm::radians(-48.0f), glm::radians(38.0f), 0.0f));
world.Add<mosaic::ecs::LightComponent>(
    sun, mosaic::ecs::LightComponent{.type = mosaic::rhi::LightType::DIRECTIONAL,
                                     .color = {1.0f, 0.96f, 0.88f},
                                     .intensity = 3.2f});

mosaic::world::UpdateTransforms(world, 0u, true);
```

`UpdateTransforms` computes world matrices from the local positions. Call it after you move things.

## 6. Update each frame

`OnUpdate` reads the keyboard, moves the cube, marks the transform dirty and updates the world matrices:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
if (mosaic::input::IsKeyDown(mosaic::input::Keys::W)) {
  cube_tr.position.z -= kMoveSpeed * dt;
}
if (mosaic::input::IsKeyDown(mosaic::input::Keys::S)) {
  cube_tr.position.z += kMoveSpeed * dt;
}
cube_tr.rotation = glm::angleAxis(spin_angle, glm::normalize(glm::vec3(0.35f, 1.0f, 0.15f)));
cube_tr.dirty = true;

mosaic::world::UpdateTransforms(ecs.GetWorld(), frame.frame_index, true);
```

The host has already polled input when this runs; do not call `mosaic::input::Update()` yourself.

## 7. Draw

A frame is: begin, describe what to draw, end. `BeginFrame` waits for a free frame slot and returns a `FrameBuilder`. The frame is skipped while there is nothing to draw into, for example when the window is minimized.

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
auto frame_res = render_ctx.BeginFrame(*rhi);
if (!frame_res) {
  std::fprintf(stderr, "RenderContext::BeginFrame failed: %s\n",
               frame_res.error().message.c_str());
  host.RequestExit(1);
  return;
}

auto &fg = *frame_res;
if (!fg.IsSkipped()) {
  const f32 aspect = static_cast<f32>(fg.Width()) / static_cast<f32>(std::max(fg.Height(), 1u));
  mosaic::gfx_3d::EcsFrameInputs inputs{};
  mosaic::gfx_3d::EcsRenderSync::SyncFrame(ecs.GetWorld(), gpu_scene, lights, aspect, inputs);
```

`EcsRenderSync::SyncFrame` copies the world into render data: every visible mesh goes into the `GpuScene` draw list, and the camera, sun and point lights come back in `inputs` and `lights`.

The text on screen is queued on the pipeline's `HudRenderer`. Clear it every frame:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
mosaic::gfx::HudRenderer &hud = pipeline.Hud();
hud.Clear();
hud.DrawRect(14.0f, 14.0f, 310.0f, 44.0f, {0.05f, 0.08f, 0.12f, 0.78f});
hud.DrawText(24.0f, 22.0f, 1.5f, "MOSAIC HELLO 3D", {0.95f, 0.98f, 1.0f, 1.0f});
hud.DrawText(24.0f, 40.0f, 1.0f, "WASD: move cube | ESC: exit", {0.72f, 0.84f, 0.96f, 1.0f});
```

One `AddToGraph` call adds every pass, and `EndFrame` records them, submits and presents:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
const mosaic::gfx_3d::Forward3DFrameInput input{
    .scene = &gpu_scene,
    .camera = inputs.camera,
    .sun = inputs.sun,
    .clear_color = {0.09f, 0.13f, 0.20f, 1.0f},
};
if (auto r = pipeline.AddToGraph(fg, input); !r) {
  std::fprintf(stderr, "Forward3DPipeline::AddToGraph failed: %s\n",
               r.error().message.c_str());
  host.RequestExit(1);
  return;
}
screenshot.AddToGraph(*rhi, fg, fg.ImportSwapchain(), frame.frame_index);

if (auto er = render_ctx.EndFrame(*rhi, fg); !er) {
  std::fprintf(stderr, "RenderContext::EndFrame failed: %s\n", er.error().message.c_str());
  host.RequestExit(1);
  return;
}
```

Nothing is drawn before `EndFrame`. Keep the scene and the pipeline unchanged and in place until it returns.

`OnResize` calls `RenderContext::Resize`. The pipeline follows the frame size by itself.

## 8. Shut down

Wait for the GPU, then destroy in the reverse order of creation:

<!-- excerpt: examples/hello_3d/src/main.cpp -->
```cpp
/* Strict reverse-order teardown: wait idle, collect garbage, destroy the
   pipeline, scene, render context, and finally reset the RHI device. */
render_ctx.WaitIdle(*rhi);
(void)rhi->CollectGarbage();
if (auto shot = screenshot.Finish(); !shot) {
  std::fprintf(stderr, "Screenshot failed: %s\n", shot.error().message.c_str());
  host.RequestExit(1);
}
pipeline.Destroy();
gpu_scene.DestroyAll(*rhi);
render_ctx.Destroy(*rhi);
rhi.reset();
```

`main` connects these methods to the host callbacks and calls `RuntimeHost::Run`, exactly as in [Hello 2D](hello-2d.md#3-the-program-owns-its-state).

## 9. Edit shaders while it runs

Debug builds reload the `forward_pbr`, `sky_dome` and `ui_quad` shaders when you save their `.slang` sources. See [hot reload](../guides/rendering-and-shaders.md#runtime-shader-hot-reload) and [screenshots](../guides/rendering-and-shaders.md#screenshots-and-golden-frames).

## 10. Turn features on

Start from the default configuration to get shadows, clustered point lights, GPU culling, ambient occlusion, HDR with bloom and temporal anti-aliasing:

```cpp
#include <span>

#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>

mosaic::Result<mosaic::gfx_3d::Forward3DPipeline>
CreateFullPipeline(mosaic::rhi::RhiDevice &rhi, const mosaic::Assets &assets) {
  return mosaic::gfx_3d::Forward3DPipeline::Create(rhi, assets);
}

mosaic::Result<mosaic::gfx::GraphHandle>
DrawFull(mosaic::gfx_3d::Forward3DPipeline &pipeline, mosaic::gfx::FrameBuilder &frame,
         const mosaic::gfx_3d::GpuScene &scene, const mosaic::gfx_3d::EcsFrameInputs &inputs) {
  pipeline.Hud().Clear();
  return pipeline.AddToGraph(frame, {.scene = &scene,
                                     .camera = inputs.camera,
                                     .sun = inputs.sun,
                                     .lights = inputs.lights});
}
```

Pass `.lights` once clustered lights are on, or point and spot lights have no effect. A point light is an entity with a transform and a `LightComponent` of type `mosaic::rhi::LightType::POINT` with a `range`.

## Next steps

- [Rendering & Shaders](../guides/rendering-and-shaders.md): the frame, the pipeline's settings and hooks, your own passes and shaders.
- [ECS & Scene](../guides/ecs-and-scene.md): hierarchies and prefabs.
- [Gameplay Subsystems](../guides/gameplay-subsystems.md): physics, audio, input actions, animation and AI.
- `examples/fps_sample/` and `examples/tps_sample/`: larger programs that use every feature.
