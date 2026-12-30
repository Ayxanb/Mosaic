#include "modules/editor_core/project_config.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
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

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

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

[[nodiscard]] std::string ForwardSlashes(std::string_view text) {
  std::string out(text);
  std::ranges::replace(out, '\\', '/');
  return out;
}

[[nodiscard]] bool EndsWithIgnoringCase(std::string_view text, std::string_view suffix) noexcept {
  return text.size() >= suffix.size() &&
         EqualsIgnoringCase(text.substr(text.size() - suffix.size()), suffix);
}

[[nodiscard]] bool IsValidRelativeSegments(std::string_view path, std::string &out_error) {
  size_t pos = 0u;
  while (pos < path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string_view seg =
        slash == std::string_view::npos ? path.substr(pos) : path.substr(pos, slash - pos);
    if (seg.empty()) {
      out_error = "path contains an empty segment ('//')";
      return false;
    }
    if (seg == "." || seg == "..") {
      out_error = "path cannot contain '.' or '..' segments";
      return false;
    }
    if (seg.starts_with('.')) {
      out_error = "path cannot contain hidden segments starting with '.'";
      return false;
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1u;
  }
  return true;
}

[[nodiscard]] bool IsAbsoluteLike(std::string_view text) noexcept {
  return text.starts_with('/') || text.starts_with('\\') ||
         text.find(':') != std::string_view::npos || text.find('\0') != std::string_view::npos;
}

void ReadStringField(JsonView obj, std::string_view key, std::string &target) {
  if (const auto field = obj.Find(key)) {
    if (const auto val = field->AsString()) {
      target.assign(*val);
    }
  }
}

[[nodiscard]] bool IsValidModuleIdChars(std::string_view id) noexcept {
  if (id.empty()) {
    return false;
  }
  size_t pos = 0u;
  while (pos <= id.size()) {
    const size_t dot = id.find('.', pos);
    const std::string_view seg =
        dot == std::string_view::npos ? id.substr(pos) : id.substr(pos, dot - pos);
    if (seg.empty() || !(seg.front() >= 'a' && seg.front() <= 'z')) {
      return false;
    }
    for (const char c : seg) {
      const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
      if (!ok) {
        return false;
      }
    }
    if (dot == std::string_view::npos) {
      break;
    }
    pos = dot + 1u;
  }
  return true;
}

// Of a constant or a changeable configuration.
template <typename Config> [[nodiscard]] auto &Subdir(Config &config, AssetKind kind) noexcept {
  auto &dirs = config.asset_dirs;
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
    return config.source_dir;
  case AssetKind::Other:
    break;
  }
  return dirs.other;
}

} // namespace

std::string &ProjectConfig::SubdirFor(AssetKind kind) noexcept { return Subdir(*this, kind); }

std::string_view ProjectConfig::SubdirFor(AssetKind kind) const noexcept {
  return Subdir(*this, kind);
}

std::string ProjectConfig::AssetDirectory(AssetKind kind) const {
  if (kind == AssetKind::Code) {
    return source_dir;
  }
  const std::string_view subdir = SubdirFor(kind);
  if (subdir.empty()) {
    return std::string(kAssetsRoot);
  }
  std::string out(kAssetsRoot);
  out.push_back('/');
  out.append(subdir);
  return out;
}

std::string ProjectConfig::ModulesDirectory() const { return source_dir + "/modules"; }

std::string ProjectConfig::ResolveAssetPath(AssetKind kind, std::string_view name_or_path,
                                            std::string_view required_suffix) const {
  std::string path = ForwardSlashes(Trim(name_or_path));
  while (path.starts_with('/')) {
    path.erase(path.begin());
  }
  if (!path.empty() && path.find('/') == std::string::npos) {
    const std::string dir = AssetDirectory(kind);
    if (!dir.empty()) {
      path = dir + "/" + path;
    }
  }
  if (!required_suffix.empty() && !path.empty() && !EndsWithIgnoringCase(path, required_suffix)) {
    path.append(required_suffix);
  }
  return path;
}

