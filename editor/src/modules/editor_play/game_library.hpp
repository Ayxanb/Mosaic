#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/modules/hot_reload.hpp>

namespace mosaic::editor {

/// A program and its arguments.
using GameCommand = std::vector<std::string>;

struct GameFile {
  std::string library{};            ///< Relative to the project.
  std::vector<GameCommand> build{}; ///< Run in order in the project directory; may be empty.
};

/// Reads a project's game.json, such as
/// {"library": "build/game", "build": [["cmake", "--build", "build"]]}. A library without an
/// extension gets the platform's: .dll, .so or .dylib. Fails with ParseFailure for anything else.
[[nodiscard]] Result<GameFile> ParseGameFile(std::string_view json_text);

/// False when the engine is linked into the editor: a library would bring an engine of its own,
/// with other component ids, and crash.
#if defined(MOSAIC_SHARED_BUILD)
inline constexpr bool kCanLoadGameLibraries = true;
#else
inline constexpr bool kCanLoadGameLibraries = false;
#endif

/// The code of the open project: a hot-reloadable library that registers components and systems
/// with the App's TypeRegistry and EcsRuntime. It is native code that can do anything, as are the
/// commands that build it, so none of it runs before the user has allowed it for that project, once
/// in every run of the editor. After
/// that it is loaded again whenever its file changes, but never while the scene plays.
///
/// Main thread only, and not from a system of the App's schedule. Unload before the App's services
/// go.
class GameLibrary {
public:
  explicit GameLibrary(App &app) noexcept : app_(app) {}
  GameLibrary(const GameLibrary &) = delete;
  GameLibrary &operator=(const GameLibrary &) = delete;

  /// Follows the open project and the library's file. Call every frame.
  void Update(f32 delta_seconds);

  /// The project names a library, which need not have been built.
  [[nodiscard]] bool IsNamed() const noexcept { return !path_.empty(); }
  [[nodiscard]] bool IsLoaded() const noexcept { return loader_.IsLoaded(); }
  /// The user has not said yet whether the project's code may run, and there is a library to load
  /// or Ask was called.
  [[nodiscard]] bool NeedsAnswer() const noexcept;
  void Answer(bool allowed);
  /// Makes NeedsAnswer hold although no library has been built yet.
  void Ask() noexcept { asked_ = true; }
  [[nodiscard]] bool IsAnswered() const noexcept { return answered_; }
  [[nodiscard]] bool IsAllowed() const { return allowed_.contains(PermissionKey()); }
  /// Of the open project's game.json; empty without one.
  [[nodiscard]] std::span<const GameCommand> BuildCommands() const noexcept { return build_; }
  /// UTF-8.
  [[nodiscard]] std::string Path() const;

  /// Loads the library, or its new build in place of the running one, which stays when that fails.
  /// Counts as the user's permission. Stops a scene that plays.
  [[nodiscard]] VoidResult Load();
  void Unload();

private:
  struct Stamp {
    std::filesystem::file_time_type time{};
    std::uintmax_t size = 0u;
    bool operator==(const Stamp &) const noexcept = default;
  };

  void FollowProject();
  void Report(const VoidResult &loaded);
  [[nodiscard]] std::optional<Stamp> FileStamp() const;
  [[nodiscard]] static std::optional<Stamp> StampOf(const std::filesystem::path &file);
  /// What the user was shown when asked: the project, its library and what building it runs.
  [[nodiscard]] std::string PermissionKey() const;

  App &app_;
  ShadowCopyModuleLoader loader_{};
  bool bound_ = false;
  u64 project_ = 0u;
  std::filesystem::path path_{};
  std::string root_{};
  std::vector<GameCommand> build_{};
  std::unordered_set<std::string> allowed_{}; ///< The PermissionKeys that were allowed.
  bool answered_ = false;
  bool asked_ = false;
  f32 until_look_ = 0.0f;
  std::optional<Stamp> game_file_stamp_{}; ///< Stamp of <root>/game.json at the last look.
  std::optional<Stamp> seen_{};            ///< At the last look.
  std::optional<Stamp> tried_{};           ///< Of the build that was loaded last or could not be.
};

} // namespace mosaic::editor
