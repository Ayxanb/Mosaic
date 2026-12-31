# Mosaic Editor Architecture

The editor is a standalone program built on an installed Mosaic SDK. It shares no source with the engine and uses only `find_package(Mosaic 0.3 CONFIG REQUIRED)` and the public `<mosaic/...>` headers.

## 1. Rules

- **Only public SDK headers.** No relative include into an engine checkout, no private engine header.
- **No graphics API or windowing headers.** `vulkan/`, `SDL3/` and `windows.h` are not included anywhere in first-party code. Rendering goes through `mosaic::rhi` and `mosaic::gfx`, windows and input through `mosaic::window` and `mosaic::input`.
- **A missing engine feature is an engine change.** When the SDK lacks something, record it in [ENGINE_FEEDBACK_LOG.md](ENGINE_FEEDBACK_LOG.md) and build the part that does not need it. No workaround through a private handle, and no stub.
- **C++23, no exceptions, no RTTI.** Recoverable failures are `mosaic::Result<T>` or `mosaic::VoidResult`. `MOSAIC_ASSERT` is for programmer errors.
- **No globals.** State lives in objects owned by the host or registered as `mosaic::App` resources.
- **Third-party code stays in `vendor/`,** as static targets with system includes. Only targets that need a library link it.
- **Comments** are ASCII and state contracts, units, lifetimes or non-obvious reasons.

## 2. Layers

```text
mosaic_editor (src/main.cpp)
  editor::host              main loop, frame composition, module activation
    editor::viewport    editor::outliner   editor::inspector     editor::assets
    editor::anim_graph  editor::material   editor::ai_debug      editor::profiler
    editor::play        editor::console    editor::code          editor::theme_studio
    editor::statistics  editor::rendering
    editor::shell
      editor::scene_view    a GpuScene from a camera into a texture of the frame graph
      editor::node_graph    shared ImNodes graph canvas
      editor::shader_tools  mosaic-cook shader compilation helper
      editor::theme         tokens, style, shell passes, fonts
      editor::core          undo, selection, commands, project, scene document (no UI, no GPU)
      editor::ui            UiFrame and UiRegistry, the contract between host and panels
      editor::rhi_imgui     Dear ImGui on mosaic::rhi and mosaic::window
        mosaic::*            the SDK
```

A library includes only from its own row or lower rows. `editor::core` links no graphics target and no ImGui, so its tests run headless. Feature modules do not include each other; they meet through `editor::core` services and `UiRegistry`.

## 3. Modules and services

Every feature is a `mosaic::ModuleDesc` with an id such as `editor.viewport`, declared dependencies and an `activate` / `deactivate` pair. `activate` registers resources on the `App`, panels in `UiRegistry` and commands in `CommandRegistry`; `deactivate` removes exactly those. A failed `activate` undoes its own work.

