# Mosaic CI Baselines

What the build enforces and what `.github/workflows/ci.yml` actually runs.

## Compiler settings & pinned CI versions

Declared in `cmake/CompilerFlags.cmake`; the language standard is C++23 (`cxx_std_23`).

- **Clang and GCC:** `-Wall -Wextra -Wpedantic -Werror -Wno-missing-field-initializers -fno-exceptions -fno-rtti` (plus `-Wno-c2y-extensions` on Clang where supported)
- **MSVC:** `/W4 /WX /permissive- /Zc:__cplusplus /Zc:preprocessor /utf-8 /wd4324 /EHs-c- /GR-`, with `_HAS_EXCEPTIONS=0` and `_CRT_SECURE_NO_WARNINGS`
- **Definitions:** `MOSAIC_NO_EXCEPTIONS=1`, `MOSAIC_NO_RTTI=1`, `JSON_NOEXCEPTION=1`, `JSON_HAS_FILESYSTEM=0`, `JSON_HAS_EXPERIMENTAL_FILESYSTEM=0` (plus `MOSAIC_DEBUG=1` in Debug)
- **Pinned CI toolchain versions (`.github/workflows/ci.yml`):** `VULKAN_SDK_VERSION=1.4.341.1`, `LLVM_MINGW_TAG=20250402` (Windows UCRT), `g++-14` / `gcc-14` (Linux), `clang++-19` / `clang-19` (Linux sanitizers and libFuzzer).

## Source gates

`python scripts/verify.py --checks-only` runs all eight:

| Gate | Script | Target |
|---|---|---|
| Formatting | `check_format.py` | `.clang-format`; skipped with a warning when `clang-format` is not installed |
| Module DAG | `check_layering.py --strict all` | no dependency missing from `engine/modules.json`, no `<engine/...>` includes |
| Comments | `check_comments.py` | no banned markers in C++ and `.slang` comments |
| Documentation | `check_docs.py` | in the repository's and the editor's docs: no broken links, C++23 lock, `docs/ARCHITECTURE.md` under 400 lines, real `<mosaic/...>` headers and preset names, excerpts match `examples/` |
| Tree hygiene | `check_tree_hygiene.py` | no stray files, empty directories, orphan shaders or unregistered sources; first-party engine within the line limit in [AGENTS.md](../../AGENTS.md) |
| Code hygiene | `check_code_hygiene.py` | in the engine and the editor: no duplicate includes, private hash constants, unsafe `fopen`, `throw` or `const_cast` |
| Script tests | `unittest` over `scripts/tests` | all pass |
| Public header firewall | `check_header_firewall.py` | every public header compiles alone without exceptions or RTTI and pulls in no vendor or OS header |

## CTest entries

All unit tests link into one `mosaic_tests` executable. `tests/CMakeLists.txt` groups the source files by module (`mosaic_add_test_sources`), and each group is one entry that selects its files with doctest's `--source-file` filter: `mosaic_unit_core`, `mosaic_unit_ecs`, `mosaic_unit_gfx_3d`, and so on, plus `mosaic_rhi_smoke`. `mosaic_unit_coverage` runs `scripts/check_test_coverage.py`, which fails unless every test case is in exactly one group. These entries carry the label `unit`.

Each harness in `tests/fuzz/` is an entry `mosaic_fuzz_<name>_smoke` (label `fuzz`) that runs a fixed, deterministic corpus. With Clang, `-DMOSAIC_BUILD_LIBFUZZERS=ON` also builds libFuzzer binaries `mosaic_fuzz_<name>`; add `-DMOSAIC_SANITIZE=address` to detect memory errors. CI runs them weekly (see below). The editor's harnesses in `editor/tests/fuzz/` work the same way: `editor_fuzz_<name>_smoke`, and `editor_fuzz_<name>` in the editor's preset `linux-clang-asan-ubsan`, which needs an SDK installed from the engine's preset of that name.

## What CI runs

These jobs run on pushes to `main`, on pull requests and when the workflow is started by hand.

| Job | What it does |
|---|---|
| Repo checks | the source gates and script tests |
| Linux Null RHI | build and CTest for `linux-gcc14-debug`, `linux-gcc14-modules-off`, `linux-clang-asan-ubsan`, `linux-clang-tsan`; on GCC also the relocated SDK consumers (`verify_sdk.py`) then the same build, tests and consumers for `linux-gcc14-shared-debug` (`MOSAIC_LINK_MODE=SHARED`) |
| Linux headless | `linux-gcc14-headless` build, tests, binary inspection and the SDK consumers |
| Linux Lavapipe | `linux-vulkan-debug`: builds everything including shaders and samples, runs CTest, uploads the golden frames, smoke runs each sample for 30 frames under Xvfb, and runs the SDK consumers. The last two also run when a test failed |
| Windows LLVM-MinGW | builds everything in `win-mingw-debug`, then CTest and the SDK consumers |
| Windows LLVM-MinGW variants | the same for `win-mingw-shared-debug` (`MOSAIC_LINK_MODE=SHARED`), and build and CTest for `win-mingw-null-debug`, which runs the render pass tests that need the Null RHI |
| Windows headless | `win-mingw-headless` build, CTest, binary inspection and the SDK consumers |
| Windows MSVC | builds `mosaic_tests` in `win-msvc-debug`, then the unit entries |
| Windows shipping | builds `win-mingw-shipping`, inspects the binary with `check_binary.py`, and packages `mosaic_vulkan_sandbox` and `mosaic_fps_sample` with `package_release.py`. The packages are not run |

