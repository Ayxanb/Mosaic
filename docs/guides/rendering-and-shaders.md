# Rendering & Shaders

How Mosaic draws a frame, and how to add your own work to it. The renderer is Vulkan and bindless. There is no monolithic hard-coded renderer: your program owns a `RenderContext`, a `GpuScene` and the passes it wants.

| Layer | CMake target | What it gives you |
|---|---|---|
| RHI | `mosaic::rhi` | `RhiDevice`, `CommandEncoder`, buffers, textures, pipelines |
| Frame | `mosaic::gfx` | `RenderContext`, `FrameBuilder`, render targets, shaders, textures, HUD |
| 3D | `mosaic::gfx_3d` | `GpuScene`, the 3D passes, `Forward3DPipeline` |
| 2D | `mosaic::gfx_2d` | `Renderer2DPass` |

Shared rendering helpers live under `<mosaic/gfx/...>` and 3D passes and pipelines live under `<mosaic/gfx_3d/...>`. Start with [Hello 3D](../getting-started/hello-3d.md) if you have not drawn anything yet.

## 1. Coordinates and depth

All projection and picking helpers live in `<mosaic/gfx_3d/depth_convention.hpp>`. Never hand-roll projection matrices.

- **View space:** right-handed. `+X` is right, `+Y` is up, **`-Z` is forward**. Linear view-space depth is `d = -z_view`.
- **Reverse-Z depth:** the near plane is `1.0` (`kNdcDepthNear`), the far plane is `0.0` (`kNdcDepthFar`), and depth is cleared to `0.0` (`kDepthClearFar`).
  - Standard test: `ComparisonFunc::GREATER_EQUAL` (`kDepthCompareEqualOk`).
  - Strict early-Z test: `ComparisonFunc::GREATER` (`kDepthCompareStrict`).
  - Helpers: `ReverseZPerspective()`, `ReverseZOrtho()`, `ScreenPointToRay()`, `HaltonSequence()`, `ComputeTaaJitterNdc()`, `ApplyTaaJitter()`.
- **Viewport:** pass `SetViewport` an ordinary rectangle. The Vulkan backend flips it to a negative height, so GLM's `+Y` up matches without flipping the winding.

## 2. The bindless descriptor set

Every graphics and compute pipeline binds one global descriptor set (`set = 0`). A shader receives the slot numbers it needs in push constants.

| Binding | `rhi::DescriptorTable` | Slang declaration (`set = 0`) | Notes |
|---|---|---|---|
| `0` | `SampledImage` | `Texture2D<float4> sampledImages[]` (aliased with `TextureCube[]`) | Index with `NonUniformResourceIndex(slot)` |
| `1` | `StorageImage` | `RWTexture2D<float4> storageImages[]` | Compute read/write targets |
| `2` | `StorageBuffer` | `StructuredBuffer<T>[]` / `RWStructuredBuffer<T>[]` | Vertices, skin weights, bones, lights, clusters, cull buffers |
| `3` | `UniformBuffer` | `ConstantBuffer<T, Std140DataLayout>[]` | Per-frame `FrameUniforms`, `ClusterCullParams` |
| `4` | `Sampler` | `SamplerState[]` / `SamplerComparisonState[]` | Linear, point, anisotropic, shadow comparison |

- **Slot `0` means "nothing".** Real slots start at `1`. Shaders guard optional textures with `slot != 0`.
- **No buffer device addresses in shaders.** All buffer access goes through `StorageBuffer` and `UniformBuffer` slots, which avoids vendor differences.

## 3. The frame and the pass contract

`RenderContext` owns the swapchain and the frame loop. Passes do not draw when you call them. They add themselves to a frame graph, and `EndFrame` runs it.

```mermaid
sequenceDiagram
    participant App
    participant Ctx as RenderContext
    participant FB as FrameBuilder
    participant Pass
    App->>Ctx: BeginFrame(device)
    Ctx-->>App: FrameBuilder
    App->>Pass: AddToGraph(frame, input)
    Pass->>FB: Target / Import / AddPass
    App->>Ctx: EndFrame(device, frame)
    Note over Ctx: compile, create targets, record, submit
    Ctx->>Pass: OnSubmitted callbacks
    Note over Ctx: present
```

```cpp
#include <mosaic/gfx/render_context.hpp>

/* One frame. `add_passes` calls the AddToGraph of each pass you want. */
template <typename AddPasses>
mosaic::VoidResult DrawFrame(mosaic::rhi::RhiDevice &rhi, mosaic::gfx::RenderContext &ctx,
                            AddPasses &&add_passes) {
  MOSAIC_TRY_ASSIGN(mosaic::gfx::FrameBuilder frame, ctx.BeginFrame(rhi));
  if (frame.IsSkipped()) {
    return {};
  }
  add_passes(frame);
  return ctx.EndFrame(rhi, frame);
}
```