| Resource on the `App` | Owner | Purpose |
|---|---|---|
| `EditorContent` | host | Engine pack, `mosaic.editor.base` and theme mods |
| `GraphicsServices` | host | `RhiDevice`, `RenderContext`, `ShaderHotReloader` |
| `UiRegistry` | host | Panels and overlays |
| `CommandRegistry`, `UndoStack`, `EntityDirectory`, `SelectionService` | `editor.core` | Editing |
| `SceneDocument` | `editor.core` | The edited world |
| `ProjectManager` | host | The open project |
| `ecs::EcsRuntime` | `editor.core` | The document's; engine modules and game code register systems in it |
| `FileDialogs` | host | The system's open and save dialogs |
| `EditorPaths`, `EditorFonts` | host | Where the program and its user files are; the fonts |
| `FileActions`, `UnsavedChanges` | `editor.core` | Opening and saving scenes and projects; what asks before changes are lost |
| `Recovery` | `editor.core` | Copies of unsaved documents, offered after a crash |
| `AssetPreview` | `editor.core` | The asset to show in the preview |
| `AssetList` | `editor.core` | The project's files, filled in by `editor.assets` |
| `AssetServices` | `editor.assets` | The asset library, thumbnails, shader compiler and preview |
| `serialize::TypeRegistry` | `editor.core` | Component types; game modules register here |
| `ThemeService` | `editor.theme` | Active tokens |
| `PlaySession`, `GameLibrary` | `editor.play` | Running the scene, and the project's code |
| `ProfilerPanel` | `editor.profiler` | The times of the last ten seconds of frames |
| `ThemeStudio` | `editor.theme_studio` | The window to choose, change, export and add themes |
| `AnimGraphPanel` | `editor.anim_graph` | The open animation graph with its independent undo history |
| `MaterialPanel` | `editor.material` | The Lookdev material graph and live preview |
| `BehaviorTreePanel` | `editor.ai_debug` | The live behavior tree and blackboard viewer |
| `ConsolePanel`, `LogStore` | `editor.console` | The filterable log and console panel |
| `CodeTools`, `CodeEditorService` | `editor.code` | External code editor launching and C++ project/module scaffolding |
| `Viewport` | `editor.viewport` | The cameras, the gizmo, and the `GpuScene` that holds the edited world's meshes |
| `SceneReport` | `editor.viewport` | Counts, draw calls and GPU memory of the shown scene |
| `ViewSettings` | `editor.rendering` | How lit views are drawn; the viewport uses the defaults without it |
| `ui::AppView` | `mosaic.ui` | Where the playing world is shown and what its UI took |
| `gfx_3d::MeshAssets` | `editor.viewport` | The mesh, material and texture files that the world names |
| `Notifications` | `EditorShell` | Messages shown in a corner |

The project's packs are mounted in the `Assets` owned by `ProjectManager`, apart from `EditorContent`, so a project can never override the editor's own files.

## 4. One frame

`RuntimeHost` drives the loop. Work that is not drawing runs as systems in the `FrameUpdate` stage. `on_render` then does the following, all between `BeginFrame` and `EndFrame`:

0. `Recovery::Update` and `UiRegistry::Update`, also while the window is minimized. An overlay's `update` is the place for work that goes on unseen, such as a build.
1. `RenderContext::BeginFrame`. A skipped frame (minimized) stops here and builds no UI.
2. `ImGuiPlatform::NewFrame`, `ImGui::NewFrame`, then the shell draws the title bar, the sidebar, each visible panel and each overlay. They receive a `UiFrame`.
3. A panel that shows rendered content adds its passes to `UiFrame::Graph()` while it draws, sized to the space it has this frame, and draws the result with `UiFrame::Texture(handle)`.
4. `ImGui::Render`, then the host adds the composition passes and calls `EndFrame`.

The UI is built while the frame graph is open. This is what lets a viewport follow its panel without a frame of lag, and lets `ImTextureID` be the bindless slot itself.

### Composition

Glass surfaces blur what is below them, including other panels. A surface asks for that by drawing with `kBackdropTexture`. The first draw command that uses it splits the draw data in two:

```text
no glass     backdrop -> screen, all UI -> screen
with glass   backdrop -> base, UI below the split -> base, blur(base) -> blurred,
             copy base -> screen, UI from the split on -> screen, sampling blurred
```

`base` and `blurred` are transient targets of the frame graph. Frames without glass pay for neither.

### Color

Every UI color, theme token and gradient is sRGB-encoded and blended in that encoding. UI shaders write premultiplied alpha. For an `_SRGB` target the shader converts to linear just before output.

## 5. Editing model

- **`EditId` names an entity across its deaths.** Undoing a deletion or leaving play mode recreates entities with new `ecs::Entity` handles. Commands and the selection therefore store an `EditId` and resolve it through `EntityDirectory` when they run.
- **Every change to the edited world is an `EditCommand`.** A drag produces many commands with one `MergeKey`; `UndoStack` folds them into one step until `Seal()`.
- **A command changes the world only in `Apply` and `Revert`.** `Record` is for a change that already happened live, such as a gizmo drag.
- **An open document knows its file.** `CheckUnchanged` compares the file's hash before a save, so a change from outside is never written over without a question, and `AssetRename` takes open documents along when a file is renamed.
- **What is not saved has a copy.** Every document that registers with `UnsavedChanges` can write one and read it back. `Recovery` keeps them in `recovery/` of the user's directory while the editor runs, and offers what a crashed run left at the next start.

