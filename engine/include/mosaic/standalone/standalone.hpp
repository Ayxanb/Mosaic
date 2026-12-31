#pragma once

#include <span>
#include <string>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::standalone {

/// What the player chooses about the window.
struct Settings {
  bool fullscreen = false;
  bool vsync = true;

  bool operator==(const Settings &) const = default;
};

/// What a program that shows one project is made of.
struct RunConfig {
  /// Of the window, and the name of the directory for logs and settings.
  std::string title = "Mosaic Application";
  u32 width = 1280u;
  u32 height = 720u;
  /// UTF-8. Every directory and .zip file directly in it and in its "mods" that has a pack.json is
  /// mounted, in the order of Assets::MountPackSet. Empty takes "content" beside the executable,
  /// where mosaic_add_game_content() of the SDK's CMake package puts it.
  std::string content_directory{};
  /// Virtual path of the scene to begin with. Empty begins with an empty world, for modules that
  /// fill it themselves.
  std::string startup_scene{};
  /// Such as "mosaic.physics". "mosaic.ui" is added when it is not among them.
  std::span<const ModuleDesc> engine_modules{};
  /// The project's own, activated after all of the engine's, whatever their load_order, and before
  /// the scene is read, so that it can have their components. Both are read only during Run.
  std::span<const ModuleDesc> modules{};
  /// For a player who has not chosen any.
  Settings settings{};
};

/// Opens a window, mounts the content, activates the modules, reads the scene and runs it until the
/// program is to end. Returns what main() should return; errors go to the log and to stderr. The
/// one that ends the program is also shown in a dialog, except with --headless, --max-frames or
/// --screenshot. Call it from the main thread.
///
/// Modules find on the App: Assets, serialize::TypeRegistry, ecs::EcsRuntime with a
/// world::TransformSystem, ui::AppView, Settings, and gfx_3d::MeshAssets unless headless. The world
/// is drawn from its primary camera, with its 2D and UI components on top.
///
/// A module that changes the Settings on the App changes the window before the next frame. They are
/// kept in `UserDataDir(title)/settings.json`, which --screenshot neither reads nor writes.
///
/// Takes the arguments of RuntimeHost and ScreenshotOption, and `--scene=<virtual path>` to begin
/// with another scene. With --headless there is no window and nothing is drawn.
[[nodiscard]] MOSAIC_STANDALONE_API int Run(const RunConfig &config, int argc,
                                            const char *const *argv);

} // namespace mosaic::standalone

MOSAIC_REFLECT_BEGIN(mosaic::standalone::Settings)
MOSAIC_REFLECT_FIELD(fullscreen)
MOSAIC_REFLECT_FIELD(vsync)
MOSAIC_REFLECT_END()
