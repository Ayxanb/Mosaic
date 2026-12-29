# Mosaic Game

A small complete game outside the engine's repository: a window, keyboard and gamepad actions, ECS entities, 3D rendering, a HUD, and settings in `content/game/config/game.json`. Move the cube onto every coin; F11 switches fullscreen. Copy this directory to start your own game.

```sh
# Build and run. A Mosaic SDK is an installed build or a release archive.
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=/path/to/sdk
cmake --build build
./build/mosaic_game

# Write a folder that players can run without the SDK.
cmake --install build --prefix dist
```

`--max-frames 60` ends the game after 60 frames, and `--screenshot shot.png` saves frame 60 as an image; both are useful for quick tests. For release, build against an SDK made with a shipping preset and use `-DCMAKE_BUILD_TYPE=Release`.