## 6. Asset browser

- **The disk is read on jobs.** `AssetLibrary` lists the project's packs in the background and publishes an immutable `AssetSnapshot`. File changes start a new scan, and the old snapshot stays until the new one is complete. The panel and the command palette read snapshots only.
- **A preview never blocks a frame.** Decoding, mesh import and JSON comparison run on jobs. Shaders are compiled by the `mosaic-cook` that lies next to the program, into a cache in the user directory.
- **Every pack stays visible.** The index keeps all packs that have a file, so the browser can tell an overridden file from a JSON document that several packs patch.

- **Models are named, not stored.** A scene keeps `ecs::MeshAssetComponent`; `gfx_3d::MeshAssets`, a resource of `editor.viewport`, loads the files and gives entities the `RenderMeshRefComponent`, which is never registered and so never saved or part of an undo step. Its reads and those of dropped files run on workers, so `ProjectManager::AddBeforeRemount` stops them before the project's content changes. Changed files reach it through `AssetList`, which `editor.assets` fills in.

## 7. Play mode

- **The scene plays on a copy.** `SceneDocument::BeginPlay` sets the edited world and its undo history aside and continues on an exact clone. `EndPlay` puts them back, so stopping cannot fail or lose anything. Saving, opening and closing call it first.
- **Systems are always registered and only attached while playing.** The engine's modules are active from the start, so the inspector knows their components. `EcsRuntime::AttachTo` starts the clock and `Detach` stops it, which is also what pausing does.
- **Views cache by `SceneDocument::WorldRevision`,** which changes when the world is exchanged. `Generation` changes only when another scene is opened.
- **Game code** is a hot-reloadable library that `game.json` names. It is never loaded before the user allows it, and never exchanged while the scene plays, because the world set aside holds components that the old build manages.
- **Building it** runs the commands of `game.json` through `platform::Process`, one after another and polled once a frame, so nothing blocks. It needs the same permission as loading the library, which is for these very commands: other ones are asked about again. A line of the output that names a file opens it in the code editor. Opening another project or closing the editor ends the running program and all it started. The library is picked up by watching its file, as after a build from outside.
- **The Output panel** (`output`) is currently implemented as a floating `NoDocking` window inside `editor_play` rather than a docked `UiRegistry` panel.

- **The world's own UI** is stepped by `Viewport` while the scene plays and the view is not detached from it, with the size of the picture and the pointer in it as `ui::AppView`, and drawn into the picture after its passes. Paused, it is drawn as it was. The pointer and the keys reach it only when the picture is hovered or focused.

## 8. Profiler

- **Recording always runs,** in an overlay, into buffers of fixed size and without allocating, so the history is there when the panel opens.
- **The host measures the frame** (`GraphicsServices::times`), because only it knows how long `BeginFrame` waited. It also passes a RenderDoc hook on to `EndFrame` when `GraphicsServices::capture` is set.
- **The frame graph is read in the `FrameUpdate` stage,** since `BeginFrame` empties it before the UI is drawn.

## 9. Statistics and rendering

- **The panels measure nothing themselves.** The viewport fills `SceneReport`; `editor.statistics` draws it.
- **Sizes are of the data** that geometry, textures and shadow maps hold, not of what the driver reserves.
- **`ViewSettings` is how the view looks, not what the scene is.** A scene file holds its lights only, so the sun of a scene is edited through undoable commands, and everything else is kept in `.editor/view.json`.
- **The sky light is built again** when the sky colors or the sun have stopped changing.

## 10. Graphs

