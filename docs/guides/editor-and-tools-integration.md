# Editor and Tools Integration

How the in-repo Mosaic Editor (`editor/`) and external tools (such as asset viewers or custom studio tools) build on Mosaic.

The core engine library (`engine/`) stays editor-free with zero UI library dependencies. Mosaic's first-party desktop editor lives in [`editor/`](../../editor/README.md) inside this repository and links strictly against an installed Mosaic SDK (`find_package(Mosaic 0.2 CONFIG REQUIRED ...)`), keeping Dear ImGui and other UI libraries isolated under `editor/vendor/`. External tools follow the exact same SDK contract. When the editor or a tool needs something the public headers do not offer, propose it as a general engine API (see [`editor/docs/ENGINE_FEEDBACK_LOG.md`](../../editor/docs/ENGINE_FEEDBACK_LOG.md)).

## 1. Link the SDK

Install the SDK as described in [Install & Build](../getting-started/install-and-build.md#use-mosaic-from-your-own-project), then name the modules you link:

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyEditor LANGUAGES C CXX)

find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS app assets ecs platform rhi gfx gfx_3d modules)

add_executable(my_editor src/main.cpp)
target_compile_features(my_editor PRIVATE cxx_std_23)
target_link_libraries(my_editor PRIVATE
  mosaic::app mosaic::assets mosaic::ecs mosaic::platform
  mosaic::rhi mosaic::gfx mosaic::gfx_3d mosaic::modules)
```

Copy `content/engine` next to the executable as that guide shows. The engine is built with `-fno-exceptions -fno-rtti`, and there is no binary compatibility across toolchains. Check at startup that the headers and libraries come from the same version; see [Versioning and ABI](../reference/versioning-and-abi.md).

## 2. Put tool features in modules

A tool's subsystems can be `mosaic::ModuleDesc` modules of their own, activated next to the engine's. That gives ordering, rollback and reverse-order teardown.

```cpp
#include <array>

#include <mosaic/app/app.hpp>
#include <mosaic/modules/module.hpp>

struct Selection {
  u64 id = 0u;
};

mosaic::VoidResult ActivateSelection(mosaic::App &app) {
  MOSAIC_TRY(app.EmplaceResource<Selection>());
  return {};
}

mosaic::VoidResult DeactivateSelection(mosaic::App &app) {
  app.RemoveResource<Selection>();
  return {};
}

mosaic::VoidResult StartTool(mosaic::App &app, mosaic::ModuleManager &modules) {
  const std::array<mosaic::ModuleDesc, 1> catalog = {
      mosaic::ModuleDesc{.id = "editor.selection",
                        .version = {1, 0, 0},
                        .host_api = mosaic::HostApiRange(),
                        .activate = &ActivateSelection,
                        .deactivate = &DeactivateSelection}};
  return modules.ActivateModules(app, catalog);
}
```

Call `modules.DeactivateAll(app)` in `on_shutdown`. See [Runtime & Modules](runtime-and-modules.md#5-modules).

## 3. Windows

A tool that draws its own title bar opens a borderless window and tells the window system what each point does. Dragging, edge snapping, double-click to maximize and resizing then work as in any other window.

```cpp
#include <mosaic/app/runtime_host.hpp>
#include <mosaic/platform/window.hpp>

mosaic::RuntimeHostConfig MakeConfig() {
  mosaic::RuntimeHostConfig config;
  config.window_flags = mosaic::window::Flags::Borderless | mosaic::window::Flags::Transparent;
  return config;
}

