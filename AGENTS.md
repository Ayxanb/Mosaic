# Workspace Rules (AGENTS.md)

These rules govern automated agents and developer tooling operating inside the **Mosaic** repository. All work must comply with [docs/MANIFESTO.md](docs/MANIFESTO.md), [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), and [CONTRIBUTING.md](CONTRIBUTING.md).

## 1. Repository boundaries and source-tree hygiene

- Stay strictly within the repository root unless the user explicitly authorizes external paths.
- Never place generated files, build directories, logs, captures, traces, AST dumps, or scratch scripts outside `build/` (build presets live under `build/<preset>`, with executables in `build/<preset>/bin/`).
- Keep the working tree clean of Python bytecode (`__pycache__/`, `*.pyc`) when finishing a task (prefer `PYTHONDONTWRITEBYTECODE=1` for verification runs).
- Never commit or track `build/`, `out/`, `.vscode/`, `.vs/`, `.idea/`, `CMakeUserPresets.json`, stray root trace/log artifacts (`*.json` traces, `*.log`), or prebuilt vendor binaries.
- Never leave empty directories, redundant `.gitkeep` files, unreferenced shaders in `engine/assets/`, or unregistered `.cpp` files under `engine/src/` or `tests/`.
- Preserve UTF-8 LF line endings on all maintained text files (CRLF only for `*.bat` / `*.cmd`).

## 2. Mosaic architecture and C++23 constraints

- **C++23 standard lock:** Target C++23 (`cxx_std_23`) exclusively. Never enable experimental or future-standard compiler flags.
- **Obey the 7 Axioms** in [docs/MANIFESTO.md](docs/MANIFESTO.md): one way to do everything (zero dual stacks), no global singletons, standard formats first (`.zip`, `pack.json`, `.slang`/`.spv`, `.glb`, `.ktx2`, `.ogg`/`.wav`), base game = Pack #0, zero unwired primitives, and honest boundaries (`kToolchainAbiHash`).
- **Acyclic module DAG:** Strictly obey the module layering enforced by [scripts/check_layering.py](scripts/check_layering.py) and documented in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). Zero upward includes, zero cycles, and zero vendor implementation headers leaked into public headers (`engine/include/`).
- **Pay-only-for-what-you-use:** Never introduce unconditional graphics, audio, or AI dependencies into spine/headless modules or break the zero-graphics `win-mingw-headless` preset (`scripts/check_binary.py`).
- **Explicit errors and type safety:**
  - Use `Result<T>` / `VoidResult` for recoverable I/O, decoding, initialization, asset, module-graph, and device errors; reserve `MOSAIC_ASSERT` / `MOSAIC_VERIFY` for programmer contracts.
  - Reuse canonical hashing, JSON, atomic FS, and handle primitives rather than reimplementing inline loops or custom parsers.
  - Never use `const_cast` on `const` references, never pass `path.string().c_str()` to `std::fopen`, never index arrays by unchecked enums/keys, never return unlocked `std::span` into mutex-guarded containers, and never mark throwing allocations/copies `noexcept`.
  - Use typed `Handle<Tag>` or full `(index, version)` entity handles rather than raw integer IDs, bounds-check narrowing casts, and mark pure getters/queries `[[nodiscard]]`.
- **Comments, ASCII hygiene, and formatting:** Use `///` for public API documentation and `//` (or `/* ... */` in sources) for implementation comments, focused on contracts, units, lifetimes, layouts, and invariants. In C++ and `.slang` files, [scripts/check_comments.py](scripts/check_comments.py) rejects AI/assistant names, session/workstream tags, untracked `TODO`/`FIXME`/`XXX` markers (must be `TODO(#123)`), decorative banner dividers (`------------`), and **non-ASCII typography** (em-dashes, arrows, curly quotes, emojis, mojibake). Format first-party C++ with `.clang-format` (`python scripts/check_format.py --fix`).

## 3. Build targets, documentation, and third-party notices

