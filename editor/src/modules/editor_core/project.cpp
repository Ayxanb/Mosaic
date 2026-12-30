#include "modules/editor_core/project.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <unordered_set>
#include <utility>

#include <mosaic/base/json.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/base/version.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::editor {

namespace {

MOSAIC_LOG_CATEGORY(LogProject, "Project", ::mosaic::logging::Priority::Info);

namespace fs = std::filesystem;

constexpr std::string_view kManifest = "pack.json";

[[nodiscard]] fs::path Native(std::string_view utf8) { return PathFromUtf8<fs::path>(utf8); }

[[nodiscard]] std::string Utf8(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

// The one spelling of a directory that Root() and the recent list use.
[[nodiscard]] std::string Normalize(std::string_view directory) {
  std::error_code ec;
  fs::path path = fs::absolute(Native(directory), ec);
  if (ec) {
    path = Native(directory);
  }
  path = path.lexically_normal();
  if (!path.has_filename() && path.has_relative_path()) {
    path = path.parent_path();
  }
  return Utf8(path);
}

[[nodiscard]] bool IsDirectory(std::string_view utf8) {
  std::error_code ec;
  return !utf8.empty() && fs::is_directory(Native(utf8), ec);
}

[[nodiscard]] bool IsFile(const fs::path &path) {
  std::error_code ec;
  return fs::is_regular_file(path, ec);
}

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

// Reads and checks the manifest of one directory or .zip.
[[nodiscard]] Result<ProjectPack> ReadPack(const std::string &path) {
  ProjectPack pack{.path = path, .is_zip = IsFile(Native(path))};
  Assets probe;
  auto manifest = probe.MountPack(path);
  if (!manifest) {
    return std::unexpected(std::move(manifest.error()).WithContext("pack '" + path + "'"));
  }
  pack.manifest = std::move(*manifest);
  return pack;
}

// The directories and .zip files in mods/ that have a pack.json, sorted by path.
[[nodiscard]] Result<std::vector<std::string>> FindMods(const fs::path &root) {
  const fs::path mods = root / "mods";
  std::error_code ec;
  if (!fs::is_directory(mods, ec)) {
    return std::vector<std::string>{};
  }
  std::vector<std::string> found;
  for (fs::directory_iterator it(mods, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path &path = it->path();
    if (it->is_directory(ec)) {
      if (IsFile(path / kManifest)) {
        found.push_back(Utf8(path));
      }
      continue;
    }
    std::string extension = Utf8(path.extension());
    std::ranges::transform(extension, extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".zip") {
      continue;
    }
    Assets probe;
    if (auto mounted = probe.MountZip("probe", Utf8(path)); !mounted) {
      return std::unexpected(std::move(mounted.error()).WithContext("mod '" + Utf8(path) + "'"));
    }
    MOSAIC_TRY_ASSIGN(const bool is_pack, probe.Exists(kManifest));
    if (is_pack) {
      found.push_back(Utf8(path));
    }
  }
  if (ec) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "cannot list '" + Utf8(mods) + "': " + ec.message()});
  }
  std::ranges::sort(found);
  return found;
}

// Every mod has to depend on the project, directly or through another mod.
[[nodiscard]] VoidResult CheckModsDependOn(std::span<const ProjectPack> packs,
                                           const std::string &project) {
  std::unordered_set<std::string> dependents{project};
  for (bool grew = true; grew;) {
    grew = false;
    for (const ProjectPack &pack : packs) {
      const bool depends = std::ranges::any_of(
          pack.manifest.deps, [&](const ModuleDep &dep) { return dependents.contains(dep.id); });
      if (depends && dependents.insert(pack.manifest.id).second) {
        grew = true;
      }
    }
  }
  for (const ProjectPack &pack : packs) {
    if (!dependents.contains(pack.manifest.id)) {
      return std::unexpected(Invalid("mod '" + pack.manifest.id + "' (" + pack.path +
                                     ") does not depend on the project '" + project + "'"));
    }
  }
  return {};
}

