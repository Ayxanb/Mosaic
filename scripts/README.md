# Mosaic Verification Scripts

Checks and build runners for the repository.

- `scripts/verify.py`: orchestrates source checks, CMake preset configure/build (`build/<preset>`), CTest execution, and binary verification with logs under `build/verify/`.
- `scripts/check_docs.py`: validates all maintained Markdown files (root, `.github/`, `docs/`, `examples/`, `tools/`, `scripts/`) for broken links, `docs/ARCHITECTURE.md` (<400 lines), C++23 standard lock, existence of `#include <mosaic/...>` headers in code blocks, valid CMake preset names, and excerpts: a fenced block preceded by `<!-- excerpt: examples/<path> -->` must appear in that file as one contiguous run of lines (common indentation and trailing spaces are ignored).
- `scripts/check_layering.py`: holds every include to the dependencies in `engine/modules.json`, and checks that each module there has its export macro, catalog row and diagram edges.
- `scripts/check_header_firewall.py`: verifies public SDK headers under `engine/include/mosaic/` compile cleanly with `-std=c++23 -fno-exceptions -fno-rtti` and zero vendor leaks. Per-header results are cached under `build/cache/header-firewall/`; delete that directory to force a cold run.
- `scripts/check_comments.py`: rejects AI/assistant names, session/workstream tags, untracked `TODO`s and banner dividers in C++ and `.slang` comments, and non-ASCII typography or garbled UTF-8 anywhere in those files.
- `scripts/check_code_hygiene.py`: duplicate includes, inline hash constants, unsafe `fopen` paths, `throw`, and `const_cast` across the engine, examples, tests, and tools.
- `scripts/check_tree_hygiene.py`: verifies maintained trees and repository root are free of empty directories, stray runtime/trace artifacts (`*.json` traces, `*.log`, unexpected directories), orphaned Slang shaders, unregistered C++ sources, and SLOC ceiling violations.
- `scripts/check_format.py`: verifies or applies `.clang-format` formatting across first-party C++ sources.
- `scripts/check_binary.py`: inspects shipping/headless binaries and dynamic dependencies.
- `scripts/smoke_run.py`: runs a graphical sample for a fixed number of frames and scans its log for errors; `--screenshot <png>` also captures a frame and fails if it has a single color. `--package` runs the output of `package_release.py` instead, without the toolchain on the search path. `--max-growth-mb <n>` fails if memory keeps growing after warm-up: `--frames 216000 --timeout 4000 --max-growth-mb 8` is an hour at 60 Hz.
- `scripts/golden_frames.py`: renders the golden frames and compares them with the references for the renderer (`tests/golden/`, or `tests/golden/lavapipe/` on Lavapipe); `--update` rewrites them.
- `scripts/compare_images.py`: compares two PNG files within a tolerance.
- `scripts/verify_sdk.py`: installs a built preset, moves the prefix, and builds and runs the consumer projects in `tests/sdk_consumers/` and `templates/mosaic-starter/` against it (`--consumer <name>` for one). `--prefix <dir>` verifies an installed SDK where it is.
- `scripts/install_sdk.py`: cleanly installs a built preset into a target prefix without leaving stale libraries behind (`--verify` runs `verify_sdk.py` afterwards).
- `scripts/package_sdk.py`: packages the SDK of a built preset under `build/packages/sdk/` with `SHA256SUMS.txt`, after verifying the extracted archive; `--check-release <tag>` checks a release tag against `VERSION` and the changelog.
- `scripts/worktree.py`: manages isolated Git worktrees under `out/worktrees/`.
- `scripts/package_release.py`: packages a built sample with the engine pack, its own content and the license files under `build/packages/<preset>/`.
- `scripts/gen_third_party_licenses.py`: regenerates `THIRD_PARTY_LICENSES.md` from `engine/vendor/` and the fetched sources under `build/*/_deps`.
- `scripts/gen_api_docs.py`: generates the API reference of the public headers under `build/docs/api/` from `docs/Doxyfile`. Needs Doxygen; the output is not committed.
- `scripts/check_test_coverage.py`: run by CTest as `mosaic_unit_coverage`; fails unless every test case in `mosaic_tests` belongs to exactly one module entry.
- `scripts/setup.py`: sets up Windows and Linux: installs missing tools, builds the SDK into `sdk/` and the editor, and tests the SDK with the starter project. `--release` fetches a published SDK, `--preset` builds one engine preset, `--check` changes nothing. `install.ps1` and `install.sh` in the repository root start it on a computer without git or Python.

## Focused test runs

`--test-regex` filters CTest entry names, one per module: `python scripts/verify.py --skip-checks --test-regex unit_ecs` runs the ECS group, `--test-regex fuzz` the fuzz smoke runs.
