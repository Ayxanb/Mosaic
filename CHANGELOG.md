# Changelog

All notable changes to Mosaic are documented in this file.

The format follows [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/) and the project follows the versioning rules in [Versioning and ABI](docs/reference/versioning-and-abi.md).

## [Unreleased]

## [0.3.2] - 2026-12-31

### Changed

- First-party targets precompile the standard library headers, which makes a full build about a tenth faster. `MOSAIC_PCH=OFF` turns it off; it is off by default in projects that include Mosaic as a subdirectory.
- The code of the engine and the editor is simpler and shorter, with the same behavior and public API.

### Fixed

- Physics: colliders with a mirrored scale are solid. Mesh colliders let bodies fall through, and boxes collapsed to a thin shape.
- Logging: a fatal error reaches the crash handler even when a log sink is stuck, and a sink may log before `logging::Initialize`.
- Editor: the behavior tree debugger no longer reads past its table of names for a node kind it does not know.

## [0.3.1] - 2026-12-31

### Fixed

- `world::UpdateTransforms` gives children their local pose when the parent loses its transform, and moves an entity without `TransformComponent` when it gets a new parent.
- The samples `vulkan_sandbox`, `fps_sample` and `tps_sample` turn on Vulkan validation in debug builds only. Before, release builds ran it too where the Vulkan SDK is installed.
- Skinned glTF files with a scaled node above their joints, such as characters exported by Blender, are no longer drawn at the wrong size.

### Security

- Loaders reject more broken files, and take time and memory in proportion to the file. [SECURITY.md](.github/SECURITY.md) lists the limits.
  - Animation graphs: an expanded graph has at most 65536 nodes and 256 MiB. Chains of nodes of any length load.
  - Scenes, prefabs and world binaries: deep hierarchies and entities with very many relations load in linear time, and every link is checked before the first is made.
  - World binaries: strings and arrays that records share may expand to 512 MiB more than the file.
  - JSON patches: `$mixins` copy at most 512 MiB, and `$remove` takes linear time.
  - Fonts: tables and glyph outlines are checked before stb_truetype reads them. A damaged glyph is not drawn, and neither is one that no atlas page can hold.
  - glTF: a file that several buffers name is read once. DDS: the faces of a cubemap must be square.
  - Editor: a shader with an unfinished `#include` line no longer ends the editor, and very large graphs, material layouts and patched arrays open.
- Assimp is updated to 6.0.6, which limits the arrays of an FBX file to 256 MiB.
- Fuzz harnesses for prefabs, materials, fonts, images, style sheets, text tables, key bindings, settings, shader sidecars, shader dependency files and the editor's own files.

## [0.3.0] - 2026-12-31

### Added

