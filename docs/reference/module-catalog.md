# Module Catalog & Maturity Matrix

Authoritative map of every Mosaic module: CMake target, C++ namespace, feature toggle, headless safety, key public headers, and **honest maturity tier**.

## Maturity Tiers

| Tier | Meaning |
|---|---|
| **Production** | Wired into real samples/tools and covered by automated unit/integration tests. |
| **Beta** | Compiled and warning-clean, but missing either use in a bundled sample or automated tests. |
| **Experimental** | Early/minimal implementation with limited coverage; API may change or be pruned. |

The render passes of a Production module can still be [advanced API](versioning-and-abi.md#advanced-api), which may change in a minor release.

## Complete Module Table

| CMake Target | C++ Namespace | `MOSAIC_ENABLE_*` | Headless Safe | Maturity | Key Public Headers |
|---|---|---|---|---|---|
| `mosaic::base` | `mosaic::` | Always ON | Yes | **Production** | `base/error.hpp`, `base/allocator.hpp`, `base/hash.hpp`, `base/reflect.hpp`, `base/logging.hpp`, `base/json.hpp`, `base/export.hpp`, `base/check.hpp`, `base/version.hpp` (generated) |
| `mosaic::math` | `mosaic::` / `glm::` | Always ON | Yes | **Production** | `math/math.hpp`, `math/aabb.hpp` |
| `mosaic::spatial` | `mosaic::spatial::` | Always ON | Yes | **Production** | `spatial/bvh.hpp` (used by `gfx_3d` picking and `examples/dedicated_server`), `spatial/spatial_hash_3d.hpp` (used by `ai` navmesh) |
| `mosaic::platform` | `mosaic::platform::`, `mosaic::window::`, `mosaic::input::` | Always ON | Yes | **Production** | `platform/platform.hpp`, `platform/window.hpp`, `platform/input.hpp`, `platform/filesystem.hpp` |
| `mosaic::core` | `mosaic::core::`, `mosaic::jobsystem::`, `mosaic::cvar::` | Always ON | Yes | **Production** | `core/jobsystem.hpp`, `core/vm_arena.hpp`, `core/crash_reporter.hpp`, `core/profiler.hpp`, `core/json_reflect.hpp`, `core/cvar.hpp` |
| `mosaic::stats` | `mosaic::stats::` | `STATS` | Yes | **Production** | `stats/frame_stats.hpp` |
| `mosaic::rhi` | `mosaic::rhi::` | `RHI` | Null RHI | **Production** | `rhi/rhi_device.hpp`, `rhi/types.hpp`, `rhi/renderdoc_hook.hpp` |
| `mosaic::modules` | `mosaic::` | Always ON | Yes | **Production** | `modules/module.hpp`, `modules/abi_hash.hpp`, `modules/semver.hpp`, `modules/hot_reload.hpp` |
| `mosaic::assets` | `mosaic::`, `mosaic::assets::` | Always ON (`IMPORTERS`, `FILE_WATCHER` optional) | Yes | **Production** | `assets/assets.hpp`, `assets/zip_pack.hpp`, `assets/pack_manifest.hpp`, `assets/mesh_loader.hpp`, `assets/texture_loader.hpp`, `assets/procedural_mesh.hpp`, `assets/asset_cache.hpp`, `assets/async_asset_loader.hpp` |
| `mosaic::app` | `mosaic::` | Always ON | Yes | **Production** | `app/app.hpp`, `app/runtime_host.hpp`, `app/schedule.hpp` |
| `mosaic::ecs` | `mosaic::ecs::` | `ECS` | Yes | **Production** | `ecs/world.hpp`, `ecs/query.hpp`, `ecs/ecs_runtime.hpp`, `ecs/components_core.hpp`, `ecs/command_buffer.hpp`, `ecs/transforms.hpp`, `ecs/world_hierarchy.hpp` |
| `mosaic::input` | `mosaic::input::` | `INPUT` | Yes | **Production** | `input/actions.hpp`, `input/module.hpp` |
| `mosaic::serialize` | `mosaic::serialize::` | `ECS` | Yes | **Production** | `serialize/type_registry.hpp`, `serialize/world_serializer.hpp`, `serialize/hot_reload_binding.hpp` |
| `mosaic::scene` | `mosaic::scene::` | `SCENE` | Yes | **Production** | `scene/scene.hpp`, `scene/prefab.hpp` |
| `mosaic::gfx` | `mosaic::gfx::`, `mosaic::gfx::text::` | `GFX` | Null RHI | **Production** | `gfx/frame_graph.hpp`, `gfx/render_context.hpp`, `gfx/staging_uploader.hpp`, `gfx/font_atlas.hpp`, `gfx/text_layout.hpp`, `gfx/hud_renderer.hpp`, `gfx/texture_utils.hpp`, `gfx/shader_pipeline.hpp`, `gfx/shader_hot_reload.hpp` |
| `mosaic::ui` | `mosaic::ui::` | `UI` | Yes | **Production** | `ui/components.hpp`, `ui/layout.hpp`, `ui/style_sheet.hpp`, `ui/app_view.hpp`, `ui/module.hpp` |
| `mosaic::gfx_2d` | `mosaic::gfx_2d::` | `GFX_2D` | Null RHI | **Production** | `gfx_2d/renderer_2d.hpp`, `gfx_2d/renderer_2d_pass.hpp`, `gfx_2d/scene_2d_assets.hpp`, `gfx_2d/components.hpp` |
| `mosaic::gfx_3d` | `mosaic::gfx_3d::` | `GFX_3D` | Null RHI | **Production** | `gfx_3d/forward_3d_pipeline.hpp`, `gfx_3d/gpu_scene.hpp`, `gfx_3d/ecs_render_sync.hpp`, `gfx_3d/mesh_assets.hpp`, `gfx_3d/scene_components.hpp`, `gfx_3d/render_passes.hpp`, `gfx_3d/clustered_lighting.hpp`, `gfx_3d/gpu_cull_pass.hpp`, `gfx_3d/ssao_pass.hpp`, `gfx_3d/water_surface_pass.hpp`, `gfx_3d/decal_pass.hpp`, `gfx_3d/outline_pass.hpp`, `gfx_3d/particle_3d_pass.hpp`, `gfx_3d/post_process_pass.hpp`, `gfx_3d/depth_convention.hpp`, `gfx_3d/debug_draw.hpp` |
| `mosaic::physics` | `mosaic::physics::` | `PHYSICS` | Yes | **Production** | `physics/scene.hpp`, `physics/components.hpp`, `physics/physics_events.hpp`, `physics/module.hpp` |
| `mosaic::audio` | `mosaic::audio::` | `AUDIO` | Yes (graceful no-device) | **Production** | `audio/audio_runtime.hpp`, `audio/components.hpp`, `audio/module.hpp` |
| `mosaic::animation` | `mosaic::animation::` | `ANIMATION` | Yes | **Production** | `animation/anim_graph.hpp`, `animation/locomotion.hpp`, `animation/ik.hpp`, `animation/montage.hpp`, `animation/skinning.hpp` |
| `mosaic::anim_physics` | `mosaic::anim_physics::` | `ANIM_PHYSICS` | Yes | **Production** | `anim_physics/ragdoll.hpp`, `anim_physics/ground.hpp`, `anim_physics/module.hpp` |
| `mosaic::ai` | `mosaic::ai::` | `AI` | Yes | **Production** | `ai/crowd_agent.hpp`, `ai/tiled_navmesh.hpp`, `ai/behavior_tree.hpp` |
| `mosaic::anim_gfx` | `mosaic::anim_gfx::` | `ANIM_GFX` | Null RHI | **Production** | `anim_gfx/gpu_skinning_runtime.hpp` |
| `mosaic::standalone` | `mosaic::standalone::` | `STANDALONE` | Null RHI | **Production** | `standalone/standalone.hpp` |

The [dependency diagram](../ARCHITECTURE.md#acyclic-dependency-dag) shows what each module needs. Link a module by its CMake target, for example `target_link_libraries(game PRIVATE mosaic::app mosaic::ecs)`.

## Naming & API Notes

1. **Graphics targets vs namespaces:** namespaces match CMake targets. `mosaic::gfx` contains FrameGraph scheduling and shared context/upload/font-atlas/text/HUD primitives under `<mosaic/gfx/...>`, `mosaic::gfx_3d` the 3D PBR/culling/shadow/world/post-processing classes under `<mosaic/gfx_3d/...>`, `mosaic::gfx_2d` the 2D runtime under `<mosaic/gfx_2d/...>`, and `mosaic::ui` the headless-safe Rank 4 layout, Pack #0 + RFC 7396 stylesheet, focus, and retained widget system under `<mosaic/ui/...>`; ECS components stay in `mosaic::ecs`.
2. **`module.hpp` headers:** Each domain module (`input`, `physics`, `audio`, `animation`, `anim_physics`, `ai`) exposes `<mosaic/<domain>/module.hpp>` declaring its `Make*ModuleDesc()` factory.
3. **JSON APIs:** Use `mosaic::JsonValue`/`JsonView` (`<mosaic/base/json.hpp>`) for PIMPL-firewalled dynamic JSON or `mosaic::core::SaveJson`/`LoadJson` (`<mosaic/core/json_reflect.hpp>`) for reflected structs. The bounded parser and nlohmann bridge live in the build-only `mosaic_json_internal` target (`engine/src/internal/`), never in installed headers.
