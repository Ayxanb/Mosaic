# Mosaic Tools

Offline asset, shader, and content-pack CLI tooling for **Mosaic** (see [`docs/MANIFESTO.md`](../docs/MANIFESTO.md), [`docs/ARCHITECTURE.md`](../docs/ARCHITECTURE.md), and [`docs/guides/assets-and-modding.md`](../docs/guides/assets-and-modding.md)).

## `mosaic-cook` (`tools/mosaic_cook/`)

All 7 supported subcommands (exact contract from `tools/mosaic_cook/main.cpp`):

### Pack & Modding Commands

```text
mosaic-cook validate-pack <dir-or-zip>
```
Parses and validates `pack.json` (it does not compare `host_api` with a host version) in a directory or `.zip` pack.

```text
mosaic-cook pack-zip <input-dir> <output.zip>
```
Bundles a pack directory into a standard `.zip` archive (Store level-0 + 4 KB alignment for `.ktx2`, `.ogg`, `.wav`, `.glb`, `.spv`, `.png`; Deflate for all other extensions such as `.json`, `.slang`, `.txt`).

### Shader Commands

```text
mosaic-cook reflect-spv <input.spv> <output.spv.json>
```
Inspects a compiled SPIR-V binary and writes a `.spv.json` reflection sidecar: the source file name (from `cook-shader`), entry points, descriptor sets and bindings, storage classes, compute local sizes, and for push-constant, uniform, and storage-buffer blocks the struct name (`type_name`) and byte size/stride (`size`). `tests/fuzz/fuzz_spirv_reflect.cpp` fuzzes this reflector, and `tests/fuzz/fuzz_ktx2.cpp` reads textures written by the cooker.

```text
mosaic-cook reflect-slang <input.slang> <output.json> [--slangc <path>] [--entry <name>] [--stage <stage>] [--target <target>] [--include <dir>]
```
Runs `slangc` reflection on a `.slang` shader source and emits JSON metadata.

```text
mosaic-cook cook-shader <input.slang> <output> [--slangc <path>] [--entry <name>] [--stage <stage>] [--target <spirv|dxil|metal|hlsl>] [--include <dir>] [--reflect <out.spv.json>] [--slang-reflect <out.json>] [--depfile <out.d>] [--debug|--release]
```
Compiles a `.slang` shader to SPIR-V (default), DXIL (shader model 6.8), Metal, or HLSL.

- `--stage` is `vertex`, `fragment`, `compute`, `hull`, or `domain`.
- `--include` repeats; the input's directory is always searched.
- `--reflect` writes the sidecar above (SPIR-V only), and `--slang-reflect` keeps the native `slangc` reflection.
- `--depfile` writes a Make-style dependency file naming the output.
- `--release` (default) optimizes; `--debug` keeps debug info.
- `slangc` comes from `--slangc`, else `MOSAIC_SLANGC`, else `PATH`.

Every output is written to a temporary file and renamed, the shader last. CMake's `mosaic_add_slang_shader` compiles only through this command.

### Texture Cooking

```text
mosaic-cook cook-texture <input.png|jpg> <output.ktx2> [--bc7|--bc4|--bc5] [--mipmaps] [--srgb|--linear]
```
Compresses an input image (any `stb_image` format supported by `DecodeImageFromMemory`: PNG, JPEG, TGA, BMP, PSD, GIF, HDR, PIC) to a block-compressed (BC4/BC5/BC7) KTX2 container with a Data Format Descriptor and optional mip chain. BC7 is sRGB unless `--linear` is given, and its sRGB mips are averaged in linear space; BC4 and BC5 are always linear.

**Recommended standard command:**
```powershell
mosaic-cook cook-texture albedo.png albedo.ktx2 --bc7 --mipmaps --srgb
```

### Mesh Cooking

```text
mosaic-cook cook-mesh <input.fbx|obj> <output.glb> [--skeleton <character>]
```
Loads a source model through the engine's importer and writes a binary glTF 2.0 file (`<output.glb>` must use lowercase `.glb`) that `LoadMesh` and `LoadAnimationClips` read back. It holds vertices with normals, tangents and UVs, indices, submeshes, materials, embedded textures (as PNG), skeleton, inverse bind matrices, skin weights and clips.

With `--skeleton`, the input's clips are matched to that character's joints by name and only the joints and clips are written; animation-only files need it.

The output is deterministic and replaced atomically. Needs a build with `MOSAIC_ENABLE_IMPORTERS=ON`; `.glb`/`.gltf` inputs need no cooking.
