#include "modules/editor_core/file_actions.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <utility>

#include <mosaic/app/app.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/file_dialogs.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/unsaved_changes.hpp"
#include "modules/editor_core/util.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

constexpr const char *kNotice = "files";
constexpr const char *kLeftOutNotice = "files.left_out";
constexpr const char *kConfigNotice = "files.config";

[[nodiscard]] fs::path Native(std::string_view utf8) { return PathFromUtf8<fs::path>(utf8); }

[[nodiscard]] FileDialogs::Filter SceneFilter() {
  return {.name = "Scene", .extension = std::string(kSceneExtension.substr(1u))};
}

[[nodiscard]] Error NoDialogs() {
  return Error{ErrorCategory::UnsupportedFormat, "there are no file dialogs"};
}

// "Harbor Game" gives "harbor_game".
[[nodiscard]] std::string PackId(std::string_view directory) {
  fs::path path = Native(directory).lexically_normal();
  if (!path.has_filename()) {
    path = path.parent_path();
  }
  std::string id;
  for (const char c : Utf8(path.filename())) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte < 0x80u && std::isalnum(byte)) {
      id += static_cast<char>(std::tolower(byte));
    } else if (!id.empty() && id.back() != '_') {
      id += '_';
    }
  }
  while (id.ends_with('_')) {
    id.pop_back();
  }
  return id.empty() ? "project" : id;
}

} // namespace

void FileActions::SetRecentFile(std::string file) {
  recent_file_ = std::move(file);
  recent_ =
      recent_file_.empty() ? std::vector<std::string>{} : ProjectManager::LoadRecent(recent_file_);
  Remember();
}

void FileActions::Report(std::string title, const VoidResult &result) {
  auto *notices = app_.Query<Notifications>();
  if (notices == nullptr) {
    return;
  }
  if (result) {
    notices->Dismiss(kNotice);
  } else {
    notices->Post(kNotice, NoticeLevel::Error, std::move(title), result.error().message);
  }
}

void FileActions::ReportLeftOut() {
  auto *notices = app_.Query<Notifications>();
  if (notices == nullptr) {
    return;
  }
  const std::vector<std::string> titles = app_.Query<SceneDocument>()->LeftOutOfFiles();
  if (titles.empty()) {
    notices->Dismiss(kLeftOutNotice);
    return;
  }
  std::string list;
  for (const std::string &title : titles) {
    list += (list.empty() ? "" : ", ") + title;
  }
  // An error, because it stays until it is read: these components are gone once the scene closes.
  notices->Post(kLeftOutNotice, NoticeLevel::Error, "Some components were not saved",
                "A scene file cannot hold these, so opening it again loses them: " + list);
}

void FileActions::ReportConfig() {
  auto *notices = app_.Query<Notifications>();
  if (notices == nullptr) {
    return;
  }
  const std::string &error = app_.Query<ProjectManager>()->ConfigError();
  if (error.empty()) {
    notices->Dismiss(kConfigNotice);
  } else {
    notices->Post(kConfigNotice, NoticeLevel::Error, "The project's settings cannot be read",
                  "Defaults are used, and .editor/project.json is left as it is: " + error);
  }
}

void FileActions::NewScene() {
  app_.Query<UnsavedChanges>()->Guard({"scene"}, [this] { app_.Query<SceneDocument>()->New(); });
}

void FileActions::OpenScene(std::string file) {
  app_.Query<UnsavedChanges>()->Guard({"scene"}, [this, file = std::move(file)] {
    Report("The scene cannot be opened", app_.Query<SceneDocument>()->Open(file));
  });
}

void FileActions::OpenSceneAsset(std::string_view path) {
  std::string file = app_.Query<ProjectManager>()->DiskPath(path);
  if (file.empty()) {
    Report("The scene cannot be opened",
           std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "'" + std::string(path) + "' is not a file on disk"}));
    return;
  }
  OpenScene(std::move(file));
}

bool FileActions::OpenAsset(const std::string &path) {
  const AssetHooks &hooks = *app_.Query<AssetHooks>();
  const AssetKind kind = KindOfPath(path);
  if (kind == AssetKind::Scene) {
    OpenSceneAsset(path);
  } else if (kind == AssetKind::Material && hooks.open_material) {
    hooks.open_material(path);
  } else if (kind == AssetKind::AnimGraph && hooks.open_anim_graph) {
    hooks.open_anim_graph(path);
  } else {
    return false;
  }
  return true;
}

void FileActions::SceneRenamed(const AssetRename &rename) {
  SceneDocument &scene = *app_.Query<SceneDocument>();
  if (scene.Path().empty()) {
    if (scene.IsDirty()) {
      scene.New();
    }
    return;
  }
  // The scene may have been opened by another spelling of the project's directory.
  std::error_code ec;
  const auto absolute = [&ec](std::string_view path) {
    return fs::absolute(Native(path), ec).lexically_normal();
  };
  std::string path = scene.Path();
  const fs::path inside = absolute(path).lexically_relative(absolute(rename.from_disk));
  if (inside == ".") {
    path = rename.to_disk;
  } else if (!inside.empty() && *inside.begin() != "..") {
    path = Utf8(Native(rename.to_disk) / inside);
  }
  const ProjectManager &project = *app_.Query<ProjectManager>();
  const bool rewritten = std::ranges::any_of(rename.rewritten, [&](const std::string &file) {
    return fs::equivalent(Native(project.DiskPath(file)), Native(path), ec);
  });
  if (rewritten || scene.IsDirty()) {
    Report("The scene cannot be opened again", scene.Open(path));
  } else {
    scene.SetPath(std::move(path));
  }
}