Create the context once with `RenderContext::Initialize(device, config)`. Call `Resize` when the window size changes, and `WaitIdle` and `Destroy` before the device goes away. `RenderContextConfig::create_swapchain = false` renders without a window.

- A **skipped** frame (minimized window, out-of-date swapchain) accepts no work. `IsSkipped()` is `true`.
- `WasResized()` is `true` when the frame size differs from the last one. Drop history that depends on the old size.
- A pass that cannot add itself calls `frame.Fail(error)`. `EndFrame` then submits nothing and returns that error.

### What every pass looks like

`CascadeShadowPass`, `ClusteredLightingPass`, `GpuCullPass`, `DepthVelocityPass`, `HzbPyramidPass`, `SsaoPass`, `ForwardPbrPass`, `SkyDomePass`, `HdrPostProcessPass`, `DebugDraw`, `HudRenderer`, `Renderer2DPass` and `anim_gfx::GpuSkinningPass` share one shape:

- `static Result<T> Create(device, assets, desc = {})`. A created pass is ready to use; there is no second initialization step.
- Move-only. `Destroy()` takes no device, is safe to call twice and runs from the destructor. `IsValid()` reports whether the pass is live.
- One `AddToGraph(FrameBuilder &, const TInput &)` that returns the graph handle or handles it produces. It does nothing on a skipped frame.
- Internal targets follow `frame.Width()` and `frame.Height()`. The RHI frees replaced textures once the GPU is done with them.
- A pass samples only what its input declares: graph handles for frame resources, `IblInput` for image lighting.

Three rules follow from the deferred execution:

1. Do not move or destroy a pass between its `AddToGraph` and the end of `EndFrame`, and destroy every pass before the device.
2. Data an input only points to, such as the `GpuScene` or a `World`, is read while the graph executes. Leave it alone until `EndFrame` returns.
3. State that must change only if the GPU really got the work goes in `frame.OnSubmitted(fn)`. `EndFrame` calls it with the frame's timeline point after a successful submit and before it returns. A frame that is skipped, or fails before or during submit, runs no callbacks, so nothing waits for work that never reached the GPU.

`GpuScene` identifies meshes and materials with generational `MeshHandle` and `MaterialHandle`. A handle to a destroyed entry is rejected, and draws that carry one are skipped.

### Meshes and materials named by a scene

Handles mean nothing in another run, so a scene names files instead. Give the entity an `ecs::MeshAssetComponent` with the virtual path of a mesh, the index of the submesh to draw and, if it should not use the material in the mesh file, the path of a material file. `gfx_3d::MeshAssets` (`<mosaic/gfx_3d/mesh_assets.hpp>`) loads them on background jobs and gives the entity its `RenderMeshRefComponent`:

```cpp
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/mesh_assets.hpp>

// Once, after the device: auto meshes = mosaic::gfx_3d::MeshAssets::Create(device, scene, assets);
mosaic::VoidResult SubmitWorld(mosaic::gfx_3d::MeshAssets &meshes, mosaic::ecs::World &world,
                              mosaic::gfx_3d::GpuScene &scene) {
  MOSAIC_TRY(meshes.Update(world)); // Before BeginFrame.
  mosaic::gfx_3d::EcsRenderSync::SubmitRenderables(world, scene);
  return {};
}
```

Register `MeshAssetComponent` in the `TypeRegistry` and leave `RenderMeshRefComponent` out of it. An entity is not drawn until its mesh is there. The paths `shape:box`, `shape:sphere`, `shape:cylinder` and `shape:plane` are built in.

A material file is a JSON object with the fields of `gfx_3d::MaterialAsset`, all optional. Packs patch it like any other JSON asset:

```json
{
  "schema_version": 1,
  "base_color": [0.8, 0.4, 0.2, 1.0],
  "roughness": 0.7,
  "albedo_map": "textures/brick.ktx2",
  "normal_map": "textures/brick_n.ktx2"
}
```

`Reload(path)` reads a changed file again, and `SetMaterial` shows values that are still being edited. `Unload(world)` releases what the world no longer names.

Meshes from 1024 triangles up also get up to three coarser levels of detail while they load, and each frame draws the coarsest one whose error stays small on the screen. Skinned meshes, built-in shapes and instanced batches always use the full mesh. `MeshAssetsConfig::generate_lods = false` turns it off; for meshes you upload yourself, call `assets::AppendMeshLods` before `UploadMesh` and hand its result to `GpuScene::SetMeshLods`.

