#pragma once

#include <optional>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/platform/process.hpp>

#include "modules/editor_play/game_library.hpp"
#include "modules/editor_play/output_log.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Runs the build commands of the open project's game.json one after another, without blocking.
/// They run a project's programs, so they need the permission of GameLibrary. Destroying it, or
/// opening another project, ends the running program and all it started. Notices are posted when
/// the App has Notifications.
///
/// Main thread only.
class GameBuild {
public:
  GameBuild(App &app, GameLibrary &library) noexcept : app_(app), library_(library) {}
  GameBuild(const GameBuild &) = delete;
  GameBuild &operator=(const GameBuild &) = delete;

  /// Starts a build, or stops the running one. Asks first when the user has not answered yet; the
  /// build starts with a later Update once they allow it. Does nothing without build commands.
  void Toggle();
  /// Collects output and goes on to the next command. Call every frame, after GameLibrary::Update.
  void Update();

  [[nodiscard]] bool IsRunning() const noexcept { return process_.has_value(); }
  [[nodiscard]] OutputLog &Output() noexcept { return output_; }
  /// What the paths in the output may be relative to: the project, and where its library goes.
  [[nodiscard]] std::vector<std::string> Directories() const;
  /// Whether a build has failed since the last call.
  [[nodiscard]] bool TakeFailure() noexcept;

private:
  void Start();
  void StartCommand();
  void Fail(const std::string &reason);
  void Stop();
  void NotifyBuilding();
  void KeepNotice();

  App &app_;
  GameLibrary &library_;
  OutputLog output_{};
  std::optional<platform::Process> process_{};
  std::vector<GameCommand> commands_{}; ///< As game.json listed them when the build started.
  size_t next_ = 0u;                    ///< Index of the command that runs.
  u64 project_ = 0u;     ///< ProjectManager generation that the build or the question belongs to.
  bool waiting_ = false; ///< For the user's answer.
  bool failed_ = false;
};

} // namespace mosaic::editor
