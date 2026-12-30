# Release Handoff: 0.3.0

Working notes for the 0.3.0 release, planned for 2027-01-03. They state what a merged pull request or a log shows. The version steps are in the [release checklist](docs/guides/maintenance-and-releases.md#release-checklist), and all user-visible changes in the [changelog](CHANGELOG.md).

0.3.0 is a minor release. 1.0.0 keeps the criteria in the [roadmap](docs/ROADMAP.md#criteria-for-100).

## Earlier unfinished work

| Work | How it was resolved |
|---|---|
| Engine audit, critical findings C-1 to C-10 | #12, each with a regression test or a reproducer |
| Audit findings C-11, H-1, H-2, H-3, H-5, H-6, H-9, H-10 | #13 |
| The other P2 and P3 audit findings | #14. The macOS port is postponed |
| Runtime, ECS and spatial safety (#8, #9, #11) | Combined with `main` and merged as #20 |
| One module table, game packaging, a windowed game template | #15 |
| Player settings, translated text, gamepad menus | #16 |
| Editor stability and interface | #17, with a test follow-up in #19 |
| One-command setup on Windows and Linux | #18 |
| Geometry and UI made at run time, programs that run without the editor, an optimized shared preset | #24 |
| One function to package games and editor projects | #26 |
| Concurrent file writes on Windows, a false audio warning, miniaudio 0.11.26 | #29 |
| Public API audit, first two parts | #23 and #28. More parts follow |

## API decisions

- Type identity has one source, `mosaic::TypeIdOf`; `base::TypeNameHash` is gone (#12).
- `engine/modules.json` is the only list of modules. Turning one off also turns off those that need it (#15).
- `ActionMap::LoadBindings` keeps the bindings that a file does not name (#16).
- `ecs::CommandBuffer::CreateDeferred` stays removed; pass the components to `Create` (#14, #20).
- The render passes are labelled as advanced API, which may change in a minor release (#23).
- `find_package(Mosaic)` refuses a debug project with an optimized SDK, and the reverse (#23).
- Functions that return `VoidResult` are `[[nodiscard]]`, and some of the input API is deprecated or no longer public (#23).
- Physics queries take one `QueryFilter`, `ColliderComponent::is_trigger` is the one trigger flag, and there is no public global platform state (#28). The old names are deprecated.
- Deferred: removing the deprecated names, to the next minor release (#28).
- `mosaic_add_game_content()` is the one function that packages a game or an editor project (#26).

Deferred: networking, Direct3D 12 and Metal backends, macOS and console ports. See the [roadmap](docs/ROADMAP.md#planned-future-capabilities).

## Verification

| What | Result | Source |
|---|---|---|
| CI and Editor CI on `main` | Passed at b5fa350 | GitHub Actions, 2026-12-29 |
| Setup from source on Windows and Linux, with the editor tests on Linux | Passed at def3cc7 | Setup workflow, 2026-12-29 |
| Weekly jobs: Linux shipping, shared Vulkan, Tracy with deterministic FP, benchmarks | Passed at 861848d. On `main` at b5fa350 the shipping check failed, as CI kept the Vulkan SDK inside the checkout and its path got into the program | CI runs started by hand, 2026-12-30 |
| One-command setup on Windows 11, with the SDK, the editor and `templates/mosaic-starter` | Passed with the engine and editor of b5fa350, in two runs, as the first was stopped for lack of memory | Local log, 2026-12-30 |
| Debug build on Windows 11, engine of b5fa350 | 38 of 38 tests; `mosaic_hello_3d` and `mosaic_hello_2d` run and draw | Local log, 2026-12-30 |
| Both templates, built against a shared SDK at cdea76b and started without the SDK or the compiler on `PATH` | Run; before #26 the game ended at once, as Windows did not find the libraries | Local log, 2026-12-30 |
| Setup workflow, all four jobs | Passed for #22 | GitHub Actions, 2026-12-30 |
| Editor on Windows, Debug, shared SDK | 19 of 19 tests, also in the local run of 2026-12-30; render checks looked at | #17 |
| Run time content on Windows: debug, shared debug and shared profile; headless; editor, Debug and RelWithDebInfo | 39 of 39 tests each; 32 of 32; 19 of 19 each | #24 |
| Fixes of #29 on Windows: debug and shared debug; headless; editor, Debug | 39 of 39 tests each; 32 of 32; 19 of 19 | #29 |
| From an empty directory to a packaged game in the editor | The render check has a scene for it, `journey` | #29 |
| Menu of `templates/mosaic-game`, with simulated keys | Passed | #16 |
| Four samples, 3,000 frames each | No memory growth | #16 |

## Known issues and risks

- 0.3.0 breaks the source API of 0.2.0. The changelog lists what was removed.
- Packs with `host_api` `^0.2.0` and projects with `find_package(Mosaic 0.2)` need the new version.
- The weekly libFuzzer job fails. Since #12 every harness compiles, and 9 ran for 300 seconds without a finding; the audio and the Assimp harness failed. The job has not run since #29.
  - Audio: #29 updates miniaudio, with decoder fixes.
  - Assimp: a small leak on a malformed text FBX file. Importers are off in the shipping presets.
- No CI machine has a hardware GPU. Local runs used one GPU (#17), and fullscreen was checked by hand on one Intel GPU (#15).
- Not tested: macOS, a physical gamepad, runs of several hours, Debian (#16, #17, #18).
- The UI of a playing world in the editor was not clicked through by hand (#24).
- The published 0.2.0 Windows SDK does not link with Clang 22. `setup.py --release` installs the matching compiler (#18).
- Two function-local types with the same name and layout share a type id under Clang (#12).
- More limits of the editor are in [its own list](editor/docs/KNOWN_LIMITS.md).