### Meshes made while running

Terrain and other geometry that no file has goes into an `ecs::RuntimeMeshComponent`, beside a `MeshAssetComponent` that gives the material. It works the same in the editor's play mode and needs no GPU device:

```cpp
#include <mosaic/gfx_3d/mesh_assets.hpp>

void Show(mosaic::ecs::World &world, mosaic::ecs::Entity entity,
          std::vector<mosaic::assets::MeshVertex> vertices, std::vector<u32> indices) {
  if (!world.TryGet<mosaic::ecs::MeshAssetComponent>(entity)) {
    world.Add<mosaic::ecs::MeshAssetComponent>(entity, {.material = "materials/ground.mat.json"});
  }
  const mosaic::gfx_3d::RuntimeMesh mesh(std::move(vertices), std::move(indices));
  if (auto *shown = world.TryGet<mosaic::ecs::RuntimeMeshComponent>(entity)) {
    shown->mesh = mesh;
  } else {
    world.Add<mosaic::ecs::RuntimeMeshComponent>(entity, {.mesh = mesh});
  }
}
```

A `RuntimeMesh` never changes. To change what is drawn, assign a new one; the old one is drawn until the new one is on the GPU. It can be made on any thread, so large surfaces are best split into chunks that are meshed on jobs. `MeshAssetsConfig::upload_bytes_per_update` spreads many new chunks over several frames. Scenes do not save it.

### 2D and UI on top of a 3D frame

Add a `gfx_2d::Renderer2DPass` in the `before_hud` hook, with `clear_target = false`. `gfx_2d::Scene2DAssets` in `Renderer2DInput::assets` loads the textures and fonts that the components name. For a target that holds sRGB-encoded color in a `UNORM` format, create the pass with `encode_srgb`.

## 4. `Forward3DPipeline`

`<mosaic/gfx_3d/forward_3d_pipeline.hpp>` owns the 3D passes and the frame uniforms, and adds them in this order:

```text
1. Clustered light culling   ClusteredLightingPass     16 x 9 x 24 clusters, up to 1024 lights, 64 per cluster
2. GPU frustum + Hi-Z cull   GpuCullPass               against last frame's depth pyramid
3. Cascaded shadows          CascadeShadowPass         4 cascades in a 2x2 D32_FLOAT atlas
4. Depth + velocity pre-pass DepthVelocityPass         D32_FLOAT depth, R16G16_FLOAT motion vectors
5. Hi-Z pyramid              HzbPyramidPass            R32_FLOAT mips for next frame's cull
6. Ambient occlusion         SsaoPass                  half resolution, two blur passes
7. Forward PBR, sky, debug   ForwardPbrPass, SkyDomePass, DebugDraw
8.   before_post hook
9. TAA, bloom, tone map      HdrPostProcessPass
10.  before_hud hook
11. HUD                      HudRenderer
```

Compute skinning (`anim_gfx::GpuSkinningPass`) is not part of the pipeline. Add it to the frame first and pass its outputs as `geometry_reads`.

```cpp
auto pipeline = mosaic::gfx_3d::Forward3DPipeline::Create(*rhi, assets, {.ssao = false});
// each frame, between BeginFrame and EndFrame:
pipeline->Hud().Clear();
auto output = pipeline->AddToGraph(frame, {.scene = &gpu_scene,
                                           .camera = inputs.camera,
                                           .sun = inputs.sun,
                                           .lights = lights});
```

### Settings

`Forward3DConfig` chooses the features at `Create`. All default to on, except `water`, `decals`, `outlines` and `particles_3d`.

| Field | Feature |
|---|---|
| `shadows`, `csm_resolution` | Cascaded shadow maps, `1024` per cascade by default |
| `clustered_lights` | Point and spot lights |
| `gpu_culling` | GPU-driven draws, depth/velocity pre-pass, Hi-Z occlusion |
| `ssao` | Ambient occlusion. Needs `gpu_culling`, or `Create` fails |
| `hdr_post`, `aa_mode` | HDR target, bloom, tone mapping, anti-aliasing (`AntiAliasingMode::Taa` by default). Without `hdr_post` there is no anti-aliasing |
| `sky`, `debug_draw`, `hud` | Sky dome, debug lines, HUD |

A disabled feature creates no GPU resources and cannot be enabled per frame. `Create` fails if any enabled feature fails.

`Forward3DFrameInput` is what changes per frame:

