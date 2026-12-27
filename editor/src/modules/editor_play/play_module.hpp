#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.play": provides PlaySession, GameLibrary, GameBuild and the OutputWindow, and the
/// commands play.toggle, play.pause, play.step, play.stop, game.reload, game.build and game.output.
/// With a UiRegistry it asks before a project's code runs, follows the library and drives the
/// build. Needs editor.core.
///
/// Its load order puts it after the engine's modules. It adds world::TransformSystem, which none of
/// them has, so a game library must not register it again, and it closes the audio device while
/// editing.
[[nodiscard]] ModuleDesc EditorPlayModule();

} // namespace mosaic::editor
