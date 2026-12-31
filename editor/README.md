# Mosaic Editor

A desktop editor for the Mosaic game engine, built against an installed Mosaic SDK. It currently has the
window with its workspaces, themes and command palette, the 3D viewport, the outliner, the inspector,
the asset browser, the console, play mode, the profiler, the graph editors (material, animation, and
behavior tree), external C++ code/module tools, and the theme studio (`Ctrl+K`, "Theme Studio").

Materials (`*.mat.json`) are edited as a graph in the Lookdev workspace: double-click one in the asset
browser, or use "New Material" or "Edit Material" (`Ctrl+K`). Drag textures from the asset browser onto
the slots; the scene shows every change before it is saved.

## Looking at a scene

Each of these is a panel on the rail and has a "Toggle" command.

- **Statistics** counts the entities, objects, triangles, materials and textures of the open scene, and
  the draw calls of the active view.
- **Memory** shows what geometry, textures and shadow maps take on the GPU, beside what the whole
  editor uses and may use.
- **Renderer** sets shadows, ambient occlusion, bloom and anti-aliasing of lit views.
- **Environment** sets the sun, the sky, the time of day and the exposure, and has presets. A
  directional light of the scene is edited with undo. Sky and exposure belong to the editor's view,
  not to the scene, and are kept in `.editor/view.json` of the project.

The status bar shows the frame time, the resolution of the active view and the GPU memory. Right-click
it, or use the "Status Bar" commands, to choose what it shows or to hide it.

## Making it yours

All of this is in the View menu and in the command palette (`Ctrl+K`).

- **The rail** on the left has a button for every panel and, below them, the workspaces (`Alt+1` to
  `Alt+5`). `Ctrl+Shift+E`, `A` and `I` show or hide the outliner, the assets and the inspector, and
  `Ctrl+Alt+B` the whole sidebar. Play is always at the top right, beside the window buttons.
- **Panels** can be hidden, auto-hidden at an edge, or locked open. Every workspace keeps its own
  arrangement, and "Save Layout as Workspace" makes a new one of it.
- **Zen Mode** (`Alt+Z`) leaves only the center, and **Maximize Panel** (`Ctrl+Shift+M`) only one
  panel. Both leave the arrangement as it is.
- **Themes** are chosen and changed in the Theme Studio. "Drifting light" there sets the slow lights
  behind the panels, or turns them off. The room in controls and the colors of axes and charts are
  there too. **Reduce Motion** stills these and every other animation.
- **Keyboard Shortcuts** lists all commands; click a shortcut and press the new keys.

Unsaved work is copied while the editor runs. If it closes unexpectedly, the next start offers it.

## Prerequisites

- A C++23 toolchain matching the installed Mosaic SDK: Windows 11 with LLVM-MinGW (UCRT, CI-tested; see [`../.github/SUPPORT.md`](../.github/SUPPORT.md)), Linux with GCC 14 (`linux-gcc14-*` presets), or macOS with Clang (`macos-clang-*` presets; not yet CI-tested)
- CMake 3.25 or newer, Ninja, and `slangc` on `PATH`
- A Mosaic SDK (0.3) with the Vulkan backend, importers and file watcher, static or shared. A shared one
  (`win-mingw-shared-debug` on Windows, `linux-vulkan-shared-debug` on Linux) lets a game library link the same engine as the editor.
  For an optimized editor on Windows, install `win-mingw-shared-profile` and use the preset `win-mingw-relwithdebinfo`

## SDK location

The presets in `editor/CMakePresets.json` (`win-mingw-{debug,relwithdebinfo,release}`, `linux-gcc14-{debug,relwithdebinfo,release}`, `macos-clang-{debug,release}`) expect the SDK in `../sdk` (i.e., `sdk/` at the repository root, installed via `python scripts/install_sdk.py --preset win-mingw-shared-debug --prefix sdk`). To use another location,
add a git-ignored `CMakeUserPresets.json` that inherits a preset and overrides `CMAKE_PREFIX_PATH`. For a
copy in `.sdk/` inside `editor/`:

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "dev",
      "inherits": "win-mingw-debug",
      "cacheVariables": { "CMAKE_PREFIX_PATH": "${sourceDir}/.sdk" }
    }
  ],
  "buildPresets": [{ "name": "dev", "configurePreset": "dev", "jobs": 2 }],
  "testPresets": [{ "name": "dev", "configurePreset": "dev" }]
}
```

## Build, run and test

With the `dev` preset above (use `win-mingw-debug` in its place for `../sdk`):

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev --output-on-failure
build/dev/bin/mosaic_editor.exe
```

