#include "modules/editor_core/project_config.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <ranges>
#include <span>
#include <system_error>
#include <unordered_set>
#include <utility>

#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/modules/semver.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/project.hpp"
#include "modules/editor_core/util.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error ParseFail(std::string message) {
  return Error{ErrorCategory::ParseFailure, std::move(message)};
}

[[nodiscard]] std::string_view Trim(std::string_view text) noexcept {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1u);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1u);
  }
  return text;
}

// What is wrong with a relative path that uses forward slashes; empty for a good one.
[[nodiscard]] std::string_view SegmentError(std::string_view path) {
  for (const auto part : std::views::split(path, '/')) {
    const std::string_view segment(part.begin(), part.end());
    if (segment.empty()) {
      return "path contains an empty segment ('//')";
    }
    if (segment == "." || segment == "..") {
      return "path cannot contain '.' or '..' segments";
    }
    if (segment.starts_with('.')) {
      return "path cannot contain hidden segments starting with '.'";
    }
  }
  return {};
}

[[nodiscard]] bool IsAbsoluteLike(std::string_view text) noexcept {
  return text.starts_with('/') || text.starts_with('\\') ||
         text.find(':') != std::string_view::npos || text.find('\0') != std::string_view::npos;
}

struct AssetDirectoryField {
  std::string_view key;
  std::string AssetDirectories::*directory;
};
constexpr AssetDirectoryField kAssetDirectoryFields[] = {
    {"scenes", &AssetDirectories::scenes},       {"animations", &AssetDirectories::animations},
    {"materials", &AssetDirectories::materials}, {"prefabs", &AssetDirectories::prefabs},
    {"shaders", &AssetDirectories::shaders},     {"meshes", &AssetDirectories::meshes},
    {"textures", &AssetDirectories::textures},   {"sounds", &AssetDirectories::sounds},
    {"other", &AssetDirectories::other},
};

