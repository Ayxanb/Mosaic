# Known Limits & Unverified Areas

## Known Limits

- OBJ and FBX models render white until a material is assigned when imported materials are not supplied by the asset.
- Components with a field that JSON cannot express are not saved in scenes. A notice names them after saving.
- A collider made from a mesh does not follow changes of the mesh file.
- The Build Output window floats and cannot be docked.
- Undo does not cover project settings, or renaming and deleting assets. A deleted asset is moved to `.editor/trash` in the project, which is emptied by hand.
- A keymap in which two commands share a shortcut is ignored as a whole. A notice says so, and a copy stays beside it.
- A new project is set up for the compiler and configuration of the editor. One made by an earlier version keeps its `CMakePresets.json`.
- Game code loads only in an editor built with a shared SDK. One with a static SDK says so. On Windows, `win-mingw-shared-profile` makes an optimized shared SDK; no preset does on Linux, so an optimized editor cannot load game code there yet.
- The editor on `main` needs an SDK built from the same commit. A published SDK may lack newer engine API.

## Not Yet Verified

- "Show in File Manager" manually through the OS shell.
- "New Material" and the color picker interactively.
- Closing the editor window while a game build subprocess is running.
- glTF and FBX models imported and placed directly inside scenes.
- Real mouse interaction edge cases in the viewport, borderless window dragging, and OS snapping.
- Display scaling set in the operating system. `--ui-scale` was seen at 1.75.
- Linux builds and other GPU vendors.
- Native OS file dialogs behind theme Export and "Add from a file".
- Live RenderDoc capture triggered from the profiler panel.
- Live desktop backdrop blur when OS transparency effects are enabled.

## Local Development Hygiene

- Run one build at a time on memory-constrained machines (12 GB RAM).
- When running editor tests, set `LOCALAPPDATA` to a temporary directory under `build/` so tests do not overwrite real user editor settings.
