#include "modules/editor_assets/asset_ops.hpp"

#include <filesystem>
#include <span>
#include <system_error>
#include <utility>

#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/project.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] Error IoFail(std::string message) {
  return Error{ErrorCategory::IoFailure, std::move(message)};
}

[[nodiscard]] bool IsSafeVirtualPath(std::string_view path) noexcept {
  if (path.empty() || path.starts_with('/') || path.ends_with('/') ||
      path.find('\\') != std::string_view::npos || path.find('\0') != std::string_view::npos) {
    return false;
  }
  size_t pos = 0u;
  while (pos < path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string_view seg =
        slash == std::string_view::npos ? path.substr(pos) : path.substr(pos, slash - pos);
    if (seg.empty() || seg == "." || seg == "..") {
      return false;
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1u;
  }
  return true;
}

[[nodiscard]] bool IsRefContainer(std::string_view name) noexcept {
  if (EqualsIgnoringCase(name, "pack.json")) {
    return false;
  }
  return (name.size() > 11u && EqualsIgnoringCase(name.substr(name.size() - 11u), ".scene.json")) ||
         (name.size() > 12u &&
          EqualsIgnoringCase(name.substr(name.size() - 12u), ".prefab.json")) ||
         (name.size() > 9u && EqualsIgnoringCase(name.substr(name.size() - 9u), ".mat.json")) ||
         (name.size() > 10u && EqualsIgnoringCase(name.substr(name.size() - 10u), ".animgraph"));
}

[[nodiscard]] VoidResult WriteNewJson(const ProjectManager &project, std::string_view virtual_path,
                                      std::string_view suffix, std::string_view content) {
  if (virtual_path.size() <= suffix.size() ||
      !EqualsIgnoringCase(virtual_path.substr(virtual_path.size() - suffix.size()), suffix)) {
    return std::unexpected(Invalid("path must end in '" + std::string(suffix) + "'"));
  }
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_path));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (fs::exists(disk, ec)) {
    return std::unexpected(Invalid("'" + std::string(virtual_path) + "' already exists"));
  }
  MOSAIC_TRY(platform::fs::CreateDirectories(disk.parent_path()));
  return platform::fs::WriteFileAtomic(disk, std::as_bytes(std::span(content)));
}

bool RewriteJsonRefs(JsonValue &node, std::string_view old_path, std::string_view new_path,
                     std::string_view old_prefix, bool is_dir) {
  bool modified = false;
  if (node.View().IsString()) {
    const auto text = node.View().AsString();
    if (!text) {
      return false;
    }
    if (*text == old_path) {
      node = JsonValue(new_path);
      return true;
    }
    if (is_dir && text->starts_with(old_prefix)) {
      std::string replaced(new_path);
      replaced.push_back('/');
      replaced.append(text->substr(old_prefix.size()));
      node = JsonValue(std::string_view(replaced));
      return true;
    }
    return false;
  }
  if (node.IsArray()) {
    JsonValue out = JsonValue::Array();
    for (u64 i = 0u; i < node.Size(); ++i) {
      JsonValue child = node.View().At(i).Clone();
      if (RewriteJsonRefs(child, old_path, new_path, old_prefix, is_dir)) {
        modified = true;
      }
      (void)out.Push(std::move(child));
    }
    if (modified) {
      node = std::move(out);
    }
    return modified;
  }
  if (node.IsObject()) {
    std::vector<std::pair<std::string, JsonValue>> updates;
    node.View().ForEachMember([&](std::string_view key, JsonView val) {
      JsonValue child = val.Clone();
      if (RewriteJsonRefs(child, old_path, new_path, old_prefix, is_dir)) {
        updates.emplace_back(std::string(key), std::move(child));
      }
    });
    for (auto &[key, val] : updates) {
      (void)node.Set(key, std::move(val));
      modified = true;
    }
    return modified;
  }
  return false;
}

} // namespace

Result<std::string> ResolvePack0Path(const ProjectManager &project, std::string_view virtual_path) {
  if (!project.IsOpen() || project.Packs().empty()) {
    return std::unexpected(Invalid("no project is open"));
  }
  const ProjectPack &base = project.Packs().front();
  if (base.is_zip) {
    return std::unexpected(Invalid("project base pack is a read-only .zip archive"));
  }
  if (!IsSafeVirtualPath(virtual_path)) {
    return std::unexpected(Invalid("invalid asset path '" + std::string(virtual_path) + "'"));
  }
  std::string_view rel = virtual_path;
  if (const std::string &prefix = base.manifest.mount_prefix; !prefix.empty()) {
    if (!rel.starts_with(prefix) || !rel.substr(prefix.size()).starts_with('/')) {
      return std::unexpected(Invalid("path must start with '" + prefix + "/'"));
    }
    rel.remove_prefix(prefix.size() + 1u);
    if (rel.empty()) {
      return std::unexpected(Invalid("cannot modify the pack root"));
    }
  }
  if (EqualsIgnoringCase(rel, "pack.json")) {
    return std::unexpected(Invalid("cannot modify pack.json"));
  }
  const fs::path full = PathFromUtf8<fs::path>(base.path) / PathFromUtf8<fs::path>(rel);
  const auto text = full.u8string();
  return std::string(text.begin(), text.end());
}