std::string ProjectConfig::NextAvailableAssetPath(const ProjectManager &project, AssetKind kind,
                                                  std::string_view base_stem,
                                                  std::string_view suffix) const {
  const std::string dir = AssetDirectory(kind);
  const auto exists = [&](const std::string &virtual_path) {
    if (!project.DiskPath(virtual_path).empty()) {
      return true;
    }
    if (!project.IsOpen() || project.Packs().empty() || project.Packs().front().is_zip) {
      return false;
    }
    std::error_code ec;
    const fs::path full =
        PathFromUtf8<fs::path>(project.Packs().front().path) / PathFromUtf8<fs::path>(virtual_path);
    return fs::exists(full, ec);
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
  std::string error;
  if (!IsValidRelativeSegments(path, error)) {
    return std::unexpected(Invalid("invalid asset directory '" + path + "': " + error));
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
  if (path.empty()) {
    return std::unexpected(Invalid("source directory cannot be empty"));
  }
  std::string error;
  if (!IsValidRelativeSegments(path, error)) {
    return std::unexpected(Invalid("invalid source directory '" + path + "': " + error));
  }
  const size_t slash = path.find('/');
  const std::string_view first = slash == std::string_view::npos
                                     ? std::string_view(path)
                                     : std::string_view(path).substr(0u, slash);
  if (EqualsIgnoringCase(first, "assets") || EqualsIgnoringCase(first, "mods") ||
      EqualsIgnoringCase(first, "build")) {
    return std::unexpected(
        Invalid("source directory cannot be inside '" + std::string(first) + "/'"));
  }
  return path;
}

VoidResult ValidateProjectConfig(ProjectConfig &config) {
  auto norm_dir = [](std::string &field, std::string_view label) -> VoidResult {
    MOSAIC_TRY_ASSIGN(std::string clean, NormalizeAssetSubdir(field));
    if (clean.find('\0') != std::string::npos) {
      return std::unexpected(Invalid("invalid " + std::string(label) + " directory"));
    }
    field = std::move(clean);
    return {};
  };
  MOSAIC_TRY(norm_dir(config.asset_dirs.scenes, "scenes"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.animations, "animations"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.materials, "materials"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.prefabs, "prefabs"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.shaders, "shaders"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.meshes, "meshes"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.textures, "textures"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.sounds, "sounds"));
  MOSAIC_TRY(norm_dir(config.asset_dirs.other, "other"));
  MOSAIC_TRY_ASSIGN(config.source_dir, NormalizeSourceDir(config.source_dir));

  std::unordered_set<std::string> names;
  std::unordered_set<std::string> ids;
  for (ProjectModuleEntry &mod : config.modules) {
    if (mod.name.empty() || !IsValidModuleIdChars(mod.name) || mod.name.contains('.')) {
      return std::unexpected(
          Invalid("invalid module name '" + mod.name + "'; use lowercase letters, digits and '_'"));
    }
    if (!IsValidModuleIdChars(mod.id)) {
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

  std::unordered_set<std::string> seen_names;
  for (const ProjectModuleEntry &entry : config.modules) {
    if (!seen_names.insert(entry.name).second) {
      return std::unexpected(Invalid("duplicate module name '" + entry.name + "'"));
    }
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
  MOSAIC_TRY_ASSIGN(const ActivationPlan plan, ResolveModuleGraph(catalog, roots, kHostApiVersion));
  (void)plan;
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
    ReadStringField(*dirs, "scenes", config.asset_dirs.scenes);
    ReadStringField(*dirs, "animations", config.asset_dirs.animations);
    ReadStringField(*dirs, "materials", config.asset_dirs.materials);
    ReadStringField(*dirs, "prefabs", config.asset_dirs.prefabs);
    ReadStringField(*dirs, "shaders", config.asset_dirs.shaders);
    ReadStringField(*dirs, "meshes", config.asset_dirs.meshes);
    ReadStringField(*dirs, "textures", config.asset_dirs.textures);
    ReadStringField(*dirs, "sounds", config.asset_dirs.sounds);
    ReadStringField(*dirs, "other", config.asset_dirs.other);
  }
  ReadStringField(document.View(), "source_dir", config.source_dir);
  ReadStringField(document.View(), "startup_scene", config.startup_scene);

  if (const auto modules = document.Find("modules"); modules && modules->IsArray()) {
    for (u64 i = 0u; i < modules->Size(); ++i) {
      const JsonView entry_view = modules->At(i);
      if (!entry_view.IsObject()) {
        return std::unexpected(ParseFail("each entry in 'modules' must be an object"));
      }
      ProjectModuleEntry entry{};
      ReadStringField(entry_view, "name", entry.name);
      ReadStringField(entry_view, "id", entry.id);
      ReadStringField(entry_view, "version", entry.version);
      if (const auto order = entry_view.Find("load_order")) {
        entry.load_order = static_cast<i32>(order->AsI64().value_or(0));
      }
      if (const auto enabled = entry_view.Find("enabled")) {
        entry.enabled = enabled->AsBool().value_or(true);
      }
      if (const auto deps = entry_view.Find("deps"); deps && deps->IsArray()) {
        for (u64 d = 0u; d < deps->Size(); ++d) {
          if (const auto dep = deps->At(d).AsString()) {
            entry.deps.emplace_back(*dep);
          }
        }
      }
      config.modules.push_back(std::move(entry));
    }
  }
  MOSAIC_TRY(ValidateProjectConfig(config));
  return config;
}

VoidResult SaveProjectConfig(std::string_view project_root, const ProjectConfig &config) {
  ProjectConfig validated = config;
  MOSAIC_TRY(ValidateProjectConfig(validated));

  JsonValue dirs = JsonValue::Object();
  (void)dirs.Set("scenes", JsonValue(std::string_view(validated.asset_dirs.scenes)));
  (void)dirs.Set("animations", JsonValue(std::string_view(validated.asset_dirs.animations)));
  (void)dirs.Set("materials", JsonValue(std::string_view(validated.asset_dirs.materials)));
  (void)dirs.Set("prefabs", JsonValue(std::string_view(validated.asset_dirs.prefabs)));
  (void)dirs.Set("shaders", JsonValue(std::string_view(validated.asset_dirs.shaders)));
  (void)dirs.Set("meshes", JsonValue(std::string_view(validated.asset_dirs.meshes)));
  (void)dirs.Set("textures", JsonValue(std::string_view(validated.asset_dirs.textures)));
  (void)dirs.Set("sounds", JsonValue(std::string_view(validated.asset_dirs.sounds)));
  (void)dirs.Set("other", JsonValue(std::string_view(validated.asset_dirs.other)));

  JsonValue modules = JsonValue::Array();
  for (const ProjectModuleEntry &entry : validated.modules) {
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
  (void)root.Set("source_dir", JsonValue(std::string_view(validated.source_dir)));
  (void)root.Set("startup_scene", JsonValue(std::string_view(validated.startup_scene)));
  (void)root.Set("asset_dirs", std::move(dirs));
  (void)root.Set("modules", std::move(modules));

  const fs::path file =
      PathFromUtf8<fs::path>(project_root) / PathFromUtf8<fs::path>(ProjectConfig::kConfigPath);
  MOSAIC_TRY(platform::fs::CreateDirectories(file.parent_path()));
  const std::string text = root.Dump(2) + "\n";
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

VoidResult EnsureAssetDirectories(const ProjectManager &project) {
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  const fs::path root = PathFromUtf8<fs::path>(project.Root());
  const ProjectConfig &cfg = project.Config();
  constexpr AssetKind kKinds[] = {
      AssetKind::Scene,  AssetKind::AnimGraph, AssetKind::Material, AssetKind::Prefab,
      AssetKind::Shader, AssetKind::Mesh,      AssetKind::Texture,  AssetKind::Sound,
      AssetKind::Other,  AssetKind::Code,
  };
  for (const AssetKind kind : kKinds) {
    MOSAIC_TRY(
        platform::fs::CreateDirectories(root / PathFromUtf8<fs::path>(cfg.AssetDirectory(kind))));
  }
  return {};
}

} // namespace mosaic::editor