- **SLOC budget (`90,000` source lines):** First-party code under `engine/include/` and `engine/src/` (excluding blanks and comments) is capped at `90,000` SLOC by [scripts/check_tree_hygiene.py](scripts/check_tree_hygiene.py). Delete replaced code; raising the ceiling is a separate design decision.
- **Adding or moving `.cpp` files / tests:** Update the owning `engine/src/<module>/CMakeLists.txt`, `examples/<sample>/CMakeLists.txt`, `tests/CMakeLists.txt` (verified by [scripts/check_tree_hygiene.py](scripts/check_tree_hygiene.py)), or the corresponding `editor/` CMake file when working in the companion editor. Every new engine test file must belong to a `mosaic_add_test_sources` module group in `tests/CMakeLists.txt` or CTest's `mosaic_unit_coverage` check fails.
- **Adding a Slang shader:** Register every new shader under `engine/assets/shaders_slang/` in `cmake/SlangShaders.cmake` (or include it from a registered shader), otherwise `check_tree_hygiene.py` rejects it as orphaned.
- **Adding an engine module:** Add it to [engine/modules.json](engine/modules.json) with the modules it requires and, if optional, its `MOSAIC_ENABLE_*` option, and create `engine/src/<module>/CMakeLists.txt`. `python scripts/check_layering.py` then names what is missing: its `MOSAIC_<MODULE>_API` macro, its row in the [module catalog](docs/reference/module-catalog.md) and its edges in the diagram of [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).
- **Adding an RHI backend:** Create `engine/src/rhi/<backend>/backend.cmake` and implement `CreateBackend`; add `engine/src/platform/sdl3/surface_<backend>.cpp` for its windows. The directory name becomes a value of `MOSAIC_RHI_BACKEND`.
- Isolate all third-party libraries under `cmake/deps/` with `SYSTEM` includes and zero public header leakage.
- Keep [docs/MANIFESTO.md](docs/MANIFESTO.md), [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) (`< 400` lines), and the curated role-based portal under [docs/README.md](docs/README.md) (`getting-started/`, `guides/`, `reference/`) accurate and in sync; do not create sprawling per-header doc trees or auto-generated API dumps. Any doc code block preceded by `<!-- excerpt: examples/... -->` must match that example file verbatim (verified by [scripts/check_docs.py](scripts/check_docs.py)).
- After adding, upgrading, or removing a library under `engine/vendor/`, regenerate [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) via `python scripts/gen_third_party_licenses.py`.

## 4. Git hygiene and commit discipline

- Keep `main` clean at all times—never commit or push directly to `main`. Work on a dedicated prefixed side branch from `main` (`feat/`, `fix/`, `docs/`, `chore/`) and merge via Pull Request after verification and review (see **Branching & Merge Workflow** in [CONTRIBUTING.md](CONTRIBUTING.md)).
- Follow **Conventional Commits 1.0.0** (`type(scope): concise imperative summary`) as defined in [CONTRIBUTING.md](CONTRIBUTING.md).
- Keep commits atomic and bisectable: never bundle unrelated cleanup, build changes, and source refactors into one commit, and inspect `git status` and `git diff --cached` before committing.
- Never commit with placeholder messages (`wip`, `@`, `tmp`) or unverified broken builds, and never run `git push --force`.

## 5. Build discipline, multi-session isolation, and verification

- **Batch edits; do not re-compile on every small change:** Complete all related header, source, CMake, and test edits first. During iteration, rely on fast zero-compile checks (`python scripts/verify.py --checks-only`).
- **Use targeted builds mid-task:** Build only the touched module or header target (`python scripts/verify.py --build-only --target <target>`) or filter CTest (`python scripts/verify.py --skip-checks --test-regex <pattern>`) instead of repeatedly rebuilding full presets.
- **Never create ad-hoc cold build directories (`cmake -B build/<custom>`):** Always invoke [scripts/verify.py](scripts/verify.py) or a preset from `CMakePresets.json`, which reuses warm `build/<preset>` caches (with executables in `build/<preset>/bin/`) and serializes concurrent builds via `build/.verify-build.lock` (never pass `--no-lock` during multi-session work).
- **Run verification at task completion** and report actual executed results:

```powershell
# Zero-compile source, hygiene, firewall, docs, and script unit checks
python scripts/verify.py --checks-only

# Windows presets
python scripts/verify.py --preset win-mingw-debug --preset win-mingw-headless

# Linux presets
python3 scripts/verify.py --preset linux-gcc14-debug
```

Use `--checks-only` for docs/script-only changes, and the preset command once at the end when C++, shaders, tests, or CMake files change. Valid presets are defined in `CMakePresets.json` (summarized in [docs/getting-started/install-and-build.md](docs/getting-started/install-and-build.md)). See [scripts/README.md](scripts/README.md) for focused checks and log locations.
