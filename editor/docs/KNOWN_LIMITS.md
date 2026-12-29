# Known Limits & Unverified Areas

Engineering status notes for the Mosaic editor.

## Known Limits

- OBJ and FBX models render white until a material is assigned when imported materials are not supplied by the asset.
- Components with a field that JSON cannot express are not saved in scenes. A notice names them after saving.
- A collider made from a mesh does not follow changes of the mesh file.
- The Build Output window floats and cannot be docked.
- Graph canvases do not support zoom.
- The editor on `main` needs an SDK built from the same commit. The published `0.2.0` SDK lacks newer engine API.

## Not Yet Verified

- "Show in File Manager" manually through the OS shell.
- "New Material" and the color picker interactively.
- Closing the editor window while a game build subprocess is running.
- glTF and FBX models imported and placed directly inside scenes.
- Real mouse interaction edge cases in the viewport, borderless window dragging, and OS snapping.
- Display scaling above 100%, Release builds, Linux builds, and other GPU vendors.
- Native OS file dialogs behind theme Export and "Add from a file".
- Live RenderDoc capture triggered from the profiler panel.
- Live desktop backdrop blur when OS transparency effects are enabled.

## Local Development Hygiene

- Run one build at a time on memory-constrained machines (12 GB RAM).
- When running editor tests, set `LOCALAPPDATA` to a temporary directory under `build/` so tests do not overwrite real user editor settings.
