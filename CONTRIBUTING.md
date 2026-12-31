# Contributing to Mosaic

This document defines the repository layout, Git workflow, commit conventions, C++/Slang coding standards, source-tree hygiene rules, and pre-merge verification criteria for **Mosaic** contributors.

Before making structural or API changes, read:
- **[docs/MANIFESTO.md](docs/MANIFESTO.md)** — Core design axioms and ubiquitous vocabulary.
- **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)** — Acyclic module DAG, C++23 lock, runtime/asset/renderer contracts, and quality gates.
- **[docs/guides/rendering-and-shaders.md](docs/guides/rendering-and-shaders.md)** — Bindless `set = 0` ABI, Reverse-Z conventions, pass transitions, and timestamp rules.
- **[AGENTS.md](AGENTS.md)** — Workspace hygiene and build/verification rules.

## Repository Layout

| Path | Ownership & Purpose |
|---|---|
| `.github/` | CI workflows, issue/PR templates, [SECURITY.md](.github/SECURITY.md), [SUPPORT.md](.github/SUPPORT.md), and [CODE_OF_CONDUCT.md](.github/CODE_OF_CONDUCT.md) |
| `cmake/` | Shared CMake 3.25+ build modules, platform/compiler flags, quality gates, and per-vendor `deps/` |
| `docs/` | Portal, tutorials, guides, reference, architecture, manifesto, and roadmap ([docs/README.md](docs/README.md)) |
| `editor/` | Standalone desktop editor built against the public Mosaic SDK ([editor/README.md](editor/README.md)) |
| `engine/include/mosaic/` | Public installed C++23 headers (standalone-compilable, zero vendor leakage) |
| `engine/src/` | Private module implementations and per-module `CMakeLists.txt` targets |
| `engine/assets/` | Built-in engine runtime assets (`shaders_slang/` and defaults) |
| `engine/vendor/` | Isolated third-party libraries (license-tracked in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)) |
| `examples/` | Playable & onboarding samples ([examples/README.md](examples/README.md)) |
| `scripts/` | Build, verification, layering, header firewall, comment, packaging, and hygiene automation |
| `templates/` | Projects to copy: `templates/mosaic-game/` (a small 3D game) and `templates/mosaic-starter/` (headless) |
| `tests/` | Automated C++ unit, contract, fuzz-smoke, and SDK consumer tests |
| `tools/` | Offline CLI tools (e.g., `mosaic-cook`) linking the public engine API |

Generated build outputs, compiled shaders, caches, logs, and release packages belong **exclusively** under the gitignored `build/` directory.

## Coding Standards

Every first-party C++ and Slang file is automatically audited by `scripts/verify.py`:

- **C++23 Only:** Target **C++23** (`-std=c++23`) across all compilers and presets. Do not use C++26 features or compiler-specific extensions.
- **No Exceptions / No RTTI:** All engine and test code compiles with `-fno-exceptions -fno-rtti` (`/EHs-c- /GR-` on MSVC). Use `Result<T>` / `VoidResult` for recoverable errors and `MOSAIC_ASSERT` / `MOSAIC_VERIFY` for programmer invariants.
- **Zero-Warning Policy:** Code must compile cleanly under `-Wall -Wextra -Wpedantic -Werror` (and `/W4 /WX` on MSVC).
- **Comments:** Use `///` for API documentation and `//` for other comments in public headers; sources may also use `/* ... */`. Comments describe the code, not how it was written: AI/assistant names, session/workstream tags, and `TODO`s without an issue (`TODO(#123)`) fail `scripts/check_comments.py`.
- **Public Header Firewall:** Headers under `engine/include/mosaic/` must never include third-party or OS headers (`vulkan/vulkan.h`, `Jolt/`, `slang.h`, `<windows.h>`, `<iostream>`, `<regex>`, `<filesystem>`, `<typeindex>`), enforced by `scripts/check_header_firewall.py`. Public APIs take file paths as `mosaic::PathArg` (`<mosaic/base/path_arg.hpp>`, UTF-8).
- **Documentation excerpts:** a code block preceded by `<!-- excerpt: examples/... -->` must match that file; update both together.
- **Acyclic Layering:** Respect the downward module DAG in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); dependencies that [engine/modules.json](engine/modules.json) does not declare and legacy `<engine/...>` includes fail `scripts/check_layering.py`.

## Git Workflow & Branch Hygiene

