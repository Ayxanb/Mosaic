# Memory & Threading

Where per-frame memory comes from, how work is spread over threads, and which objects you may touch from more than one thread.

## 1. Allocators

| Allocator | Header | Lifetime | Use it for |
|---|---|---|---|
| Ordinary `new`, `std::vector` | — | yours | setup, loading, long-lived data |
| `mosaic::TaggedHeapAllocator` | `<mosaic/base/allocator.hpp>` | until `Deallocate` | heap memory counted per subsystem (`AllocTag`) |
| `mosaic::FrameAllocator` | `<mosaic/core/frame_allocator.hpp>` | one frame | scratch arrays built and consumed in a frame |
| `mosaic::WorkerFrameArena` | `<mosaic/core/frame_allocator.hpp>` | one frame | the same, inside a job, with no contention |
| `mosaic::FrameScratch<T>` | `<mosaic/core/frame_allocator.hpp>` | the enclosing scope | a temporary array that must never fail |
| `mosaic::core::VmLinearArena` | `<mosaic/core/vm_arena.hpp>` | until `Reset` or `Release` | your own large linear arena over reserved virtual memory |

Each `App` owns a `FrameAllocator`, reachable through `app.FrameArena()`. It has two 4 MiB arenas and is reset at the start of each host frame (or each `StepFixed` when you drive the `App` yourself).

- **Never keep a frame pointer past the frame.**
- `Alloc` returns `nullptr`, and `AllocSpan<T>` an empty span, when the arena is full. Check for it; `Overflowed()` and `HighWaterBytes()` help you size things.
- `AllocSpan<T>` accepts only types that are trivially default-constructible and trivially destructible.
- `WorkerFrameArena::Get()` returns non-null on job workers and on the thread that initialized the job system (`nullptr` elsewhere and past `kMaxWorkers = 64`); each slot has two 256 KiB arenas.
- `FrameScratch<T>` uses the worker arena and falls back to an uninitialized heap array (`make_unique_for_overwrite`), exposing the result via `.Span()` so it always gives you `count` elements.

```cpp
#include <mosaic/app/app.hpp>
#include <mosaic/core/frame_allocator.hpp>

void BuildVisibleList(mosaic::App &app, u32 count) {
  std::span<u32> visible = app.FrameArena().AllocSpan<u32>(count);
  if (visible.empty()) {
    return; /* empty request, or the arena is full */
  }
  for (u32 i = 0; i < count; ++i) {
    visible[i] = i;
  }
}
```

`mosaic::ScopedNoAllocGuard` helps catch heap allocation in a hot loop. It only sees allocations made through `TaggedHeapAllocator`, not plain `new`.

## 2. The job system

`<mosaic/core/jobsystem.hpp>` is a work-stealing pool with three priorities: `High` for frame-critical work, `Normal`, and `Background` for loading.

**It does not start by itself.** `AppConfig::worker_threads` defaults to `0`; set it to start the pool with that many workers (`serial_mode` forces none). Without a running pool, submitted jobs run immediately on the calling thread, so the same code works either way.

```cpp
#include <span>

#include <mosaic/core/jobsystem.hpp>

void Integrate(std::span<f32> positions, std::span<const f32> velocities, f32 dt) {
  const u32 count = static_cast<u32>(positions.size());
  mosaic::jobsystem::ParallelForRange(count, 256u, [&](u32 begin, u32 end) {
    for (u32 i = begin; i < end; ++i) {
      positions[i] += velocities[i] * dt;
    }
  });
}
```

| Need | Call |
|---|---|
| Loop over indices and wait | `ParallelFor(begin, end, group_size, fn)` |
| Loop over chunks and wait (cheaper for tight loops) | `ParallelForRange(count, min_grain, fn)` |
| Run a few different functions and wait | `ParallelInvoke(a, b, c)` |
| Submit now, wait later | `Counter::Submit` or `Counter::Dispatch`, then `Counter::Wait` |
| Hand a result back to the main thread | `SubmitMainThread(fn)`; the `App` drains the queue after running stages |

A `Counter` waits in its destructor, so data a job captures by reference must be declared before the counter. `Wait` on a worker or on the thread that started the pool runs other jobs meanwhile, so nested parallel loops do not deadlock. A job callable has a fixed inline capacity of 72 bytes: capture pointers or references, not large objects.

