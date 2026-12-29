# Known Limits & Unverified Areas

Engineering status notes for the Mosaic editor.

## Known Limits

- OBJ and FBX models render white until a material is assigned when imported materials are not supplied by the asset.
- Components with a field that JSON cannot express are not saved in scenes. A notice names them after saving.
- A collider made from a mesh does not follow changes of the mesh file.
- The Build Output window floats and cannot be docked.
- Undo does not cover project settings, or renaming and deleting assets.
- A keymap in which two commands share a shortcut is ignored as a whole. A notice says so, and a copy stays beside it.
- A new project is set up for the compiler and configuration of the editor. One made by an earlier version keeps its `CMakePresets.json`.
- The editor targets Mosaic `0.2.0` (`main`) until the first tagged `0.2.0` release is published.

## Not Yet Verified

- "Show in File Manager" manually through the OS shell.
- "New Material" and the color picker interactively.
- Pressing Restore in the recovery question after a real crash. The question itself was seen after one, and restoring is tested without a window.
- Clicking a build error with the mouse. Reading the place and starting the code editor are tested.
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