1. **Keep `main` clean and always green.** Never commit or push directly to `main`; every commit on `main` must configure, compile, and pass automated gates so `git bisect` remains reliable.
2. **Branch from an up-to-date `main`** for every task using a short-lived prefixed branch:
   - `feat/<topic>` — new engine capability or public API
   - `fix/<topic>` — bug fix or regression repair
   - `refactor/<topic>` — internal restructuring without behavioral change
   - `build/<topic>` — CMake, presets, toolchain, or dependency changes
   - `docs/<topic>` — updates to root or `docs/` documentation
   - `chore/<topic>` — repository hygiene, scripts, formatting, or maintenance
3. **Keep history linear and atomic.** Make small Conventional Commits, inspect `git status` and `git diff --cached` before committing, separate formatting/cleanup from behavioral changes, rebase onto `main`, squash WIP/fixup commits, and never commit placeholder messages (`wip`, `@`, `fixup`).
4. **Verify, push, and merge via Pull Request.** Run `scripts/verify.py`, push without force-pushing (`git push -u origin <branch>`), merge into `main` via Pull Request after CI and review pass, and delete merged branches promptly.

## Conventional Commits

All commits follow [Conventional Commits 1.0.0](https://www.conventionalcommits.org/):

```text
<type>(<scope>): <imperative summary in lowercase, max ~72 chars>

[optional body explaining WHY, constraints, and verification evidence]

[optional footer(s), e.g., BREAKING CHANGE: ...]
```

| Type | When to Use |
|---|---|
| `feat` | New engine capability, public API, or tool feature |
| `fix` | Bug fix, crash/UB fix, or contract enforcement fix |
| `refactor` | Code or architecture restructuring with no intended behavioral change |
| `perf` | Measurable runtime, memory, or compile-time optimization |
| `build` | Build system, presets, compiler flags, or dependency wiring |
| `ci` | GitHub Actions or automated verification pipeline changes |
| `docs` | Documentation updates |
| `test` | Adding or improving automated tests or fixtures |
| `chore` | Repository hygiene, script maintenance, or non-production tooling |

**Canonical scopes:**
- Mosaic modules: `base`, `core`, `math`, `platform`, `ecs`, `modules`, `assets`, `app`, `scene`, `rhi`, `gfx`, `gfx_2d`, `gfx_3d`, `physics`, `audio`, `animation`, `anim_gfx`, `anim_physics`, `ai`, `input`, `serialize`, `spatial`, `standalone`, `stats`, `ui`
- Repository areas: `build`, `ci`, `docs`, `editor`, `examples`, `repo`, `scripts`, `templates`, `tests`, `tools`, `vendor`

## Source-Tree Hygiene Rules

- Never commit build outputs (`build/`, `out/`, `*.spv`, `*.o`, `*.obj`, `*.pdb`, `*.a`, `*.lib`, `*.dll`, `*.exe`), runtime logs, Python bytecode (`__pycache__/`), or local IDE configs (`.vscode/`, `.vs/`, `.idea/`, `CMakeUserPresets.json`).
- Do not leave empty directories, redundant `.gitkeep` placeholders in non-empty directories, or unreferenced shader files in `engine/assets/`.
- Normalize all maintained text files to UTF-8 with LF line endings (except `*.bat`/`*.cmd`, which stay CRLF per `.editorconfig`).
- Refresh [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) with `python scripts/gen_third_party_licenses.py` whenever a vendored library is added, upgraded, or removed.

## Scope & Non-Goals

Before opening a feature pull request, check [docs/MANIFESTO.md](docs/MANIFESTO.md) and open an issue for architectural changes. In particular, Mosaic intentionally does **not** accept:

- Embedded scripting VMs (extensions use pure C++23 modules or Pack #0 JSON data patches).
- Parallel or legacy stacks for an existing capability (replace and delete the old stack instead).
- Unwired primitives that are not exercised by a real sample, tool, or end-to-end execution path.
- Genre-specific gameplay logic inside engine modules.

## Definition of Done (Pre-Merge Checklist)

```mermaid
flowchart LR
    A{What changed?} -->|Docs or scripts| B[verify.py --checks-only]
    A -->|C++, shaders, CMake, tests| C[verify.py --preset for your platform]
    C --> D[Checks, build, tests]
    D --> E[Headless preset and binary check]
    B --> F[Open a pull request]
    E --> F
```

Run from the repository root before committing or opening a pull request:

```powershell
# Docs or script-only changes
python scripts/verify.py --checks-only

# C++, Slang shader, build, or public API changes (Windows)
python scripts/verify.py --preset win-mingw-debug --preset win-mingw-headless

# Linux headless + sanitizer verification (CI also runs linux-gcc14-debug and linux-clang-tsan)
python3 scripts/verify.py --preset linux-gcc14-headless --preset linux-clang-asan-ubsan
```

See [scripts/README.md](scripts/README.md) for targeted module builds, CTest regex filtering, and worktree options.