- `scene`, `camera` (without jitter), `sun` (`direction` points toward the sun) and `lights`.
- `shadows`, `clustered_lights`, `gpu_culling`, `ssao`, `sky`, `hud` and `aa_mode` switch built features off or override the mode for one frame.
- `exposure`, `fog_density`, `clear_color`, `shadow_distance`, `cascade_lambda`, `ssao_settings`, `ssao_strength`, `post` (bloom, tone mapping, sharpening, TAA tuning) and `ibl` tune the look.
- `layer_mask` and `shadow_layer_mask` filter what is drawn.
- `reset_history = true` on a camera cut. TAA history and the Hi-Z pyramid are otherwise handled for you and reset on resize.
- `output` is the target; it defaults to the swapchain.

`AddToGraph` returns the output handle. `Stats()` reports draw counts, complete after `EndFrame`. `Debug()` and `Hud()` are filled by you each frame. `Pbr()`, `Shadows()` and the other accessors reach the owned passes, for custom pipelines and shader reload; they return null when the feature is off.

### Hooks

| Hook | When | Use it to |
|---|---|---|
| `edit_uniforms` | Last change to `FrameUniforms` | Set sky colors, a clip plane |
| `geometry_reads` | (not a function) | Name buffers written by earlier passes, such as compute skinning |
| `before_post` | After sky and debug lines | Draw into the HDR scene color and depth |
| `before_hud` | After post processing | Draw over the output |

`before_post` and `before_hud` receive the `FrameBuilder` and `Forward3DTargets`: `color`, `depth`, `output`, and `shadow_map`, `velocity` and `ambient_occlusion`, which are invalid when their pass did not run. Passes that write the same target run in the order they were added. The next section has a hook example.

### `FrameUniforms`

`FrameUniforms` (`736 B`, checked by `static_assert` in `<mosaic/gfx_3d/render_passes.hpp>`) has chaining setters, so you never pack `uvec4` fields by hand. You need them only when you drive `ForwardPbrPass` yourself; with the pipeline, use `edit_uniforms`.

```cpp
const glm::vec2 jitter = mosaic::gfx_3d::ComputeTaaJitterNdc(jitter_index, width, height);
const glm::mat4 jittered_proj = mosaic::gfx_3d::ApplyTaaJitter(proj, jitter);

mosaic::gfx_3d::FrameUniforms ubo{};
ubo.SetCamera(view, use_taa ? jittered_proj : proj, cam_pos, fog_density)
    .SetSun(sun_dir, sun_color, sun_intensity)
    .SetExposure(exposure) /* LDR in-shader tone mapping; ambient is sky_zenith.a */
    .SetShadows(cascades, shadow_tex_slot, shadow_sampler_slot, atlas_res,
                mosaic::gfx_3d::kShadowModeCsm4)
    .SetOutputMode(frame.SwapchainFormat(), use_hdr)
    .SetClustered(near_z, far_z, width, height, lights_slot, grid_slot, indices_slot, run_clustered)
    .SetIbl(env_cube_slot, brdf_lut_slot, env_mip_count, ibl_sampler_slot)
    .SetSsao(ao_tex_slot, ao_sampler_slot, ssao_strength)
    .SetVelocitySlot(velocity_slot)
    .SetClipPlane(cutaway_plane);
ubo.inv_view_proj = glm::inverse(proj * view); /* Keep unjittered for world reconstruction */
```

## 5. Your own passes and shaders

### A custom pass

This pass draws a translucent color over a target, for a fade or a damage flash. It follows the contract above. The shader is one triangle that covers the screen:

```hlsl
struct FadePush {
    float4 color;
};

[[vk::push_constant]]
ConstantBuffer<FadePush> pc;

[shader("vertex")]
float4 vertexMain(uint vertex_id : SV_VertexID) : SV_Position {
    /* One triangle that covers the screen. */
    float2 ndc = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(ndc, 0.0, 1.0);
}

[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return pc.color;
}
```

The pass keeps the device so that `Destroy` needs no argument. `ShaderPipeline` also releases itself when destroyed or assigned over; `Destroy` releases it early. Either way it must go before the device.

