# Versioning and ABI

How Mosaic numbers releases, what stays compatible, and what must be rebuilt.

## Where the version comes from

The root `VERSION` file is the only source. The build generates `<mosaic/base/version.hpp>` from it:

| Name | Meaning |
|---|---|
| `MOSAIC_VERSION_MAJOR`, `MOSAIC_VERSION_MINOR`, `MOSAIC_VERSION_PATCH`, `MOSAIC_VERSION_STRING` | Preprocessor values of the headers you compile against |
| `mosaic::GetHeaderVersion()` | The same as a `mosaic::EngineVersion`, usable in constant expressions; `git_sha` is empty |
| `mosaic::GetEngineVersion()` | The version of the linked engine library, including `git_sha` (`unknown` outside a git checkout; captured when CMake configures) |
| `mosaic::kHostApiVersion` (`<mosaic/modules/semver.hpp>`) | The host API version that modules and packs are checked against: the engine version of the headers |

Compare the two at startup to detect headers and a DLL or shared object from different versions:

```cpp
#include <mosaic/base/version.hpp>

bool EngineMatchesHeaders() {
  return mosaic::GetEngineVersion().string == mosaic::GetHeaderVersion().string;
}
```

## Version numbers

Versions are `MAJOR.MINOR.PATCH`.

| Change | Before 1.0.0 | From 1.0.0 |
|---|---|---|
| Source-breaking API change | minor | major |
| New API | minor | minor |
| Fix that keeps the public API | patch | patch |

Before 1.0.0 a minor release may break anything; read the [changelog](../../CHANGELOG.md) before upgrading. A patch release does not break the source API.

The public API is what is declared in the installed headers under `mosaic/`, the CMake targets and options an SDK consumer uses, and the documented file formats. Names in a `detail` namespace are not part of it.

### Advanced API

Some installed headers show how the renderer works inside, for programs that write their own passes. They are public and tested, but they follow the renderer: a minor release may change them, also after 1.0.0, and without a `[[deprecated]]` period. The changelog lists every such change. A patch release does not change them.

| Header | What is advanced |
|---|---|
| `<mosaic/gfx/rhi_pass_utils.hpp>` | Everything |
| `<mosaic/gfx_3d/render_passes.hpp>`, `clustered_lighting.hpp`, `gpu_cull_pass.hpp`, `ssao_pass.hpp`, `water_surface_pass.hpp`, `decal_pass.hpp`, `outline_pass.hpp`, `particle_3d_pass.hpp`, `post_process_pass.hpp` | The pass classes with their descriptors, inputs and shader data |
| `<mosaic/gfx_3d/forward_3d_pipeline.hpp>` | The accessors of the owned passes, such as `Pbr()` and `Shadows()` |
| `<mosaic/gfx_3d/gpu_scene.hpp>` | `GpuMesh`, the `Mega*` functions, `RegisterExternalMesh` and `SetExternalMeshVertexBuffer` |

The types that `Forward3DConfig` and `Forward3DFrameInput` take, such as `GpuLight`, `IblInput`, `SsaoSettings` and `HdrPostProcessSettings`, are not advanced, whichever header declares them. The exception is `FrameUniforms`, which `edit_uniforms` receives.

No release promises binary compatibility. Rebuild your game and every native module when you change the engine version or the toolchain.

### CMake package compatibility

A project must be a debug or an optimized build like the SDK, because `NDEBUG` is part of the ABI hash below. `find_package(Mosaic)` refuses the other kind. A generator with several configurations, such as Visual Studio, is not checked.

| Version | `find_package(Mosaic x.y)` accepts |
|---|---|
| 0.x | `SameMinorVersion`: the same `0.y` only |
| 1.0.0 and later | `SameMajorVersion` |

## Toolchain ABI hash

`mosaic::kToolchainAbiHash` (`<mosaic/modules/abi_hash.hpp>`) identifies what must match for C++ objects to cross a library boundary:

- compiler family and version, `__cplusplus` and pointer size
- standard library (libc++, libstdc++ or MSVC STL) and its version
- platform and architecture macros (Windows, Linux, Apple, MinGW, UCRT, x86_64, aarch64)
- `NDEBUG`, `_DEBUG`, `_DLL`, `_MT`, the libstdc++ ABI and debug modes, and the MSVC iterator debug level
- exceptions, RTTI, address and thread sanitizers, deterministic floating point, Tracy
- the size of `std::string`, `std::vector<int>`, `SemVer`, `SemVerRange` and `Error`, and the alignment of `SemVer`

`ModuleDesc::abi_hash` and `HotReloadEntry::abi_hash` carry it, and a mismatch is rejected.

Equal hashes are necessary, not sufficient. Other differences between engine headers, such as a changed class layout, are not detected. The hash is not a signature.

## Module and pack ranges

A `ModuleDesc` and a `pack.json` state which host API versions they accept, as a half-open range `[min, max_exclusive)`.

`pack.json` accepts these forms for `host_api` and for dependency versions:

| Form | Range |
|---|---|
| `"^0.2.0"` | `[0.2.0, 0.3.0)` |
| `"^1.4.0"` | `[1.4.0, 2.0.0)` |
| `"[0.2.0, 0.4.0)"` | as written |
| `">=0.2.0 <0.4.0"` | as written; the upper bound is optional |
| `"0.2.0"` | that patch only |
| `{"min": "0.2.0", "max_exclusive": "0.3.0"}` | as written |

A caret range on `0.0.x` covers that patch only. A pack that omits `host_api` accepts every version.

In C++, `mosaic::HostApiRange()` is the range compatible with the headers being compiled against: the minor line while 0.x, the major line from 1.0.0. The built-in modules use it.

```cpp
#include <mosaic/modules/module.hpp>

mosaic::ModuleDesc MakeGameModuleDesc() {
  return {.id = "game.rules", .version = {1, 0, 0}, .host_api = mosaic::HostApiRange()};
}
```

Write the bounds out, for example `{.min = {0, 2, 0}, .max_exclusive = {0, 3, 0}}`, when a rebuild against a newer engine must not widen what the module claims.

While the engine is 0.x, `^0.y.z` stops at the next minor release, so packs and modules state support for each minor line. This is deliberate. A wider range is a claim you have to test.

## Deprecation

From 0.2.0, a public declaration outside the [advanced API](#advanced-api) is marked `[[deprecated]]`, with a message that names the replacement, for at least one minor release before it is removed. A deprecated declaration forwards to the replacement and is not a second implementation. The changelog lists it under Deprecated, and later under Removed.

Changes that cannot be expressed with `[[deprecated]]`, such as a changed data layout, a file format or a behaviour, are listed under Changed with migration steps. File formats carry their own version numbers; a reader rejects a version it does not know.

A build with `-Werror` turns a deprecation warning into an error. Use `-Wno-error=deprecated-declarations` while you migrate.