- `install.ps1`, `install.sh` and `scripts/setup.py` set up Windows and Linux with one command: tools, SDK and editor, or with `--release` a published SDK and the compiler it needs. The SDK gets a `toolchain.cmake` for projects that use it. On Windows the editor gets a Start menu shortcut, unless `--no-path` is given. The setup ends with the commands that copy, build and run a first game.
- `find_package(Mosaic)` warns when a project uses another compiler than the SDK was built with.
- `templates/mosaic-game`, a small windowed 3D game to copy, and the CMake function `mosaic_add_game_content`, which places a game's content next to the program and makes `cmake --install` write a folder that runs without the SDK. With a shared SDK on Windows it also copies the DLLs next to the program.
- `templates/mosaic-game` has a pause menu for display, language and key settings, which are kept for each player.
- `assets::TextTable` reads translated text from `lang/<language>.json`, with a fallback language; packs can patch it.
- `StepUI` moves the focus with the arrow keys, and with a gamepad through `UIFrameInput::navigate`.
- `ActionMap::ListAxes` and `SetPrimaryAxisKeyBinding` rebind the keys of an axis.
- `window::SetFullscreen` and `RenderContext::SetVsync` change the display settings while a game runs.
- `BindCallbacks(state)` forwards the host callbacks to the methods of an object, `RenderContext::RenderFrame` runs one whole frame, and `Forward3DPipeline::AttachHotReload` and `ReloadChangedShaders` reload the built-in shaders.
- `anim_gfx::GpuSkinnedMesh::RegisterWith` and `Submit` draw a skinned mesh, with one part per submesh.
- Editor: the `library` in `game.json` needs no file extension; the platform's is added.
- Editor: unsaved work is copied while the editor runs and offered again after a crash.
- Editor: a panel rail on the left, play buttons in the title bar, and a layout of its own for every workspace.
- Editor: shortcuts can be changed, build errors open at their line with a click, and node graphs zoom.
- Editor: five more themes, slow drifting lights behind the panels, and Reduce Motion, which stills every animation.
- `ecs::RuntimeMeshComponent` and `gfx_3d::RuntimeMesh`: geometry that a program makes while it runs, uploaded, shared and released by `gfx_3d::MeshAssets`.
- Module `mosaic.ui` (`ui::MakeUiModuleDesc`), which registers the widget components, and `ui::AppView` with `ui::StepAppView`: where the world is shown, the pointer in it, and what its UI took.
- `gfx_2d::Scene2DAssets` and `Renderer2DInput::assets`: the textures and TrueType fonts that 2D and UI components name, loaded in the background.
- `encode_srgb` in `gfx::HudDesc` and `gfx_2d::Renderer2DPassDesc`, for targets that hold sRGB-encoded color without an `_SRGB` format.
- `mosaic::standalone`: `standalone::Run` shows one project in a window of its own. `mosaic_add_game_content(<target> PROJECT <directory>)` packages it.
- `gfx_3d::RegisterSceneComponents`, the names that scenes use for lights, cameras and meshes.
- Preset `win-mingw-shared-profile`: optimized engine DLLs, for an optimized editor that loads game code.
- Editor: the UI of a playing world is drawn in the viewport and takes the pointer and the keys; "Use as Startup Scene"; new code projects can also be built as a program that runs without the editor.

### Changed