The SDK consumers are the projects in `tests/sdk_consumers/` (headless, 2D, 3D with a consumer shader, physics, audio, standalone) plus `templates/mosaic-starter/` (`mosaic-starter`). Only those the installed SDK's features allow are built. Before building consumers, `scripts/verify_sdk.py` audits the installed SDK layout to reject `pkgconfig` directories, leaked vendor headers, dissolved legacy libraries, raw `vendor::` targets, and (for SHARED SDKs) `include/SDL3`, debug-suffixed duplicate libraries, and private vendor libraries such as Assimp or zlib.

Two jobs run weekly, and on a manual start; a scheduled run runs only these.

`linux-weekly` builds what no pull request builds:

| Configuration | What it does |
|---|---|
| Shipping | builds `linux-vulkan-shipping` and inspects the binary with `check_binary.py` |
| Shared Vulkan | builds and tests `linux-vulkan-shared-debug` on Lavapipe, then the SDK consumers |
| Tracy and deterministic FP | builds and tests `linux-gcc14-debug` with `MOSAIC_ENABLE_TRACY=ON` and `MOSAIC_DETERMINISTIC_FP=ON` |
| Benchmarks | runs `mosaic_bench` from a Release build and prints its report |

`linux-libfuzzer` builds every libFuzzer harness with the `linux-clang-asan-ubsan` preset (AddressSanitizer and UBSan), runs each for 300 seconds, three at a time, seeded from `tests/fuzz/corpus/<name>/`, does the same with the editor's harnesses and an SDK from that build. A failure names the harness and the kind of error. The input and the full log are not published, because `.github/SECURITY.md` asks for private reports: run the harness locally to find the input.

CI does not run `win-mingw-profile` or `win-mingw-shared-profile`, smoke runs on Windows, or anything on a hardware GPU or macOS.

## Editor CI

`.github/workflows/editor-ci.yml` runs on pushes to `main` and pull requests touching `editor/`, `engine/`, `cmake/`, `CMakeLists.txt`, `CMakePresets.json`, `VERSION`, `tools/`, or `scripts/install_sdk.py`:

| Job | What it does |
|---|---|
| Editor Layer Checks | `ubuntu-24.04`: runs `python3 scripts/check_editor_layers.py` in `editor/` |
| Editor Windows LLVM-MinGW Build & Tests | `windows-latest`: builds/caches the `win-mingw-shared-debug` SDK via `scripts/install_sdk.py`, configures and builds `editor/` with `win-mingw-debug`, verifies editor layering, and runs `ctest` |

## Setup CI

`.github/workflows/setup.yml` runs the one-command setup on pushes to `main` and pull requests touching `install.ps1`, `install.sh`, `scripts/setup.py`, `cmake/MosaicConfig.cmake.in` or `editor/`, and by hand:

| Job | What it runs |
|---|---|
| Linux from source | `ubuntu-24.04`: `./install.sh`, then the editor tests with `linux-gcc14-debug`. The only job that builds the editor on Linux |
| Windows from source | `windows-latest`: `install.ps1` |
| Published SDK | Both systems: `python scripts/setup.py --release` |

## Golden frames

Only the Lavapipe job compares rendered images (`mosaic_golden_frames`, with `MOSAIC_GOLDEN_STRICT=1` so skipping fails the job); CI runners without a Vulkan device skip the entry. `scripts/golden_frames.py` picks the references by the device the tests log (`--strict` or `MOSAIC_GOLDEN_STRICT=1` turns a skip into a failure):

| Renderer | References |
|---|---|
| A hardware GPU | `tests/golden/`, rendered on an Intel Iris Xe |
| Lavapipe (`llvmpipe`) | `tests/golden/lavapipe/` |
| Another CPU device | `tests/golden/cpu/` |

A missing reference fails the entry; there is no fallback from one set to another. The Lavapipe references are committed in `tests/golden/lavapipe/`. To refresh them:

1. Download the `golden-frames` artifact of the Lavapipe job.
2. Look at `forward3d.png` and `renderer2d.png`. Compare them with `tests/golden/` by eye: the scene, lighting and text must be right.
3. Copy both to `tests/golden/lavapipe/` and commit them with the change that altered the image, if any.

A later Mesa or LLVM upgrade on the runner can change the images. Check the difference before replacing a reference.

## Releases

`.github/workflows/release.yml` runs on tags `v*.*.*`. It fails unless the tag is `v` plus `VERSION` and `CHANGELOG.md` has a section for that version. It then builds and packages the SDK with `package_sdk.py` for `win-mingw-shipping` and `linux-vulkan-shipping`, and publishes the archives, `SHA256SUMS.txt` and the changelog section as a GitHub release. Only the publishing job can write to the repository. It does not run the test suite; tag a commit whose CI run passed.
