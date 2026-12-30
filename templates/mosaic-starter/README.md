# Mosaic Starter

Minimal external project consuming **Mosaic** via `find_package(Mosaic 0.2 CONFIG REQUIRED COMPONENTS app assets)`.

## Quickstart

```sh
# 1. Install a Mosaic SDK to a prefix
cmake --install build/<preset> --prefix /path/to/sdk

# 2. Configure, build & run this starter against the installed SDK
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=/path/to/sdk
cmake --build build
./build/mosaic_starter

# 3. Validate or bundle content/base into a shipping .zip pack
mosaic-cook validate-pack content/base
mosaic-cook pack-zip content/base dist/base.zip
```

On Windows, put the `bin` directory of a shared SDK, such as the one that `python scripts/setup.py` builds, on `PATH` before you start the program: `$env:PATH = "C:\path\to\sdk\bin;$env:PATH"` in PowerShell. `mosaic-cook` is there too.