The executable finds its content in `bin/content` and the DLLs of a shared SDK in `bin`, so it can be
started from any directory. For an automated check, `--max-frames <n>` exits after `n` frames and
`--screenshot <file.png>` writes the frame chosen by `--screenshot-frame <n>` (60 by default).

## 3D models

"Create Cube", "Sphere", "Cylinder" and "Plane" add unit shapes. A mesh file (`.glb`, `.gltf`,
`.obj`, `.fbx`) dragged from the asset browser onto a view becomes an entity where the pointer meets
the scene, with a child for each submesh when it has several. A material file (`*.mat.json`) dragged
onto a mesh assigns it. Changed files are reloaded.

"Mesh Collider from Mesh" and "Convex Collider from Mesh" (`Ctrl+K`) let the selected entity collide
as its mesh. The first follows every triangle and is for things that stand still; the second also
works for bodies that move. An entity without a Rigidbody gets one that stands still. The geometry, up
to 20,000 triangles, is copied into the scene, so run the command again after the mesh file changes.

## Game code

A project can name a hot-reloadable library in `game.json` next to its `pack.json`:

```json
{
  "library": "build/dev/game",
  "build": [["cmake", "--preset", "dev"], ["cmake", "--build", "build/dev", "--target", "game"]]
}
```

The library's path is relative to the project and gets the platform's extension if it has none. The library exports `mosaic_hot_reload_query` and registers its
components and systems in `on_load`, as `tests/play_game/game.cpp` does. It links the shared engine
libraries of the same SDK. The editor loads it again whenever the file changes.

`build` is optional: commands, each a program and its arguments, that "Build Game" (`Ctrl+B`) runs in
order in the project directory, up to the first that fails. Running it again stops the build. No
shell is involved, so batch files do not work as programs. The output is shown in the "Output" panel
("Show Output"), which opens by itself when a build fails.

While the scene plays, its 2D and UI components are drawn over it. Game code asks `ui::AppView`, a
resource of the App, where the pointer is in the picture and whether the UI took a click or a key. Geometry
that the code makes goes into `ecs::RuntimeMeshComponent`.

A new code project can also be built as a program that runs without the editor. Open the scene that it
should begin with, choose "Use as Startup Scene", and run in the project directory:

```powershell
cmake --preset dev
cmake --build --preset dev --target standalone
cmake --install build/dev --prefix dist
```

`build/dev/standalone/` then has the program, to try it, and `dist/` is the folder to give to others, with
the libraries it loads and Mosaic's license notices. For a release, configure another build directory with
`CMAKE_BUILD_TYPE=Release` and a static SDK (`win-mingw-shipping`) in `CMAKE_PREFIX_PATH`.
A code project made by an earlier version lacks the target; copy it from the `CMakeLists.txt` of a new one.

The editor asks once, in every run, before it loads a project's library or runs its build commands, and
again when these commands change. Click a compiler message in the output to open its file.

## Layout

- `src/`: the executable and the editor libraries (`editor_add_library`)
- `assets/`: the `mosaic.editor.base` content pack and `shaders_slang/` (`editor_add_shader`)
- `samples/`: sample editor project (`rollball/`). Its `dev` preset names the compiler and build type of the `win-mingw-debug` editor; change both to those of your editor on another platform
- `scripts/`: editor verification scripts (`check_editor_layers.py`)
- `tests/`: doctest tests run by CTest (`editor_add_test`)
- `vendor/`: pinned third-party sources, listed in `vendor/README.md`
- `docs/`: editor architecture ([`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)), feedback log ([`docs/ENGINE_FEEDBACK_LOG.md`](docs/ENGINE_FEEDBACK_LOG.md)), and known limits ([`docs/KNOWN_LIMITS.md`](docs/KNOWN_LIMITS.md))