```cpp
#include <array>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>

struct FadePush {
  std::array<f32, 4> color{};
};

struct FadeInput {
  mosaic::gfx::GraphHandle target{};
  std::array<f32, 4> color{0.0f, 0.0f, 0.0f, 0.5f};
};

class FadePass {
public:
  FadePass() = default;
  FadePass(FadePass &&other) noexcept { *this = std::move(other); }
  FadePass &operator=(FadePass &&other) noexcept {
    if (this != &other) {
      Destroy();
      device_ = std::exchange(other.device_, nullptr);
      pipeline_ = std::move(other.pipeline_);
      format_ = other.format_;
    }
    return *this;
  }
  ~FadePass() { Destroy(); }

  [[nodiscard]] static mosaic::Result<FadePass> Create(mosaic::rhi::RhiDevice &device,
                                                      const mosaic::Assets &assets,
                                                      mosaic::rhi::Format target_format) {
    FadePass pass;
    MOSAIC_TRY_ASSIGN(pass.pipeline_,
                     mosaic::gfx::ShaderPipeline::CreateFullscreen(
                         device, assets,
                         {.vertex_shader = "shaders/fade.vertex",
                          .fragment_shader = "shaders/fade.fragment",
                          .color_format = target_format,
                          .blend_mode = mosaic::gfx::FullscreenBlendMode::AlphaBlend,
                          .debug_name = "Fade",
                          .block_sizes = {.push_constants = sizeof(FadePush)}}));
    pass.device_ = &device;
    pass.format_ = target_format;
    return pass;
  }

  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  void Destroy() noexcept {
    if (device_ != nullptr) {
      pipeline_.Destroy(*device_);
      device_ = nullptr;
    }
  }

  mosaic::gfx::GraphHandle AddToGraph(mosaic::gfx::FrameBuilder &frame, const FadeInput &input) {
    if (frame.IsSkipped() || !IsValid() || !input.target) {
      return {};
    }
    if (frame.TextureFormat(input.target) != format_) {
      frame.Fail({mosaic::ErrorCategory::InvalidArgument, "FadePass: wrong target format"});
      return {};
    }
    const mosaic::gfx::GraphHandle target = input.target;
    frame.AddPass("Fade")
        .Write(target, mosaic::rhi::ImageLayout::ColorAttachment,
               mosaic::rhi::PipelineStage::ColorOutput)
        .Execute([this, target, push = FadePush{input.color}](
                     mosaic::gfx::RenderPassCtx &ctx) -> mosaic::VoidResult {
          const std::array colors = {mosaic::rhi::RenderingAttachment{
              .texture = ctx.Texture(target),
              .load = mosaic::rhi::LoadOp::LOAD,
              .store = mosaic::rhi::StoreOp::STORE,
          }};
          MOSAIC_TRY_ASSIGN(auto rendering,
                           mosaic::rhi::RenderScope::Begin(
                               ctx.encoder,
                               {.width = ctx.width, .height = ctx.height, .colors = colors}));
          MOSAIC_TRY(ctx.encoder.SetViewport(
              {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height)}));
          MOSAIC_TRY(ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height}));
          MOSAIC_TRY(ctx.encoder.BindPipeline(pipeline_.Handle()));
          MOSAIC_TRY(mosaic::gfx::PushConstants(ctx.encoder, push));
          MOSAIC_TRY(ctx.encoder.Draw(3u));
          return rendering.End();
        });
    return target;
  }

private:
  mosaic::rhi::RhiDevice *device_ = nullptr;
  mosaic::gfx::ShaderPipeline pipeline_{};
  mosaic::rhi::Format format_ = mosaic::rhi::Format::UNKNOWN;
};
```

Create it with `ctx.SwapchainFormat()` and add it from the `before_hud` hook, so that the HUD stays on top:

```cpp
input.before_hud = [&fade](mosaic::gfx::FrameBuilder &frame,
                           const mosaic::gfx_3d::Forward3DTargets &targets) {
  (void)fade.AddToGraph(frame, {.target = targets.output});
};
```

What the graph does for you:

- **Declare everything you touch.** `Read`, `ReadBuffer`, `Write` and `WriteBuffer` on the `PassBuilder` give the graph the order and the barriers.
- **Unused passes are removed.** A pass survives if it writes an external resource such as the swapchain or a history target, if something alive reads its output, or if it calls `SideEffect()`.
- **Order:** passes that write one resource run in the order they were added. `After(name)` adds an ordering the resources do not express.
- **Reading a texture:** `Read(handle)` in the builder, then `ctx.BindlessSlot(handle)` inside `Execute`, pushed to the shader with a sampler slot from `device.GetBindlessIndex(sampler)`.
- **Scratch targets:** `frame.Target("name", format)` is a transient texture of the frame size.

### Per-material custom pipelines

To shade some objects differently (water, foliage, stylized surfaces), set `GpuMaterial::custom_pipeline` to your own `rhi::PipelineHandle`, for example `ShaderPipeline::CreateMaterial(...)->Handle()`, with an optional `custom_data_slot`. `ForwardPbrPass` then draws those meshes with it, using the same `FrameUniforms` and `ForwardDrawPush`.