void FileActions::Remember() {
  const ProjectManager &project = *app_.Query<ProjectManager>();
  if (recent_file_.empty() || !project.IsOpen()) {
    return;
  }
  if (const VoidResult added = ProjectManager::AddRecent(recent_file_, project.Root()); !added) {
    Report("The list of recent projects is not saved", added);
  }
  recent_ = ProjectManager::LoadRecent(recent_file_);
}

void FileActions::OpenProject(std::string directory) {
  app_.Query<UnsavedChanges>()->Guard({}, [this, directory = std::move(directory)] {
    app_.Query<SceneDocument>()->EndPlay(); // what plays reads the project's files
    const VoidResult opened = app_.Query<ProjectManager>()->Open(directory);
    Report("The project cannot be opened", opened);
    if (opened) {
      app_.Query<SceneDocument>()->New();
      Remember();
      ReportConfig();
    }
  });
}

void FileActions::CreateProject(std::string directory) {
  app_.Query<UnsavedChanges>()->Guard({}, [this, directory = std::move(directory)] {
    app_.Query<SceneDocument>()->EndPlay(); // what plays reads the project's files
    const VoidResult made = app_.Query<ProjectManager>()->Create(directory, PackId(directory));
    Report("The project cannot be created", made);
    if (made) {
      app_.Query<SceneDocument>()->New();
      Remember();
    }
  });
}

void FileActions::CloseProject() {
  app_.Query<UnsavedChanges>()->Guard({}, [this] {
    app_.Query<SceneDocument>()->New();
    app_.Query<ProjectManager>()->Close();
    ReportConfig();
  });
}

std::string FileActions::SceneDirectory() const {
  const std::string &file = app_.Query<SceneDocument>()->Path();
  if (!file.empty()) {
    return Utf8(Native(file).parent_path());
  }
  const ProjectManager &project = *app_.Query<ProjectManager>();
  if (!project.IsOpen()) {
    return {};
  }
  std::error_code ec;
  const fs::path root = Native(project.Root());
  const fs::path configured = root / Native(project.Config().AssetDirectory(AssetKind::Scene));
  if (fs::is_directory(configured, ec)) {
    return Utf8(configured);
  }
  const fs::path legacy = root / "scenes";
  const bool has_config = fs::exists(root / Native(ProjectConfig::kConfigPath), ec);
  if (!has_config && fs::is_directory(legacy, ec)) {
    return Utf8(legacy);
  }
  const fs::path assets_dir = root / Native(ProjectConfig::kAssetsRoot);
  return fs::is_directory(assets_dir, ec) ? Utf8(assets_dir) : project.Root();
}

Result<bool> FileActions::SaveScene() {
  auto &scene = *app_.Query<SceneDocument>();
  if (scene.Path().empty()) {
    return SaveSceneAs();
  }
  MOSAIC_TRY(scene.Save());
  ReportLeftOut();
  return true;
}

Result<bool> FileActions::SaveSceneAs() {
  auto *dialogs = app_.Query<FileDialogs>();
  if (dialogs == nullptr) {
    return std::unexpected(NoDialogs());
  }
  auto &scene = *app_.Query<SceneDocument>();
  std::string start_dir = SceneDirectory();
  const ProjectManager &project = *app_.Query<ProjectManager>();
  if (scene.Path().empty() && project.IsOpen()) {
    std::error_code ec;
    const fs::path root = Native(project.Root());
    const bool has_config = fs::exists(root / Native(ProjectConfig::kConfigPath), ec);
    const fs::path configured = root / Native(project.Config().AssetDirectory(AssetKind::Scene));
    if (has_config || !fs::is_directory(root / "scenes", ec)) {
      if (platform::fs::CreateDirectories(configured)) {
        start_dir = Utf8(configured);
      }
    }
  }
  MOSAIC_TRY_ASSIGN(
      std::string file,
      dialogs->SaveFile(SceneFilter(), start_dir, scene.Title() + std::string(kSceneExtension)));
  if (file.empty()) {
    return false;
  }
  if (!file.ends_with(kSceneExtension)) {
    // The browser tells scenes from other JSON files by the whole extension.
    if (file.ends_with(".json")) {
      file.resize(file.size() - 5u);
    }
    file += kSceneExtension;
    std::error_code ec;
    if (fs::exists(Native(file), ec)) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "'" + file + "' already exists; choose it to replace it"});
    }
  }
  MOSAIC_TRY(scene.SaveAs(file));
  ReportLeftOut();
  return true;
}

VoidResult FileActions::ChooseScene() {
  auto *dialogs = app_.Query<FileDialogs>();
  if (dialogs == nullptr) {
    return std::unexpected(NoDialogs());
  }
  MOSAIC_TRY_ASSIGN(std::string file, dialogs->OpenFile(SceneFilter(), SceneDirectory()));
  if (!file.empty()) {
    OpenScene(std::move(file));
  }
  return {};
}

Result<std::string> FileActions::PickProjectDirectory() const {
  auto *dialogs = app_.Query<FileDialogs>();
  if (dialogs == nullptr) {
    return std::unexpected(NoDialogs());
  }
  const std::string &root = app_.Query<ProjectManager>()->Root();
  return dialogs->PickDirectory(root.empty() ? root : Utf8(Native(root).parent_path()));
}

VoidResult FileActions::ChooseProject() {
  MOSAIC_TRY_ASSIGN(std::string directory, PickProjectDirectory());
  if (!directory.empty()) {
    OpenProject(std::move(directory));
  }
  return {};
}

VoidResult FileActions::ChooseNewProject() {
  MOSAIC_TRY_ASSIGN(std::string directory, PickProjectDirectory());
  if (!directory.empty()) {
    CreateProject(std::move(directory));
  }
  return {};
}

} // namespace mosaic::editor