[[nodiscard]] std::vector<std::string> ReadList(std::string_view file) {
  std::string text;
  std::vector<std::string> list;
  if (!platform::fs::ReadTextFile(file, &text)) {
    return list;
  }
  const auto document = JsonValue::Parse(text);
  if (!document || !document->IsArray()) {
    return list;
  }
  for (u64 i = 0u; i < document->Size(); ++i) {
    if (const auto entry = document->At(i).AsString()) {
      list.emplace_back(*entry);
    }
  }
  return list;
}

} // namespace

ProjectManager::ProjectManager(std::string engine_pack) : engine_pack_(std::move(engine_pack)) {}

VoidResult ProjectManager::Open(std::string_view directory) {
  if (!IsDirectory(directory)) {
    return std::unexpected(Error{ErrorCategory::FileNotFound,
                                 "no project directory '" + std::string(directory) + "'"});
  }
  std::string root = Normalize(directory);
  if (!IsFile(Native(root) / kManifest)) {
    return std::unexpected(Error{ErrorCategory::FileNotFound, "'" + root + "' has no pack.json"});
  }

  MOSAIC_TRY_ASSIGN(ProjectPack engine, ReadPack(engine_pack_));
  MOSAIC_TRY_ASSIGN(ProjectPack base, ReadPack(root));
  base.is_base = true;
  const std::string engine_id = engine.manifest.id;
  const std::string project_id = base.manifest.id;

  std::vector<ProjectPack> mods;
  MOSAIC_TRY_ASSIGN(const auto mod_paths, FindMods(Native(root)));
  for (const std::string &path : mod_paths) {
    MOSAIC_TRY_ASSIGN(ProjectPack mod, ReadPack(path));
    mods.push_back(std::move(mod));
  }
  MOSAIC_TRY(CheckModsDependOn(mods, project_id));

  std::vector<ProjectPack> found;
  found.push_back(std::move(engine));
  found.push_back(std::move(base));
  std::ranges::move(mods, std::back_inserter(found));
  std::vector<PackManifest> manifests;
  for (const ProjectPack &pack : found) {
    manifests.push_back(pack.manifest);
  }
  MOSAIC_TRY_ASSIGN(auto order, ResolvePackOrder(manifests, kHostApiVersion));
  // The engine pack lies below everything, also below a project that does not name it.
  std::ranges::stable_partition(order, [&](const PackManifest *m) { return m->id == engine_id; });

  Assets assets;
  std::vector<ProjectPack> packs;
  i32 priority = 0;
  for (const PackManifest *manifest : order) {
    ProjectPack &pack = found[static_cast<size_t>(manifest - manifests.data())];
    const PackManifest &m = pack.manifest;
    MOSAIC_TRY(pack.is_zip ? assets.MountZip(m.id, pack.path, priority, m.mount_prefix)
                           : assets.MountDirectory(m.id, pack.path, priority, m.mount_prefix));
    if (m.id != engine_id) {
      packs.push_back(std::move(pack));
    }
    ++priority;
  }

  RunBeforeRemount();
  assets_ = std::move(assets);
  packs_ = std::move(packs);
  root_ = std::move(root);
  if (auto loaded = LoadProjectConfig(root_)) {
    config_ = std::move(*loaded);
    config_error_.clear();
  } else {
    MOSAIC_LOG_WARN(LogProject, "Cannot read .editor/project.json in '{}': {}", root_,
                    loaded.error().message);
    config_ = {};
    config_error_ = std::move(loaded.error().message);
  }
  ++config_revision_;
  ++generation_;
  return {};
}

