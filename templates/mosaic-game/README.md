# Mosaic Game

A small complete game outside the engine's repository: a window, keyboard and gamepad actions, ECS entities, 3D rendering, and a pause menu (Escape or Start) with display, language and key settings. Move the cube onto every coin; F11 switches fullscreen. Copy this directory to start your own game.

- `src/main.cpp` is the game and `src/game_ui.cpp` its score and menu.
- `content/game` is a pack that mods can patch: `config/game.json`, the text in `lang/`, and the look of the menu in `ui/style.json`. To add a language, add its file to `lang/` and its name to `languages` in `game.json`.
- What the player changes in the menu is saved in the user data directory, on Windows `%LOCALAPPDATA%\Mosaic Game`.

```sh
# Build and run. A Mosaic SDK is an installed build or a release archive.
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=/path/to/sdk
cmake --build build
./build/mosaic_game

# Write a folder that players can run without the SDK.
cmake --install build --prefix dist
```

On Windows, the `bin` directory of a shared SDK, such as the one that `python scripts/setup.py` builds, has to be on `PATH` when you start the game from `build`: `$env:PATH = "C:\path\to\sdk\bin;$env:PATH"` in PowerShell. Without it the game ends at once and says nothing. The folder that `cmake --install` writes has its own copy of the libraries.

`--screenshot shot.png` saves frame 60 as an image and `--max-frames 90` ends the game after 90 frames; together they make a quick test. For release, build against an SDK made with a shipping preset and use `-DCMAKE_BUILD_TYPE=Release`.