## 3. What runs in parallel for you

```mermaid
flowchart TD
    Stage["Schedule stage"] --> P{"systems marked parallel_safe with no conflicting access"}
    P -->|yes| J["run together on the job system"]
    P -->|no| M["run one after another"]
    Ecs["ecs::SystemScheduler"] --> D["systems whose reads and writes do not conflict run together"]
    D --> F["command buffer is flushed after the phase"]
```

ECS scheduling is described in [ECS & Scene](ecs-and-scene.md). Physics runs Jolt on the same pool. Audio has its own threads. `--mosaic-serial` (or `AppConfig::serial_mode`) takes parallelism out of the picture, which is the first thing to try when you suspect a race.

## 4. Thread safety

"Main thread" below means the thread that runs the host loop. If an object is not listed, treat it as not thread-safe. Paths are relative to `engine/`.

| Object | Rule | Where to check |
|---|---|---|
| `Assets` | thread-safe, including mounts | `include/mosaic/assets/assets.hpp` (`std::shared_mutex`) |
| `AssetReader` | one thread per reader | `include/mosaic/assets/assets.hpp` |
| `ZipPack` reads | concurrent reads are safe | `include/mosaic/assets/zip_pack.hpp` |
| `assets::AssetCache` | thread-safe | `include/mosaic/assets/asset_cache.hpp` |
| `AsyncAssetLoader` | completions run on the thread that calls `PollCompletions` | `include/mosaic/assets/async_asset_loader.hpp` |
| `ecs::World` | no locking; structural changes need exclusive access. Use `ForEachParallel` with a command buffer | `include/mosaic/ecs/query.hpp` |
| `ecs::CommandBuffer` | jobs may append concurrently; flush and move only when nothing appends | `include/mosaic/ecs/command_buffer.hpp` |
| `ecs::EventQueue` | `Publish` from any thread; `SwapBuffers` and `Clear` only when nothing publishes or reads | `include/mosaic/ecs/event_queue.hpp` |
| `ecs::ResourceContext` | lookups and registration are safe; `BindServices` is not synchronized | `include/mosaic/ecs/resource_context.hpp` |
| `App` services (`Provide`, `Query`) | not synchronized: register everything before running | `include/mosaic/app/app.hpp` |
| `App::RecordError` | thread-safe | `src/app/app.cpp` |
| `serialize::TypeRegistry` | not thread-safe: register before serializing | `include/mosaic/serialize/type_registry.hpp` |
| `FrameAllocator::Alloc` | concurrent calls are safe; `BeginFrame` must not run while pointers are in use | `src/core/frame_allocator.cpp` |
| `core::VmLinearArena` | `Alloc` is single-threaded; `AllocConcurrent` is thread-safe (`Init`/`Release`/`Reset`/moves must not overlap allocations) | `include/mosaic/core/vm_arena.hpp` |
| `TaggedHeapAllocator` | thread-safe | `src/core/allocator.cpp` |
| Logging macros | thread-safe | `src/base/logging.cpp` |
| `cvar::CVarRegistry`, scalar CVars | thread-safe | `include/mosaic/core/cvar.hpp`, `src/core/cvar.cpp` |
| `platform::FileWatcher` | your callback runs on the watcher's thread | `include/mosaic/platform/file_watcher.hpp` |
| `rhi::RhiDevice` | locks internally | `src/rhi/rhi_device.cpp` |
| `gfx::StagingUploader` | locks internally | `include/mosaic/gfx/staging_uploader.hpp` |
| `gfx::RenderContext` | no locking: main thread only | `src/gfx/render_context.cpp` |
| `input::ActionMap` | main thread | `include/mosaic/input/actions.hpp` |
| `ai::TiledNavMesh` queries | thread-safe | `include/mosaic/ai/tiled_navmesh.hpp` |
| `spatial::SpatialQueryScratch` | one per thread | `include/mosaic/spatial/spatial_hash_3d.hpp` |
| `audio::Runtime` | runs its own audio and decode threads and locks what they share | `src/audio/audio_runtime.cpp` |

A lock makes one call safe, not a sequence of calls: checking `Exists` and then reading can still race with a remount.

## See also

- [Debugging & Profiling](debugging-and-profiling.md): sanitizer presets and profiling.
