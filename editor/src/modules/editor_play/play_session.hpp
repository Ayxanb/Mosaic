#pragma once

#include <mosaic/base/error.hpp>

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Runs the scene of the SceneDocument, whose Play() tells the state: the systems of the document's
/// ecs::EcsRuntime step with the App's schedule, on a copy of the edited world. Physics bodies and
/// sounds exist only while a session runs. Main thread only, and not from a system of the schedule.
class PlaySession {
public:
  explicit PlaySession(App &app) noexcept : app_(app) {}
  PlaySession(const PlaySession &) = delete;
  PlaySession &operator=(const PlaySession &) = delete;

  /// On an error the scene is as it was and nothing runs.
  [[nodiscard]] VoidResult Start();
  /// Does nothing while editing. Whatever replaces or saves the scene has the same effect, by
  /// SceneDocument::EndPlay.
  void Stop();
  /// Stops the clock or lets it go on. When going on fails, the session stays paused.
  [[nodiscard]] VoidResult SetPaused(bool paused);
  /// Runs one fixed step of a paused session.
  [[nodiscard]] VoidResult Step();

private:
  void Release();

  App &app_;
};

} // namespace mosaic::editor