VoidResult ProjectManager::Create(std::string_view directory, std::string_view pack_id) {
  if (directory.empty()) {
    return std::unexpected(Invalid("no project directory given"));
  }
  const fs::path root = Native(directory);
  const fs::path manifest_path = root / kManifest;
  std::error_code ec;
  if (fs::exists(manifest_path, ec)) {
    return std::unexpected(Invalid("'" + std::string(directory) + "' already has a pack.json"));
  }
  MOSAIC_TRY_ASSIGN(const ProjectPack engine, ReadPack(engine_pack_));
  if (pack_id.empty() || pack_id == engine.manifest.id) {
    return std::unexpected(Invalid("'" + std::string(pack_id) + "' cannot be a project id"));
  }

  JsonValue manifest = JsonValue::Object();
  JsonValue deps = JsonValue::Array();
  MOSAIC_TRY(deps.Push(JsonValue(std::string_view(engine.manifest.id))));
  MOSAIC_TRY(manifest.Set("id", JsonValue(pack_id)));
  MOSAIC_TRY(manifest.Set("version", JsonValue("0.1.0")));
  const std::string host_api =
      "^" + ToString(SemVer{kHostApiVersion.major, kHostApiVersion.minor, 0});
  MOSAIC_TRY(manifest.Set("host_api", JsonValue(std::string_view(host_api))));
  MOSAIC_TRY(manifest.Set("load_order", JsonValue(0)));
  MOSAIC_TRY(manifest.Set("deps", std::move(deps)));

  const ProjectConfig defaults{};
  constexpr AssetKind kDefaultKinds[] = {
      AssetKind::Scene,  AssetKind::AnimGraph, AssetKind::Material, AssetKind::Prefab,
      AssetKind::Shader, AssetKind::Mesh,      AssetKind::Texture,  AssetKind::Sound,
      AssetKind::Other,  AssetKind::Code,
  };
  for (const AssetKind kind : kDefaultKinds) {
    MOSAIC_TRY(platform::fs::CreateDirectories(
        root / PathFromUtf8<fs::path>(defaults.AssetDirectory(kind))));
  }
  const std::string text = manifest.Dump(2) + "\n";
  MOSAIC_TRY(platform::fs::WriteFileAtomic(manifest_path, std::as_bytes(std::span(text))));
  const VoidResult cfg_saved = SaveProjectConfig(directory, defaults);
  if (!cfg_saved) {
    fs::remove(manifest_path, ec);
    return cfg_saved;
  }
  auto opened = Open(directory);
  if (!opened) {
    fs::remove(manifest_path, ec);
  }
  return opened;
}

Result<std::vector<std::string>> ListPackFiles(const ProjectPack &pack) {
  const std::string prefix =
      pack.manifest.mount_prefix.empty() ? std::string() : pack.manifest.mount_prefix + "/";
  std::vector<std::string> files;
  if (pack.is_zip) {
    Assets assets;
    MOSAIC_TRY(assets.MountZip(pack.manifest.id, pack.path, 0, pack.manifest.mount_prefix));
    MOSAIC_TRY_ASSIGN(files, assets.Enumerate());
    std::erase_if(files, [&](const std::string &path) {
      return path.substr(path.rfind('/') + 1u) == kManifest || path.starts_with(prefix + "mods/") ||
             path.starts_with('.') || path.contains("/.");
    });
    return files;
  }
  // Assets::Enumerate resolves links for every file, which takes seconds for a large project.
  const fs::path root = Native(pack.path);
  const size_t skip = root.generic_u8string().size() + 1u;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    const auto name = it->path().filename().u8string();
    std::error_code unknown; // such a file has just been deleted
    if (it->is_directory(unknown)) {
      if (name.starts_with(u8'.') || (it.depth() == 0 && (name == u8"mods" || name == u8"build" ||
                                                          name.starts_with(u8"cmake-build-")))) {
        it.disable_recursion_pending();
      }
      continue;
    }
    if (name.starts_with(u8'.') || name == u8"pack.json" || !it->is_regular_file(unknown)) {
      continue;
    }
    const auto path = it->path().generic_u8string();
    files.push_back(prefix +
                    std::string(path.begin() + static_cast<std::ptrdiff_t>(skip), path.end()));
  }
  if (ec) {
    return std::unexpected(
        Error{ErrorCategory::IoFailure, "cannot list '" + pack.path + "': " + ec.message()});
  }
  return files;
}