The pipeline's formats and sample count must match the pass: by default an `R16G16B16A16_FLOAT` color target and `D32_FLOAT` depth, which is what `hdr_post` uses. With `gpu_culling` on, draws are indirect and the push constants carry no model matrix or material. The shader must check `kForwardFlagGpuDriven` and read the per-object record from the storage buffer, as `vertexMain` in `engine/assets/shaders_slang/forward_pbr.slang` does.

### Compiling `.slang` shaders in CMake

Use `mosaic_add_slang_shader` (from `cmake/SlangShaders.cmake`):

```cmake
mosaic_add_slang_shader(
  NAME fade
  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/shaders/fade.slang"
  OUTPUT_DIR "${PROJECT_BINARY_DIR}/bin/content/my_game/shaders"
  STAGES vertex fragment
  OUT_FILES_VAR _fade_shaders
)
add_custom_target(my_game_shaders DEPENDS ${_fade_shaders})
add_dependencies(my_game my_game_shaders)
```

The output directory is part of a content pack: mount `content/my_game` (it needs a `pack.json`) and load `shaders/fade.fragment`. Shaders are named without the extension; the device adds the one of its format (`DeviceCaps::shader_extension`, `.spv` on Vulkan).

Each stage compiles its `<stage>Main` entry point (`vertexMain`, `fragmentMain`, `computeMain`, `hullMain`, `domainMain`). To compile a different entry, pass `ENTRY_OVERRIDES fragment:fragmentMainOpaque`; the output keeps the `<NAME>.<stage>.spv` naming, so give the variant its own `NAME`.

CMake compiles every shader with `mosaic-cook cook-shader`, which runs `slangc` and writes a depfile, so editing any `#include`d file rebuilds the shaders that use it. `mosaic-cook` is built for the host before any shader; this needs `MOSAIC_BUILD_TOOLS=ON` (or an installed `mosaic::cook`), and a cross build must set `MOSAIC_COOK_EXECUTABLE` to a host `mosaic-cook`. `MOSAIC_SHADER_TARGETS` selects `spirv`, `dxil` and/or `metal`.

`ShaderPipeline` builds material, fullscreen and compute pipelines from those files. To build a pipeline on the RHI yourself, load modules with `mosaic::gfx::LoadShaderModule(device, assets, "shaders/fade.fragment", rhi::ShaderStage::Fragment)`.

### Checking C++ and Slang struct sizes

Each `.spv` has a `.spv.json` sidecar with the size of its push-constant and uniform blocks. Give `ShaderPipeline` the C++ sizes, and creation returns an `Error` when a shader disagrees:

```cpp
auto pipeline = mosaic::gfx::ShaderPipeline::CreateMaterial(
    device, assets,
    {.vertex_shader = "shaders/water.vertex",
     .fragment_shader = "shaders/water.fragment",
     .block_sizes = {.push_constants = sizeof(mosaic::gfx_3d::ForwardDrawPush),
                     .uniform_blocks = {{"FrameUBO", sizeof(mosaic::gfx_3d::FrameUniforms)}}}});
```

Uniform blocks are matched by the Slang struct name. A C++ struct matches when it covers the shader block and exceeds it by no more than padding to 16 bytes. The check is opt-in, and hot reload does not repeat it. The built-in passes check their push constants through the last argument of `LoadShaderModule`, which skips shaders shipped without a sidecar. `ValidateShaderBlockSizes` runs the same check for pipelines built directly on the RHI.

Push constants are limited to `rhi::MaxPushConstants` = 128 bytes on every backend.

| Struct | Size | Where it goes | Holds |
|---|---|---|---|
| `FrameUniforms` | `736 B` | `UniformBuffer` | Camera, cascades, sun/sky/fog, clusters, IBL, SSAO, velocity, `clip_plane` |
| `ForwardDrawPush` | `128 B` | Push constant (VS + FS) | `model`, `base_color`, `material`, slot numbers |
| `ClusterCullParams` | `160 B` | `UniformBuffer` | `inv_proj`, `view`, depth, viewport, light count |
| `GpuLight` | `64 B` | `StorageBuffer` | Point or spot light |
| `GpuCullCommand` | `48 B` | `StorageBuffer` | World AABB and draw metadata |
| `GpuIndirectDrawCommand` | `20 B` | Indirect buffer | Matches `VkDrawIndexedIndirectCommand` |
| `anim_gfx::SkinningPush` | `24 B` | Push constant (CS) | `vertex_count`, `bone_offset`, four buffer slots |

## Textures

A texture upload is recorded on a command encoder through a `StagingUploader` (`<mosaic/gfx/staging_uploader.hpp>`). Outside the frame loop, submit it with the uploader:

