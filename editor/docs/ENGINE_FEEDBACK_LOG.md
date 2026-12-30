# Engine Feedback Log

What the editor needs from the Mosaic SDK, and what it does until then. Checked against SDK 0.2.0 (`win-mingw-shared-debug`) on `main` (including mesh collider geometry serialization). Older packages with the same version lack what is listed under [Closed](#closed).

## Missing features

| Need | SDK 0.2.0 | Effect on the editor | Status |
|---|---|---|---|
| GPU times beside the frame graph | The labels of `LastGpuTimings` are given by hand in the passes and are not the names of the graph's passes | The profiler shows both lists, but cannot match them | Open |
| From a compiled animation graph back to the authored one | `Compile` sorts nodes and copies nested graphs without keeping where they came from | Compiles a copy with numbers for names and compares the result | Open |

## Closed

| Need | What the SDK has | Used by the editor |
|---|---|---|
| A component that names a mesh and a material file | `ecs::MeshAssetComponent` and `gfx_3d::MeshAssets` | Yes. Meshes are placed from the Create commands and the asset browser, and changed files are reloaded |
| Geometry made by game code, without a GPU device | `ecs::RuntimeMeshComponent` | Yes, through `gfx_3d::MeshAssets` |
| UI of the world drawn into a picture with sRGB-encoded color | `encode_srgb`, `gfx_2d::Scene2DAssets`, `ui::AppView` | Yes, while playing |
| Running a project without the editor | `mosaic::standalone`, `mosaic_add_game_content()` | Yes. New code projects have the target `standalone` |
| Window backdrop, transparent windows, swapchain alpha | `window::SetBackdropEffect`, `Flags::Transparent`, `rhi::CompositeAlpha` | Yes |
| Showing a file in the system's file manager, and starting a program | `platform::ShowInFileManager`, `platform::Process` | Yes. "Show in File Manager" in the asset browser, and "Build Game" |
| Hit-test callback for a borderless window | `window::SetHitTestCallback` | Yes. A maximize button drawn by the application does not open the snap layout menu on hover |
| Window flags in `RuntimeHostConfig` | `window_flags` | Yes |
| Display content scale | `window::GetContentScale` | Yes. `--ui-scale` overrides it |
| Entity references and relations in scene files | Written as indices into the document. `write_json` and `read_json` leave them alone | Yes. `MakeSetEntityField` edits them |
| Reading a transform from JSON onto an entity that has one | Replaces it | Yes |
| Several 3D views in one frame | `Forward3DFrameInput::target_prefix`; each view has the size of its output | Yes |
| Picking a rendered entity | `gfx_3d::EntityPicker`, by bounding boxes | Yes |
| Field metadata and enumerator names | `ComponentFieldDesc::meta` and `enumerators` | Yes |
| Materials of OBJ files | `LoadMesh` reads the `.mtl` and the texture files beside a model. FBX files get their textures the same way | Yes, without changes |
| The element type of a list field | `ComponentFieldDesc::default_element`, and `enumerators` for lists of enums | Yes. Elements of a list of enums have a menu |
| What kind of file a text field names | `FieldMeta::asset` | Yes. The field's name still decides where a game's component does not say it |
| Mouse leave event | `events::MouseLeft` | Yes |
| Input method position | `window::SetTextInputArea`, `SetTextInput` | The position. Text input stays on |
| Moving component hooks to another world | `World::CopyHooks` | Yes, for a new or opened scene and for playing |
| Names and sizes in the frame graph | `FrameGraph::Passes` and `Resources` | Yes |
| Which frame a GPU timing is of | `RenderContext::LastGpuTimingsFrame` | Yes. The profiler holds a frame back until its times arrive |
| Time spent waiting to present | `RenderContext::LastPresentMs` | Yes. It no longer counts as CPU time |
| Names in behavior trees | `BtNode::name`, `Blackboard::Values` | Yes |
| Which children of a `Parallel` run | `Blackboard::IsChildRunning` | Yes |
| Saving an animation graph safely | `SaveGraph` replaces the file only once it is complete, and did so before | Yes |
| Opening the audio device on demand | `MakeAudioModuleDesc(false)` | Yes. The device opens when a scene plays |
| Taking one pack out of an `Assets`, and replacing a mounted `.zip` | `Assets::Unmount` | Not yet. Mods are still mounted until the next start |
| Wait while the window is minimized | `RuntimeHostConfig::minimized_fps` | Yes |
| Leftover device resources reported at teardown | A warning that counts them by kind | Yes, without changes |
| Mesh collider geometry is stored | Scenes and world blobs keep the vectors of `MeshColliderComponent` | Yes. "Mesh Collider from Mesh" and "Convex Collider from Mesh" fill them |
| Swapchains for secondary windows | `SwapchainDesc::window`, `RenderContextConfig::window` | Not yet |
| Launching an external program detached (code editor) | `platform::LaunchDetached` | Yes. Opening project folders and files in the configured code editor |

## Behavior to know

| Topic | SDK 0.2.0 | What the editor does |
|---|---|---|
| Components without a JSON form | A field that JSON cannot express, such as a list of entities or a struct without `REFLECT`, keeps the whole component out of scene files; `SerializeScene` logs a warning | Saves the rest, and shows a notice that names these components and stays until it is dismissed. No type the editor registers is one |
| Entity order in world blobs | `LoadWorldFromBlob` creates entities in blob order, but a world that was used and cleared hands out its old indices in reverse | Loads into a fresh `ecs::World`; `EntityDirectory::Rebind` depends on it |
| `Assets::Enumerate` on a large directory | Resolves links for every file: seconds for 10,000 files on Windows | Walks the directories itself; `.zip` packs still go through `Enumerate` |
| Waiting for a job | A thread that waits for `ParallelFor` may run any queued job meanwhile, also a long one | Keeps background jobs short |
| Job system without workers | `AppConfig::worker_threads` of 0 runs every job on the thread that submits it | Asks for one worker fewer than the hardware has threads |
| Order of children | `world::TrySetParent` puts a new child first, and prefabs list children in that order | Reorders the list where the order matters |
| See-through windows on Intel Iris Xe | The driver offers the opaque and inherit composite modes only, and both behave the same: what is behind shows once the window itself is transparent | Draws the backdrop translucent when the window is transparent, the system took the material and the swapchain does not ignore alpha |
| Windows without transparency effects | Mica and Acrylic become a plain color, focused or not, and `SetBackdropEffect` still succeeds | Text and controls must stay readable over a plain color |
| Hit tests on a window with a system title bar | The callback also decides for the system's own buttons, which stop working | Uses it with a borderless window only |
| Resizing while minimizing | One resize with a size that is not zero, although the surface has none; `RenderContext::Resize` then fails | Does not resize while the window is minimized |
| `window::GetNativeHandle` | Returns the `SDL_Window`, not the `HWND` | Passes it to the SDK only |
| Physical keys | Keypad Enter arrives as Enter; the extra ISO key is not mapped | Shortcuts cannot tell them apart |
| Resources of game systems | `ResourceContext` entries live as long as the library | They keep their values from one play session to the next; a game resets them itself |
| `world::TransformSystem` | No engine module registers it | `editor.play` does, so a game library that also does fails to load with a duplicate name |