Result<std::vector<std::string>> ProjectManager::Files() const {
  std::vector<std::string> files;
  for (const ProjectPack &pack : packs_) {
    MOSAIC_TRY_ASSIGN(std::vector<std::string> found, ListPackFiles(pack));
    std::ranges::move(found, std::back_inserter(files));
  }
  std::ranges::sort(files);
  const auto repeated = std::ranges::unique(files);
  files.erase(repeated.begin(), repeated.end());
  return files;
}

std::string ProjectManager::DiskPath(std::string_view virtual_path) const {
  std::string found;
  for (const ProjectPack &pack : packs_) {
    std::string_view path = virtual_path;
    if (const std::string &prefix = pack.manifest.mount_prefix; !prefix.empty()) {
      if (!path.starts_with(prefix) || !path.substr(prefix.size()).starts_with('/')) {
        continue;
      }
      path.remove_prefix(prefix.size() + 1u);
    }
    if (pack.is_zip || !IsFile(Native(pack.path) / Native(path))) {
      continue;
    }
    found = Utf8(Native(pack.path) / Native(path));
    if (virtual_path.ends_with(".json")) {
      break;
    }
  }
  return found;
}

void ProjectManager::AddBeforeRemount(const void *owner, std::function<void()> hook) {
  RemoveBeforeRemount(owner);
  if (hook) {
    before_remount_hooks_.emplace_back(owner, std::move(hook));
  }
}

void ProjectManager::RemoveBeforeRemount(const void *owner) noexcept {
  std::erase_if(before_remount_hooks_, [owner](const auto &entry) { return entry.first == owner; });
}

void ProjectManager::RunBeforeRemount() {
  for (const auto &[owner, hook] : before_remount_hooks_) {
    if (hook) {
      hook();
    }
  }
}

VoidResult ProjectManager::SaveConfig(ProjectConfig config) {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  if (!config_error_.empty()) {
    ReloadConfig();
    return std::unexpected(
        Invalid(config_error_.empty()
                    ? "the settings file was repaired and has been read again; check the values "
                      "and save once more"
                    : ".editor/project.json cannot be read, so it is not replaced. Repair or "
                      "delete it, then save again: " +
                          config_error_));
  }
  MOSAIC_TRY(ValidateProjectConfig(config));
  MOSAIC_TRY(SaveProjectConfig(root_, config));
  config_ = std::move(config);
  ++config_revision_;
  return {};
}

void ProjectManager::ReloadConfig() {
  if (!IsOpen()) {
    return;
  }
  if (auto loaded = LoadProjectConfig(root_)) {
    config_error_.clear();
    if (*loaded != config_) {
      config_ = std::move(*loaded);
      ++config_revision_;
    }
  } else {
    MOSAIC_LOG_WARN(LogProject, "Cannot reload .editor/project.json in '{}': {}", root_,
                    loaded.error().message);
    config_error_ = std::move(loaded.error().message);
  }
}

void ProjectManager::Close() noexcept {
  if (!IsOpen()) {
    return;
  }
  RunBeforeRemount();
  assets_.ClearMounts();
  packs_.clear();
  root_.clear();
  config_ = {};
  config_error_.clear();
  ++config_revision_;
  ++generation_;
}

std::vector<std::string> ProjectManager::LoadRecent(std::string_view file) {
  std::vector<std::string> list = ReadList(file);
  std::erase_if(list, [](const std::string &entry) { return !IsDirectory(entry); });
  return list;
}

VoidResult ProjectManager::AddRecent(std::string_view file, std::string_view directory) {
  constexpr size_t kMaxRecent = 20u;
  const std::string added = Normalize(directory);
  std::vector<std::string> list = LoadRecent(file);
  std::erase(list, added);
  list.insert(list.begin(), added);
  if (list.size() > kMaxRecent) {
    list.resize(kMaxRecent);
  }

  JsonValue document = JsonValue::Array();
  for (const std::string &entry : list) {
    MOSAIC_TRY(document.Push(JsonValue(std::string_view(entry))));
  }
  if (const fs::path parent = Native(file).parent_path(); !parent.empty()) {
    MOSAIC_TRY(platform::fs::CreateDirectories(parent));
  }
  const std::string text = document.Dump(2) + "\n";
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

} // namespace mosaic::editor
