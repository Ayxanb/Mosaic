# Security Policy

## Supported versions

| Version | Security fixes |
|---|---|
| `0.3.x`, the latest released minor line | Yes |
| Older releases | No |

Fixes land on `main` and are released as a patch of the latest minor line.

## Reporting a vulnerability

Report privately, through the private vulnerability reporting feature of the repository host (on GitHub: the **Security** tab, then **Report a vulnerability**). If that option is not available, open an issue that asks for a private channel and contains no details.

Include the commit, the platform and preset, the input file or a way to build it, and what happens. Do not attach content you have no right to share. This project states no response time.

## Threat model

Mosaic treats **data** as untrusted and **native code** as trusted. There is no sandbox.

### Trusted: anything that executes

- **Native modules** run with the full rights of the process. This includes libraries loaded by `ShadowCopyModuleLoader`, which is a development tool. `kToolchainAbiHash` detects a toolchain mismatch. It is not a signature and proves nothing about who built a library.
- **Shaders.** `.spv` files are read through `Assets`, so a pack that overrides a shader path changes code that runs on the GPU. Only toolchain-level size and magic checks stand between a shader file and the driver. Do not treat a pack that contains shaders as data only.
- **Source importers** (`.fbx`, `.obj` through Assimp, `MOSAIC_ENABLE_IMPORTERS`) are a development feature. `tests/fuzz/fuzz_assimp_mesh.cpp` exercises the `.obj` import path, but ship builds should keep `MOSAIC_ENABLE_IMPORTERS=OFF` and import only files you trust.
- **Audio files** are decoded by miniaudio and stb_vorbis (`tests/fuzz/fuzz_audio.cpp` exercises decoding with a deterministic corpus and weekly libFuzzer runs).

### Untrusted: data the loaders check

A way for one of these inputs to cause memory corruption, a crash, a path escape or unbounded resource use is a vulnerability.

| Input | What is enforced |
|---|---|
| `.zip` packs (`ZipLimits` defaults) | 256 MiB per entry, 512 MiB total uncompressed, 65536 entries, compression ratio 100 for Deflate entries, 256 MiB central directory, CRC-32 on read. Traversal, absolute, drive-letter and NUL paths, duplicate entries, Unix symlinks, encryption, multi-disk archives and other compression methods are rejected |
| Loose pack directories | Symlinks that resolve outside the mount root and `..` segments are rejected. There is **no file size limit** |
| `pack.json` | Bounded JSON parser: 64 MiB of text, depth 128, 1,000,000 nodes |
| Scene JSON from text | The same bounded parser limits |
| JSON patches and `$mixins` (`ResolvePatchedJson`) | Depth 32 by default and at most 128, 4096 documents, 1,000,000 nodes and 512 MiB of copied mixins across the resolution; `$mixins` cycles fail |
| glTF and GLB | 1 GiB document, 2^26 elements per accessor, 2^24 vertices, 2^26 indices, 2^24 keyframes, 65536 joints, buffer ranges checked before use. External URIs must be relative and stay inside the virtual file system |
| Images, DDS, KTX2 | 16384 pixels per side, 32 Mi pixels, 2048 array layers; KTX2 supercompression, 3D textures and cubemaps whose faces are not square are rejected |
| World binaries (`MOSW`) | 10,000,000 entities, 100,000 chunks, 4096 fields, 50,000,000 relation edges; strings and arrays that records share may expand to 512 MiB more than the file |
| Prefabs, materials, style sheets, text tables, key bindings and settings | The bounded JSON parser |
| Animation graphs | The bounded JSON parser; 65536 nodes and 256 MiB after nested graphs are expanded |
| TrueType and OpenType fonts | 256 MiB, table offsets and glyph outlines checked before use, composite glyphs 8 levels deep. A glyph must fit an atlas page |

The hash in a world binary detects corruption. It is FNV-1a and does not authenticate the file.

A caller can raise the `ZipLimits`; the figures above are the defaults.

### Outside the model

- Denial of service that stays inside the limits above, such as a pack that is slow to load.
- What a game does with the values it reads, such as using a string from a pack as a file path or a command.
- Local attackers who can already replace the executable, its libraries or its packs.

## Testing

Each harness in `tests/fuzz/`, and in `editor/tests/fuzz/` for the files that only the editor reads, runs a fixed, deterministic corpus as a CTest entry. A weekly CI job runs the libFuzzer builds (`MOSAIC_BUILD_LIBFUZZERS=ON`, Clang) with AddressSanitizer and UndefinedBehaviorSanitizer. See [CI Baselines](../docs/reference/ci-baselines.md).