```cpp
#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>

struct BrickTexture {
  mosaic::gfx::GpuTexture2D texture{};
  mosaic::rhi::SamplerHandle sampler{};
};

mosaic::Result<mosaic::gfx_3d::MaterialHandle>
CreateBrickMaterial(mosaic::rhi::RhiDevice &rhi, const mosaic::Assets &assets,
                    mosaic::gfx::StagingUploader &uploader, mosaic::gfx_3d::GpuScene &scene,
                    BrickTexture &out) {
  MOSAIC_TRY_ASSIGN(auto encoder, rhi.BeginCommands(mosaic::rhi::QueueType::Graphics));
  MOSAIC_TRY_ASSIGN(out.texture, mosaic::gfx::LoadTexture2D(rhi, uploader, encoder, assets,
                                                          "textures/brick.ktx2"));
  MOSAIC_TRY(uploader.Submit(rhi, std::move(encoder)));
  MOSAIC_TRY_ASSIGN(out.sampler, mosaic::gfx::CreateLinearRepeatSampler(rhi));
  MOSAIC_TRY_ASSIGN(const u32 sampler_slot, rhi.GetBindlessIndex(out.sampler));
  return scene.CreateMaterial({.albedo_bindless = out.texture.bindless_slot,
                               .sampler_bindless = sampler_slot});
}
```

Create the uploader once with `StagingUploader::Create(device)`. During a frame, record the upload on a pass's `ctx.encoder` or on your own encoder, and call `uploader.Track(frame)` before `EndFrame` so the staging memory is reused only after the GPU has read it. Release textures with `mosaic::gfx::DestroyTexture2D` and samplers with `device.Destroy`. `UploadTexture2D` does the same for pixels you generate yourself.

`mosaic::gfx::LoadTexture2D(device, uploader, encoder, assets, "textures/albedo.ktx2")` reads a KTX2, DDS or image file from mounted packs, records its upload, and returns the bindless slot. Cook textures with [`mosaic-cook cook-texture`](../../tools/README.md). The KTX2 reader accepts only conforming files without supercompression. The FPS sample cooks its crate texture this way at build time (`examples/fps_sample/CMakeLists.txt`) and loads it from its pack.

### Runtime Shader Hot Reload
`ShaderHotReloader` (`<mosaic/gfx/shader_hot_reload.hpp>`) watches a directory of compiled shaders. `Subscribe("fade.fragment", stage, callback)` returns a `ShaderSubscription` that unsubscribes when destroyed; any number of subscribers may share a shader, and each gets its own module. `ShaderPipeline::AttachHotReload` subscribes for you. Call `PollAndReload(device, dt)` once a frame, outside `BeginFrame`/`EndFrame`.

`WatchSources` also recooks changed `.slang` files with `mosaic-cook` (blocking that one poll). It finds out what to cook from the `.spv.json` sidecars next to the compiled shaders, or from `rules` you list. A shader that fails to compile or load is logged and the previous pipeline stays. Destroying a replaced pipeline is safe while frames are in flight, because the RHI releases it only once the GPU is done.

Debug builds of `examples/hello_3d` use all of this: edit `engine/assets/shaders_slang/sky_dome.slang` while it runs. `examples/vulkan_sandbox` draws with a `ShaderPipeline` attached to a reloader: edit `sandbox.slang` and build the `mosaic_shader_sandbox` target. With `MOSAIC_ENABLE_FILE_WATCHER=OFF` (the shipping preset) the watch calls return `UnsupportedFormat`.

`Forward3DPipeline::AttachHotReload(reloader)` subscribes to every shader its configuration uses. After `PollAndReload`, call `ReloadChangedShaders(assets)`: it creates the passes again if one of them changed. Never keep a pointer to a pass (`Pbr()`, `Sky()`) across that call.

## Screenshots and Golden Frames
`mosaic::gfx::FrameCapture` (`<mosaic/gfx/frame_capture.hpp>`) copies a color target or the backbuffer into a readback buffer during a frame. `TryRead()` returns the pixels once the GPU is done without stalling; `Read()` waits. A pooled target must be created with `TextureUsage::TransferSource`.

Every graphical sample takes `--screenshot <path> [--screenshot-frame N]` (default 60) through `mosaic::gfx::ScreenshotOption`. While capturing, `RuntimeHostConfig::fixed_frame_time` advances each frame by exactly `fixed_dt` and ignores input, and GPU timings are off, so frame N repeats:

```bash
python scripts/smoke_run.py --target mosaic_hello_3d --frames 90 --screenshot build/hello_3d.png
```