- **An animation graph has an undo history of its own.** The scene's `UndoStack` says whether the scene is saved and is set aside while the game plays; a graph is another file and can be edited meanwhile. Closing a graph ends its history, so no step can refer to a graph that is gone.
- **The panel with the focus answers the commands of editing.** `CommandRegistry::SetFocused` replaces what undo, delete, save and the like do while a graph has the focus, and the panel takes it back when it loses it or is no longer drawn.
- **Edits are functions on `GraphContent`** (`graph_model.hpp`) without any UI. They keep the engine's indices right; `GraphDocument` makes each a step that holds the graph before and after.
- **Places are not part of the engine's format.** They are in `.editor/graphs/<virtual path>.json` of the project, and what does not fit the graph is arranged anew.
- **What runs is mapped back exactly:** `CompiledNodes` compiles a copy whose node names are numbers, because `Compile` sorts nodes and copies nested graphs but keeps names. When the running definition has other nodes, the panel says so and shows nothing live.
- **A material graph shows what `gfx_3d::MaterialAsset` holds,** nothing more: the material node has a pin for each texture slot, a texture node stands for a file, and the values are fields beside the graph. A node that no slot names is kept with the places, not in the file. Saving keeps the keys of the file that the engine does not know.
- **A material that is being edited is drawn through `MeshAssets::SetMaterial`,** in every frame while it has unsaved changes, because the file may be read again meanwhile. `MeshAssets::Reload` returns to the file once it has none.
- **The asset browser and the panels meet in `AssetHooks`** (`editor.core`): thumbnails, opening a material, and `editor.code` hooks for creating C++ files/modules and opening project settings.
- **ImNodes draws the canvas** and holds the selection while indices stay the same. It has no zoom of its own: `GraphCanvas` scales positions, sizes and the font, so all that it draws goes through `ToScreen`.

## 11. Theme studio

- **A draft is a preview of `ThemeService`,** so the whole editor follows it at once. It is an unsaved document like a scene, and stays in effect while the window is closed.
- **A theme made here is a directory in the user's `theme_mods`,** a pack with a complete `themes/<id>.json`. A mounted `.zip` cannot be written over. Export writes the same pack as a `.zip`; adding one copies it to that directory and mounts it.
- **A shipped theme is never changed:** its first edit makes another theme of it.
- **`backdrop.workspace_gradients`** says whether a dark theme gives way to the gradients of the workspaces. Files without it do, and changing the gradient in the studio switches it off.
- **The chosen theme** is in `theme.json` of the user's directory. `--theme` goes before it, and a theme that no longer loads falls back to the default one.

## 12. Shell

- **The arrangement belongs to the workspace.** `PanelLayout` says which panels are opened, hidden, locked open or auto-hidden. `shell.json` keeps one for each workspace, with the dock layout. "Save Layout as Workspace" writes a workspace of the user's own to `workspaces/`.
- **The rail is always there** (`DrawRail`): a button for every panel of the workspace on top, the workspaces below. A button shows or hides its panel wherever that is. A panel of the sidebar unfolds the column beside the rail, and hiding the last one folds it again (`PanelLayout::ToggleInSidebar`). Nothing floats over the scene to bring a panel back.
- **Play is in the title bar**, beside the window buttons, so that it stays in one place in every workspace. The buttons for a running game appear to its left. The picture holds only its toolbar, which leaves out buttons when the picture is narrow.
- **Zen and Maximize Panel are views.** They change what `Shown()` returns, never the arrangement, so nothing can be left behind when they end.
- **The words are Hide, Auto-hide and Lock Open.** An auto-hidden panel is in the `Drawer` of its edge, which opens after a short rest of the pointer.
- **One motion.** Everything moves with `Damp`, `Spring` or `Presence` from `ui_motion.hpp`, over the time that `MotionDelta()` gives; with Reduce Motion that is enough to arrive at once. `Presence` is for what comes and goes: it fades out as well. Behavior never waits for it, so a closed dialog is closed while its picture fades.
- **Text has four sizes** (`text.hpp`), and an empty panel uses `EmptyState` to say what to do.
- **Shortcuts have two layers:** the shipped `keymaps/default.json` and the user's `keymap.json`, which "Keyboard Shortcuts" writes.
- **The drifting lights** are part of the theme's `backdrop` (`lights`, `light_intensity`, `light_speed`). The host advances their phase, and Reduce Motion stops it.

## 13. Content

`assets/` is the pack `mosaic.editor.base`. Themes are JSON files in `themes/`. A theme mod is a pack that depends on `mosaic.editor.base` and carries a file with the same path; `Assets::ResolvePatchedJson` merges it as an RFC 7396 patch. Shaders in `assets/shaders_slang/` are compiled by `mosaic-cook` into the pack's `shaders/`.