/* Call it from on_init. title_height and border are in design units. */
bool UseOwnTitleBar(mosaic::window::WindowHandle window, f32 title_height, f32 border) {
  using mosaic::window::HitTest;
  return mosaic::window::SetHitTestCallback(window, [=](i32 x, i32 y) {
    const f32 scale = mosaic::window::GetContentScale(window);
    const i32 edge = static_cast<i32>(border * scale);
    const i32 width = static_cast<i32>(mosaic::window::GetWidth(window));
    if (!mosaic::window::IsMaximized(window)) {
      if (y < edge)
        return x < edge ? HitTest::TopLeft : x >= width - edge ? HitTest::TopRight : HitTest::Top;
      /* The other edges follow the same pattern. */
    }
    return y < static_cast<i32>(title_height * scale) ? HitTest::Caption : HitTest::Client;
  });
}
```

Return `HitTest::Client` for buttons inside the title bar; the application gets mouse events only there. Windows 11 shows its snap layout menu for a dragged window and for Win+Z, but not when the mouse rests on a maximize button that the tool draws.

`window::SetBackdropEffect` puts Mica or Acrylic behind the transparent pixels of a window. For them to show, two independent things must hold:

- The window is transparent: `window::IsTransparent` is true, and `SetBackdropEffect` returned true.
- The swapchain keeps alpha. Set `RenderContextConfig::composite_alpha` to `rhi::CompositeAlpha::PreMultiplied`, clear with alpha 0, and write color multiplied by alpha. `RhiDevice::GetSwapchainCompositeAlpha(context.Swapchain())` returns the mode in use. `Inherit` means that the driver leaves it to the window system and promises nothing; `Opaque` means that alpha is ignored.

When either is missing, draw an opaque background.

Windows replaces both materials with a plain color while the user has transparency effects turned off, and Acrylic also while the window is unfocused. The engine does not report either case, so the interface must stay readable over a plain color.

To draw into a second window, give it its own `gfx::RenderContext` on the same device, with `RenderContextConfig::window` set. Each context presents on its own. Turn `enable_gpu_profiler` off in all but one, because pass timings belong to the device. Destroy the context before closing its window.

## 4. Render the scene to an offscreen target

`gfx_3d::Forward3DPipeline` writes to `Forward3DFrameInput::output`, which defaults to the swapchain. Give it a graph target instead, and the UI pass can sample the result.

The pipeline renders at the size of `output`, which may differ from the frame's. Build the camera's projection with that aspect ratio.

For split views and previews, use one `Forward3DPipeline` per view, because each keeps its own history. They can share a frame and a `GpuScene`. Give each a different `Forward3DFrameInput::target_prefix`, the same every frame; without it their pass and target names collide and `EndFrame` fails.

`before_post` and `before_hud` run inside the pipeline's view: names they declare get the prefix, and `RenderPassCtx` has the view's size. `FrameBuilder::BeginView` opens such a view for other code that uses fixed names or the frame's size.

For an editor camera that is not an ECS entity, fill `gfx_3d::RenderCameraDesc` directly and build the projection with `ReverseZPerspective` (`<mosaic/gfx_3d/depth_convention.hpp>`). `Forward3DFrameInput::before_post` adds passes over scene color and depth, for gizmos and outlines; `before_hud` adds passes over the output after tonemapping.

## 5. Draw the UI over it

For panels, text and images, `gfx::HudRenderer` (`<mosaic/gfx/hud_renderer.hpp>`) is the built-in batcher: solid and textured quads, scissoring and TrueType text, in target pixels with the origin top left.

The pipeline writes the scene into a target. One pass then declares that the UI samples it and clears the swapchain; the HUD draws after that pass.

```cpp
#include <array>

#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/gfx/render_context.hpp>

/* sampler comes from RhiDevice::CreateBoundSampler. ui is a HudRenderer::Create result that the
   caller clears and fills with panels once per frame. */