The `mosaic_golden_frames` CTest entry renders fixed scenes through `Forward3DPipeline` and `Renderer2DPass` and compares them with `tests/golden/`, or with `tests/golden/lavapipe/` on that software renderer (`scripts/compare_images.py`: at most 0.5% of pixels may differ by more than 8 in a channel). It is skipped without a Vulkan device and fails when a reference is missing. After an intended visual change, update the references, look at them, and commit:

```bash
python scripts/golden_frames.py --preset win-mingw-debug --update
```

## 6. GPU Timestamp Profiling Rules

Use `ScopedGpuTimestamp` (`<mosaic/gfx/rhi_pass_utils.hpp>`) or `CommandEncoder::BeginTimestamp` / `EndTimestamp`:

1. **Strictly outside dynamic render passes** (`BeginRendering` / `EndRendering`). Recording timestamps inside an active pass causes Vulkan validation errors.
2. **Paired and non-overlapping** per command buffer.
3. **Asynchronous readback:** `RenderContext::LastGpuTimings()` resolves only after the frame's timeline semaphore completes (zero CPU stalls).

## 7. Performance notes

- **Keep the graph stable.** An unchanged set of targets allocates nothing. Changing a target's size or format replaces every placed target.
- **Upload static meshes once.** `UploadMesh` uses CPU-visible buffers. `UploadMeshDeviceLocal` copies into device-local memory through a `StagingUploader`.
- **Changing geometry:** `UpdateMeshVertices` waits for GPU work that reads the mesh, so it can stall a frame. `UpdateMeshDynamic` creates new buffers instead, and does not wait for a mesh that has its own buffers.
- **Share buffers:** `GpuScene::EnableMegaBuffer` before uploading puts meshes in one vertex and index buffer. With GPU culling, objects that share a pipeline and buffers become one `DrawIndexedIndirectCount`.
- **Reclaim:** `DestroyMesh` frees buffers after the GPU is done with them. For a mesh in the mega-buffer it waits for the GPU first. `Resize` also waits, so call it only when the size changes.
- **Turn off what you do not use** in `Forward3DConfig`.
- **Measure** with GPU timestamps (above) and [RenderDoc](debugging-and-profiling.md), with validation off.

## 8. RHI resources

**Texture views.** `device.CreateTextureView({.texture, .first_mip, .mip_count, .first_layer, .layer_count, .sampled, .storage})` gives a mip or layer range its own bindless slots (`GetBindlessIndex(view, table)`). Storage views cover one color mip. Transition the texture with a `SubresourceRange`: sample in `ShaderReadOnly`, store in `General`. Destroying the texture destroys its views.

**Buffer fills.** `FillBuffer` needs `TransferDestination` usage; synchronize it as `Transfer` / `TransferWrite`.

**Depth and stencil.** Unset `stencil_load`/`stencil_store` follow depth. `depth_resolve = Min/Max` needs `DeviceCaps::depth_resolve_min/max`, plus `independent_depth_stencil_resolve` on stencil formats. Vulkan performs resolves, depth included, at `ColorOutput` / `ColorWrite`.

## 9. Render target memory reuse

`FrameBuilder::Target` declares a transient target. Its contents are undefined at first use, and targets with equal descriptors and disjoint lifetimes share memory in a transient heap.

- The texture exists once `EndFrame` has compiled the graph, so a pass may use only the targets it declares with `Read` or `Write`.
- `Texture`, `BindlessSlot` or `StorageSlot` called on the `FrameBuilder` before `EndFrame` gives the target a dedicated texture for that frame, so the value stays right.
- `HistoryTarget` keeps its contents and layout into later frames. It and imported resources never alias. Passes must leave it in the layout they declare.
- An unchanged graph allocates nothing. A changed one replaces every placed target and heap; the RHI frees the old ones once the GPU is done. A target whose heap cannot be made gets a dedicated texture.
- `ctx.Targets().EstimatedBytes()` is the memory held, and `UnaliasedBytes()` what it would be without aliasing. `RenderContextConfig::alias_targets = false` (or `SetTargetAliasing`) turns sharing off to isolate an aliasing bug.

The Hi-Z pyramid and the bloom chain are each one mipped texture with a view per level, barriered level by level.

## 10. Examples to read

- A minimal pipeline: `examples/hello_3d/src/main.cpp`
- Raw low-level RHI: `examples/vulkan_sandbox/src/main.cpp`
- Every pipeline feature: `examples/fps_sample/src/fps_render.cpp`
- Tessellation, parallax mapping, MSAA/TAA/FXAA and GPU skinning: `examples/tps_sample/src/tps_render.cpp`
