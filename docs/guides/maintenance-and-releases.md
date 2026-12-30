# Maintenance and Releases

How to upgrade third-party code, keep the engine within its size budget, and cut a release.

## Vendored and fetched libraries

Vendored code lives under `engine/vendor/`. Fetched code is pinned in `cmake/deps/` by version and SHA-256.

| Library | Version | Where it is pinned |
|---|---|---|
| SDL3 | `3.4.22` | `cmake/deps/SDL3.cmake` (fetched) |
| zlib | `1.3.1` | `cmake/deps/Zlib.cmake` (fetched when not found, and in sanitizer builds) |
| volk | `1.4.304` | `cmake/deps/Vulkan.cmake` (fetched) |
| Slang compiler | `2026.21` | `cmake/deps/Slang.cmake`, with a SHA-256 per host platform |
| Assimp | `6.0.5` | `cmake/deps/Assimp.cmake` (fetched) |
| Jolt Physics | 5.5.1 | `engine/vendor/JoltPhysics/` |
| Recast and Detour | not recorded in the tree | `engine/vendor/recast/` |
| GLM | 1.0.1 | `engine/vendor/glm/` |
| nlohmann/json | 3.11.3 | `engine/vendor/nlohmann/` |
| cgltf | 1.15 | `engine/vendor/cgltf/` |
| meshoptimizer | 1.3 | `engine/vendor/meshoptimizer/` (simplification, vertex cache, overdraw and vertex fetch only) |
| Vulkan Memory Allocator | 3.3.0 | `engine/vendor/vma/` |
| miniaudio | 0.11.26 | `engine/vendor/miniaudio/` |
| stb_image, stb_image_write | 2.30, 1.16 | `engine/vendor/stb/include/` |
| stb_truetype (Dear ImGui variant) | 1.26 | `engine/vendor/stb/include/imstb_truetype.h` |
| stb_vorbis | 1.25 | `engine/vendor/stb/stb_vorbis.c` |
| Tracy | 0.11.1 | `engine/vendor/tracy/` |
| doctest | 2.4.12 | `engine/vendor/doctest/` (tests only) |
| bc_compress | in-tree | `engine/vendor/bc_compress/` |

The Vulkan SDK is not vendored; CI pins it as `VULKAN_SDK_VERSION` and the LLVM-MinGW release as `LLVM_MINGW_TAG` in `.github/workflows/ci.yml`. `engine/vendor/llvm_runtime/` holds only the license notice for the runtime DLLs that packaged builds copy.

### Cadence

- Before each minor release, check every row for new upstream releases and security advisories.
- Apply a security fix to a library that parses untrusted input (zlib, cgltf, nlohmann/json, stb, miniaudio) as soon as it is available, in a patch release.
- Upgrade one library per commit (`build(vendor): ...`). Do not mix an upgrade with engine changes it does not require.

### Procedure

1. Read the upstream release notes for API, format, license and default changes.
2. For a vendored library, replace its directory with the upstream files and keep the license file. Note any local edit in the commit message; `imstb_truetype.h` is already a modified copy. For a fetched library, change the version and the SHA-256 of the archive; Slang has one per host platform.
3. Update the include or compile definitions in `cmake/deps/` if needed. Vendor headers stay `SYSTEM` and out of public headers.
4. Regenerate the notices with `python scripts/gen_third_party_licenses.py`. For vendored libraries without a license file, the text is embedded in that script, so update the text and copyright years there first. For fetched libraries that are redistributed (SDL3, Assimp, volk, zlib), the script reads the sources under `build/*/_deps`, so configure `win-mingw-debug` or `linux-vulkan-debug` first, and reconfigure or delete build trees that hold an older version. When Assimp gains or drops a bundled library, update the list in the script. Check that the diff of `THIRD_PARTY_LICENSES.md` is what you expect.
5. Update the table above.
6. Run `python scripts/verify.py` with the Windows and Linux presets in [CONTRIBUTING.md](../../CONTRIBUTING.md), including `win-mingw-shipping` and `win-mingw-profile` (`win-mingw-profile` is local-only).
7. Where the library is behind a parser, run its fuzz entry, and the libFuzzer binary if you have Clang. For graphics or shader compiler changes, run the golden frames on a real GPU (`scripts/golden_frames.py`).

## Size budget

First-party source in `engine/include` and `engine/src` has a line limit, not counting blank lines and comments; [AGENTS.md](../../AGENTS.md) states it. `python scripts/check_tree_hygiene.py` prints the current count and fails above the limit. Delete what a change replaces. Raising the ceiling is a design decision, made in its own commit.

## SDK archives

`python scripts/package_sdk.py --preset <preset>` packages the SDK of a preset that is already built. It installs into a staging directory, adds `LICENSE`, `THIRD_PARTY_LICENSES.md` and `CHANGELOG.md`, rejects installed CMake files that name a directory of this machine, writes a `.zip` (Windows) or `.tar.gz` (Linux), extracts it elsewhere and builds and runs the SDK consumers against the extracted tree. Only an archive that passes is left in `build/packages/sdk/`, with `SHA256SUMS.txt`.

The file name is `mosaic-sdk-<version>-<platform>-<arch>-<compiler>-<compiler version>-<preset>`. The preset fixes the build type, link mode and features.

An SDK has no binary compatibility across toolchains, and does not contain the compiler, its runtime DLLs, the Vulkan headers or `slangc`. The pkg-config files of fetched libraries are left out; consume the SDK with `find_package(Mosaic)`. Static libraries built with debug information still record source paths of the build machine, so publish archives built by CI.

## Release checklist

Pushing a tag starts `.github/workflows/release.yml`, which builds, checks and publishes the SDK archives (see [CI Baselines](../reference/ci-baselines.md#releases)).

1. Start from a clean `main` with green CI.
2. Set the version in `VERSION`.
3. In [CHANGELOG.md](../../CHANGELOG.md), rename `## [Unreleased]` to `## [x.y.z] - YYYY-MM-DD` and add a new empty `## [Unreleased]` above it. Check that every breaking change has migration steps.
4. For a new minor version (or major, from 1.0.0), update `host_api` in the engine pack, the editor's packs, the sample and template packs and the documentation, and the version in every `find_package(Mosaic x.y)`: in `editor/`, `templates/`, `tests/sdk_consumers/`, and the project files that `editor/src/modules/editor_core/code_project.cpp` writes. `git grep` for the old version finds the rest. The built-in modules use `mosaic::HostApiRange()` and need no edit.
5. Remove declarations whose [deprecation period](../reference/versioning-and-abi.md#deprecation) has ended.
6. Refresh `THIRD_PARTY_LICENSES.md`.
7. Run `python scripts/verify.py --checks-only`, then the Windows presets `win-mingw-debug`, `win-mingw-headless` and `win-mingw-shared-debug`, and on Linux the presets CI runs.
8. Build `win-mingw-shipping` and package a sample with `scripts/package_release.py`. Run it on a machine without the toolchain.
9. Run `python scripts/package_sdk.py --preset win-mingw-shipping`, and `python scripts/verify_sdk.py --preset win-mingw-headless`.
10. Run the golden frames and every sample on a real GPU.
11. Generate the API reference with `python scripts/gen_api_docs.py` and read the warnings. It needs Doxygen.
12. Check the changelog section with `python scripts/package_sdk.py --check-release vx.y.z`.
13. Commit, then create an annotated tag `vx.y.z` on that commit and push it. The workflow publishes the release with the changelog section as its notes.

Update the supported versions in [SECURITY.md](../../.github/SECURITY.md) when a new minor line starts.
