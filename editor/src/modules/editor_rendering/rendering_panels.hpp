#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_rendering/environment.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Takes the sun and the sky of an environment, keeping the exposure.
[[nodiscard]] VoidResult ApplyEnvironment(App &app, const EnvironmentSettings &environment);

/// The panel "Renderer", inside its window.
void DrawRenderer(App &app);

/// The panel "Environment", inside its window.
void DrawEnvironment(App &app);

} // namespace mosaic::editor
