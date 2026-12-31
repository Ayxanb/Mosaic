#include "modules/editor_play/game_library.hpp"

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/serialize/hot_reload_binding.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/util.hpp"

namespace mosaic::editor {

namespace {

#if defined(_WIN32)
constexpr std::string_view kLibrarySuffix = ".dll";
#elif defined(__APPLE__)
constexpr std::string_view kLibrarySuffix = ".dylib";
#else
constexpr std::string_view kLibrarySuffix = ".so";
#endif

namespace fs = std::filesystem;

constexpr const char *kFile = "game.json";
constexpr const char *kNotice = "game";
constexpr f32 kLookSeconds = 0.5f;

[[nodiscard]] Error Malformed(std::string message) {
  return Error{ErrorCategory::ParseFailure, std::move(message)};
}

[[nodiscard]] Result<GameCommand> ParseCommand(JsonView view) {
  constexpr const char *kForm = "each command of \"build\" must be a list of strings that starts "
                                "with a program";
  if (!view.IsArray() || view.Size() == 0u) {
    return std::unexpected(Malformed(kForm));
  }
  GameCommand command;
  for (u64 i = 0u; i < view.Size(); ++i) {
    const auto text = view.At(i).AsString();
    if (!text || (i == 0u && text->empty())) {
      return std::unexpected(Malformed(kForm));
    }
    command.emplace_back(*text);
  }
  return command;
}

} // namespace

Result<GameFile> ParseGameFile(std::string_view json_text) {
  MOSAIC_TRY_ASSIGN(const JsonValue document, JsonValue::Parse(json_text));
  const std::optional<JsonView> library = document.Find("library");
  if (!library) {
    return std::unexpected(Malformed("\"library\" is missing"));
  }
  MOSAIC_TRY_ASSIGN(const std::string_view path, library->AsString());
  // Linux takes a path with a drive letter for a relative one, but the project is for each system.
  const bool has_drive = path.size() > 1u && path[1] == ':';
  // Backslashes separate on Windows only, and must not hide a way out of the project elsewhere.
  std::string portable(path);
  std::ranges::replace(portable, '\\', '/');
  const fs::path relative = PathFromUtf8<fs::path>(portable).lexically_normal();
  if (path.empty() || has_drive || PathFromUtf8<fs::path>(path).has_root_path() ||
      relative.has_root_path() || (!relative.empty() && *relative.begin() == "..")) {
    return std::unexpected(Malformed("\"library\" must be a path inside the project"));
  }
  GameFile file{.library = std::string(path)};
  if (!PathFromUtf8<fs::path>(path).has_extension()) {
    file.library += kLibrarySuffix;
  }
  if (const std::optional<JsonView> build = document.Find("build")) {
    if (!build->IsArray()) {
      return std::unexpected(Malformed("\"build\" must be a list of commands"));
    }
    for (u64 i = 0u; i < build->Size(); ++i) {
      MOSAIC_TRY_ASSIGN(GameCommand command, ParseCommand(build->At(i)));
      file.build.push_back(std::move(command));
    }
  }
  return file;
}

std::string GameLibrary::Path() const { return Utf8(path_); }

std::optional<GameLibrary::Stamp> GameLibrary::StampOf(const fs::path &file) {
  std::error_code ec;
  const fs::file_time_type time = fs::last_write_time(file, ec);
  if (ec) {
    return std::nullopt;
  }
  const std::uintmax_t size = fs::file_size(file, ec);
  if (ec) {
    return std::nullopt;
  }
  return Stamp{time, size};
}

std::optional<GameLibrary::Stamp> GameLibrary::FileStamp() const { return StampOf(path_); }

std::string GameLibrary::PermissionKey() const {
  // With the lengths, so that no two lists of commands read the same.
  std::string key = root_ + '\n' + Path() + '\n';
  for (const GameCommand &command : build_) {
    key += std::format("{}\n", command.size());
    for (const std::string &part : command) {
      key += std::format("{}:{}", part.size(), part);
    }
  }
  return key;
}

bool GameLibrary::NeedsAnswer() const noexcept {
  return IsNamed() && !answered_ && (seen_.has_value() || asked_);
}

void GameLibrary::Answer(bool allowed) {
  answered_ = true;
  if (!allowed) {
    return;
  }
  allowed_.insert(PermissionKey());
  if (FileStamp()) {
    Report(Load());
  }
}

void GameLibrary::Report(const VoidResult &loaded) {
  if (loaded) {
    PostNotice(app_, kNotice, NoticeLevel::Success, "Game code loaded");
  } else {
    PostNotice(app_, kNotice, NoticeLevel::Error, "The game code cannot be loaded",
               loaded.error().message);
  }
}

void GameLibrary::FollowProject() {
  Unload();
  path_.clear();
  root_.clear();
  build_.clear();
  answered_ = false;
  asked_ = false;
  seen_.reset();
  tried_.reset();
  until_look_ = 0.0f;
  const ProjectManager &project = *app_.Query<ProjectManager>();
  const fs::path root = PathFromUtf8<fs::path>(project.Root());
  game_file_stamp_ = project.IsOpen() ? StampOf(root / kFile) : std::nullopt;
  if (!project.IsOpen() || !game_file_stamp_) {
    return;
  }
  std::string text;
  const auto read = [&]() -> Result<GameFile> {
    MOSAIC_TRY(platform::fs::ReadTextFile(root / kFile, &text));
    return ParseGameFile(text);
  }();
  if (!read) {
    PostNotice(app_, kNotice, NoticeLevel::Error, "game.json cannot be read", read.error().message);
    return;
  }
  path_ = (root / PathFromUtf8<fs::path>(read->library)).lexically_normal();
  path_.make_preferred();
  root_ = project.Root();
  build_ = read->build;
  answered_ = IsAllowed();
}

void GameLibrary::Update(f32 delta_seconds) {
  const ProjectManager &project = *app_.Query<ProjectManager>();
  if (const u64 now = project.Generation(); now != project_) {
    project_ = now;
    FollowProject();
  }
  if (!project.IsOpen()) {
    return;
  }
  until_look_ -= delta_seconds;
  if (until_look_ > 0.0f) {
    return;
  }
  until_look_ = kLookSeconds;
  const std::optional<Stamp> game_stamp = StampOf(PathFromUtf8<fs::path>(project.Root()) / kFile);
  if (game_stamp != game_file_stamp_) {
    FollowProject();
  }
  if (!IsNamed()) {
    return;
  }
  const std::optional<Stamp> now = FileStamp();
  // A linker writes for a while, so a file counts once it has stayed the same between two looks.
  const bool settled = now.has_value() && now == seen_;
  seen_ = now;
  if (settled && now != tried_ && IsAllowed() &&
      app_.Query<SceneDocument>()->Play() == PlayMode::Editing) {
    Report(Load());
  }
}

VoidResult GameLibrary::Load() {
  if (!IsNamed()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "the project has no game.json that names a library"});
  }
  answered_ = true;
  allowed_.insert(PermissionKey());
  if (!kCanLoadGameLibraries) {
    tried_ = FileStamp();
    return std::unexpected(
        Error{ErrorCategory::Unknown,
              "this editor was built with a static engine; game code needs an editor built with a "
              "shared Mosaic SDK (MOSAIC_LINK_MODE=SHARED)"});
  }
  SceneDocument &document = *app_.Query<SceneDocument>();
  document.EndPlay(); // the world set aside has components that the old build's code manages
  if (!bound_) {
    MOSAIC_TRY(serialize::BindEcsHotReload(loader_, document.Runtime(),
                                           *app_.Query<serialize::TypeRegistry>(),
                                           app_.AllocateModuleId()));
    bound_ = true;
  }
  tried_ = FileStamp();
  if (!tried_) {
    return std::unexpected(Error{ErrorCategory::FileNotFound,
                                 "'" + Path() + "' does not exist; build the game first"});
  }
  VoidResult loaded = loader_.LoadOrReload(Path(), &app_);
  document.TypesChanged();
  return loaded;
}

void GameLibrary::Unload() {
  if (!loader_.IsLoaded()) {
    return;
  }
  SceneDocument &document = *app_.Query<SceneDocument>();
  document.EndPlay();
  loader_.Unload(&app_);
  document.TypesChanged();
}

} // namespace mosaic::editor
