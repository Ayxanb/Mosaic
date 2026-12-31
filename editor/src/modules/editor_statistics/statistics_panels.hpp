#pragma once

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

struct ThemeTokens;

/// The page of the panel "statistics": what the open scene holds. Reads the SceneReport on `app`.
void DrawStatistics(const App &app, const ThemeTokens &theme);

/// The page of the panel "memory": what the scene takes on the GPU. Reads the SceneReport on `app`.
void DrawMemory(const App &app, const ThemeTokens &theme);

} // namespace mosaic::editor
