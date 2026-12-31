# Assets & Modding (Pack #0)

Mosaic obeys [MANIFESTO.md](../MANIFESTO.md) Axiom #5: **the base game is just Pack #0**. Every content source—engine defaults, base game, DLC, or community mod—mounts through the exact same virtual filesystem (`mosaic::Assets`), `.zip` reader (`ZipPack`), and RFC 7396 JSON Merge Patch pipeline.

## 1. The `pack.json` Manifest

Every directory or `.zip` pack contains a root `pack.json`:

```json
{
  "id": "mygame.base",
  "version": "1.0.0",
  "host_api": "^0.3.0",
  "load_order": 0,
  "mount_prefix": "",
  "deps": [],
  "conflicts": []
}
```

- **`load_order`:** Lower values mount first (`0` for engine/base content, higher values override lower ones; among equal values the pack mounted last wins). In a `MountPackSet`, a pack always overrides the packs in its `deps`, even with a lower `load_order`.
- **`host_api`:** Range of engine versions the pack accepts, checked against `mosaic::kHostApiVersion` at mount time. `^0.3.0` means `[0.3.0, 0.4.0)`; see [Versioning and ABI](../reference/versioning-and-abi.md#module-and-pack-ranges).
- **`deps` / `conflicts`:** Validated deterministically by `Assets::MountPackSet(...)` with cycle detection.

## 2. Mounting Packs with `mosaic::Assets`

Include `<mosaic/assets/assets.hpp>`:

```cpp
mosaic::Assets assets;

/* Locate built-in engine Pack #0 (compiled Slang SPIR-V shaders & defaults). */
MOSAIC_TRY(assets.MountEngineDefaults(argv0));

/* Mount a single loose directory or .zip pack. */
MOSAIC_TRY(assets.MountPack("content/base"));

/* Or resolve and atomically mount an entire multi-pack directory. */
const std::array<std::string_view, 2> packs = {"content/base", "mods/balance_patch.zip"};
MOSAIC_TRY(assets.MountPackSet(packs));
```

- All virtual paths are validated as relative POSIX paths (case-sensitive as far as the backing store is; no leading `/`, `\`, `:`, `.`, `..`, empty segments, or control characters) with **strict symlink and path-traversal containment** (escaping symlinks and `..` segments return an `Error`).
- `Assets` is thread-safe (`std::shared_mutex`) and supports clean remounting via `ClearMounts()`. `Unmount(pack_id)` removes one pack, for instance to replace its archive.
- Track which pack served an asset using optional `AssetAttribution *out_attr` on `ReadBytes` / `ReadText`.

### How a file is found

```mermaid
flowchart TD
    A[MountPackSet checks and orders the packs] --> B{What is loaded?}
    B -->|Text or bytes| C[The highest-priority pack with the file wins]
    B -->|Patched JSON| D[Start from the lowest pack]
    D --> E[Merge each higher pack, its mixins first]
    E --> F[Final value and the list of packs applied]
```

## 3. RFC 7396 JSON Merge Patch Composition

A higher pack changes a JSON file from a lower pack by shipping a file at the **same virtual path** that contains only the differences. `ResolvePatchedJson` merges every mounted copy, lowest priority first.

```mermaid
flowchart LR
    B["base pack: data/enemy.json"] --> M["ResolvePatchedJson"]
    O["mod pack: data/enemy.json (differences only)"] --> M
    M --> R["merged value + applied_packs"]
```

`ReadText` and `ReadBytes` do not merge: they return the winning file as it is. So read any file that mods may patch with `ResolvePatchedJson`.

Nothing has to be listed in `pack.json`: sharing the virtual path is what makes a file a patch. Keys the engine does not know, such as an old `patches` array, are ignored.

```cpp
MOSAIC_TRY_ASSIGN(const mosaic::PatchedJsonResult cfg,
                 assets.ResolvePatchedJson("data/enemy.json"));
/* cfg.value is the merged mosaic::JsonValue; cfg.applied_packs lists exact provenance. */
const std::optional<mosaic::JsonView> health = cfg.value.Find("health");
```

### Worked example: the FPS overdrive mod

`examples/fps_sample/mods/overdrive_patch/` is a mod for the shipped FPS sample. It makes the player and the sentinels faster, recolors the sentinels and adds one, changes the targets and replaces the shot sound. No code changes.

```text
examples/fps_sample/
  pack.json                        the sample's own pack, id "fps_sample"
  assets/arena_config.json
  assets/prefabs/target_pedestal.json
  assets/audio/shot.wav
  mods/overdrive_patch/
    pack.json
    arena_config.json              only the fields it changes
    palettes/neon.json             colors that the config pulls in with $mixins
    prefabs/target_pedestal.json   whole replacement
    audio/shot.wav                 whole replacement
```

The mod's manifest depends on the sample, so it always ranks above it:

<!-- excerpt: examples/fps_sample/mods/overdrive_patch/pack.json -->
```json
{
  "id": "overdrive_patch",
  "version": "1.0.0",
  "host_api": "^0.3.0",
  "load_order": 10,
  "deps": [
    {
      "id": "fps_sample",
      "version": "[1.0.0, 2.0.0)"
    }
  ]
}
```

Its `arena_config.json` names only what differs. Everything else, such as `player_sprint_speed` and `patrol_speed`, keeps the base value:

<!-- excerpt: examples/fps_sample/mods/overdrive_patch/arena_config.json -->
```json
{
  "title": "Mosaic FPS Tactical Range: Overdrive",
  "player_move_speed": 9.5,
  "player_jump_speed": 9.0,
  "sentinels": {
    "$mixins": "palettes/neon.json",
    "chase_speed": 6.5,
    "routes": {
      "$append": [[[-5.8, -14.0], [5.8, -14.0], [0.0, -12.0]]]
    }
  }
}
```

The sample mounts the engine pack, its own pack and the chosen mods in one set, so that either all of them mount or none:

<!-- excerpt: examples/fps_sample/src/fps_arena.cpp -->
```cpp
/* Mount engine and sample packs via Pack #0 MountPackSet. */
const std::string engine_dir = ResolveContentDir(argv0, "engine");
const std::string sample_dir = ResolveContentDir(argv0, "fps_sample");
std::vector<std::string> mod_dirs;
for (const std::string &mod : mods) {
  /* A .zip may also be given by its path. */
  std::error_code ec;
  mod_dirs.push_back(mod.ends_with(".zip") && std::filesystem::exists(mod, ec)
                         ? std::string(mosaic::PathArg(std::filesystem::path(mod)).Utf8())
                         : ResolveContentDir(argv0, "mods/" + mod));
}
std::vector<std::string_view> pack_paths = {engine_dir, sample_dir};
pack_paths.insert(pack_paths.end(), mod_dirs.begin(), mod_dirs.end());
if (auto r = assets.MountPackSet(pack_paths); !r) {
  return std::unexpected(r.error());
}
```

It reads the config with `ResolvePatchedJson`, which merges every mounted copy:

<!-- excerpt: examples/fps_sample/src/fps_config.hpp -->
```cpp
MOSAIC_TRY_ASSIGN(const mosaic::PatchedJsonResult merged,
                  assets.ResolvePatchedJson("arena_config.json"));
const mosaic::JsonView root = merged.value.View();

ArenaConfig config;
MOSAIC_TRY_ASSIGN(const mosaic::JsonView title, Member(root, "title"));
MOSAIC_TRY_ASSIGN(const std::string_view title_text, title.AsString());
config.title = title_text;
MOSAIC_TRY(Read(root, "player_move_speed", config.walk_speed));
MOSAIC_TRY(Read(root, "player_sprint_speed", config.sprint_speed));
MOSAIC_TRY(Read(root, "player_jump_speed", config.jump_speed));
```

The other two files are read with `ReadBytes`, so the mod's copy simply wins. (`prefabs/target_pedestal.json` is a small data file of the sample, not a scene prefab.)

The build copies the mod to `bin/content/mods/`. Run the sample with and without it to compare:

```powershell
./build/win-mingw-debug/bin/mosaic_fps_sample.exe
./build/win-mingw-debug/bin/mosaic_fps_sample.exe --mod overdrive_patch
```

`--mod <name>` is the sample's own flag, not an engine flag, and may be repeated.

The same mod works as a single `.zip`, with the same result. Pack it, then pass the archive's path (or a name ending in `.zip` under `content/mods/`):

```powershell
./build/win-mingw-debug/bin/mosaic-cook.exe pack-zip examples/fps_sample/mods/overdrive_patch build/overdrive_patch.zip
./build/win-mingw-debug/bin/mosaic_fps_sample.exe --mod build/overdrive_patch.zip
```

Two directives in this patch go beyond RFC 7396. `$append` adds a patrol route behind the six of the base file, where a plain array would replace them. `$mixins` merges `palettes/neon.json` into the `sentinels` object first, so fields written next to it win.

Supported patch extensions in `ResolvePatchedJson`:
- Standard RFC 7396 object merge and `null` deletion.
- Array directives: `$append`, `$prepend`, `$remove`.
- `$mixins` composition with configurable `max_depth` (default `32`).

### Translated text

`assets::TextTable` (`<mosaic/assets/text_table.hpp>`) reads the game's text in one language from `lang/<language>.json`, a flat object of strings:

```json
{"menu.quit": "Quit", "score": "Coins {0} / {1}"}
```

```cpp
MOSAIC_TRY_ASSIGN(const auto texts, mosaic::assets::TextTable::Load(assets, "de"));
const std::string score = texts.Format("score", {"3", "8"});
```

Text that is not translated comes from the fallback language, English by default, and an unknown key is returned as is, so it shows on screen. A pack can patch a language or add one with its own `lang/<language>.json`. Draw the text with a `gfx::FontAtlas` made from a TrueType font that has the characters; the built-in bitmap font only has ASCII.

## 4. Standard Asset Formats & Loaders

Per Axiom #4 (**Standard Formats First**), Mosaic ships and recommends standard formats:

| Asset Type | Recommended Standard Format | Loader Header |
|---|---|---|
| **3D Meshes & Skeletons** | **`.glb`** / `.gltf` (`.fbx` and `.obj` in development builds only) | `<mosaic/assets/mesh_loader.hpp>` |
| **Textures** | **`.ktx2`** (preferred GPU-ready BCn), `.dds`, `.png`/`.jpg`/`.tga`/`.bmp`/`.psd`/`.gif`/`.hdr`/`.pic` (via stb) | `<mosaic/assets/texture_loader.hpp>` |
| **Audio** | `.ogg`, `.wav`, `.flac`, `.mp3` (recommended shipping: `.ogg`, `.wav`) | `<mosaic/audio/audio_runtime.hpp>` |
| **Shaders** | `.slang` → compiled `.spv` + `.spv.json` | [Rendering & Shaders](rendering-and-shaders.md) |
| **Archives & Data** | `.zip` + `pack.json` + JSON | `<mosaic/assets/zip_pack.hpp>` |

### Meshes, Skeletons and Animation Clips

`.glb`/`.gltf` load in every build through cgltf. Input is treated as untrusted: malformed or out-of-range data returns an `Error`.

```cpp
/* External .bin and image URIs resolve next to the model, inside the mounted packs. */
MOSAIC_TRY_ASSIGN(auto mesh, mosaic::assets::LoadMesh(assets, "models/hero.glb"));
MOSAIC_TRY_ASSIGN(auto clips, mosaic::assets::LoadAnimationClips(assets, "models/walk.glb",
                                                               *mesh.skeleton));
```

`LoadMeshFromMemory` and `LoadAnimationClipsFromMemory` take a byte buffer (external buffers are rejected there); `LoadMeshFromFile` and `LoadAnimationClipsFromFile` take a filesystem path, whose URIs cannot leave the file's directory.

Loaded data is right-handed, Y-up, in glTF units, with counter-clockwise front faces and a top-left UV origin. Rigid meshes have node transforms baked into their vertices; skinned documents stay in bind space. `materials` holds one entry per glTF material plus a trailing default. Not imported: morph targets, extra UV sets, vertex colors, Draco/meshopt compression, KTX2/WebP texture images. Animation is sampled linearly, so `STEP` and `CUBICSPLINE` curves keep only their key values.

`.fbx`, `.obj` and other source formats go through Assimp, which is built only when `MOSAIC_ENABLE_IMPORTERS=ON` (the default for development presets, off for shipping and headless). `.glb` is what ships: cook source files with `mosaic-cook cook-mesh` from a build with importers. An `.obj` gets its materials from the `.mtl` it names, and textures are found under the path the file gives or by name in the model's directory; only files inside the mounts are read. The output loads as the same mesh, materials, embedded textures, skeleton, weights and clips.

```powershell
./build/win-mingw-debug/bin/mosaic-cook.exe cook-mesh character.fbx character.glb
# An animation-only file holds no mesh: name the character it drives.
./build/win-mingw-debug/bin/mosaic-cook.exe cook-mesh walk.fbx walk.glb --skeleton character.fbx
```

### `TextureFormat` DX10 DDS Behavior
When loading `.dds` files with DX10 headers, explicit `*_UNORM` and `*_UNORM_SRGB` formats are strictly respected as authored; `srgb_hint` applies only to `*_TYPELESS` formats.

### Thread-Safe Caching (`AssetCache`)
`<mosaic/assets/asset_cache.hpp>` provides `assets::AssetCache<Tag, T>`: load once per path, hand out reference-counted handles, and decode outside the cache lock.

```cpp
#include <string>
#include <string_view>

#include <mosaic/assets/asset_cache.hpp>
#include <mosaic/assets/assets.hpp>

struct DialogueTag {};
using DialogueCache = mosaic::assets::AssetCache<DialogueTag, std::string>;

mosaic::VoidResult UseDialogue(const mosaic::Assets &assets, DialogueCache &cache) {
  MOSAIC_TRY_ASSIGN(const auto handle,
                   cache.GetOrLoad("data/intro.txt", [&assets](std::string_view path) {
                     return assets.ReadText(path);
                   }));
  if (const auto lease = cache.Get(handle)) {
    const bool empty = lease->empty(); /* the text stays alive while the lease does */
    static_cast<void>(empty);
  }
  cache.Release(handle);
  return {};
}
```

Call `cache.Invalidate(path)` to make the next `GetOrLoad` read the file again, and `SetByteBudget` with `EvictToBudget` to bound memory.

### Background Loading (`AsyncAssetLoader`)
`<mosaic/assets/async_asset_loader.hpp>` runs loader functions as background jobs on `mosaic::jobsystem` and delivers results on the thread that calls `PollCompletions()`. Call `Shutdown()` (or destroy the loader) before `jobsystem::Shutdown()`.

- Queues are bounded by `AsyncLoaderLimits`: a request beyond `max_outstanding` returns `kInvalidAsyncRequest`, and loading pauses while `max_ready` results await polling.
- Pending loads start in `Critical`, `Normal`, `Background` order, first come first served within a priority. A request for a path already on its way joins it, and can raise its priority.
- `Cancel(id)` returning `true` means the callback will not run, even when another callback of the same `PollCompletions()` cancels it.
- The loader is not a cache: hand what it delivers to an `AssetCache`, as below. Acquire in the completion callback, never in the loader function, which would leak a reference when the request is cancelled.
- `WatchDirectory()` hot reload is development-only; with `MOSAIC_ENABLE_FILE_WATCHER=OFF` (the shipping preset) it returns `UnsupportedFormat`.

```cpp
#include <string>
#include <string_view>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/async_asset_loader.hpp>

void StartLoading(const mosaic::Assets &assets, mosaic::assets::AsyncAssetLoader &loader,
                  std::string &out) {
  loader.Initialize();
  loader.RequestTyped<std::string>(
      "data/intro.txt",
      [&assets](std::string_view path) { return assets.ReadText(path); },
      [&out](std::string_view, mosaic::Result<std::string> text) {
        if (text) {
          out = std::move(*text);
        }
      });
}

/* Once per frame, on the main thread. */
void DeliverLoaded(mosaic::assets::AsyncAssetLoader &loader) { loader.PollCompletions(); }
```

To keep the result, put it in the cache from the callback:

```cpp
#include <string>
#include <string_view>
#include <utility>

#include <mosaic/assets/asset_cache.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/async_asset_loader.hpp>

struct LevelTag {};
using LevelCache = mosaic::assets::AssetCache<LevelTag, std::string>;

void StreamLevel(const mosaic::Assets &assets, mosaic::assets::AsyncAssetLoader &loader,
                 LevelCache &cache, LevelCache::Handle &level) {
  (void)loader.RequestTyped<std::string>(
      "levels/first.txt",
      [&assets](std::string_view path) { return assets.ReadText(path); },
      [&cache, &level](std::string_view path, mosaic::Result<std::string> text) {
        if (const auto handle = cache.GetOrLoad(
                path, [&text](std::string_view) { return std::move(text); })) {
          level = *handle;
        }
      },
      mosaic::assets::LoadPriority::Critical);
}
```

The loader function runs on a worker, so `assets` must outlive the loader. Loads only go to the background when the job system is running (see [Memory & Threading](memory-and-threading.md)); without it they run on the submitting thread. `examples/dedicated_server` streams its zones this way.

## 5. Offline Validation & Packaging (`mosaic-cook`)

```powershell
# Parse and validate pack.json (syntax and schema; does not check host_api or patch files)
./build/win-mingw-debug/bin/mosaic-cook.exe validate-pack content/my_mod

# Bundle into a standard .zip (Store + 4K alignment for binary assets; Deflate for text)
./build/win-mingw-debug/bin/mosaic-cook.exe pack-zip content/my_mod dist/my_mod.zip

# Compress a PNG texture to standard KTX2 (BC7 + mipmaps)
./build/win-mingw-debug/bin/mosaic-cook.exe cook-texture albedo.png albedo.ktx2 --bc7 --mipmaps --srgb
```

See [tools/README.md](../../tools/README.md) for the complete 7-subcommand CLI reference.