VoidResult CreateAssetFolder(const ProjectManager &project, std::string_view virtual_dir) {
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_dir));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (fs::exists(disk, ec)) {
    return std::unexpected(Invalid("'" + std::string(virtual_dir) + "' already exists"));
  }
  return platform::fs::CreateDirectories(disk);
}

VoidResult CreateSceneFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".scene.json",
                      "{\n  \"schema_version\": 1,\n  \"entities\": []\n}\n");
}

VoidResult CreateMaterialFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".mat.json", "{\n  \"schema_version\": 1\n}\n");
}

VoidResult CreateAnimGraphFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".animgraph",
                      "{\n  \"version\": 1,\n  \"result_node\": 0,\n  \"nodes\": [{\"kind\": 0, "
                      "\"name\": \"Result\"}]\n}\n");
}

VoidResult CreatePrefabFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".prefab.json",
                      "{\n  \"schema_version\": 1,\n  \"entities\": []\n}\n");
}

VoidResult CreateShaderFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".slang",
                      "[shader(\"fragment\")]\n"
                      "float4 fragmentMain() : SV_Target {\n"
                      "  return float4(1.0, 1.0, 1.0, 1.0);\n"
                      "}\n");
}

Result<RenameResult> RenameAsset(const ProjectManager &project, std::string_view old_virtual,
                                 std::string_view new_virtual) {
  MOSAIC_TRY_ASSIGN(const std::string old_disk_str, ResolvePack0Path(project, old_virtual));
  MOSAIC_TRY_ASSIGN(const std::string new_disk_str, ResolvePack0Path(project, new_virtual));
  if (old_virtual == new_virtual) {
    return RenameResult{};
  }
  const fs::path old_disk = PathFromUtf8<fs::path>(old_disk_str);
  const fs::path new_disk = PathFromUtf8<fs::path>(new_disk_str);
  std::error_code ec;
  if (!fs::exists(old_disk, ec)) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "'" + std::string(old_virtual) + "' does not exist"});
  }
  if (fs::exists(new_disk, ec)) {
    return std::unexpected(Invalid("'" + std::string(new_virtual) + "' already exists"));
  }
  const bool is_dir = fs::is_directory(old_disk, ec);
  if (const fs::path parent = new_disk.parent_path(); !parent.empty()) {
    MOSAIC_TRY(platform::fs::CreateDirectories(parent));
  }
  fs::rename(old_disk, new_disk, ec);
  if (ec) {
    return std::unexpected(IoFail("rename failed: " + ec.message()));
  }

  RenameResult result{};
  const std::string old_prefix = std::string(old_virtual) + "/";
  const fs::path root = PathFromUtf8<fs::path>(project.Packs().front().path);
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    const auto fname_u8 = it->path().filename().u8string();
    const std::string fname(fname_u8.begin(), fname_u8.end());
    if (it->is_directory(file_ec)) {
      if (fname.starts_with('.') || (it.depth() == 0 && (fname == "mods" || fname == "build" ||
                                                         fname.starts_with("cmake-build-")))) {
        it.disable_recursion_pending();
      }
      continue;
    }
    if (!it->is_regular_file(file_ec) || !IsRefContainer(fname)) {
      continue;
    }
    std::string text;
    if (!platform::fs::ReadTextFile(it->path(), &text)) {
      continue;
    }
    auto parsed = JsonValue::Parse(text);
    if (!parsed) {
      continue;
    }
    if (RewriteJsonRefs(*parsed, old_virtual, new_virtual, old_prefix, is_dir)) {
      const std::string dumped = parsed->Dump(2) + "\n";
      if (platform::fs::WriteFileAtomic(it->path(), std::as_bytes(std::span(dumped)))) {
        ++result.updated_files;
      } else {
        ++result.failed_files;
      }
    }
  }
  return result;
}

VoidResult DeleteAsset(const ProjectManager &project, std::string_view virtual_path) {
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_path));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (!fs::exists(disk, ec)) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "'" + std::string(virtual_path) + "' does not exist"});
  }
  fs::remove_all(disk, ec);
  if (ec) {
    return std::unexpected(IoFail("delete failed: " + ec.message()));
  }
  return {};
}

} // namespace mosaic::editor
