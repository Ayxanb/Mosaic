# engine/vendor/assimp - Open Asset Import Library

Model importer (glTF/FBX/OBJ/...) used by `engine/src/scene/` in importer-enabled builds (`Debug` and `Development`).
Pinned to **v6.0.5**.

- `include/` is tracked in git (staged headers for v6.0.5, including the
  CMake-generated `config.h`/`revision.h`).
- `lib/` is **not** tracked in git — build the static libraries locally on demand.
- `Shipping` builds exclude Assimp and source model importers completely.

## One-time setup (Windows)

Requires `git`, `cmake`, `ninja`, and `clang`/`clang++` on `PATH`:

```powershell
engine\vendor\assimp\build.bat
```

This clones `assimp/assimp` at `v6.0.5` into `engine/vendor/assimp/src/`, builds
release static libraries with Clang/Ninja, stages:

```text
engine/vendor/assimp/lib/libassimp.a
engine/vendor/assimp/lib/libzlib.a     (assimp's bundled zlibstatic, renamed)
```

and removes the temporary clone directory. `cmake/VendorDependencies.cmake` imports
these libraries for `Debug` and `Development` presets and reports missing files
during CMake configuration.

If you bump `ASSIMP_TAG`, re-stage `include/` from the new clone
(`src/include/` plus the generated `config.h`/`revision.h` from the build
directory) so headers and libraries remain in sync.