// Dot-separated names of lowercase letters, digits and '_', each beginning with a letter.
[[nodiscard]] bool IsModuleId(std::string_view id) noexcept {
  const auto is_name = [](auto part) {
    const std::string_view name(part.begin(), part.end());
    return !name.empty() && name.front() >= 'a' && name.front() <= 'z' &&
           std::ranges::all_of(name, [](char c) {
             return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
  };
  return !id.empty() && std::ranges::all_of(std::views::split(id, '.'), is_name);
}

[[nodiscard]] const std::string &Subdir(const AssetDirectories &dirs, AssetKind kind) noexcept {
  switch (kind) {
  case AssetKind::Scene:
    return dirs.scenes;
  case AssetKind::AnimGraph:
    return dirs.animations;
  case AssetKind::Material:
    return dirs.materials;
  case AssetKind::Prefab:
    return dirs.prefabs;
  case AssetKind::Shader:
    return dirs.shaders;
  case AssetKind::Mesh:
    return dirs.meshes;
  case AssetKind::Texture:
    return dirs.textures;
  case AssetKind::Sound:
    return dirs.sounds;
  case AssetKind::Code:
  case AssetKind::Other:
    break;
  }
  return dirs.other;
}

} // namespace

std::string ProjectConfig::AssetDirectory(AssetKind kind) const {
  if (kind == AssetKind::Code) {
    return source_dir;
  }
  const std::string &subdir = Subdir(asset_dirs, kind);
  return subdir.empty() ? std::string(kAssetsRoot) : std::format("{}/{}", kAssetsRoot, subdir);
}

std::string ProjectConfig::ModulesDirectory() const { return source_dir + "/modules"; }

std::string ProjectConfig::ResolveAssetPath(AssetKind kind, std::string_view name_or_path,
                                            std::string_view required_suffix) const {
  std::string path = ForwardSlashes(Trim(name_or_path));
  while (path.starts_with('/')) {
    path.erase(path.begin());
  }
  if (!path.empty() && !path.contains('/')) {
    path = AssetDirectory(kind) + "/" + path;
  }
  if (!path.empty() && !EndsWithIgnoringCase(path, required_suffix)) {
    path.append(required_suffix);
  }
  return path;
}

std::string ProjectConfig::NextAvailableAssetPath(const ProjectManager &project, AssetKind kind,
                                                  std::string_view base_stem,
                                                  std::string_view suffix) const {
  const std::string dir = AssetDirectory(kind);
  const fs::path root = PathFromUtf8<fs::path>(project.Root());
  const auto exists = [&](const std::string &virtual_path) {
    std::error_code ec;
    return !project.DiskPath(virtual_path).empty() ||
           (project.IsOpen() && fs::exists(root / PathFromUtf8<fs::path>(virtual_path), ec));
  };
  std::string candidate = std::format("{}/{}{}", dir, base_stem, suffix);
  for (u32 i = 2u; exists(candidate); ++i) {
    candidate = std::format("{}/{}_{}{}", dir, base_stem, i, suffix);
  }
  return candidate;
}

Result<std::string> NormalizeAssetSubdir(std::string_view input) {
  const std::string_view trimmed = Trim(input);
  if (IsAbsoluteLike(trimmed)) {
    return std::unexpected(Invalid("asset directory must be a relative path inside 'assets/'"));
  }
  std::string path = ForwardSlashes(trimmed);
  while (path.ends_with('/')) {
    path.pop_back();
  }
  if (path.empty() || EqualsIgnoringCase(path, ProjectConfig::kAssetsRoot)) {
    return std::string{};
  }
  constexpr std::string_view kPrefix = "assets/";
  if (path.size() > kPrefix.size() &&
      EqualsIgnoringCase(path.substr(0u, kPrefix.size()), kPrefix)) {
    path.erase(0u, kPrefix.size());
  }
  if (const std::string_view error = SegmentError(path); !error.empty()) {
    return std::unexpected(Invalid(std::format("invalid asset directory '{}': {}", path, error)));
  }
  return path;
}

Result<std::string> NormalizeSourceDir(std::string_view input) {
  const std::string_view trimmed = Trim(input);
  if (trimmed.empty()) {
    return std::unexpected(Invalid("source directory cannot be empty"));
  }
  if (IsAbsoluteLike(trimmed)) {
    return std::unexpected(Invalid("source directory must be relative to the project root"));
  }
  std::string path = ForwardSlashes(trimmed);
  while (path.ends_with('/')) {
    path.pop_back();
  }
  if (const std::string_view error = SegmentError(path); !error.empty()) {
    return std::unexpected(Invalid(std::format("invalid source directory '{}': {}", path, error)));
  }
  const std::string_view first = std::string_view(path).substr(0u, path.find('/'));
  if (EqualsIgnoringCase(first, "assets") || EqualsIgnoringCase(first, "mods") ||
      EqualsIgnoringCase(first, "build")) {
    return std::unexpected(
        Invalid("source directory cannot be inside '" + std::string(first) + "/'"));
  }
  return path;
}

VoidResult ValidateProjectConfig(ProjectConfig &config) {
  for (const auto &[key, directory] : kAssetDirectoryFields) {
    MOSAIC_TRY_ASSIGN(config.asset_dirs.*directory,
                      NormalizeAssetSubdir(config.asset_dirs.*directory));
  }
  MOSAIC_TRY_ASSIGN(config.source_dir, NormalizeSourceDir(config.source_dir));

  std::unordered_set<std::string> names;
  std::unordered_set<std::string> ids;
  for (ProjectModuleEntry &mod : config.modules) {
    if (!IsModuleId(mod.name) || mod.name.contains('.')) {
      return std::unexpected(
          Invalid("invalid module name '" + mod.name + "'; use lowercase letters, digits and '_'"));
    }
    if (!IsModuleId(mod.id)) {
      return std::unexpected(
          Invalid("invalid module id '" + mod.id + "'; use dot-separated lowercase identifiers"));
    }
    if (!ParseSemVer(mod.version)) {
      return std::unexpected(Invalid("module '" + mod.id + "' has invalid version '" + mod.version +
                                     "' (expected MAJOR.MINOR.PATCH)"));
    }
    if (!names.insert(mod.name).second) {
      return std::unexpected(Invalid("duplicate module name '" + mod.name + "'"));
    }
    if (!ids.insert(mod.id).second) {
      return std::unexpected(Invalid("duplicate module id '" + mod.id + "'"));
    }
  }
  return {};
}

VoidResult ValidateProjectModules(const ProjectConfig &config) {
  std::vector<ModuleDesc> catalog;
  std::vector<std::string_view> roots;
  catalog.reserve(config.modules.size());
  roots.reserve(config.modules.size());
  for (const ProjectModuleEntry &entry : config.modules) {
    if (!entry.enabled) {
      continue;
    }
    MOSAIC_TRY_ASSIGN(const SemVer version, ParseSemVer(entry.version));
    ModuleDesc desc{
        .id = entry.id,
        .version = version,
        .host_api = HostApiRange(),
        .load_order = entry.load_order,
    };
    for (const std::string &dep : entry.deps) {
      desc.deps.push_back(ModuleDep{.id = dep});
    }
    catalog.push_back(std::move(desc));
  }
  for (const ModuleDesc &desc : catalog) {
    roots.push_back(desc.id);
  }
  MOSAIC_TRY(ResolveModuleGraph(catalog, roots, kHostApiVersion));
  return {};
}

Result<ProjectConfig> LoadProjectConfig(std::string_view project_root) {
  ProjectConfig config{};
  const fs::path file =
      PathFromUtf8<fs::path>(project_root) / PathFromUtf8<fs::path>(ProjectConfig::kConfigPath);
  if (!platform::fs::Exists(file)) {
    return config;
  }
  std::string text;
  MOSAIC_TRY(platform::fs::ReadTextFile(file, &text));
  MOSAIC_TRY_ASSIGN(const JsonValue document, JsonValue::Parse(text));
  if (!document.IsObject()) {
    return std::unexpected(ParseFail("project config must be a JSON object"));
  }
  if (const auto version = document.Find("schema_version")) {
    if (version->AsI64().value_or(0) != 1) {
      return std::unexpected(ParseFail("unsupported project config schema_version"));
    }
  }
  if (const auto dirs = document.Find("asset_dirs"); dirs && dirs->IsObject()) {
    for (const auto &[key, directory] : kAssetDirectoryFields) {
      ReadString(*dirs, key, config.asset_dirs.*directory);
    }
  }
  ReadString(document.View(), "source_dir", config.source_dir);
  ReadString(document.View(), "startup_scene", config.startup_scene);

  if (const auto modules = document.Find("modules"); modules && modules->IsArray()) {
    for (u64 i = 0u; i < modules->Size(); ++i) {
      const JsonView entry_view = modules->At(i);
      if (!entry_view.IsObject()) {
        return std::unexpected(ParseFail("each entry in 'modules' must be an object"));
      }
      ProjectModuleEntry entry{};
      ReadString(entry_view, "name", entry.name);
      ReadString(entry_view, "id", entry.id);
      ReadString(entry_view, "version", entry.version);
      if (const auto order = entry_view.Find("load_order")) {
        entry.load_order = static_cast<i32>(order->AsI64().value_or(0));
      }
      if (const auto enabled = entry_view.Find("enabled")) {
        entry.enabled = enabled->AsBool().value_or(true);
      }
      ReadStrings(entry_view, "deps", entry.deps);
      config.modules.push_back(std::move(entry));
    }
  }
  MOSAIC_TRY(ValidateProjectConfig(config));
  return config;
}

VoidResult SaveProjectConfig(std::string_view project_root, const ProjectConfig &config) {
  JsonValue dirs = JsonValue::Object();
  for (const auto &[key, directory] : kAssetDirectoryFields) {
    (void)dirs.Set(key, JsonValue(std::string_view(config.asset_dirs.*directory)));
  }

  JsonValue modules = JsonValue::Array();
  for (const ProjectModuleEntry &entry : config.modules) {
    JsonValue obj = JsonValue::Object();
    (void)obj.Set("name", JsonValue(std::string_view(entry.name)));
    (void)obj.Set("id", JsonValue(std::string_view(entry.id)));
    (void)obj.Set("version", JsonValue(std::string_view(entry.version)));
    (void)obj.Set("load_order", JsonValue(static_cast<i64>(entry.load_order)));
    (void)obj.Set("enabled", JsonValue(entry.enabled));
    JsonValue deps = JsonValue::Array();
    for (const std::string &dep : entry.deps) {
      (void)deps.Push(JsonValue(std::string_view(dep)));
    }
    (void)obj.Set("deps", std::move(deps));
    (void)modules.Push(std::move(obj));
  }

  JsonValue root = JsonValue::Object();
  (void)root.Set("schema_version", JsonValue(1));
  (void)root.Set("assets_root", JsonValue(ProjectConfig::kAssetsRoot));
  (void)root.Set("source_dir", JsonValue(std::string_view(config.source_dir)));
  (void)root.Set("startup_scene", JsonValue(std::string_view(config.startup_scene)));
  (void)root.Set("asset_dirs", std::move(dirs));
  (void)root.Set("modules", std::move(modules));

  const fs::path file =
      PathFromUtf8<fs::path>(project_root) / PathFromUtf8<fs::path>(ProjectConfig::kConfigPath);
  MOSAIC_TRY(platform::fs::CreateDirectories(file.parent_path()));
  const std::string text = root.Dump(2) + "\n";
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

VoidResult CreateAssetDirectories(std::string_view project_root, const ProjectConfig &config) {
  const fs::path root = PathFromUtf8<fs::path>(project_root);
  for (u32 kind = 0u; kind < kAssetKindCount; ++kind) {
    MOSAIC_TRY(platform::fs::CreateDirectories(
        root / PathFromUtf8<fs::path>(config.AssetDirectory(static_cast<AssetKind>(kind)))));
  }
  return {};
}

} // namespace mosaic::editor
