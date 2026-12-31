#pragma once

#include <string_view>

#include <mosaic/base/error.hpp>

#include "scene_view/view_settings.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// What lights the scene as its sun.
struct SceneSun {
  enum class Source : u8 {
    Entity,  ///< A directional light of the scene.
    View,    ///< The scene has no light at all, so the view brings its own.
    Missing, ///< The scene is lit by lamps only.
  };
  Source source = Source::View;
  SunSettings settings{}; ///< Zero intensity when missing.
  /// Of the entity; empty when it has none.
  std::string_view name{};
};

[[nodiscard]] SceneSun ReadSceneSun(App &app);

/// Turns and colors the sun. A directional light of the scene is edited as one undoable step, which
/// merges with the steps before it until the history is sealed; without any light the view's sun
/// changes. Does nothing for a scene that is lit by lamps only.
[[nodiscard]] VoidResult SetSceneSun(App &app, const SunSettings &sun);

/// Ends the merging of sun edits, such as at the end of a slider drag.
void SealSceneSun(App &app);

} // namespace mosaic::editor