mosaic::VoidResult BuildEditorFrame(mosaic::gfx::FrameBuilder &frame,
                                   mosaic::gfx_3d::Forward3DPipeline &pipeline,
                                   mosaic::gfx_3d::Forward3DFrameInput input,
                                   mosaic::gfx::HudRenderer &ui,
                                   const mosaic::rhi::BoundSampler &sampler) {
  if (frame.IsSkipped()) {
    return {};
  }
  const mosaic::gfx::GraphHandle screen = frame.ImportSwapchain();
  const mosaic::gfx::GraphHandle scene = frame.Target("EditorScene", frame.SwapchainFormat());

  input.output = scene;
  input.hud = false;
  MOSAIC_TRY(pipeline.AddToGraph(frame, input));

  frame.AddPass("EditorBackground")
      .Read(scene)
      .Write(screen)
      .Execute([screen](mosaic::gfx::RenderPassCtx &ctx) -> mosaic::VoidResult {
        const std::array<mosaic::rhi::RenderingAttachment, 1> colors = {
            mosaic::rhi::RenderingAttachment{.texture = ctx.Texture(screen),
                                            .load = mosaic::rhi::LoadOp::CLEAR,
                                            .clear_color = {0.05f, 0.05f, 0.06f, 1.0f}}};
        MOSAIC_TRY(ctx.encoder.BeginRendering(
            {.width = ctx.width, .height = ctx.height, .colors = colors}));
        return ctx.encoder.EndRendering();
      });

  /* The viewport panel: the scene at three quarters of the window. */
  const f32 width = 0.75f * static_cast<f32>(frame.Width());
  const f32 height = 0.75f * static_cast<f32>(frame.Height());
  ui.DrawTexturedRect(0.0f, 0.0f, width, height, frame.BindlessSlot(scene), sampler.slot);
  (void)ui.AddToGraph(
      frame, {.target = screen, .pass_name = "EditorUi", .after_pass = "EditorBackground"});
  return {};
}
```

`HudRenderer` does not declare the textures it samples, so the `Read` in the earlier pass is what moves the scene target into a shader-readable layout.

A tool that brings its own UI library writes its own backend on the public RHI: `RhiDevice::CreateShader` and `CreateGraphicsPipeline`, buffers, and in a `FrameBuilder::AddPass` callback `BindPipeline`, `BindVertexBuffer`, `BindIndexBuffer`, `SetScissor`, `PushConstants` and `DrawIndexed`. Textures are addressed by bindless slot; follow the `set = 0` contract in [Rendering & Shaders](rendering-and-shaders.md). Compile the backend's shaders with `mosaic_add_slang_shader`.

## 6. Input

`RuntimeHostCallbacks::on_event` delivers window, key, mouse button, mouse move, mouse leave and scroll events. `RuntimeEvent` has no text input event; read `input::GetTextInput`, and tell the input method where the caret is with `window::SetTextInputArea`. `window::AddMessageHook` passes the backend's raw SDL event to a hook, which needs the SDL headers in the tool.

For picking, `gfx_3d::EntityPicker` returns the rendered entity at a position in the viewport, given as (0, 0) top left to (1, 1) bottom right, with the `RenderCameraDesc` the viewport was drawn with. Call `Rebuild` after the world has changed, for example on the click itself. It tests the bounding boxes of the meshes, not their triangles. To pick other things, such as handles, fill a `spatial::DynamicBvh` and use `ScreenPointToRay` with `PickNearest`. All are in `<mosaic/gfx_3d/entity_picking.hpp>`.

## 7. Data

Scenes, prefabs and binary worlds go through one `serialize::TypeRegistry` that the application owns; register the tool's and the game's component types in it. See [ECS & Scene](ecs-and-scene.md).

A property inspector can be generated from `TypeRegistry`. Each `ComponentFieldDesc` has the field's type and offset, and:

- `meta`: the `FieldMeta` given to `MOSAIC_REFLECT_FIELD_META`, with a hint (path, color or angle), label, tooltip, unit, range and step, and for a field that names a file the kind of `asset`, such as `"mesh"` or `"texture"`. The engine does not enforce any of it. The range is in the stored unit, so that of an angle is in radians.
- `enumerators`: the names of an enum field, for a dropdown. Write one with `enum_from_hash(field, serialize::ComponentNameHash(name))`.

```cpp
struct Turret {
  f32 heading = 0.0f;
  f32 range = 20.0f;
  glm::vec3 tint{1.0f};
};

MOSAIC_REFLECT_BEGIN(Turret)
MOSAIC_REFLECT_FIELD_META(heading, .hint = FieldHint::Angle, .tooltip = "Zero looks along -Z")
MOSAIC_REFLECT_FIELD_META(range, .unit = "m", .min = 0.0, .max = 100.0)
MOSAIC_REFLECT_FIELD_AS(tint, Color)
MOSAIC_REFLECT_END()
```

## 8. Starting programs

`platform::Process` in `<mosaic/platform/process.hpp>` starts a compiler, the game or an external editor without a shell. Poll `ReadOutput` and `TryWait` once per frame; both return at once. Destroying the `Process` ends the program and everything it started, so keep it as long as the program should run.

```cpp
auto build = mosaic::platform::Process::Start(
    {.program = "cmake", .args = {"--build", "build"}, .capture_output = true});
if (!build) // ErrorCategory::FileNotFound: cmake is not installed.
  return;
log += build->ReadOutput();
const std::optional<mosaic::i32> exit_code = build->TryWait();
```

Windows batch files are refused. `platform::ShowInFileManager` opens a directory or selects a file.

Planned hooks for tools are listed in the [Roadmap](../ROADMAP.md).