- **Breaking:** `find_package(Mosaic)` refuses a debug project with an optimized SDK and the reverse. Set `CMAKE_BUILD_TYPE` to match the SDK, or install an SDK from a preset of the other kind.
- **Breaking:** functions that return `VoidResult` are `[[nodiscard]]`, among them `App::Provide`, `App::StepFixed`, `App::Shutdown` and all of `Schedule`. Check the result, or pass it on with `MOSAIC_TRY`.
- **Breaking:** `Forward3DConfig::enable_water`, `enable_decals`, `enable_outlines` and `enable_particles_3d` are now `water`, `decals`, `outlines` and `particles_3d`, like the other features.
- **Breaking:** the render pass classes, `rhi_pass_utils.hpp` and the buffers of `GpuScene` are [advanced API](docs/reference/versioning-and-abi.md#advanced-api), which may change in a minor release without a deprecation period.
- The SDK no longer defines `JSON_NOEXCEPTION`, `JSON_HAS_FILESYSTEM` and `JSON_HAS_EXPERIMENTAL_FILESYSTEM` in projects that use it. A project that relied on them for its own nlohmann/json defines them itself.
- `templates/mosaic-game` keeps its rules in ECS systems that run in fixed steps with the physics module, instead of moving everything in `OnUpdate`. Its GPU objects are destroyed in the right order by themselves.
- `mosaic::u8`, `mosaic::f32` and the other number types are declared in `<mosaic/base/defines.hpp>`, not only in `<mosaic/app/schedule.hpp>`.
- Writing `TransformComponent` is enough to move an entity: `world::UpdateTransforms` finds what changed.
- miniaudio is now 0.11.26, with fixes to its decoders, its asynchronous loading and the playback of sounds up to their end.
- `ActionMap::LoadBindings` keeps the bindings of actions and axes that the file does not name. Before, it removed them.
- `DecalPass`, `OutlinePass` and `Particle3DPass` are created from a descriptor, like the other passes.
- `--dump-graphs` logs the frame graph only when it changes, and every sample with a `RenderContext` honors it. `gfx::FrameGraph::Execute` is no longer `const`.
- SDL3, zlib, volk and Assimp are downloaded as release archives and checked against a SHA-256. An installed volk is no longer used. Sanitizer builds compile their own zlib, and AddressSanitizer covers the third-party libraries that the build compiles.
- `mosaic::TypeIdOf` is the only source of type identity. `base::TypeNameHash` is gone and `ecs::ComponentKeyFor`, `ResourceKeyFor` and `RelationKeyFor` are no longer `constexpr`.
- `gfx_3d::GpuScene::SubmitInstanced` and `InstancedBatch` have no `custom_data` any more: no shader read it as such. The fields of `GpuInstanceData` are named as in the shaders.
- Shaders are named without the file extension: `"shaders/fade.fragment"` instead of `"shaders/fade.fragment.spv"`. This applies to `gfx::LoadShaderModule`, the `ShaderPipeline` descriptors, whose `*_spv` fields are now `*_shader`, the `shader_path` fields of the compute passes, and `ShaderHotReloader`, whose event has `name` instead of `filename`. `rhi::DeviceCaps` has the `shader_format` and `shader_extension` of the device, and `gfx::ValidateShaderBlockSizes` takes the caps.
- An example is built only when every module it uses is enabled.
- `engine/modules.json` lists every module with the modules it requires, and the CMake options, build order, SDK dependencies and layering check follow it. Turning a module off also turns off the modules that need it instead of failing. An RHI backend is a directory with a `backend.cmake`.

### Deprecated

These still work, and will be removed in the next minor release after this one.

- `input::DrainTextInput` and `DrainRawKeyEvents`, which never emptied anything; call `GetTextInput` and `GetRawKeyEvents`.
- `input::GetMouseDelta`; call `GetMouseDeltaF`, which returns nothing while the UI has the mouse.
- `input::GetPreviousMousePosition`; keep the result of `GetMousePosition` from the frame before.
- `input::ActionSet`, `InputMap`, `ActionRef` and `AxisRef`; call `ActionMap` and keep the ids that it returns.
- `platform::g_platform_state`, and with it `PlatformState`, `WindowState` and `InputState`; call the functions of `mosaic::input` and `mosaic::window`.
- The overloads of `physics::Scene::RayCast`, `RayCastAll`, `SweepSphere`, `OverlapSphere` and `OverlapBox` that take a `layer_mask`; pass `physics::QueryFilter{.layer_mask = mask}`.
- `RigidbodyComponent::is_sensor`; set `ColliderComponent::is_trigger`, which does the same. Scenes that contain `is_sensor` still load.
- The macros `LOG_*`, `PROFILE_*` and `REFLECT_*`; write `MOSAIC_` in front of them. Define `MOSAIC_NO_UNPREFIXED_MACROS` to leave the old names out, for example when another library has the same ones.
- `TransformComponent::dirty`, which has no effect any more; remove the assignments.
- `ecs::World::SparseStorage`, `ArchetypeStorageMutable`, `NotifyComponentAddedById`, `StorageOwners`, `RebindComponent` and `RemoveHooksIf`, which are internals of the engine; use `View`, `TryGet` and `Add`.

### Removed

- **Breaking:** `events::RegisterRaw`, `UnregisterRaw`, `DispatchRaw`, `EventTypeID`, `RegisterEventTypeID` and `ErasedHandler`, now in `events::detail`; call `Register`, `Unregister` and `Dispatch`.
- **Breaking:** the namespace `input::internal`, now `input::detail`. To ignore the user's input, call `SetCaptureKeyboard` and `SetCaptureMouse`.
- **Breaking:** the test hooks `ActionMap::InjectSynthetic*ForTest`, `ActionMap::ClearSyntheticGamepadsForTest` and `AsyncAssetLoader::NotifyFileChangedForTest`. They have no public replacement.
- `setup.bat` and `scripts/setup.ps1`; use `install.ps1`.
- `ui::UpdateUILayoutAndButtons`; call `ui::StepUI`.
- `ecs::CommandBuffer::CreateDeferred` and `DeferredEntity`; pass the components to `Create`. Cached queries and the epochs behind them.
- `scene::SaveWorldState`, `LoadWorldState` and `UpdateSceneTransforms`; call `serialize::SaveWorldToBlob`, `LoadWorldFromBlob` and `world::UpdateTransforms`.
- `jobsystem::ParallelInvoke`, `CVarRegistry::ResetAllToDefaults`, `physics::PhysicsScene::ShiftOrigin`, `stats::FrameStats`, `animation::AnimGraphBuilder`, `<mosaic/core/logging.hpp>` (include `<mosaic/base/logging.hpp>`), `DispatchIndirect`, `BlitTexture`, `CreatePlacedBuffer` and `GetBufferDeviceAddress` of the RHI, and the option `MOSAIC_JOLT_DOUBLE_PRECISION`.
- The unused vendored LZ4 and the prebuilt Assimp path under `engine/vendor/assimp/`.
- `window::GetRequiredSurfaceExtensions` and `window::CreateNativeSurface`, which only the Vulkan backend could use.
- `gfx::kSpirvMagic`.
- `MOSAIC_RHI_IS_VULKAN` and `MOSAIC_USE_VOLK` in the installed CMake package; `MOSAIC_RHI_BACKEND` names the backend.
- The CMake variables `MOSAIC_PLATFORM_NAME` and `MOSAIC_PLATFORM_DEF`. They selected no sources, so they could not add a platform.

### Fixed

- The audio runtime warns that the device was lost only when it was. Before, it warned at every shutdown, and the editor at every end of play mode.
- `platform::fs::WriteFileAtomic` on Windows waits up to half a second for a program, such as a virus scanner, that has the older file open. Before, saving could fail at random.
- Editor: a `library` in `game.json` with a drive letter is refused on Linux too, not only on Windows.
- Editor: it compiles on Linux with GCC 14.
- Components, resources, services and events whose types have the same name in the anonymous namespaces of two files no longer share an id and corrupt each other. An ECS component id that is reused with another size or alignment aborts.
- `platform::fs::ReadFile` and `ReadTextFile` return an error for a directory on POSIX instead of aborting.
- Collecting garbage while another thread submits no longer marks the RHI device as lost.
- GPU-driven cascade shadows no longer fail the frame in which the casters outgrow the indirect buffer.
- `cmake --install` no longer deletes the `pkgconfig` directory of the install prefix.
- Editor: reloading the game library while the "Add Component" list is open, or changing `game.json` during a build, no longer reads freed memory.
- Configuring with `MOSAIC_ENABLE_AUDIO`, `AI`, `INPUT`, `STATS` or `SCENE` off no longer fails.
- GPU-driven skinned meshes get motion vectors for their deformation.
- Instanced batches submitted with `custom_data` no longer read another vertex buffer.
- A windowed Vulkan device keeps `VK_KHR_portability_enumeration` enabled, which MoltenVK needs.
- With the null RHI, windows are no longer created for Vulkan.
- Configuring a Vulkan build stops with a clear message when the Vulkan headers are older than `1.4.321`, which cannot compile the engine.
- Editor: a new game project is built with the compiler and build type of the editor, so that the editor can load it, and its library has the expected file name on macOS.
- `mosaic-cook` accepts paths outside the system code page on Windows.
- In a JSON patch, `$append`, `$prepend`, `$remove` and `null` next to a nested `$mixins` act on the base file instead of on the mixin.
- Navigation agents, alone and in a crowd, cross off-mesh links instead of stopping where the link begins.
- 2D sprites without a sampler of their own are sampled correctly.
- Text typed in a frame that does not read it no longer appears in a later one.
- `ZipStreamWriter::Finish` fails after an entry could not be written, instead of finishing a broken archive.
- A component field too large for the world save format is rejected when it is compiled, instead of being saved wrong.
- The memory of worker frame arenas is returned when the job system stops.
- The hot-reload loader finds a library given by a relative path.
- The POSIX crash handler no longer loads the unwinder inside the signal handler.
- Several libraries can be hot-reloaded from the same shadow directory at the same time.
- `platform::fs::WriteFileAtomic` is safe when several threads or processes write the same file, and leaves the old or the new file after a power loss.
- A `FileWatcher` can be destroyed from its own callback, and a moved-from `platform::Process` can be used without a crash.
- `kToolchainAbiHash` tells shared builds and Clang sanitizer builds apart, so a library from the wrong one is refused.
- Event listeners that are removed while an event is dispatched are no longer called.
- Moving into an `App`, or destroying it, shuts the old one down like `Shutdown()` does.
- CVars and frame times ignore values that are not finite, and `RuntimeHost` refuses a `minimized_fps` other than 0 or 1 to 10000.
- An added hook that destroys the entity or removes the component stops the hooks that follow, instead of running them on a dead entity.
- Destructors of ECS resources may use the `ResourceContext` that destroys them.
- The hooks that keep parents and children consistent run only once in builds with shared modules.
- Queries of `DynamicBvh` no longer miss entries in deep trees, and the spatial structures handle very large coordinates.
- Editor: renaming an asset changes only fields that hold asset references, updates open documents, reports components it cannot check, and undoes everything if a file cannot be written.
- Editor: game builds and library reloads continue while the window is minimized.
- Editor: saving no longer ends play mode, and project settings that cannot be read are never replaced.
- Editor: a file that another program changed is not written over without a question.
- Editor: a project asks again before it runs build commands that have changed.
- Editor: an SDK of the other build type is refused when configuring, and an editor with a static engine says why it loads no game code.

### Migrating to 0.3.0

1. In every `pack.json`, set `"host_api": "^0.3.0"`, which means `[0.3.0, 0.4.0)`. A native module with `mosaic::HostApiRange()` needs no edit, only a rebuild against the 0.3.0 SDK.
2. Ask for `find_package(Mosaic 0.3)`, and set `CMAKE_BUILD_TYPE` to the kind of build that the SDK is.
3. Use or pass on every `VoidResult`; the compiler names the places.
4. Name shaders without `.spv`, and rename the `*_spv` descriptor fields to `*_shader`.
5. Rename `Forward3DConfig::enable_water`, `enable_decals`, `enable_outlines` and `enable_particles_3d` to `water`, `decals`, `outlines` and `particles_3d`.
6. Replace what is listed under Removed. What is listed under Deprecated still compiles, with a warning that names the replacement.

## [0.2.0] - 2026-12-27

Initial tagged release. "Changed" and "removed" below are relative to the untagged 0.1.0 source tree.

### Added

- `platform::Process` and `platform::ShowInFileManager` in `<mosaic/platform/process.hpp>`: start a program without a shell, capture its output, and end it together with everything it started. `mosaic-cook` starts `slangc` this way, so a `.bat` or `.cmd` can no longer stand in for it.
- A root `VERSION` file as the only version source, and `<mosaic/base/version.hpp>` with `MOSAIC_VERSION_MAJOR`, `MOSAIC_VERSION_MINOR`, `MOSAIC_VERSION_PATCH`, `MOSAIC_VERSION_STRING`, `mosaic::GetEngineVersion()` and `mosaic::GetHeaderVersion()` to detect a header and library mismatch.
- `mosaic::kHostApiVersion` and `mosaic::HostApiRange()` in `<mosaic/modules/semver.hpp>`.
- `MOSAIC_LINK_MODE=SHARED`, which builds one DLL or shared object per module.
- Relocatable SDK consumers that are built and run against an installed package: headless, 2D, 3D with a consumer shader, physics and audio.
- Runtime glTF (`.glb`, `.gltf`) loading in every build, with external URIs resolved through `Assets`.
- `AssetReader` for chunked reads, and `gfx::LoadTexture2D`.
- `mosaic-cook cook-mesh`, and in `cook-shader` DXIL output, hull and domain stages, `--depfile` and `--slang-reflect`.
- RHI texture views, `CommandEncoder::FillBuffer`, separate stencil load and store, `MIN`/`MAX` depth resolve, `DeviceCaps::integrated_gpu` and `VK_EXT_device_fault` logging.
- Transient render target aliasing, frame capture with `--screenshot` in the samples, and `ShaderHotReloader` subscriptions with recompilation through `slangc`.
- Window hooks for custom title bars: `Flags::Transparent`, `SetBackdropEffect` (Mica and Acrylic on Windows 11 22H2), `SetHitTestCallback`, `GetContentScale` and `IsTransparent`, and `RuntimeHostConfig::window_flags`.
- One swapchain per window from one device (`SwapchainDesc::window`, `RenderContextConfig::window`), and `rhi::CompositeAlpha` with `RhiDevice::GetSwapchainCompositeAlpha`.
- Several `Forward3DPipeline` instances in one frame, each at the size of its output (`Forward3DFrameInput::target_prefix`, `FrameBuilder::BeginView`).
- `FieldMeta` and `REFLECT_FIELD_META`: hint, label, tooltip, unit, range and step of a reflected field, in `ComponentFieldDesc::meta`, with the names of an enum field in `ComponentFieldDesc::enumerators`. The engine's components carry them.
- A source radius parameter on point and spot lights.
- ECS state is carried across a module hot reload (`ReloadHooks`, `scene::BindEcsHotReload`).
- `examples/dedicated_server`: a headless server with streamed and cached zone data, CVar settings, spatial interest queries, checkpoint replay and hot-reloadable rules.
- `assets::AssetRef` component fields are serializable, so `Sprite`, `Tilemap` and the other components that hold one can be registered in a `TypeRegistry`.
- `gfx_3d::EntityPicker`, which returns the rendered entity under a viewport position.
- `ecs::MeshAssetComponent` and `gfx_3d::MeshAssets`: entities name their mesh and material by virtual path, so scenes and world blobs keep them, and files are loaded in the background and can be reloaded. `gfx_3d::MaterialAsset` is the JSON material file, and `gfx::UploadDecodedTexture2D` uploads a texture decoded elsewhere.
- `events::MouseLeft`, sent when the pointer leaves a window and part of `RuntimeEvent`, and `window::SetTextInput` and `SetTextInputArea` for input methods and on-screen keyboards.
- `RuntimeHostConfig::minimized_fps`, 60 by default: the frame limit while the window is minimized.
- For tools: `FrameGraph::Resources` and `Passes`, `RenderContext::LastGpuTimingsFrame` and `LastPresentMs`, `ComponentFieldDesc::default_element`, the enumerators of lists of enums, `FieldMeta::asset`, `ecs::World::CopyHooks`, names for behavior tree nodes, and `ai::Blackboard::Values` and `IsChildRunning`.
- `Assets::Unmount` removes one pack. On Windows its archive can then be replaced.
- `audio::MakeAudioModuleDesc(false)` leaves the output device closed until `Runtime::Initialize`.
- A warning that counts, by kind, the RHI resources that are alive when their device is destroyed.
- Imported `.obj` files read their `.mtl`, and imported materials the texture files beside the model.
- Audio: voice handles, occlusion filtering, chunked streaming and Ogg Vorbis decoding.
- Input: name-based binding files, several gamepads and pad capture.
- Fuzz harnesses for packs, manifests, JSON patches, glTF, KTX2, scenes, world binaries and SPIR-V reflection.
- `scripts/package_sdk.py`, which builds a relocatable SDK archive and tests the extracted copy, and a workflow that publishes checked archives for a version tag.
- Notices in `THIRD_PARTY_LICENSES.md` for the fetched libraries that are redistributed: Assimp with its bundled libraries, SDL3, volk and zlib.
- Guides, tutorials, security and support policies, and an API reference generator (`scripts/gen_api_docs.py`).

### Changed

- **Breaking:** the host API version that modules and packs are checked against is now the engine version (`0.2.0`), not a fixed `1.0.0`. See [Migrating to 0.2.0](#migrating-to-020).
- **Breaking:** `find_package(Mosaic)` compatibility is `SameMinorVersion` while the version is 0.x.
- **Breaking:** `MOSAIC_API` and `MOSAIC_EXPORT` are replaced by one `MOSAIC_<MODULE>_API` macro per library.
- **Breaking:** namespaces of `gfx`, `gfx_3d` and `rhi` code match their CMake targets. `core/json_view.hpp` is now `core/json_reflect.hpp`.
- **Breaking:** runtime components use `-Z` forward and radians. Physics component schema 2 migrates the old degree fields.
- **Breaking:** physics, input, CVar and filesystem I/O functions return `Result` types; some getters lose their `Get` prefix.
- **Breaking:** scenes, prefabs and binary worlds are driven by one application-owned `serialize::TypeRegistry`.
- **Breaking:** schedule stages have a cadence (frame begin, fixed, frame, render) that `RuntimeHost` steps, and modules own their services and systems.
- **Breaking:** sounds are virtual paths read through `Assets`; one-shot sounds return a `VoiceHandle` and no longer expire after 30 seconds.
- **Breaking:** `GpuSkinningPipeline` is replaced by `GpuSkinningPass`, `ShaderHotReloader::RegisterShader` by `Subscribe`, and `SetPreUnloadHook` by `SetHooks`.
- **Breaking:** input binding files are versioned JSON with names. Files in the earlier numeric layout are rejected.
- **Breaking:** scene files store `LightComponent::type` and `CameraComponent::projection` by name. A file that still has a number is rejected with an error that names the field; replace 0, 1 and 2 with `"DIRECTIONAL"`, `"POINT"` and `"SPOT"`, and 0 and 1 with `"Perspective"` and `"Orthographic"`. World blobs load unchanged: an enum field saved before its enum had a `REFLECT_ENUM` keeps its value.
- `DynamicBvh` and `SpatialHash3D` share one set of query functions.
- Scene files keep `ecs::Entity` fields and registered relations, as indices into the document's `entities`, for scenes and prefabs. `SerializeScene` logs what it cannot keep: component types without a JSON form, and references to entities that are not saved.
- World blobs are deterministic: saving twice, or saving after a restore into an empty or cleared world, gives the same bytes.
- The animation module registers `AnimatorComponent` and `AnimationGraphComponent` with their reflected fields, so scenes and world blobs keep them.
- Assimp (`.fbx`, `.obj`) is used only when `MOSAIC_ENABLE_IMPORTERS` is on.
- The HDR scene format is `R11G11B10_FLOAT`, and forward shading, shadows, culling and post-processing shaders were revised.
- The Null RHI backend always validates.

### Removed

- The process-wide `FrameAllocator` instance, the layered navigation grid, task board, standalone IK system and animation driver, and other unused allocator, ECS, CVar and stats interfaces.
- The `patches` list in `pack.json`. A file at the same virtual path as a lower pack's file is the patch.
- `SetPathResolver` and `PlaySoundAsync` in audio.
- `rhi::ResidencyGroupHandle`, which no function created or accepted.
- The procedural PBR surface map generators in `graphics/texture_utils.hpp`; the samples carry their own.
- `GpuMaterial::detail_scale` and the unused light shadow settings. Shadow distance and cascade split are frame inputs.

### Fixed

- A `Parallel` that fails before it reaches a child that was running aborts that child too.
- Source-format models and clips loaded from a path read only files in their own directory, and an `.obj` height map is no longer used as a normal map.
- Change detection reports changes made after a system ran in the same step, and old change ticks no longer wrap round to look new.
- Command buffer flush re-entrancy, scheduler recompilation after systems change, and resource lookup racing with registration.
- Mesh buffer growth and failed mesh uploads are synchronized with the copies around them; staged bytes are flushed before the submit that uses them.
- Reading a transform from JSON replaces the one the entity has instead of aborting.
- Scenes and world blobs keep the geometry of `MeshColliderComponent`. Older files load as before, without it.
- Ambient occlusion at half resolution, the default, no longer bands flat ground.
- Sun shadows no longer draw a faint pattern of rings on lit surfaces at an angle to the sun.
- Shadows and the CPU draw path use the same level of detail as the main view; additive materials use additive blending.
- Aliased transient targets are synchronized, and a color output wait was added after an MSAA depth resolve.
- Asset, zip, shader, mod and hot-reload paths are treated as UTF-8.
- Animation keeps variables and montages set before the first evaluation and ends montages whose clip is missing or reversed.
- JSON is saved atomically, and scene documents with another `schema_version` are rejected.
- Loading a world blob into a cleared world no longer numbers its entities in another order than they were saved in.
- A completion callback of `AsyncAssetLoader` can cancel another of the same poll or shut the loader down, and a reload listener removed during a dispatch is not called.
- A windowed window opens with the requested size in pixels on displays scaled above 100 %, instead of smaller.

### Migrating to 0.2.0

Packs and modules that accept only `[1.0.0, 2.0.0)` no longer mount or activate.

In each `pack.json`, change `host_api`:

```json
"host_api": "^0.2.0"
```

`^0.2.0` means `[0.2.0, 0.3.0)`. The `version` of your pack and the version ranges in `deps` describe packs, not the engine, and stay as they are.

In each native module, change the `ModuleDesc` range and rebuild it against the 0.2.0 SDK. `mosaic::HostApiRange()` accepts `[0.2.0, 0.3.0)` when built against 0.2.x:

```cpp
desc.host_api = mosaic::HostApiRange();
```

A program that passes its own `host_api` argument to `MountPack`, `MountPackSet`, `MountEngineDefaults` or `ActivateModules` should pass `mosaic::kHostApiVersion` or drop the argument.
